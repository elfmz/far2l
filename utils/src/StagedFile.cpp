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
// Keep the Mach boolean macros out of callers that embed this implementation.
#pragma push_macro("TRUE")
#pragma push_macro("FALSE")
#include <sys/acl.h>
#pragma pop_macro("FALSE")
#pragma pop_macro("TRUE")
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
	// fcopyfile can report success when the ACL write was denied. Preserve
	// the error so WinPort can retry with the same descriptors via sudo.
	acl_t acl = acl_get_fd(source);
	if (!acl) {
		if (errno != ENOENT)
			return errno == ENOTSUP ? 0 : -1;
		// The staged file may have inherited an ACL from its directory.
		acl = acl_get_fd(destination);
		if (!acl)
			return errno == ENOENT || errno == ENOTSUP ? 0 : -1;
		acl_free(acl);
		acl = acl_init(0);
		if (!acl)
			return -1;
	}
	const int result = acl_set_fd(destination, acl);
	const int error = errno;
	acl_free(acl);
	errno = error;
	return result;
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
static bool PreserveAccess(int directory, const std::string &from, const std::string &to,
		const struct stat &original, const StageIO &io, bool &owner_denied)
{
	const int flags = O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC;
	int fd = openat(directory, "item", O_WRONLY | flags);
	if (fd < 0 && io.make_private_dir && (errno == EACCES || errno == EPERM))
		fd = io.open_file(to.c_str(), O_WRONLY | flags, 0);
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
	struct stat staged{}, inside{};
	if (fstat(fd, &staged) != 0 || !S_ISREG(staged.st_mode))
		return false;
	if (fstatat(directory, "item", &inside, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!SameFileVersion(inside, staged)) {
			errno = ESTALE;
			return false;
		}
	} else if (!io.make_private_dir || (errno != EACCES && errno != EPERM))
		return false;
	if (io.set_mode(fd, original.st_mode & 0777) != 0)
		return false;
	// FarFTP may replace a read-only export in a writable directory.
	// Editor saves can also target a write-only file.
	CloseFD input{open(from.c_str(), O_RDONLY | flags)};
	if (input.value == -1 && (errno == EACCES || errno == EPERM))
		input.value = io.open_file(from.c_str(), O_WRONLY | flags, 0);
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
			&& io.set_owner(to.c_str(), original.st_uid, original.st_gid) != 0) {
		owner_denied = errno == EPERM || errno == EACCES;
		return false;
	}
	guard.value = -1;
	return close(fd) == 0;
}

// On filesystems without an exclusive rename or hard links, write only to
// a descriptor created with O_EXCL. Never rename over a checked placeholder.
static void DiscardIncomplete(const std::string &path, const std::string &stage, const struct stat &created,
		const StageIO &io);

static bool CopyExclusive(const std::string &from, const std::string &to, const StageIO &io,
		bool inherit_parent = false)
{
	const int input = io.open_file(from.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW, 0);
	if (input == -1)
		return false;
	struct stat source{};
	if (fstat(input, &source) != 0 || !S_ISREG(source.st_mode)) {
		close(input);
		return false;
	}
	const int output = io.open_file(to.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL,
			inherit_parent ? 0666 : source.st_mode & 0777);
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
		DiscardIncomplete(to, from, created, io);
		errno = error ? error : EIO;
		return false;
	}
	return true;
}

int StageRename(int dir, const char *from, const char *to, bool exchange)
{
#ifdef __APPLE__
	return renameatx_np(dir, from, AT_FDCWD, to, exchange ? RENAME_SWAP : RENAME_EXCL);
#elif defined(__linux__) && defined(SYS_renameat2)
	return syscall(SYS_renameat2, dir, from, AT_FDCWD, to, exchange ? 2 : 1);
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
		bool *copied = nullptr, int directory = AT_FDCWD)
{
	const char *name = directory == AT_FDCWD ? from.c_str() : "item";
	if (io.rename_with_flags(directory, name, to.c_str(), false) == 0)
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
static bool SameMovedVersion(struct stat after, const struct stat &before)
{
	after.st_ctim = before.st_ctim;
	return SameFileVersion(before, after);
}

static bool MatchesMoved(const std::string &path, const struct stat &before, const StageIO &io)
{
	struct stat after{};
	return io.stat_entry(path.c_str(), &after) == 0 && SameMovedVersion(after, before);
}

static bool MatchesMovedAt(int dir, const char *name, const struct stat &before)
{
	struct stat after{};
	return fstatat(dir, name, &after, AT_SYMLINK_NOFOLLOW) == 0 && SameMovedVersion(after, before);
}

// After exchange, the displaced file belongs to the open directory. Its
// previous pathname can no longer identify either the directory or the file.
static bool RestoreAt(int dir, const char *name, const char *destination, const StageIO &io)
{
	if (io.rename_with_flags(dir, name, destination, false) == 0)
		return true;
	if (!Unsupported(io) || linkat(dir, name, AT_FDCWD, destination, 0) != 0)
		return false;
	return unlinkat(dir, name, 0) == 0;
}

// Move a failed copy into the private directory before removing anything.
// If the name changed since fstat, restore that file without overwriting a third writer.
static void DiscardIncomplete(const std::string &path, const std::string &stage, const struct stat &created,
		const StageIO &io)
{
	const std::string failed = stage + ".failed";
	if (io.rename_entry(path.c_str(), failed.c_str()) != 0)
		return;
	if (MatchesMoved(failed, created, io))
		io.unlink_entry(failed.c_str());
	else if (!InstallExclusive(failed, path, io))
		fprintf(stderr, "far2l: competing file retained at '%s'\n", failed.c_str());
}

bool StagedFile::Publish(bool inherit_parent, const std::function<bool(int)> &on_owner_denied)
{
	if (_path.empty()) {
		errno = EINVAL;
		return false;
	}
	struct stat opened{}, named{};
	if (fstat(_stage_fd, &opened) != 0 || _io.stat_entry(_directory.c_str(), &named) != 0
			|| opened.st_dev != named.st_dev || opened.st_ino != named.st_ino) {
		errno = ESTALE;
		return false;
	}
	if (!_approved.exists) {
		if (inherit_parent) {
			_copied = CopyExclusive(_path, _destination, _io, true);
			return _copied;
		}
		return InstallExclusive(_path, _destination, _io, &_copied, _stage_fd);
	}

	const auto &original = _approved.snapshot;
	if (!_approved.Matches(_destination, _io))
		return false;
	bool owner_denied = false;
	if (S_ISREG(original.st_mode) && !PreserveAccess(_stage_fd, _destination, _path, original, _io, owner_denied))
		return owner_denied && on_owner_denied && _approved.Matches(_destination, _io)
				&& on_owner_denied(_stage_fd);
	struct stat staged{};
	if (_io.stat_entry(_path.c_str(), &staged) != 0 || !_approved.Matches(_destination, _io))
		return false;

	int error = ESTALE;
	if (_io.rename_with_flags(_stage_fd, "item", _destination.c_str(), true) == 0) {
		if (MatchesMovedAt(_stage_fd, "item", original))
			return true;
		// Never let cleanup unlink the displaced file if rollback fails.
		_keep = true;
		if (renameat(AT_FDCWD, _destination.c_str(), _stage_fd, "candidate") == 0) {
			if (MatchesMovedAt(_stage_fd, "candidate", staged)) {
				if (RestoreAt(_stage_fd, "item", _destination.c_str(), _io))
					_keep = unlinkat(_stage_fd, "candidate", 0) != 0;
			} else {
				// A later writer owns the destination. Retain the displaced file.
				RestoreAt(_stage_fd, "candidate", _destination.c_str(), _io);
			}
		} else if (errno == ENOENT) {
			_keep = !RestoreAt(_stage_fd, "item", _destination.c_str(), _io);
		}
	} else {
		// Both installation and rollback need a non-overwriting operation.
		// Check capability inside the stage while the approved file is still in place.
		if (!Unsupported(_io))
			return false;
		const std::string backup = _directory + "/previous";
		const std::string candidate = _directory + "/candidate";
		if (_io.rename_with_flags(_stage_fd, "item", candidate.c_str(), false) == 0) {
			if (_io.rename_entry(candidate.c_str(), _path.c_str()) != 0)
				return false;
		} else if (!Unsupported(_io) || _io.link_entry(_path.c_str(), candidate.c_str()) != 0
				|| _io.unlink_entry(candidate.c_str()) != 0)
			return false;
		if (!_approved.Matches(_destination, _io)
				|| _io.rename_entry(_destination.c_str(), backup.c_str()) != 0)
			return false;
		if (MatchesMoved(backup, original, _io)) {
			if (InstallExclusive(_path, _destination, _io, nullptr, _stage_fd)) {
				_io.unlink_entry(backup.c_str());
				return true;
			}
			error = errno;
		}
		_keep = !InstallExclusive(backup, _destination, _io);
	}
	if (_keep)
		fprintf(stderr, "far2l: concurrent replacement, recovery files in '%s'\n", _directory.c_str());
	errno = error;
	return false;
}
