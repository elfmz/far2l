#include "StagedFile.h"
#include "FileVersion.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <memory>
#include <unistd.h>
#if defined(__linux__)
#include <sys/syscall.h>
#endif

ApprovedDestination ApprovedDestination::Version(const struct stat &s)
{
	return {true, s, static_cast<mode_t>(s.st_mode & 0777)};
}

bool ApprovedDestination::CaptureRegularFile(std::string &path, struct stat &target)
{
	*this = {};
	if (lstat(path.c_str(), &target) != 0)
		return errno == ENOENT;
	if (S_ISLNK(target.st_mode)) {
		std::unique_ptr<char, decltype(&free)> resolved(realpath(path.c_str(), nullptr), &free);
		if (!resolved)
			return false;
		path.assign(resolved.get());
		if (lstat(path.c_str(), &target) != 0)
			return false;
	}
	if (!S_ISREG(target.st_mode)) {
		errno = EINVAL;
		return false;
	}
	if (access(path.c_str(), W_OK) != 0)
		return false;
	*this = Version(target);
	return true;
}

bool ApprovedDestination::Matches(const std::string &path) const
{
	struct stat current{};
	if (lstat(path.c_str(), &current) != 0)
		return !exists && errno == ENOENT;
	if (exists && SameFileVersion(snapshot, current))
		return true;
	errno = exists ? ESTALE : EEXIST;
	return false;
}

StagedFile::StagedFile(const std::string &destination, const ApprovedDestination &approved)
	: _destination(destination), _approved(approved)
{
	if (!_approved.Matches(destination))
		return;
	const auto slash = destination.rfind('/');
	_directory = destination.substr(0, slash == std::string::npos ? 0 : slash + 1) + ".far2l-stage-XXXXXX";
	_path = _directory + "/item";
	if (mkdtemp(_directory.data())) {
		_path.replace(0, _directory.size(), _directory);
	} else {
		_directory.clear();
		_path.clear();
	}
}

StagedFile::~StagedFile()
{
	if (!_directory.empty()) {
		const int error = errno;
		unlink(_path.c_str());
		rmdir(_directory.c_str());
		errno = error;
	}
}

bool StagedFile::Publish()
{
	if (_path.empty()) {
		errno = EINVAL;
		return false;
	}
	if (_approved.exists) {
		if (!_approved.Matches(_destination))
			return false;
		return rename(_path.c_str(), _destination.c_str()) == 0;
	}

	// Never replace a file that appeared after the initial existence check.
#ifdef __APPLE__
	if (renamex_np(_path.c_str(), _destination.c_str(), RENAME_EXCL) == 0)
		return true;
#elif defined(__linux__) && defined(SYS_renameat2)
	if (syscall(SYS_renameat2, AT_FDCWD, _path.c_str(), AT_FDCWD, _destination.c_str(), 1 /* RENAME_NOREPLACE */) == 0)
		return true;
#else
	errno = ENOTSUP;
#endif
	if (errno != ENOTSUP && errno != ENOSYS && errno != EINVAL)
		return false;
	return link(_path.c_str(), _destination.c_str()) == 0;
}
