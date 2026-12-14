#include "NativeFileOperations.hpp"

#include <cerrno>
#include <cstdio>
#include <fcntl.h>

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
