#pragma once

#ifdef WINPORT_HAVE_SMALL_FILE_COPY

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <vector>

// Prepares source descriptors or copies into unnamed files. The caller handles
// publication, conflicts, retries and privilege escalation in operation order.
class SmallFileCopy
{
public:
	static constexpr size_t FileLimit = 64 * 1024;
	static constexpr size_t BatchLimit = 64;
	static constexpr int MaxWorkers = 8;

	struct File
	{
		std::string Source;
		std::string Name;
		uint64_t Device, Inode, Size;
		mode_t Mode;
		bool CopyMode, RestoreMode;
	};

	explicit SmallFileCopy(int workers);
	~SmallFileCopy();
	bool Enabled() const { return Limit >= 2; }
	bool KeepsSourcesOpen() const { return OpenSources; }
#if defined(__linux__)
	bool ProbeDestination(const std::string &directory);
#endif
	bool Stage(const std::string &directory, const std::vector<File> &files,
			const std::function<bool()> &cancelled);
	bool Publish(size_t index);
	int TakeSource(size_t index);
	void Clear();

private:
	struct State;
	int Limit;
	bool OpenSources = false;
	std::unique_ptr<State> Data;
};

#endif
