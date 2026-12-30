#pragma once

#include <FileVersion.h>
#include <fcntl.h>
#include <unistd.h>
#include <vector>
#include <cstdio>
#include <RandomString.h>
#include <ScopeHelpers.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/vfs.h>
#include <sys/xattr.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#include <copyfile.h>
#elif defined(__FreeBSD__)
#include <sys/mount.h>
#include <sys/acl.h>
#endif

namespace Sudo
{
namespace ListSave
{
inline int CopyAccessACL(int source, int destination)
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

inline bool Matches(int dir, const char *name, const struct stat &expected, bool moved = false)
{
	struct stat actual{};
	if (fstatat(dir, name, &actual, AT_SYMLINK_NOFOLLOW) != 0)
		return false;
	if (moved)
		actual.st_ctim = expected.st_ctim;
	if (SameFileVersion(actual, expected))
		return true;
	errno = ESTALE;
	return false;
}

inline int Rename(int from, const char *item, int to, const char *name, bool exchange)
{
#if defined(__APPLE__)
	return renameatx_np(from, item, to, name, exchange ? RENAME_SWAP : RENAME_EXCL);
#elif defined(__linux__) && defined(SYS_renameat2)
	return syscall(SYS_renameat2, from, item, to, name, exchange ? 2 : 1);
#else
	errno = ENOTSUP;
	return -1;
#endif
}

// FAT directory permissions come from the mount mask, not mkdirat's mode.
inline bool UsesMountMask(int dir)
{
#if defined(__linux__)
	struct statfs fs{};
	return fstatfs(dir, &fs) == 0 && (fs.f_type == 0x4d44 || fs.f_type == 0x2011bab0); // MSDOS, exFAT
#elif defined(__APPLE__) || defined(__FreeBSD__)
	struct statfs fs{};
	return fstatfs(dir, &fs) == 0 && (!strcmp(fs.f_fstypename, "msdos")
			|| !strcmp(fs.f_fstypename, "msdosfs") || !strcmp(fs.f_fstypename, "exfat"));
#else
	return false;
#endif
}

inline bool Unsupported()
{
	return errno == ENOSYS || errno == EINVAL || errno == ENOTSUP;
}

inline bool Install(int from, const char *item, int to, const char *name)
{
	if (Rename(from, item, to, name, false) == 0)
		return true;
	if (!Unsupported() || linkat(from, item, to, name, 0) != 0)
		return false;
	unlinkat(from, item, 0);
	return true;
}

// Read from a fixed offset so a permission retry can reuse the same input.
inline bool CopyInput(int source, int out, off_t size)
{
	char block[16384];
	for (off_t pos = 0; pos < size;) {
		const auto len = static_cast<size_t>(std::min<off_t>(sizeof(block), size - pos));
		const auto n = pread(source, block, len, pos);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return false;
		if (!n) {
			errno = EIO;
			return false;
		}
		if (WriteAll(out, block, n) != static_cast<size_t>(n))
			return false;
		pos+= n;
	}
	return true;
}

// The same code runs locally and, on permission denial, in WinPort's existing
// sudo dispatcher. Only the final component is supplied by the caller.
class Stage
{
	const int _parent;
	std::string _name = ".far2l-stage-";
	FDScope _dir;
	bool _keep = false;
	bool _created = false;

	bool SameDirectory() const
	{
		struct stat held{}, named{};
		if (fstat(_dir, &held) != 0 || fstatat(_parent, _name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0)
			return false;
		if (held.st_dev == named.st_dev && held.st_ino == named.st_ino)
			return true;
		errno = ESTALE;
		return false;
	}

	static bool SyncDirectory(int fd)
	{
		int rc;
		do {
			rc = fsync(fd);
		} while (rc && errno == EINTR);
		return !rc || errno == EINVAL || errno == ENOTSUP;
	}

	bool Published(bool displaced)
	{
		// O_PATH and O_SEARCH permit publication but not necessarily fsync.
		// The new name is visible already. Never retry this as a sudo write.
		FDScope parent(openat(_parent, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
		const bool parent_synced = parent.Valid() ? SyncDirectory(parent)
				: (errno == EACCES || errno == EPERM);
		if (SyncDirectory(_dir) && parent_synced)
			return true;
		_keep = displaced;
		fprintf(stderr, "far2l: list published but directory sync failed\n");
		errno = EIO;
		return false;
	}

	// Only a previously absent destination may use the exclusive-copy fallback.
	bool CreateExclusive(int source, off_t size, const char *name)
	{
		FDScope out(openat(_parent, name, O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0644));
		if (!out.Valid())
			return false;
		const bool complete = CopyInput(source, out, size) && fsync(out) == 0;
		int error = complete ? 0 : errno;
		struct stat created{};
		if (fstat(out, &created) != 0)
			return false;
		if (close(out.Detach()) && !error)
			error = errno;
		if (!Matches(_parent, name, created))
			return false;
		if (!error)
			return true;
		// Move before unlinking, so a later writer is retained on a conflict.
		if (!renameat(_parent, name, _dir, "failed")) {
			if (Matches(_dir, "failed", created, true))
				unlinkat(_dir, "failed", 0);
			else
				_keep = !Install(_dir, "failed", _parent, name);
		}
		errno = error;
		return false;
	}

public:
	explicit Stage(int parent) : _parent(parent) {}
	~Stage()
	{
		const int saved = errno;
		if (_dir.Valid() && !_keep) {
			if (_created)
				unlinkat(_dir, "item", 0);
			if (SameDirectory())
				unlinkat(_parent, _name.c_str(), AT_REMOVEDIR);
		}
		if (_keep)
			fprintf(stderr, "far2l: list recovery files retained in %s\n", _name.c_str());
		errno = saved;
	}

	bool Write(int source, const char *name, const struct stat *previous)
	{
		struct stat input{};
		if (!name || !*name || strchr(name, '/') || !strcmp(name, ".") || !strcmp(name, "..")
				|| fstat(source, &input) != 0 || !S_ISREG(input.st_mode)
				|| (previous && !S_ISREG(previous->st_mode))) {
			errno = EINVAL;
			return false;
		}
		RandomStringAppend(_name, 16, 16, RNDF_ALNUM);
		if (mkdirat(_parent, _name.c_str(), 0700) != 0)
			return false;
		_dir = openat(_parent, _name.c_str(), O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
		if (!_dir.Valid()) {
			const int error = errno;
			unlinkat(_parent, _name.c_str(), AT_REMOVEDIR);
			errno = error;
			return false;
		}
		struct stat dir{};
		if (fstat(_dir, &dir) != 0 || dir.st_uid != geteuid() || !SameDirectory()
				|| ((dir.st_mode & 0077) && !UsesMountMask(_dir))) {
			errno = ESTALE;
			return false;
		}
		FDScope out(openat(_dir, "item", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW,
				previous ? 0600 : 0644));
		if (!out.Valid())
			return false;
		_created = true;
		if (!CopyInput(source, out, input.st_size))
			return false;

		if (previous) {
			const int flags = O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW;
			FDScope original(openat(_parent, name, O_WRONLY | flags));
			struct stat before{}, created{};
			if (!original.Valid() || fstat(original, &before) || fstat(out, &created))
				return false;
			if (!SameFileVersion(*previous, before)) {
				errno = ESTALE;
				return false;
			}
			if ((before.st_uid != created.st_uid || before.st_gid != created.st_gid)
					&& fchown(out, before.st_uid, before.st_gid) != 0)
				return false;
			FDScope readable(openat(_parent, name, O_RDONLY | flags));
			struct stat inspected{};
			if (readable.Valid() && (fstat(readable, &inspected) || !SameFileVersion(inspected, before))) {
				errno = ESTALE;
				return false;
			}
			const int acl_source = readable.Valid() ? int(readable) : int(original);
			if (fchmod(out, before.st_mode & 0777) || ListSave::CopyAccessACL(acl_source, out))
				return false;
		}
		struct stat written{};
		if (fsync(out) || fstat(out, &written) || close(out.Detach()) || !SameDirectory()
				|| !Matches(_dir, "item", written))
			return false;
		if (!previous) {
			if (Install(_dir, "item", _parent, name))
				return Published(false);
			if (!Unsupported() && errno != EPERM)
				return false;
			return CreateExclusive(source, input.st_size, name) && Published(false);
		}
		if (!Matches(_parent, name, *previous))
			return false;

		if (Rename(_dir, "item", _parent, name, true) == 0) {
			if (Matches(_dir, "item", *previous, true))
				return Published(true);
			_keep = true;
			if (renameat(_parent, name, _dir, "candidate") == 0) {
				if (!Matches(_dir, "candidate", written, true))
					Install(_dir, "candidate", _parent, name);
				else if (Install(_dir, "item", _parent, name))
					_keep = unlinkat(_dir, "candidate", 0) != 0;
			} else if (errno == ENOENT) {
				_keep = !Install(_dir, "item", _parent, name);
			}
			errno = ESTALE;
			return false;
		}
		// Some volumes implement exclusive rename but neither exchange nor hard links.
		if (!Unsupported())
			return false;
		if (Rename(_dir, "item", _dir, "probe", false) == 0) {
			if (renameat(_dir, "probe", _dir, "item") != 0)
				return false;
		} else if (!Unsupported() || linkat(_dir, "item", _dir, "probe", 0) || unlinkat(_dir, "probe", 0))
			return false;
		if (!Matches(_parent, name, *previous) || renameat(_parent, name, _dir, "previous"))
			return false;
		if (Matches(_dir, "previous", *previous, true) && Install(_dir, "item", _parent, name)) {
			if (!Published(true))
				return false;
			unlinkat(_dir, "previous", 0);
			return true;
		}
		const int error = errno;
		_keep = !Install(_dir, "previous", _parent, name);
		errno = _keep ? ESTALE : error;
		return false;
	}
};
}
}
