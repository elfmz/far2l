#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <sys/stat.h>

class DarwinDirReader
{
	int _fd = -1;
	std::unique_ptr<uint64_t[]> _buffer;
	std::size_t _offset = 0;
	int _remaining = 0;
#ifdef TESTING
	int _batchesBeforeFailure = -1;
	bool _testMetadataMismatch = false;
#endif

public:
	struct Entry
	{
		const char *name = nullptr; // valid until the next call
		mode_t type = 0;
		bool hasStat = false;
		struct stat metadata;
	};

	DarwinDirReader() = default;
	~DarwinDirReader();
	DarwinDirReader(const DarwinDirReader &) = delete;
	DarwinDirReader &operator=(const DarwinDirReader &) = delete;

	static std::unique_ptr<DarwinDirReader> Open(int parentFd);
	bool Next(Entry &entry); // false with errno == 0 at end of directory
};
