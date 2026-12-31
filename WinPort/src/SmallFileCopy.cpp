#include "SmallFileCopy.hpp"
#include "utils.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <mutex>
#include <thread>
#include <unistd.h>

namespace
{
std::atomic<int> WorkersInUse{0};

class Descriptor
{
	int Value;

public:
	explicit Descriptor(int fd) : Value(fd) {}
	~Descriptor() { if (Value != -1) close(Value); }
	Descriptor(const Descriptor &) = delete;
	Descriptor &operator=(const Descriptor &) = delete;
	int Get() const { return Value; }
	int Release()
	{
		const int fd = Value;
		Value = -1;
		return fd;
	}
};

bool SameInode(const struct stat &a, const struct stat &b)
{
	return a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

bool SameTime(const timespec &a, const timespec &b)
{
	return a.tv_sec == b.tv_sec && a.tv_nsec == b.tv_nsec;
}

bool MatchesSource(const SmallFileCopy::File &file, const struct stat &current)
{
	return S_ISREG(current.st_mode) && static_cast<uint64_t>(current.st_dev) == file.Device
			&& static_cast<uint64_t>(current.st_ino) == file.Inode
			&& static_cast<uint64_t>(current.st_size) == file.Size && current.st_mode == file.Mode;
}

#if defined(__linux__) && defined(O_TMPFILE) && defined(O_PATH) && defined(AT_EMPTY_PATH)
bool UnnamedFileUnsupported(int error)
{
	return error == EOPNOTSUPP || error == EINVAL || error == EISDIR || error == ENOSYS;
}

void DescriptorPath(char (&path)[64], int fd)
{
	snprintf(path, sizeof(path), "/proc/self/fd/%d", fd);
}
#endif

bool Transfer(int fd, char *bytes, size_t size, bool writing)
{
	while (size) {
		const ssize_t count = writing ? write(fd, bytes, size) : read(fd, bytes, size);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return false;
		bytes += count;
		size -= count;
	}
	return true;
}
}

struct SmallFileCopy::State
{
	struct Staged
	{
		struct stat Info{};
		timespec SourceChangeTime{};
		int Unnamed = -1;
		int Source = -1;
	};

	explicit State(int count, bool openSources)
		: Count(count), OpenSources(openSources)
	{
#ifdef TESTING
		if (const char *delay = std::getenv("FAR2L_TEST_SMALL_COPY_DELAY_MS"))
			Delay = std::chrono::milliseconds(std::clamp(std::atoi(delay), 0, 1000));
		if (const char *failure = std::getenv("FAR2L_TEST_SMALL_COPY_FAILURE"))
			Failure = failure;
#endif
	}
	~State()
	{
		{
			std::lock_guard<std::mutex> lock(Mutex);
			Stop = true;
		}
		Work.notify_all();
		for (auto &worker : Threads)
			worker.join();
		Clear();
		WorkersInUse.fetch_sub(Count);
	}

	void Run()
	{
		std::array<char, FileLimit> buffer;
		size_t generation = 0;
		std::unique_lock<std::mutex> lock(Mutex);
		for (;;) {
			Work.wait(lock, [&] { return Stop || generation != Generation; });
			if (Stop)
				return;
			generation = Generation;
			while (!Cancel.load(std::memory_order_relaxed) && Next < Stages.size()) {
				const size_t index = Next++;
				lock.unlock();
				Copy((*Files)[index], Stages[index], buffer.data());
				lock.lock();
			}
			if (--Active == 0)
				Done.notify_one();
		}
	}

	void Copy(const File &file, Staged &stage, char *buffer)
	{
#ifdef TESTING
		if (Delay.count() != 0)
			std::this_thread::sleep_for(Delay);
#endif
		Descriptor source(open(file.Source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
		if (source.Get() == -1) {
			if (OpenSources && (errno == EMFILE || errno == ENFILE)) {
				DescriptorsExhausted.store(true, std::memory_order_relaxed);
				Cancel.store(true, std::memory_order_relaxed);
			}
			return;
		}
		struct stat before{}, after{};
		if (fstat(source.Get(), &before) != 0 || !MatchesSource(file, before))
			return;
		stage.SourceChangeTime = before.st_ctim;
		if (OpenSources) {
			stage.Source = source.Release();
			return;
		}
		if (!Transfer(source.Get(), buffer, file.Size, false))
			return;
		// Some virtual files report size zero but still return data.
		char extra;
		ssize_t trailing;
		do {
			trailing = read(source.Get(), &extra, 1);
		} while (trailing < 0 && errno == EINTR);
		if (trailing != 0 || fstat(source.Get(), &after) != 0 || after.st_size != before.st_size || !SameTime(after.st_mtim, before.st_mtim)
				|| !SameTime(after.st_ctim, before.st_ctim) || Cancel.load(std::memory_order_relaxed))
			return;

#if defined(__linux__) && defined(O_TMPFILE) && defined(O_PATH) && defined(AT_EMPTY_PATH)
		if (!CanStage.load(std::memory_order_relaxed))
			return;
		const mode_t createMode = file.CopyMode ? (file.Mode | S_IWUSR) & 0777 : 0644;
		const int fd = openat(Folder, ".", O_WRONLY | O_CLOEXEC | O_TMPFILE, createMode);
		if (fd == -1) {
			if (UnnamedFileUnsupported(errno))
				CanStage.store(false, std::memory_order_relaxed);
			return;
		}
		Descriptor target(fd);
		int result;
		do {
			result = fstat(target.Get(), &stage.Info);
		} while (result == -1 && errno == EINTR);
		if (result != 0)
			return;
#ifdef TESTING
		if (InjectedFailure("write", file.Name)) {
			Transfer(target.Get(), buffer, file.Size / 2, true);
			return;
		}
#endif
		if (!Transfer(target.Get(), buffer, file.Size, true))
			return;
		if (file.RestoreMode && fchmod(target.Get(), file.Mode) != 0)
			return;
		const timespec times[2] = {{}, before.st_mtim};
		if (futimens(target.Get(), times) != 0)
			return;
		// Keep the unnamed inode reachable while closing its writer. Any write
		// or close error must reach serial recovery before the name is visible.
		char path[64];
		DescriptorPath(path, target.Get());
		Descriptor pinned(open(path, O_PATH | O_CLOEXEC));
		if (pinned.Get() == -1) {
			if (errno == ENOENT || errno == EACCES)
				CanStage.store(false, std::memory_order_relaxed);
			return;
		}
		if (close(target.Release()) != 0)
			return;
#ifdef TESTING
		if (InjectedFailure("close", file.Name))
			return;
#endif
		stage.Unnamed = pinned.Release();
#endif
	}

	bool Owns(const Staged &stage, const char *name) const
	{
		struct stat current{};
		return fstatat(Folder, name, &current, AT_SYMLINK_NOFOLLOW) == 0
				&& SameInode(stage.Info, current);
	}

	bool SameFolder() const
	{
		struct stat current{};
		return stat(Path.c_str(), &current) == 0 && SameInode(FolderInfo, current);
	}

	void Clear()
	{
		for (const auto &stage : Stages) {
			if (stage.Source != -1)
				close(stage.Source);
			if (stage.Unnamed != -1)
				close(stage.Unnamed);
		}
		Stages.clear();
		if (Folder != -1)
			close(Folder);
		Folder = -1;
	}

	const int Count;
	const bool OpenSources;
	std::vector<std::thread> Threads;
	std::mutex Mutex;
	std::condition_variable Work, Done;
	std::atomic<bool> Cancel{false};
	std::atomic<bool> DescriptorsExhausted{false};
	bool Stop = false;
	int Active = 0;
	size_t Next = 0, Generation = 0;
	const std::vector<File> *Files = nullptr;
	std::vector<Staged> Stages;
	int Folder = -1;
	struct stat FolderInfo{};
	std::string Path;
	std::atomic<bool> CanStage{true};
#ifdef TESTING
	std::chrono::milliseconds Delay{0};
	std::string Failure;
	bool InjectedFailure(const char *operation, const std::string &name) const
	{
		if (Failure != operation || name != "f0001.dat")
			return false;
		fprintf(stderr, "SmallFileCopy: injected %s failure for %s\n", operation, name.c_str());
		return true;
	}
#endif
};

SmallFileCopy::SmallFileCopy(int workers) : Limit(workers == -1 ? 4 : std::clamp(workers, 0, MaxWorkers))
{
#if defined(__APPLE__)
	OpenSources = true;
#elif !defined(__linux__) || !defined(O_TMPFILE) || !defined(O_PATH) || !defined(AT_EMPTY_PATH)
	Limit = 0;
#endif
}
SmallFileCopy::~SmallFileCopy() = default;

#if defined(__linux__)
bool SmallFileCopy::ProbeDestination(const std::string &directory)
{
#if defined(O_TMPFILE) && defined(O_PATH) && defined(AT_EMPTY_PATH)
	// Bypass batch preflight on destinations that cannot stage unnamed files.
	const Descriptor probe(open(directory.c_str(), O_WRONLY | O_CLOEXEC | O_TMPFILE, 0600));
	if (probe.Get() == -1 && UnnamedFileUnsupported(errno))
		Limit = 0;
#else
	(void)directory;
#endif
	return Enabled();
}
#endif

bool SmallFileCopy::Stage(const std::string &directory, const std::vector<File> &files,
		const std::function<bool()> &cancelled)
{
	if (Limit < 2 || files.size() < 8 || files.size() > BatchLimit || cancelled())
		return false;
#if defined(__APPLE__) && defined(__clang__)
	if (__builtin_available(macOS 10.13, *)) {
	} else {
		return false;
	}
#endif
	if (!Data) {
		int inUse = WorkersInUse.load();
		int count;
		do {
			count = std::min(Limit, MaxWorkers - inUse);
			if (count < 2)
				return false;
		} while (!WorkersInUse.compare_exchange_weak(inUse, inUse + count));
		try {
			Data = std::make_unique<State>(count, OpenSources);
			for (int i = 0; i < count; ++i)
				Data->Threads.emplace_back(&State::Run, Data.get());
#ifdef TESTING
			if (Data->Delay.count() != 0)
				fprintf(stderr, "SmallFileCopy: worker total %d\n", inUse + count);
#endif
		} catch (...) {
			if (Data)
				Data.reset();
			else
				WorkersInUse.fetch_sub(count);
			Limit = 0;
			return false;
		}
	}
	State &state = *Data;
	state.Clear();
	if (!state.CanStage.load(std::memory_order_relaxed)) {
		Limit = 0;
		return false;
	}
	state.Stages.resize(files.size());
	if (!OpenSources) {
		state.Folder = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (state.Folder == -1 || fstat(state.Folder, &state.FolderInfo) != 0) {
			state.Clear();
			return false;
		}
		state.Path = directory;
	}

	std::unique_lock<std::mutex> lock(state.Mutex);
	state.Files = &files;
	state.Next = 0;
	state.Active = state.Count;
	state.Cancel.store(false, std::memory_order_relaxed);
	++state.Generation;
	state.Work.notify_all();
#ifdef TESTING
	if (state.Delay.count() != 0)
		fprintf(stderr, "SmallFileCopy: batch started\n");
#endif
	while (state.Active != 0) {
		state.Done.wait_for(lock, std::chrono::milliseconds(15), [&] { return state.Active == 0; });
		if (cancelled())
			state.Cancel.store(true, std::memory_order_relaxed);
	}
#ifdef TESTING
	const char *pauseFile = std::getenv("FAR2L_TEST_SMALL_COPY_PAUSE_FILE");
	const char *pauseBatch = std::getenv("FAR2L_TEST_SMALL_COPY_PAUSE_BATCH");
	if (pauseFile && pauseBatch && state.Generation == std::strtoul(pauseBatch, nullptr, 10)) {
		if (state.Stages.front().Unnamed != -1)
			fprintf(stderr, "SmallFileCopy: first staged file=%s\n", files.front().Name.c_str());
		fprintf(stderr, "SmallFileCopy: publication paused\n");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (!cancelled() && access(pauseFile, F_OK) != 0 && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
	}
#endif
#ifdef __APPLE__
	if (OpenSources) {
		const auto ready = std::find_if(state.Stages.begin(), state.Stages.end(),
				[](const auto &stage) { return stage.Source >= 0; });
		if (ready != state.Stages.end() && !state.DescriptorsExhausted.load(std::memory_order_relaxed)) {
			// A stale or absent staged descriptor needs room to open both paths.
			const Descriptor source(fcntl(ready->Source, F_DUPFD_CLOEXEC, 0));
			const Descriptor target(source.Get() == -1 ? -1 : fcntl(ready->Source, F_DUPFD_CLOEXEC, 0));
			if (target.Get() == -1)
				state.DescriptorsExhausted.store(true, std::memory_order_relaxed);
		}
		if (state.DescriptorsExhausted.load(std::memory_order_relaxed)) {
			state.Clear();
			Limit = 0;
			return false;
		}
	}
#endif
	if (cancelled() || (!OpenSources && !state.SameFolder())) {
		state.Clear();
		return false;
	}
	return true;
}

bool SmallFileCopy::Publish(size_t index)
{
#if defined(__linux__) && defined(O_TMPFILE) && defined(O_PATH) && defined(AT_EMPTY_PATH)
	State &state = *Data;
	auto &stage = state.Stages[index];
	if (stage.Unnamed == -1 || !state.SameFolder())
		return false;
	const auto &file = (*state.Files)[index];
	struct stat current{};
	// A conflict on an earlier item can leave this file staged across a dialog.
	if (lstat(file.Source.c_str(), &current) != 0 || !MatchesSource(file, current)
			|| !SameTime(stage.SourceChangeTime, current.st_ctim))
		return false;
	const char *target = file.Name.c_str();

	int result = linkat(stage.Unnamed, "", state.Folder, target, AT_EMPTY_PATH);
	if (result != 0 && (errno == ENOENT || errno == EPERM || errno == EACCES)) {
		char path[64];
		DescriptorPath(path, stage.Unnamed);
		result = linkat(AT_FDCWD, path, state.Folder, target, AT_SYMLINK_FOLLOW);
	}
	const int error = errno;
	const bool published = result == 0 || state.Owns(stage, target);
	close(stage.Unnamed);
	stage.Unnamed = -1;
	if (published)
		return true;
	if (error == ENOENT || error == EPERM || error == EOPNOTSUPP)
		state.CanStage.store(false, std::memory_order_relaxed);
#else
	(void)index;
#endif
	return false;
}

int SmallFileCopy::TakeSource(size_t index)
{
	if (!OpenSources)
		return -1;
	auto &stage = Data->Stages[index];
	Descriptor source(stage.Source);
	stage.Source = -1;
	struct stat current{};
	// The path must still identify the opened file after any overwrite dialog.
	const auto &file = (*Data->Files)[index];
	if (source.Get() == -1 || lstat(file.Source.c_str(), &current) != 0 || !MatchesSource(file, current)
			|| !SameTime(stage.SourceChangeTime, current.st_ctim))
		return -1;
	return source.Release();
}

void SmallFileCopy::Clear()
{
	if (Data)
		Data->Clear();
}
