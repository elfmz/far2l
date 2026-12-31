#pragma once

#include <cstdint>
#include <cerrno>
#include <fcntl.h>
#include <functional>
#include <limits.h>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

#include "RandomString.h"
#include "sudo.h"
#include "ScopeHelpers.h"
#include "CopyMetadata.hpp"
#include "NativeFileOperations.hpp"

inline bool SameCopyVersion(const struct stat &a, const struct stat &b)
{
	return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_nlink == b.st_nlink
		&& a.st_size == b.st_size && a.st_mode == b.st_mode
		&& a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec
		&& a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

// A user may still own a file after leaving its group. Replacing the inode
// would then require a group change that even the file owner cannot make.
inline bool CanPreserveCopyOwnership(const struct stat &file, const std::string &path)
{
	const auto user = geteuid();
	if (!user) return true;
	if (user != file.st_uid) return false;
	if (getegid() == file.st_gid) return true;
	// No group change is needed if the stage and its file inherit this GID.
	const auto slash = path.rfind('/');
	const auto parent = slash == std::string::npos ? "." : path.substr(0, slash + 1);
	struct stat dir{};
	if (stat(parent.c_str(), &dir) == 0 && dir.st_gid == file.st_gid) {
#ifdef __APPLE__
		return true;
#else
		if (dir.st_mode & S_ISGID) return true;
#endif
	}
	const int count = getgroups(0, nullptr);
	if (count <= 0) return false;
	std::vector<gid_t> groups(count);
	const int actual = getgroups(count, groups.data());
	for (int i = 0; i < actual; ++i)
		if (groups[i] == file.st_gid) return true;
	return false;
}

// Prefer staged replacement. A shared inode or a file we may write but cannot
// replace needs an identity-checked update through the existing descriptor.
class CopyDestination
{
	std::string _directory;
	std::string _name;
	FDScope _parent, _stage, _writer;
	bool _keep = false;
	bool _created = false;
	std::string _resolved;
	struct stat _original{};
	bool _overwrite_in_place = false;
	bool _verify_version = false;
	bool _missing_target = false;

	// Follow final-component links without requiring the final file to exist.
	// Keep ".." intact until the OS has resolved any directory symlinks.
	static bool MissingTarget(std::string path, std::string &target)
	{
		char text[PATH_MAX + 1];
		for (unsigned depth = 0; depth < 40; ++depth) {
			const auto len = sdc_readlink(path.c_str(), text, sizeof(text));
			if (len < 0) return false;
			if (!len || size_t(len) == sizeof(text)) {
				errno = ENAMETOOLONG;
				return false;
			}
			path.resize(text[0] == '/' ? 0 : path.rfind('/') + 1);
			path.append(text, len);
			struct stat entry{};
			if (!sdc_lstat(path.c_str(), &entry)) {
				if (S_ISLNK(entry.st_mode)) continue;
				errno = EEXIST;
				return false;
			}
			if (errno != ENOENT || path.back() == '/') return false;
			const auto slash = path.rfind('/');
			const auto parent = slash == std::string::npos ? "." : path.substr(0, slash + 1);
			if (!sdc_realpath(parent.c_str(), text)) return false;
			target = text;
			if (target.back() != '/') target += '/';
			target += path.substr(slash + 1);
			return true;
		}
		errno = ELOOP;
		return false;
	}

	bool Matches(const struct stat &st) const
	{
		return st.st_dev == _original.st_dev && st.st_ino == _original.st_ino;
	}

	bool StillNamed(const std::string &destination) const
	{
		struct stat named{};
		if (sdc_stat(destination.c_str(), &named)) return false;
		if (Matches(named)) return true;
		errno = EEXIST;
		return false;
	}

	bool SameDirectory(const struct stat &held) const
	{
		struct stat named{};
		if (fstatat(_parent, _directory.c_str(), &named, AT_SYMLINK_NOFOLLOW)) return false;
		if (held.st_dev == named.st_dev && held.st_ino == named.st_ino) return true;
		errno = ESTALE;
		return false;
	}

	bool SameStage() const
	{
		struct stat held{};
		return _stage.Valid() && !fstat(_stage, &held) && SameDirectory(held);
	}

	bool DiscardDirectory(const struct stat &created)
	{
		const int error = errno;
		if (SameDirectory(created)) unlinkat(_parent, _directory.c_str(), AT_REMOVEDIR);
		_stage.CheckedClose();
		errno = error;
		return false;
	}

	bool CloseWriter()
	{
		return !_writer.Valid() || close(_writer.Detach()) == 0;
	}

	bool ReadyToPublish()
	{
		if (!SameStage()) {
			errno = ESTALE;
			return false;
		}
		if (_writer.Valid()) {
			struct stat named{}, held{};
			if (fstat(_writer, &held) || fstatat(_stage, "item", &named, AT_SYMLINK_NOFOLLOW)) return false;
			if (held.st_dev != named.st_dev || held.st_ino != named.st_ino || held.st_nlink != 1) {
				errno = ESTALE;
				return false;
			}
		}
		return CloseWriter();
	}

public:
	bool create_new = false;

	~CopyDestination()
	{
		const int error = errno;
		CloseWriter();
		if (!_keep && _stage.Valid()) {
			if (_created) unlinkat(_stage, "item", 0);
			if (SameStage()) unlinkat(_parent, _directory.c_str(), AT_REMOVEDIR);
		}
		errno = error;
	}

	bool Prepare(const std::string &source, const std::string &destination, bool in_place,
			uint64_t device = 0, uint64_t inode = 0, bool check_approval = false)
	{
		struct stat dst{};
		if (sdc_lstat(destination.c_str(), &dst) != 0) {
			if (errno != ENOENT || in_place || (check_approval && inode)) return false;
			create_new = true;
			return true;
		}

		struct stat src{};
		if (sdc_stat(source.c_str(), &src) != 0) return false;
		if (S_ISLNK(dst.st_mode)) {
			char path[PATH_MAX + 1];
			if (!sdc_realpath(destination.c_str(), path)) {
				if (errno != ENOENT || in_place || !S_ISREG(src.st_mode)) return false;
				if (check_approval && (device != uint64_t(dst.st_dev) || inode != uint64_t(dst.st_ino))) {
					errno = EEXIST;
					return false;
				}
				if (!MissingTarget(destination, _resolved) || !Stage(_resolved, {})) return false;
				_original = dst;
				_missing_target = true;
				return true;
			}
			if (sdc_lstat(path, &dst) || S_ISLNK(dst.st_mode)) return false;
			_resolved = path;
		}
		if (src.st_dev == dst.st_dev && src.st_ino == dst.st_ino) {
			errno = EINVAL;
			return false;
		}
		if (check_approval && (device != uint64_t(dst.st_dev) || inode != uint64_t(dst.st_ino))) {
			errno = EEXIST;
			return false;
		}
		if (in_place || !S_ISREG(dst.st_mode)) return true;

		_original = dst;
		const auto &path = _resolved.empty() ? destination : _resolved;
		const auto slash = path.rfind('/');
		const auto parent = slash == std::string::npos ? "." : path.substr(0, slash + 1);
		// If staging needs extra privileges, the normal WinPort open can ask
		// for elevation. BeginOverwrite validates the returned fd before truncate.
		_overwrite_in_place = dst.st_nlink > 1 || !CanPreserveCopyOwnership(dst, path)
				|| access(path.c_str(), R_OK) != 0 || access(parent.c_str(), W_OK | X_OK) != 0;
		if (_overwrite_in_place || Stage(path, dst)) return true;
		_overwrite_in_place = errno == EACCES || errno == EPERM;
		return _overwrite_in_place;
	}

	bool OverwriteInPlace() const { return _overwrite_in_place; }

	bool BeginOverwrite(int source, int output, const std::string &destination) const
	{
		struct stat src{}, dst{};
		if (fstat(source, &src) || fstat(output, &dst)) return false;
		if (!_overwrite_in_place || !S_ISREG(dst.st_mode) || !Matches(dst) || Matches(src)) {
			errno = EEXIST;
			return false;
		}
		return StillNamed(destination) && ftruncate(output, 0) == 0;
	}

	bool Stage(const std::string &destination, const struct stat &dst, bool verify_version = false)
	{
		_original = dst;
		_verify_version = verify_version;
		const auto slash = destination.rfind('/');
		const auto parent = slash == std::string::npos ? "." : destination.substr(0, slash + 1);
		_name = destination.substr(slash + 1);
#if defined(O_PATH)
		constexpr int access_mode = O_PATH;
#elif defined(O_SEARCH)
		constexpr int access_mode = O_SEARCH;
#else
		constexpr int access_mode = O_RDONLY;
#endif
		_parent = open(parent.c_str(), access_mode | O_DIRECTORY | O_CLOEXEC);
		if (!_parent.Valid()) return false;
		for (unsigned attempt = 0; attempt < 32; ++attempt) {
			_directory = ".far2l-copy-";
			RandomStringAppend(_directory, 16, 16, RNDF_ALNUM);
			if (mkdirat(_parent, _directory.c_str(), 0700) != 0) {
				if (errno == EEXIST) continue;
				return false;
			}
			struct stat created{}, held{};
			if (fstatat(_parent, _directory.c_str(), &created, AT_SYMLINK_NOFOLLOW)) return false;
			if (!S_ISDIR(created.st_mode)) {
				errno = ESTALE;
				return false;
			}
			// Fixed mount ownership or permissions can prevent private staging.
			if (created.st_uid != geteuid() || (created.st_mode & 0077)) {
				errno = EPERM;
				return DiscardDirectory(created);
			}
			_stage = openat(_parent, _directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
			if (!_stage.Valid() || fstat(_stage, &held)) return DiscardDirectory(created);
			if (held.st_dev != created.st_dev || held.st_ino != created.st_ino
					|| held.st_uid != geteuid() || (held.st_mode & 0077)) {
				errno = ESTALE;
				return DiscardDirectory(created);
			}
			if (!SameDirectory(held)) return DiscardDirectory(created);
#ifdef __APPLE__
			// A replacement must not inherit the parent's ACL, even during
			// serialization or if the staged image is retained for recovery.
			if (dst.st_nlink && !ClearCopyACL(_stage)) return DiscardDirectory(created);
#elif defined(__linux__) || defined(__CYGWIN__)
			// With no inherited default, an access ACL on the item can only
			// come from a successful source attribute transfer.
			if (dst.st_nlink && fremovexattr(_stage, "system.posix_acl_default") != 0
					&& errno != ENODATA && errno != ENOTSUP)
				return DiscardDirectory(created);
#endif
			create_new = true;
			return true;
		}
		return false;
	}

	bool Staged() const { return _stage.Valid(); }

	// The transfer and the metadata update share one open file. Check both
	// closes before installing it and never reopen the workspace by pathname.
	int OpenStage(mode_t mode, int flags = 0)
	{
		if (!SameStage()) {
			errno = ESTALE;
			return -1;
		}
		if (!_writer.Valid()) {
			_writer = openat(_stage, "item", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW | flags, mode);
			if (!_writer.Valid()) return -1;
			_created = true;
		}
		return fcntl(_writer, F_DUPFD_CLOEXEC, 0);
	}

	bool Publish(const std::string &destination)
	{
		if (!Staged()) return !_overwrite_in_place || StillNamed(destination);
		if (!ReadyToPublish()) return false;
		if (!_resolved.empty() && !StillNamed(destination)) return false;
		struct stat current{};
		if (fstatat(_parent, _name.c_str(), &current, AT_SYMLINK_NOFOLLOW)) return false;
		if (_verify_version && !SameCopyVersion(current, _original)) {
			errno = ESTALE;
			return false;
		}
		if (!Matches(current) || current.st_nlink != _original.st_nlink) {
			errno = EEXIST;
			return false;
		}
		return renameat(_stage, "item", _parent, _name.c_str()) == 0;
	}

	// Only the unsupported-operation cases may use an exclusive copy.
	// Keep the verified input open if a filesystem cannot rename or link it.
	bool PublishNew(FDScope &input, bool &can_copy)
	{
		can_copy = false;
		if (!ReadyToPublish()) return false;
		if (RenameNoReplaceAt(_stage, "item", _parent, _name.c_str()) == 0) return true;
		if (errno != ENOSYS && errno != ENOTSUP && errno != EINVAL) return false;
		if (linkat(_stage, "item", _parent, _name.c_str(), 0) == 0) return true;
		if (errno != ENOSYS && errno != ENOTSUP && errno != EPERM && errno != EINVAL) return false;
		input = openat(_stage, "item", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		can_copy = input.Valid();
		return false;
	}

	static bool CopyContents(int input, int output, bool &partial, const std::function<bool()> &cancelled = {})
	{
		off_t size = 0;
		char block[16384];
		for (;;) {
			if (cancelled && cancelled()) {
				errno = ECANCELED;
				return false;
			}
			ssize_t n = read(input, block, sizeof(block));
			if (n < 0 && errno == EINTR) continue;
			if (n < 0) return false;
			if (!n) break;
			for (ssize_t pos = 0; pos < n;) {
				if (cancelled && cancelled()) {
					errno = ECANCELED;
					return false;
				}
				const ssize_t written = write(output, block + pos, n - pos);
				if (written < 0 && errno == EINTR) continue;
				if (written <= 0) {
					if (!written) errno = EIO;
					return false;
				}
				partial = true;
				pos+= written;
			}
			size+= n;
		}
		return ftruncate(output, size) == 0;
	}

	int CreateExclusive(mode_t mode = 0644) const
	{
		return openat(_parent, _name.c_str(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, mode);
	}

private:
	// No exclusive rename or hard links. Only write a file that we created
	// through the held parent, and never unlink a competing directory entry.
	bool CopyNewTarget(const std::string &destination, int input, const struct stat &staged,
			struct stat *move_target, const std::function<bool()> &cancelled)
	{
		struct stat source{};
		if (fstat(input, &source)) return false;
		if (!SameCopyVersion(source, staged) || (move_target && !SameCopyVersion(source, *move_target))) {
			errno = ESTALE;
			return false;
		}
		FDScope output(CreateExclusive(0600));
		struct stat created{}, saved{};
		if (!output.Valid()) return false;
		while (fstat(output, &created))
			if (errno != EINTR) return false;
		bool partial = false;
		auto transfer = [&]() {
			if (!CopyContents(input, output, partial, cancelled) || fstat(input, &source)) return false;
			if (!SameCopyVersion(source, staged)) {
				errno = ESTALE;
				return false;
			}
			if ((created.st_uid != staged.st_uid || created.st_gid != staged.st_gid)
					&& fchown(output, staged.st_uid, staged.st_gid)) return false;
			const timespec times[] = {staged.st_atim, staged.st_mtim};
			if (!PreserveCopyAttributes(input, output, true, true) || sdc_fchmod(output, staged.st_mode & 07777)
					|| sdc_futimens(output, times) || fsync(output) || fstat(output, &saved)) return false;
			if (saved.st_size == staged.st_size && saved.st_nlink == 1) return true;
			errno = ESTALE;
			return false;
		};
		int error = transfer() ? 0 : errno;
		if (close(output.Detach()) && !error) error = errno;
		struct stat named{}, linked{};
		const bool ours = !fstatat(_parent, _name.c_str(), &named, AT_SYMLINK_NOFOLLOW)
				&& named.st_dev == created.st_dev && named.st_ino == created.st_ino;
		if (error || !ours) {
			if (ours) unlinkat(_parent, _name.c_str(), 0);
			errno = error ? error : ESTALE;
			return false;
		}
		if (sdc_stat(destination.c_str(), &linked) || !SameCopyVersion(saved, linked)) {
			errno = ESTALE;
			return false;
		}
		// A copy creates a different inode. Verify it before deleting a move source.
		if (move_target) *move_target = saved;
		return true;
	}

public:
	bool PublishFile(const std::string &destination, bool copy_mode, bool copy_xattrs,
			struct stat *move_target = nullptr, const std::function<bool()> &cancelled = {})
	{
		if (!Staged()) return Publish(destination);
		if (!_writer.Valid() || !SameStage()) {
			errno = ESTALE;
			return false;
		}
		if (_missing_target) {
			std::string target;
			struct stat link{}, held{}, named{};
			if (sdc_lstat(destination.c_str(), &link) || !SameCopyVersion(link, _original)
					|| !MissingTarget(destination, target) || target != _resolved
					|| fstat(_parent, &held) || sdc_stat(target.substr(0, target.rfind('/') + 1).c_str(), &named)
					|| held.st_dev != named.st_dev || held.st_ino != named.st_ino) {
				errno = ESTALE;
				return false;
			}
			// Publish only to a still-missing name, leaving the link untouched.
			FDScope input;
			struct stat staged{};
			if (fstat(_writer, &staged)) return false;
			bool can_copy;
			if (PublishNew(input, can_copy)) return true;
			return can_copy && CopyNewTarget(destination, input, staged, move_target, cancelled);
		}
		FDScope original(openat(_parent, _name.c_str(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
		struct stat current{}, staged{};
		if (!original.Valid() || fstat(original, &current) || fstat(_writer, &staged)) return false;
		if (!Matches(current)) {
			errno = EEXIST;
			return false;
		}
		const bool change_owner = current.st_uid != staged.st_uid || current.st_gid != staged.st_gid;
		if (change_owner && fchown(_writer, current.st_uid, current.st_gid)) return false;
		const auto mode = copy_mode ? staged.st_mode : current.st_mode;
		const mode_t mask = copy_mode && !change_owner ? 07777 : 0777;
		bool keep_acl = true;
#if defined(__linux__) || defined(__CYGWIN__)
		if (copy_xattrs) {
			if (fgetxattr(_writer, "system.posix_acl_access", nullptr, 0) >= 0)
				keep_acl = false;
			else if (errno != ENODATA && errno != ENOTSUP)
				return false;
		}
#endif
		// chmod must set the final ACL mask after restoring access entries.
		if (!PreserveCopyAttributes(original, _writer, keep_acl, !copy_xattrs) || sdc_fchmod(_writer, mode & mask))
			return false;
		return Publish(destination);
	}

	// Replacing a directory entry with a hard link must not edit a shared inode.
	bool ReplaceLink(const std::string &source, const std::string &destination, const struct stat &approved)
	{
		if (!Stage(destination, approved)) return false;
		if (linkat(AT_FDCWD, source.c_str(), _stage, "item", 0)) return false;
		_created = true;
		return Publish(destination);
	}

	std::string KeepForRecovery(const std::string &parent)
	{
		_keep = true;
		return parent + "/" + _directory + "/item";
	}
};

// Serialize a complete description file before opening a restricted destination.
// If an in-place commit fails, keep the full replacement for manual recovery.
class SaveDestination
{
	CopyDestination _stage;
	std::string _path, _temporary, _recovery;
	struct stat _original{};
	bool _new = false;
	bool _repair = false;
	bool _partial = false;
	bool _rewrite_visible = false;
	struct stat _partial_version{};

	bool CommitCopy(int input)
	{
		if ((!_temporary.empty() && fsync(input)) || lseek(input, 0, SEEK_SET) < 0) return false;
		const int flags = O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW;
		FDScope output(_new
				? (_temporary.empty() ? _stage.CreateExclusive()
					: sdc_open(_path.c_str(), flags | O_CREAT | O_EXCL, 0644u))
				: sdc_open(_path.c_str(), flags));
		struct stat current{};
		if (!output.Valid() || fstat(output, &current)) return false;
		if (_repair ? !SameCopyVersion(current, _original)
				: !_new && (current.st_dev != _original.st_dev || current.st_ino != _original.st_ino)) {
			errno = ESTALE;
			return false;
		}
		const bool written = CopyDestination::CopyContents(input, output, _partial);
		// Retain the new repair version even if only sync or close fails.
		if (written) _partial = _repair;
		int error = written ? 0 : errno;
		while (_partial && fstat(output, &_partial_version)) {
			if (errno == EINTR) continue;
			// Block other readers of this inode even without a repairable version.
			_partial_version = current;
			_partial_version.st_size = -1;
			break;
		}
		if (!error && fsync(output)) error = errno;
		if (close(output.Detach()) && !error) error = errno;
		struct stat named{};
		const bool ours = !sdc_lstat(_path.c_str(), &named)
				&& named.st_dev == current.st_dev && named.st_ino == current.st_ino;
		if (!error && ours) {
			_partial = false;
			return true;
		}
		if (_new && ours && !sdc_unlink(_path.c_str())) _partial = false;
		else if (written && ours && !_partial) _rewrite_visible = true;
		errno = error ? error : ESTALE;
		return false;
	}

public:
	int Open(const std::string &path, bool isNew, const struct stat *repair = nullptr)
	{
		_new = isNew;
		_repair = repair != nullptr;
		_path = path;
		if (!_new) {
			char resolved[PATH_MAX + 1];
			if (!sdc_realpath(path.c_str(), resolved)) return -1;
			_path = resolved;
			if (sdc_lstat(_path.c_str(), &_original) || !S_ISREG(_original.st_mode)) return -1;
		}
		if (repair && (_new || !SameCopyVersion(_original, *repair))) {
			errno = ESTALE;
			return -1;
		}
		if (_new || (_original.st_nlink == 1 && CanPreserveCopyOwnership(_original, _path))) {
			if (_stage.Stage(_path, _original, _repair)) return _stage.OpenStage(_new ? 0644 : 0600);
			if (errno != EACCES && errno != EPERM && errno != EROFS) return -1;
		}
		_temporary = InMyTemp();
		if (_temporary.empty() || !_stage.Stage(_temporary + "/description", _original)) return -1;
		return _stage.OpenStage(0600);
	}

	bool Publish()
	{
		FDScope input;
		if (_temporary.empty()) {
			if (!_new) {
				if (_stage.PublishFile(_path, false, false)) return true;
				if (_repair) _recovery = _stage.KeepForRecovery(_path.substr(0, _path.rfind('/')));
				return false;
			}
			bool can_copy;
			if (_stage.PublishNew(input, can_copy)) return true;
			if (!can_copy) return false;
		} else {
			input = _stage.OpenStage(0600);
			if (!input.Valid()) return false;
		}
		if (CommitCopy(input)) return true;
		if (_temporary.empty()) {
			if (errno == EEXIST) return false;
			const auto slash = _path.rfind('/');
			_temporary = slash == std::string::npos ? "." : _path.substr(0, slash);
		}
		_recovery = _stage.KeepForRecovery(_temporary);
		return false;
	}

	bool InPlace() const { return !_temporary.empty(); }
	bool Partial() const { return _partial; }
	bool RewriteVisible() const { return _rewrite_visible; }
	const struct stat &PartialVersion() const { return _partial_version; }
	const std::string &RecoveryPath() const { return _recovery; }
};
