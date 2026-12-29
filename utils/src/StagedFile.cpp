#include "StagedFile.h"
#include "FileVersion.h"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/xattr.h>
#include <vector>
#elif defined(__APPLE__)
#include <copyfile.h>
#elif defined(__FreeBSD__)
#include <sys/acl.h>
#endif

ApprovedDestination ApprovedDestination::Version(const struct stat &s)
{
	return {true, s};
}

bool ApprovedDestination::CaptureRegularFile(std::string &path, struct stat &target, const StageIO &io)
{
	*this = {};
	if (io.stat_entry(path.c_str(), &target) != 0)
		return errno == ENOENT;
	if (S_ISLNK(target.st_mode)) {
		std::unique_ptr<char, decltype(&free)> resolved(io.resolve(path.c_str(), nullptr), &free);
		if (!resolved)
			return false;
		path.assign(resolved.get());
		if (io.stat_entry(path.c_str(), &target) != 0)
			return false;
	}
	if (!S_ISREG(target.st_mode)) {
		errno = EINVAL;
		return false;
	}
	const int fd = io.open_file(path.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW, 0);
	if (fd == -1)
		return false;
	struct stat opened{};
	const int result = fstat(fd, &opened);
	if (close(fd) != 0 || result != 0)
		return false;
	if (!SameFileVersion(target, opened)) {
		errno = ESTALE;
		return false;
	}
	*this = Version(target);
	return true;
}

bool ApprovedDestination::Matches(const std::string &path, const StageIO &io) const
{
	struct stat current{};
	if (io.stat_entry(path.c_str(), &current) != 0)
		return !exists && errno == ENOENT;
	if (exists && SameFileVersion(snapshot, current))
		return true;
	errno = exists ? ESTALE : EEXIST;
	return false;
}

StagedFile::StagedFile(const std::string &destination, const ApprovedDestination &approved,
		const std::string &parent, const StageIO &io)
	: _destination(destination), _approved(approved), _io(io)
{
	if (!_approved.Matches(destination, _io))
		return;
	const auto slash = destination.rfind('/');
	_directory = parent.empty() ? destination.substr(0, slash == std::string::npos ? 0 : slash + 1) : parent + "/";
	const std::string base = _directory.empty() ? "." : _directory;
	_directory+= ".far2l-stage-XXXXXX";
	_path = _directory + "/item";
	if (mkdtemp(_directory.data()) || ((errno == EACCES || errno == EPERM)
			&& _io.make_private_dir && _io.make_private_dir(_directory))) {
		_path.replace(0, _directory.size(), _directory);
		// Hold both directories for cleanup even if their names change.
		_parent_fd = open(base.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		_stage_fd = _io.open_file(_directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW, 0);
		if (_stage_fd < 0) {
			const int error = errno;
			_io.remove_dir(_directory.c_str());
			_directory.clear();
			_path.clear();
			errno = error;
		}
	} else {
		_directory.clear();
		_path.clear();
	}
}

StagedFile::~StagedFile()
{
	const int error = errno;
	if (_stage_fd != -1) {
		if (!_keep) {
			const bool denied = unlinkat(_stage_fd, "item", 0) != 0 && (errno == EPERM || errno == EACCES);
			const int parent = _parent_fd == -1 ? AT_FDCWD : _parent_fd;
			const char *name = _directory.c_str();
			if (_parent_fd != -1)
				name+= _directory.rfind('/') + 1;
			struct stat opened{}, current{};
			if (fstat(_stage_fd, &opened) == 0
					&& (parent == AT_FDCWD ? _io.stat_entry(name, &current)
							: fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW)) == 0
					&& opened.st_dev == current.st_dev && opened.st_ino == current.st_ino) {
				if (denied)
					_io.unlink_entry(_path.c_str());
				if (unlinkat(parent, name, AT_REMOVEDIR) != 0 && (errno == EPERM || errno == EACCES))
					_io.remove_dir(_directory.c_str());
			}
		}
		close(_stage_fd);
	}
	if (_parent_fd != -1)
		close(_parent_fd);
	errno = error;
}

// Operate on the descriptors already opened for this save. An ACL failure
// must abort replacement rather than dropping a named access restriction.
int CopyAccessACL(int source, int destination)
{
#if defined(__APPLE__)
	return fcopyfile(source, destination, nullptr, COPYFILE_ACL);
#elif defined(__linux__)
	const char *key = "system.posix_acl_access";
	const auto size = fgetxattr(source, key, nullptr, 0);
	if (size >= 0) {
		std::vector<char> acl(size);
		if (fgetxattr(source, key, acl.data(), acl.size()) != size)
			return -1;
		return fsetxattr(destination, key, acl.data(), acl.size(), 0);
	}
	if (errno == ENODATA) {
		if (fgetxattr(destination, key, nullptr, 0) >= 0)
			return fremovexattr(destination, key);
		if (errno == ENODATA)
			return 0;
	}
	return errno == ENOTSUP ? 0 : -1;
#elif defined(__FreeBSD__)
	const int nfs4 = fpathconf(source, _PC_ACL_NFS4);
	if (nfs4 < 0 && errno != EINVAL)
		return -1;
	if (nfs4 <= 0) {
		const int extended = fpathconf(source, _PC_ACL_EXTENDED);
		if (extended <= 0)
			return extended == 0 || errno == EINVAL ? 0 : -1;
	}
	const acl_type_t type = nfs4 > 0 ? ACL_TYPE_NFS4 : ACL_TYPE_ACCESS;
	acl_t acl = acl_get_fd_np(source, type);
	if (!acl)
		return -1;
	const int result = acl_set_fd_np(destination, acl, type);
	const int error = errno;
	acl_free(acl);
	errno = error;
	return result;
#else
	return 0;
#endif
}

// A replacement must not silently broaden access or change ownership.
static bool PreserveAccess(const std::string &from, const std::string &to,
		const struct stat &original, const StageIO &io)
{
	const int flags = O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
	const int fd = io.open_file(to.c_str(), O_WRONLY | flags, 0);
	if (fd < 0)
		return false;
	struct CloseFD {
		int value;
		~CloseFD() {
			const int error = errno;
			if (value != -1) close(value);
			errno = error;
		}
	} guard{fd};
	struct stat staged{};
	if (fstat(fd, &staged) != 0 || !S_ISREG(staged.st_mode))
		return false;
	if (io.set_mode(fd, original.st_mode & 0777) != 0)
		return false;
	// The existing target may be writable but not readable.
	CloseFD input{io.open_file(from.c_str(), O_WRONLY | flags, 0)};
	if (input.value == -1)
		return false;
	struct stat inspected{};
	if (fstat(input.value, &inspected) != 0 || !SameFileVersion(inspected, original)) {
		errno = ESTALE;
		return false;
	}
	if (io.copy_acl(input.value, fd) != 0)
		return false;
	if ((original.st_uid != staged.st_uid || original.st_gid != staged.st_gid)
			&& io.set_owner(to.c_str(), original.st_uid, original.st_gid) != 0)
		return false;
	guard.value = -1;
	return close(fd) == 0;
}

// On filesystems without an exclusive rename or hard links, write only to
// a descriptor created with O_EXCL. Never rename over a checked placeholder.
static bool CopyExclusive(const std::string &from, const std::string &to, const StageIO &io)
{
	const int input = io.open_file(from.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0);
	if (input == -1)
		return false;
	struct stat source{};
	if (fstat(input, &source) != 0 || !S_ISREG(source.st_mode)) {
		close(input);
		return false;
	}
	const int output = io.open_file(to.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, source.st_mode & 0777);
	if (output == -1) {
		const int error = errno;
		close(input);
		errno = error;
		return false;
	}
	int error = 0;
	char buffer[16384];
	off_t remaining = source.st_size;
	while (remaining > 0 && !error) {
		const ssize_t count = read(input, buffer, std::min<off_t>(remaining, sizeof(buffer)));
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			error = count == 0 ? EIO : errno;
			break;
		}
		for (ssize_t offset = 0; offset < count;) {
			const auto written = write(output, buffer + offset, count - offset);
			if (written < 0 && errno == EINTR)
				continue;
			if (written <= 0) {
				error = written == 0 ? EIO : errno;
				break;
			}
			offset+= written;
		}
		remaining-= count;
	}
	close(input);
	if (!error && fsync(output) != 0)
		error = errno;
	struct stat created{};
	const bool known = fstat(output, &created) == 0;
	if (!known && !error)
		error = errno;
	if (close(output) != 0 && !error)
		error = errno;
	if (!known || !ApprovedDestination::Version(created).Matches(to, io)) {
		errno = error ? error : ESTALE;
		return false;
	}
	if (error || created.st_size != source.st_size) {
		io.unlink_entry(to.c_str());
		errno = error ? error : EIO;
		return false;
	}
	return true;
}

static int RenameWithFlags(const char *from, const char *to, bool exchange)
{
#ifdef __APPLE__
	return renamex_np(from, to, exchange ? RENAME_SWAP : RENAME_EXCL);
#elif defined(__linux__) && defined(SYS_renameat2)
	return syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, exchange ? 2 : 1);
#else
	errno = ENOTSUP;
	return -1;
#endif
}

static bool Unsupported(const StageIO &io)
{
	return errno == ENOSYS || errno == ENOTSUP || errno == EINVAL
		|| (io.make_private_dir && (errno == EPERM || errno == EACCES));
}

static bool InstallExclusive(const std::string &from, const std::string &to, const StageIO &io,
		bool *copied = nullptr)
{
	if (RenameWithFlags(from.c_str(), to.c_str(), false) == 0)
		return true;
	if (!Unsupported(io))
		return false;
	if (io.link_entry(from.c_str(), to.c_str()) == 0) {
		io.unlink_entry(from.c_str());
		return true;
	}
	if (errno != ENOTSUP && errno != ENOSYS && errno != EPERM)
		return false;
	// Do not copy a displaced file back with different metadata on rollback.
	if (!copied || !CopyExclusive(from, to, io))
		return false;
	*copied = true;
	return true;
}

// A rename itself may change ctime. Check the actual displaced file against
// the approved inode and the version fields that survive a rename.
static bool MatchesMoved(const std::string &path, const struct stat &before, const StageIO &io)
{
	struct stat after{};
	if (io.stat_entry(path.c_str(), &after) != 0)
		return false;
	after.st_ctim = before.st_ctim;
	return SameFileVersion(before, after);
}

bool StagedFile::Publish(bool inherit_parent)
{
	if (_path.empty()) {
		errno = EINVAL;
		return false;
	}
	if (!_approved.exists) {
		if (inherit_parent) {
			_copied = CopyExclusive(_path, _destination, _io);
			return _copied;
		}
		return InstallExclusive(_path, _destination, _io, &_copied);
	}

	const auto &original = _approved.snapshot;
	if (!_approved.Matches(_destination, _io))
		return false;
	if (S_ISREG(original.st_mode) && !PreserveAccess(_destination, _path, original, _io))
		return false;
	struct stat staged{};
	if (_io.stat_entry(_path.c_str(), &staged) != 0 || !_approved.Matches(_destination, _io))
		return false;

	const std::string backup = _directory + "/previous";
	const std::string candidate = _directory + "/candidate";
	const bool swapped = RenameWithFlags(_path.c_str(), _destination.c_str(), true) == 0;
	if (!swapped && (!Unsupported(_io) || _io.rename_entry(_destination.c_str(), backup.c_str()) != 0))
		return false;
	const auto &previous = swapped ? _path : backup;
	int error = ESTALE;
	if (MatchesMoved(previous, original, _io)) {
		if (swapped)
			return true;
		if (InstallExclusive(_path, _destination, _io)) {
			_io.unlink_entry(previous.c_str());
			return true;
		}
		error = errno;
	} else if (swapped) {
		// Only discard our own output. Preserve a competing writer on rollback.
		if (_io.rename_entry(_destination.c_str(), candidate.c_str()) == 0) {
			if (MatchesMoved(candidate, staged, _io))
				_io.unlink_entry(candidate.c_str());
			else {
				InstallExclusive(candidate, _destination, _io);
				_keep = true;
			}
		}
	}
	if (!InstallExclusive(previous, _destination, _io))
		_keep = true;
	if (_keep)
		fprintf(stderr, "far2l: concurrent replacement, recovery files in '%s'\n", _directory.c_str());
	errno = error;
	return false;
}
