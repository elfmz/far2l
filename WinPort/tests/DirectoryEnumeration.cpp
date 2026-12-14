#include "WinPort.h"
#include "NativeFileOperations.hpp"

#include <array>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <condition_variable>
#include <cstdlib>
#include <cwchar>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <stdexcept>
#include <vector>
#include <unistd.h>

namespace fs = std::filesystem;

extern "C" {
	bool g_far2l_use_vs16 = true; // normally supplied by far2l
}

namespace
{
	void Require(bool condition, const char *message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	struct Fixture
	{
		fs::path path;
		Fixture()
		{
			auto pattern = (fs::temp_directory_path() / "far2l-dir-enum.XXXXXX").string();
			Require(mkdtemp(pattern.data()) != nullptr, "mkdtemp");
			path = pattern;
		}
		~Fixture()
		{
			std::error_code err;
			fs::remove_all(path, err);
		}
	};

	void WriteFile(const fs::path &path)
	{
		std::ofstream out(path);
		out << "test data\n";
		out.close();
		Require(out.good(), "write fixture");
	}

	uint64_t Time(const FILETIME &ft)
	{
		return (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
	}

	struct Result
	{
		std::map<std::wstring, std::array<uint64_t, 13>> entries;
		std::vector<std::wstring> order;
		DWORD end = 0;
	};

	Result Enumerate(const fs::path &path, const char *mode, bool allowUnordered = true)
	{
		Require(setenv("FAR2L_TEST_ENUMERATION", mode, 1) == 0, "set test mode");
		// mkdtemp uses an ASCII path. The directory entries also exercise
		// WinPort's conversion of non-ASCII names.
		const auto pattern = (path / "*").wstring();
		WIN32_FIND_DATAW entry;
		DWORD flags = FIND_FILE_FLAG_NO_CUR_UP;
		if (allowUnordered)
			flags|= FIND_FILE_FLAG_ALLOW_UNORDERED;
		const auto handle = WINPORT(FindFirstFileWithFlags)(pattern.c_str(), &entry, flags);
		Result result;
		if (handle == INVALID_HANDLE_VALUE) {
			result.end = WINPORT(GetLastError)();
			return result;
		}
		do {
			const std::wstring name(entry.cFileName, wcsnlen(entry.cFileName, MAX_NAME));
			result.order.push_back(name);
			Require(result.entries.emplace(name, std::array<uint64_t, 13>{
				Time(entry.ftCreationTime), Time(entry.ftLastAccessTime), Time(entry.ftLastWriteTime),
				entry.UnixOwner, entry.UnixGroup, entry.UnixDevice, entry.UnixNode, entry.nPhysicalSize,
				entry.nFileSize, entry.dwFileAttributes, entry.dwUnixMode, entry.nHardLinks, entry.nBlockSize
			}).second, "duplicate directory entry");
		} while (WINPORT(FindNextFile)(handle, &entry));
		result.end = WINPORT(GetLastError)();
		Require(WINPORT(FindClose)(handle), "FindClose");
		return result;
	}

	void Compare(const Result &expected, const Result &actual, const Result &after, bool live = false)
	{
		Require(expected.end == actual.end, "different end status");
		Require(expected.entries.size() == actual.entries.size(), "different entry count");
		std::size_t changedTimes = 0;
		for (const auto &[name, metadata] : expected.entries) {
			const auto found = actual.entries.find(name);
			const auto reread = after.entries.find(name);
			Require(found != actual.entries.end(), "missing directory entry");
			Require(reread != after.entries.end(), "fixture changed during enumeration");
			for (std::size_t i = 0; i < metadata.size(); ++i) {
				// A background process can read a fixture or update a live device.
				if ((i == 1 || (live && i < 3)) && metadata[i] != reread->second[i]) {
					++changedTimes;
					continue;
				}
				if (metadata[i] != found->second[i]) {
					std::wcerr << L"Different metadata for " << name << L", field " << i
							<< L": " << metadata[i] << L" vs " << found->second[i] << L'\n';
					throw std::runtime_error("different metadata");
				}
			}
		}
		if (changedTimes)
			std::cout << changedTimes << " timestamps changed between reference scans\n";
	}

	struct ReadGate
	{
		std::string directory;
		std::mutex mutex;
		std::condition_variable changed;
		bool entered = false, proceed = false;
	};

	ReadGate *readGate;

	void BlockDirectoryRead(const char *directory)
	{
		auto &gate = *readGate;
		if (gate.directory != directory)
			return;
		std::unique_lock<std::mutex> lock(gate.mutex);
		gate.entered = true;
		gate.changed.notify_one();
		gate.changed.wait(lock, [&] { return gate.proceed; });
	}

	HANDLE OpenCursor(const fs::path &directory, WIN32_FIND_DATAW &first)
	{
		const auto pattern = (directory / "*").wstring();
		const auto handle = WINPORT(FindFirstFileWithFlags)(pattern.c_str(), &first, FIND_FILE_FLAG_NO_CUR_UP);
		Require(handle != INVALID_HANDLE_VALUE, "open directory cursor");
		return handle;
	}

	void TestIndependentReads(const fs::path &root, bool observeBaseline)
	{
		for (const auto *name : {"slow", "fast"}) {
			const auto directory = root / name;
			fs::create_directory(directory);
			WriteFile(directory / "one");
			WriteFile(directory / "two");
		}
		WIN32_FIND_DATAW first;
		const auto slowHandle = OpenCursor(root / "slow", first);
		const auto fastHandle = OpenCursor(root / "fast", first);
		ReadGate gate;
		gate.directory = (root / "slow").string();
		readGate = &gate;
		SetDirectoryReadHook(BlockDirectoryRead);
		auto slow = std::async(std::launch::async, [&] {
			WIN32_FIND_DATAW entry;
			return WINPORT(FindNextFile)(slowHandle, &entry);
		});
		std::unique_lock<std::mutex> lock(gate.mutex);
		const bool entered = gate.changed.wait_for(lock, std::chrono::seconds(5), [&] { return gate.entered; });
		lock.unlock();
		const auto start = std::chrono::steady_clock::now();
		auto fast = std::async(std::launch::async, [&] {
			WIN32_FIND_DATAW entry;
			const bool read = WINPORT(FindNextFile)(fastHandle, &entry);
			return std::pair{read, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count()};
		});
		auto closed = std::async(std::launch::async, [&] { return WINPORT(FindClose)(slowHandle); });
		const auto deadline = start + std::chrono::milliseconds(200);
		const bool independent = fast.wait_until(deadline) == std::future_status::ready;
		const bool closedEarly = closed.wait_until(deadline) == std::future_status::ready;
		lock.lock();
		gate.proceed = true;
		lock.unlock();
		gate.changed.notify_all();
		const auto result = fast.get();
		const bool readSlow = slow.get();
		const bool closedSlow = closed.get();
		SetDirectoryReadHook(nullptr);
		Require(entered && result.first && readSlow && closedSlow, "concurrent directory operations failed");
		Require(WINPORT(FindClose)(fastHandle), "close independent cursor");
		std::cout << "independent read: " << result.second << " ms; close while reading: " << closedEarly << '\n';
		if (!observeBaseline) {
			Require(independent && closedEarly, "independent read or close waited for a blocked cursor");
			const auto next = OpenCursor(root / "slow", first);
			Require(!WINPORT(FindNextFile)(slowHandle, &first)
					&& WINPORT(GetLastError)() == ERROR_INVALID_HANDLE, "closed handle reached another cursor");
			Require(!WINPORT(FindClose)(slowHandle), "closed handle was accepted twice");
			Require(WINPORT(FindClose)(next), "close newly opened cursor");
		}
	}

	void TestSharedCursor(const fs::path &root)
	{
		const auto directory = root / "slow";
		for (int i = 0; i < 128; ++i)
			WriteFile(directory / std::to_string(i));
		WIN32_FIND_DATAW first;
		const auto handle = OpenCursor(directory, first);
		auto read = [&] {
			std::vector<std::wstring> entries;
			WIN32_FIND_DATAW entry;
			while (WINPORT(FindNextFile)(handle, &entry))
				entries.emplace_back(entry.cFileName);
			Require(WINPORT(GetLastError)() == ERROR_NO_MORE_FILES, "concurrent read lost EOF");
			return entries;
		};
		auto other = std::async(std::launch::async, read);
		auto entries = read();
		auto rest = other.get();
		Require(WINPORT(FindClose)(handle), "close shared cursor");
		std::set<std::wstring> unique{first.cFileName};
		unique.insert(entries.begin(), entries.end());
		unique.insert(rest.begin(), rest.end());
		Require(unique.size() == 130 && unique.size() == entries.size() + rest.size() + 1,
				"concurrent read repeated or lost entries");
	}

	size_t CountEntries(const fs::path &directory)
	{
		WIN32_FIND_DATAW entry;
		const auto handle = OpenCursor(directory, entry);
		size_t count = 1;
		while (WINPORT(FindNextFile)(handle, &entry))
			++count;
		const auto end = WINPORT(GetLastError)();
		Require(WINPORT(FindClose)(handle) && end == ERROR_NO_MORE_FILES, "scan benchmark did not complete");
		return count;
	}

	void MeasureIndependentScans(const fs::path &left, const fs::path &right)
	{
		const auto leftCount = CountEntries(left);
		const auto rightCount = CountEntries(right);
		for (int repeat = 0; repeat < 7; ++repeat) {
			const auto start = std::chrono::steady_clock::now();
			Require(CountEntries(left) == leftCount, "single scan count changed");
			const auto concurrent = std::chrono::steady_clock::now();
			auto other = std::async(std::launch::async, CountEntries, std::cref(right));
			const auto a = CountEntries(left);
			const auto b = other.get();
			const auto end = std::chrono::steady_clock::now();
			Require(a == leftCount && b == rightCount, "concurrent scan count changed");
			using Milliseconds = std::chrono::duration<double, std::milli>;
			std::cout << "{\"one_ms\":" << Milliseconds(concurrent - start).count()
					<< ",\"two_ms\":" << Milliseconds(end - concurrent).count() << "}\n";
		}
	}

	void TestCollationPrefixes()
	{
		const std::wstring prefix = L"shared-\u00e9-e\u0301-\U0001f331-'";
		const std::vector<std::wstring> endings{
			L"", L"A", L"a", L"a-1", L"a'1", L"a1", L"\u00e9", L"e\u0301", L"\u96ea", std::wstring(L"a\0b", 3)
		};
		for (DWORD flags : {DWORD(SORT_STRINGSORT), DWORD(NORM_IGNORECASE), DWORD(NORM_IGNORESYMBOLS),
				DWORD(NORM_IGNORENONSPACE | NORM_STOP_ON_NULL)}) {
			for (const auto &left : endings)
				for (const auto &right : endings) {
					const auto a = prefix + left;
					const auto b = prefix + right;
					Require(WINPORT(CompareString)(0, flags, a.c_str(), a.size(), b.c_str(), b.size())
							== WINPORT(CompareString)(0, flags, left.c_str(), left.size(), right.c_str(), right.size()),
							"shared collation prefix changed the comparison");
				}
		}
	}

	void TestRename(const fs::path &root)
	{
		const auto from = root / "rename-from";
		const auto to = root / "rename-to";
		fs::create_directory(from);
		fs::create_symlink("missing-rename-target", to);
		Require(RenameNoReplace(from.c_str(), to.c_str()) != 0, "rename replaced a dangling symlink");
		const int conflict = errno;
		Require(fs::is_symlink(to) && fs::is_directory(from), "rename conflict changed the filesystem");
		fs::remove(to);
		if (conflict == ENOSYS || conflict == ENOTSUP || conflict == EINVAL) {
			fs::remove(from);
			return;
		}
		Require(conflict == EEXIST, "rename returned an unexpected conflict");
		struct stat before{}, after{};
		Require(lstat(from.c_str(), &before) == 0, "stat before rename");
		Require(RenameNoReplace(from.c_str(), to.c_str()) == 0, "exclusive rename");
		Require(lstat(to.c_str(), &after) == 0 && before.st_ino == after.st_ino && !fs::exists(from),
				"rename did not preserve inode");
		fs::remove(to);
	}

	void TestReadWithEnd(const fs::path &file)
	{
		const auto name = file.wstring();
		auto handle = WINPORT(CreateFile)(name.c_str(), GENERIC_READ, FILE_SHARE_READ,
				nullptr, OPEN_EXISTING, 0, nullptr);
		Require(handle != INVALID_HANDLE_VALUE, "open file for EOF test");
		char buffer[16];
		DWORD bytes = 0;
		bool atEnd = true;
		Require(ReadFileWithEnd(handle, buffer, 5, &bytes, atEnd) && bytes == 5 && !atEnd,
				"unexpected EOF after filling the buffer");
		Require(ReadFileWithEnd(handle, buffer, sizeof(buffer), &bytes, atEnd) && bytes == 5 && atEnd,
				"missing EOF after a partial block");
		Require(WINPORT(CloseHandle)(handle), "close file after EOF test");
	}
}

int main(int argc, char **argv)
{
	try {
		std::setlocale(LC_ALL, "");
		if (argc == 4 && std::string(argv[1]) == "--scan-pair") {
			MeasureIndependentScans(argv[2], argv[3]);
			return 0;
		}
		if (argc == 2 && std::string(argv[1]) == "--contention-baseline") {
			Fixture fixture;
			TestIndependentReads(fixture.path, true);
			return 0;
		}
		if (argc == 2) {
			const auto before = Enumerate(argv[1], "legacy");
			const auto actual = Enumerate(argv[1], "native");
			Compare(before, actual, Enumerate(argv[1], "legacy"), true);
			Require(actual.end == ERROR_NO_MORE_FILES || actual.end == ERROR_FILE_NOT_FOUND,
					"unexpected end status");
			std::cout << actual.entries.size() << " directory entries compared\n";
			return 0;
		}
		Fixture fixture;
		const auto &root = fixture.path;
		Fixture concurrencyFixture;
		TestIndependentReads(concurrencyFixture.path, false);
		TestSharedCursor(concurrencyFixture.path);
		TestCollationPrefixes();
		TestRename(root);
		fs::create_directory(root / "empty");
		Require(Enumerate(root / "empty", "").end == ERROR_FILE_NOT_FOUND, "empty directory");
		WriteFile(root / "resume.dat");
		TestReadWithEnd(root / "resume.dat");
		WIN32_FIND_DATAW single;
		const auto specific = (root / "resume.dat").wstring();
		const auto exact = WINPORT(FindFirstFile)(specific.c_str(), &single);
		Require(exact != INVALID_HANDLE_VALUE, "exact-name lookup");
		WINPORT(SetLastError)(EIO);
		Require(!WINPORT(FindNextFile)(exact, &single)
				&& WINPORT(GetLastError)() == ERROR_NO_MORE_FILES, "exact-name result must end at EOF");
		Require(WINPORT(FindClose)(exact), "close exact-name result");
		WriteFile(root / u8"雪.txt");
		WriteFile(root / ".hidden");
		WriteFile(root / std::string(255, 'n'));
		WriteFile(root / "sparse");
		Require(truncate((root / "sparse").c_str(), 1024 * 1024) == 0, "truncate");
		fs::create_hard_link(root / "resume.dat", root / "hardlink");
		fs::create_symlink("resume.dat", root / "symlink");
		fs::create_directory_symlink("empty", root / "dirlink");
		fs::create_symlink("missing", root / "broken");
		Require(mkfifo((root / "fifo").c_str(), 0600) == 0, "mkfifo");
#ifdef __APPLE__
		Require(chflags((root / "resume.dat").c_str(), UF_HIDDEN) == 0, "chflags");
		WriteFile(root / "forked");
		WriteFile(root / "forked/..namedfork/rsrc");
#endif
		for (int i = 0; i < 1600; ++i)
			WriteFile(root / ("file" + std::to_string(i)));

		// Make fixtures independent of creation-time granularity.
		const struct timespec times[] = {{1700000000, 0}, {1710000000, 0}};
		for (const auto &entry : fs::directory_iterator(root)) {
			Require(utimensat(AT_FDCWD, entry.path().c_str(), times, AT_SYMLINK_NOFOLLOW) == 0,
					"set fixture timestamps");
		}

		const auto legacy = Enumerate(root, "legacy");
		Require(legacy.entries.size() >= 1610 && legacy.end == ERROR_NO_MORE_FILES, "legacy enumeration");
		for (const auto *mode : {"posix", "native", "bulk-fail-first", "bulk-mismatch-first"}) {
			std::cout << "Comparing " << mode << '\n' << std::flush;
			const auto before = Enumerate(root, "legacy");
			const auto actual = Enumerate(root, mode);
			Compare(before, actual, Enumerate(root, "legacy"));
		}
		const auto before = Enumerate(root, "legacy");
		const auto ordered = Enumerate(root, "bulk-fail-later", false);
		Compare(before, ordered, Enumerate(root, "legacy"));
		Require(ordered.order == before.order, "POSIX directory order changed");
#ifdef WINPORT_HAVE_GETATTRLISTBULK
		const auto interrupted = Enumerate(root, "bulk-fail-later");
		Require(interrupted.end == EIO && !interrupted.entries.empty()
				&& interrupted.entries.size() < legacy.entries.size(), "late error must reach the caller");
		fs::create_directory(root / "only-dirs");
		for (int i = 0; i < 1600; ++i)
			fs::create_directory(root / "only-dirs" / std::to_string(i));
		const auto directories = Enumerate(root / "only-dirs", "bulk-fail-later");
		Require(directories.end == ERROR_NO_MORE_FILES && directories.entries.size() == 1600,
				"POSIX fallback after a batch without usable attrs");
#endif
		std::cout << legacy.entries.size() << " directory entries compared\n";
	} catch (const std::exception &error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
