#pragma once

#include <string>
#include <functional>
#include <sys/stat.h>
#include <cstdlib>
#include <cstdio>
#include <fcntl.h>
#include <unistd.h>

int StageRename(int dir, const char *from, const char *to, bool exchange);
int CopyAccessACL(int source, int destination);

// Plugins can supply the host's file operations. Other callers use POSIX.
struct StageIO
{
	int (*open_file)(const char *, int, unsigned) = [](const char *path, int flags, unsigned mode) {
		return open(path, flags, mode);
	};
	char *(*resolve)(const char *, char *) = realpath;
	int (*copy_acl)(int, int) = CopyAccessACL;
	int (*stat_entry)(const char *, struct stat *) = lstat;
	int (*rename_with_flags)(int, const char *, const char *, bool) = StageRename;
	int (*rename_entry)(const char *, const char *) = rename;
	int (*link_entry)(const char *, const char *) = link;
	int (*unlink_entry)(const char *) = unlink;
	int (*remove_dir)(const char *) = rmdir;
	int (*set_owner)(const char *, uid_t, gid_t) = lchown;
	int (*set_mode)(int, mode_t) = fchmod;
	bool (*make_private_dir)(std::string &) = nullptr;
	int (*truncate_file)(int, off_t) = ftruncate;
};

// Capture before prompting. An empty approval permits creation only.
struct ApprovedDestination
{
	bool exists = false;
	struct stat snapshot{};

	static ApprovedDestination Version(const struct stat &s);
	bool CaptureRegularFile(std::string &path, struct stat &target, const StageIO &io = {});
	bool Matches(const std::string &path, const StageIO &io = {}) const;
};

// Write and close Path() before publishing. The private directory is on the
// destination filesystem so the final rename cannot cross devices.
class StagedFile
{
	std::string _destination;
	ApprovedDestination _approved;
	StageIO _io;
	std::string _directory;
	std::string _path;
	int _parent_fd = -1;
	int _stage_fd = -1;
	bool _keep = false;
	bool _copied = false;

public:
	StagedFile(const std::string &destination, const ApprovedDestination &approved,
			const std::string &parent = {}, const StageIO &io = {});
	~StagedFile();
	StagedFile(const StagedFile &) = delete;
	StagedFile &operator=(const StagedFile &) = delete;

	explicit operator bool() const { return !_path.empty(); }
	const std::string &Path() const { return _path; }
	int DirectoryFD() const { return _stage_fd; } // Borrowed until destruction.
	bool PublishedByCopy() const { return _copied; }
	// A caller that can safely update the approved inode may handle a denied
	// ownership change. The callback borrows the private staging directory fd.
	bool Publish(bool inherit_parent = false, const std::function<bool(int)> &on_owner_denied = {});
};
