#pragma once

#include <string>
#include <sys/stat.h>

// Capture before prompting. An empty approval permits creation only.
struct ApprovedDestination
{
	bool exists = false;
	struct stat snapshot{};
	mode_t permissions = 0600;

	static ApprovedDestination Version(const struct stat &s);
	bool CaptureRegularFile(std::string &path, struct stat &target);
	bool Matches(const std::string &path) const;
};

// Write and close Path() before publishing. The private directory is on the
// destination filesystem so the final rename cannot cross devices.
class StagedFile
{
	std::string _destination;
	ApprovedDestination _approved;
	std::string _directory;
	std::string _path;

public:
	StagedFile(const std::string &destination, const ApprovedDestination &approved);
	~StagedFile();
	StagedFile(const StagedFile &) = delete;
	StagedFile &operator=(const StagedFile &) = delete;

	explicit operator bool() const { return !_path.empty(); }
	const std::string &Path() const { return _path; }
	bool Publish();
};
