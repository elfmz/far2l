#pragma once

#ifdef WINPORT_HAVE_SMALL_FILE_COPY

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <sys/stat.h>
#include <vector>

// Prepares source descriptors or copies into temporary files. The caller handles
// publication, conflicts, retries and privilege escalation in operation order.
class SmallFileCopy
{
public:
	static constexpr size_t FileLimit = 64 * 1024;
	static constexpr size_t BatchLimit = 64;
	static constexpr int MaxWorkers = 8;
	static constexpr char TemporaryPrefix[] = ".far2l-copy-";

	struct File
	{
		std::string Source;
		std::string Name;
		uint64_t Device, Inode, Size;
		mode_t Mode;
		timespec ModificationTime;
		bool CopyMode, RestoreMode;
	};

	explicit SmallFileCopy(int workers);
	~SmallFileCopy();
	bool Enabled() const { return Limit >= 2; }
	bool Stage(const std::string &directory, const std::vector<File> &files,
			const std::function<bool()> &cancelled);
	bool Publish(size_t index);
	int TakeSource(size_t index);
	void Clear();

private:
	struct State;
	int Limit;
	bool UnnamedOnly;
	bool OpenSources = false;
	std::unique_ptr<State> Data;
};

#endif
