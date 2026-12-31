#include "DarwinDirReader.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/attr.h>
#include <sys/vnode.h>
#include <unistd.h>

namespace
{
	constexpr std::size_t BufferBytes = 64 * 1024;
	constexpr uint32_t CommonAttrs = ATTR_CMN_NAME | ATTR_CMN_DEVID | ATTR_CMN_OBJTYPE
			| ATTR_CMN_MODTIME | ATTR_CMN_CHGTIME | ATTR_CMN_ACCTIME | ATTR_CMN_OWNERID
			| ATTR_CMN_GRPID | ATTR_CMN_ACCESSMASK | ATTR_CMN_FLAGS | ATTR_CMN_FILEID;
	constexpr uint32_t FileAttrs = ATTR_FILE_LINKCOUNT | ATTR_FILE_ALLOCSIZE
			| ATTR_FILE_IOBLOCKSIZE | ATTR_FILE_DATALENGTH;

	struct AttrCursor
	{
		const char *pos;
		const char *end;

		template<typename T>
		bool Get(T &value)
		{
			if (static_cast<std::size_t>(end - pos) < sizeof(T))
				return false;
			std::memcpy(&value, pos, sizeof(T));
			pos+= sizeof(T);
			return true;
		}
	};

	bool Decode(AttrCursor record, DarwinDirReader::Entry &entry)
	{
		attribute_set_t returned;
		uint32_t error = 0;
		if (!record.Get(returned) || !(returned.commonattr & ATTR_CMN_NAME)
				|| ((returned.commonattr & ATTR_CMN_ERROR) && !record.Get(error)))
			return false;

		const char *reference = record.pos;
		attrreference_t name;
		if (!record.Get(name) || name.attr_dataoffset < static_cast<int>(sizeof(name))
				|| name.attr_dataoffset > record.end - reference || name.attr_length <= 1)
			return false;

		const char *text = reference + name.attr_dataoffset;
		const auto length = name.attr_length;
		if (length > static_cast<std::size_t>(record.end - text)
				|| std::memchr(text, '\0', length) != text + length - 1
				|| std::memchr(text, '/', length - 1))
			return false;

		entry.name = text;
		entry.type = 0;
		entry.hasStat = false;
		record.end = text;
		struct stat &st = entry.metadata;
		fsobj_type_t type = VNON;
		if (((returned.commonattr & ATTR_CMN_DEVID) && !record.Get(st.st_dev))
				|| ((returned.commonattr & ATTR_CMN_OBJTYPE) && !record.Get(type)))
			return false;

		switch (type) {
			case VREG: entry.type = S_IFREG; break;
			case VDIR: entry.type = S_IFDIR; break;
			case VLNK: entry.type = S_IFLNK; break;
			case VBLK: entry.type = S_IFBLK; break;
			case VCHR: entry.type = S_IFCHR; break;
			case VFIFO: entry.type = S_IFIFO; break;
			case VSOCK: entry.type = S_IFSOCK; break;
			default: break;
		}
		// In particular, the attributes of mount points and firmlinks can
		// describe a different object from the one visible through stat.
		if (error || (returned.commonattr & CommonAttrs) != CommonAttrs
				|| type != VREG || (returned.fileattr & FileAttrs) != FileAttrs)
			return true;

		uint32_t mode, links, blockSize;
		off_t allocation, dataLength;
		if (!record.Get(st.st_mtimespec) || !record.Get(st.st_ctimespec)
				|| !record.Get(st.st_atimespec) || !record.Get(st.st_uid) || !record.Get(st.st_gid)
				|| !record.Get(mode) || !record.Get(st.st_flags) || !record.Get(st.st_ino)
				|| !record.Get(links) || !record.Get(allocation) || !record.Get(blockSize)
				|| !record.Get(dataLength))
			return false;

		if (allocation < 0 || allocation % 512 != 0 || dataLength < 0
				|| links > std::numeric_limits<nlink_t>::max() || blockSize > std::numeric_limits<blksize_t>::max())
			return true;

		st.st_mode = (mode & ~S_IFMT) | S_IFREG;
		st.st_nlink = links;
		st.st_blksize = blockSize;
		st.st_blocks = allocation / 512;
		st.st_size = dataLength;
		entry.hasStat = true;
		return true;
	}

	bool ReadRecord(const char *buffer, std::size_t &offset, DarwinDirReader::Entry &entry)
	{
		AttrCursor cursor{buffer + offset, buffer + BufferBytes};
		uint32_t bytes;
		if (!cursor.Get(bytes) || bytes < sizeof(bytes) || bytes > BufferBytes - offset
				|| !Decode({cursor.pos, buffer + offset + bytes}, entry)) {
			errno = EIO;
			return false;
		}
		offset+= bytes;
		return true;
	}

	bool MatchesStat(int fd, const DarwinDirReader::Entry &entry)
	{
		struct stat actual;
		int result;
		do {
			result = fstatat(fd, entry.name, &actual, AT_SYMLINK_NOFOLLOW);
		} while (result < 0 && errno == EINTR);
		if (result < 0)
			return false;

		const auto &bulk = entry.metadata;
		const auto sameTime = [](const timespec &a, const timespec &b) {
			return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
		};
		return bulk.st_dev == actual.st_dev && bulk.st_ino == actual.st_ino
				&& bulk.st_uid == actual.st_uid && bulk.st_gid == actual.st_gid
				&& bulk.st_mode == actual.st_mode && bulk.st_flags == actual.st_flags
				&& bulk.st_nlink == actual.st_nlink && bulk.st_blksize == actual.st_blksize
				&& bulk.st_blocks == actual.st_blocks && bulk.st_size == actual.st_size
				&& sameTime(bulk.st_mtimespec, actual.st_mtimespec)
				&& sameTime(bulk.st_ctimespec, actual.st_ctimespec)
				&& sameTime(bulk.st_atimespec, actual.st_atimespec);
	}
}

DarwinDirReader::~DarwinDirReader()
{
	if (_fd >= 0)
		close(_fd);
}

std::unique_ptr<DarwinDirReader> DarwinDirReader::Open(int parentFd)
{
#ifdef __clang__
	if (!__builtin_available(macOS 10.10, *))
		return {};
#endif
	auto reader = std::make_unique<DarwinDirReader>();
	// Opening "." yields an independent offset. A dup would share it
	// with the POSIX stream and could consume entries needed for fallback.
	reader->_fd = openat(parentFd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (reader->_fd < 0)
		return {};
#ifdef TESTING
	const char *test = std::getenv("FAR2L_TEST_ENUMERATION");
	if (test && std::strcmp(test, "bulk-fail-first") == 0)
		reader->_batchesBeforeFailure = 0;
	else if (test && std::strcmp(test, "bulk-fail-later") == 0)
		reader->_batchesBeforeFailure = 1;
	else if (test && std::strcmp(test, "bulk-mismatch-first") == 0)
		reader->_testMetadataMismatch = true;
#endif
	return reader;
}

bool DarwinDirReader::Next(Entry &entry)
{
	if (_remaining == 0) {
#ifdef TESTING
		if (_batchesBeforeFailure == 0) {
			errno = EIO;
			return false;
		}
		if (_batchesBeforeFailure > 0)
			--_batchesBeforeFailure;
#endif
		const bool firstBatch = !_buffer;
		if (firstBatch)
			_buffer = std::make_unique<uint64_t[]>(BufferBytes / sizeof(uint64_t));
		struct attrlist request{};
		request.bitmapcount = ATTR_BIT_MAP_COUNT;
		request.commonattr = CommonAttrs | ATTR_CMN_RETURNED_ATTRS | ATTR_CMN_ERROR;
		request.fileattr = FileAttrs;
		int count;
#ifdef __clang__
		if (__builtin_available(macOS 10.10, *))
#endif
		{
			do {
				count = getattrlistbulk(_fd, &request, _buffer.get(), BufferBytes, 0);
			} while (count < 0 && errno == EINTR);
		}
#ifdef __clang__
		else {
			errno = ENOSYS;
			return false;
		}
#endif
		if (count <= 0) {
			if (count == 0)
				errno = 0;
			return false;
		}
		_remaining = count;
		_offset = 0;
		if (firstBatch) {
			const auto *buffer = reinterpret_cast<const char *>(_buffer.get());
			std::size_t probeOffset = 0;
			for (int i = 0; i < count; ++i) {
				if (!ReadRecord(buffer, probeOffset, entry))
					return false;
				if (entry.hasStat)
					break;
			}
			// A batch with no usable metadata would require both bulk reading
			// and a stat for every entry. Some filesystems also synthesize
			// different inode numbers for bulk records and stat(). Check that
			// the metadata agrees while the POSIX stream is still untouched.
#ifdef TESTING
			if (_testMetadataMismatch && entry.hasStat)
				entry.metadata.st_ino ^= 1;
#endif
			if (!entry.hasStat || !MatchesStat(_fd, entry)) {
				errno = ENOTSUP;
				return false;
			}
		}
	}

	const auto *buffer = reinterpret_cast<const char *>(_buffer.get());
	if (!ReadRecord(buffer, _offset, entry))
		return false;
	--_remaining;
	return true;
}
