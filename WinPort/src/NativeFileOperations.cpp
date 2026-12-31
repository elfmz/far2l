#include "NativeFileOperations.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>

#if defined(__APPLE__) || defined(__linux__)
#include <string>
#include <RandomString.h>
#include <ScopeHelpers.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

int RenameNoReplace(const char *source, const char *destination)
{
#if defined(WINPORT_HAVE_RENAMEATX_NP) || defined(WINPORT_HAVE_RENAMEAT2)
	return RenameNoReplaceAt(AT_FDCWD, source, AT_FDCWD, destination);
#else
	errno = ENOSYS;
	return -1;
#endif
}

int RenameNoReplaceAt(int sourceDir, const char *source, int destinationDir, const char *destination)
{
#ifdef WINPORT_HAVE_RENAMEATX_NP
#ifdef __clang__
	if (__builtin_available(macOS 10.12, *))
#endif
		return renameatx_np(sourceDir, source, destinationDir, destination, RENAME_EXCL);
#elif defined(WINPORT_HAVE_RENAMEAT2)
	return renameat2(sourceDir, source, destinationDir, destination, RENAME_NOREPLACE);
#endif
	errno = ENOSYS;
	return -1;
}

#if defined(__APPLE__) || defined(__linux__)
int ReplaceHardLinkNative(const char *source, const char *target, const struct stat &approved)
{
	if (!S_ISREG(approved.st_mode) && !S_ISLNK(approved.st_mode)) {
		errno = EEXIST;
		return -1;
	}

	const std::string destination(target);
	const auto slash = destination.rfind('/');
	const auto directory = slash == std::string::npos ? "." : destination.substr(0, slash + 1);
	const char *name = destination.c_str() + (slash == std::string::npos ? 0 : slash + 1);
#if defined(O_SEARCH)
	constexpr int directoryAccess = O_SEARCH;
#elif defined(O_PATH)
	constexpr int directoryAccess = O_PATH;
#else
	constexpr int directoryAccess = O_RDONLY;
#endif
	const FDScope parent(open(directory.c_str(), directoryAccess | O_DIRECTORY | O_CLOEXEC));
	if (!parent.Valid())
		return -1;

	struct stat parentStat{};
	if (fstat(parent, &parentStat) != 0)
		return -1;
	if ((parentStat.st_mode & S_IWOTH) && !(parentStat.st_mode & S_ISVTX)) {
		errno = EPERM;
		return -1;
	}

	const auto stillApproved = [&] {
		struct stat current{};
		if (stat(directory.c_str(), &current) != 0)
			return false;
		if (current.st_dev != parentStat.st_dev || current.st_ino != parentStat.st_ino) {
			errno = EEXIST;
			return false;
		}
		if (fstatat(parent, name, &current, AT_SYMLINK_NOFOLLOW) != 0)
			return false;
		if (current.st_dev == approved.st_dev && current.st_ino == approved.st_ino
				&& (current.st_mode & S_IFMT) == (approved.st_mode & S_IFMT))
			return true;
		errno = EEXIST;
		return false;
	};
	if (!stillApproved())
		return -1;

	std::string staging = ".far2l-link-";
	RandomStringAppend(staging, 16, 16, RNDF_LOCASE | RNDF_DIGITS);
	struct RestoreDirectoryMode {
		int fd;
		mode_t mode;
		bool changed = false;
		int Restore()
		{
			if (!changed)
				return 0;
			changed = false;
			struct stat current{};
			if (fstat(fd, &current) != 0)
				return -1;
			return (current.st_mode & 07777) == (mode | S_IWUSR) ? fchmodat(fd, ".", mode, 0) : 0;
		}
		~RestoreDirectoryMode()
		{
			const int error = errno;
			if (Restore() != 0)
				perror("far2l: restore hardlink parent permissions");
			errno = error;
		}
	} restoreMode{parent, static_cast<mode_t>(parentStat.st_mode & 07777)};
	if (mkdirat(parent, staging.c_str(), 0700) != 0) {
		// A confirmed replacement may temporarily grant write access to its owned parent.
		// Changing an owned setgid directory's mode can clear its group inheritance bit.
		if (errno != EACCES || parentStat.st_uid != geteuid() || (restoreMode.mode & (S_IWUSR | S_ISGID))
				|| (approved.st_mode & S_IWUSR) || fchmodat(parent, ".", restoreMode.mode | S_IWUSR, 0) != 0)
			return -1;
		restoreMode.changed = true;
		if (mkdirat(parent, staging.c_str(), 0700) != 0)
			return -1;
	}

	struct stat stageStat{};
	if (fstatat(parent, staging.c_str(), &stageStat, AT_SYMLINK_NOFOLLOW) != 0)
		return -1;
	const auto sameStage = [&stageStat](const struct stat &current) {
		return current.st_dev == stageStat.st_dev && current.st_ino == stageStat.st_ino;
	};
	if (!S_ISDIR(stageStat.st_mode) || stageStat.st_uid != geteuid()) {
		errno = EPERM;
		return -1;
	}
	if (stageStat.st_mode & 0077) {
		struct stat currentStage{};
		if (fstatat(parent, staging.c_str(), &currentStage, AT_SYMLINK_NOFOLLOW) == 0 && sameStage(currentStage))
			unlinkat(parent, staging.c_str(), AT_REMOVEDIR);
		errno = EPERM;
		return -1;
	}
	const FDScope temporary(openat(parent, staging.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
	struct stat currentStage{};
	bool ours = temporary.Valid() && fstat(temporary, &currentStage) == 0;
	if (ours && !sameStage(currentStage)) {
		errno = EBUSY;
		ours = false;
	}
	// Match the platform's link() semantics for a symbolic-link source.
#ifdef __APPLE__
	constexpr int linkFlags = AT_SYMLINK_FOLLOW;
#else
	constexpr int linkFlags = 0;
#endif
	const bool linked = ours && linkat(AT_FDCWD, source, temporary, "item", linkFlags) == 0;
	// POSIX rename cannot make the final identity check part of the commit.
	const bool result = linked && stillApproved() && renameat(temporary, "item", parent, name) == 0;
	const int error = errno;
	if (linked)
		unlinkat(temporary, "item", 0);
	if (fstatat(parent, staging.c_str(), &currentStage, AT_SYMLINK_NOFOLLOW) == 0 && sameStage(currentStage))
		unlinkat(parent, staging.c_str(), AT_REMOVEDIR);
	if (result && restoreMode.Restore() != 0)
		return 1;
	errno = error;
	return result ? 0 : -1;
}
#endif
