#include "SmallFileCopy.hpp"
#include "NativeFileOperations.hpp"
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
std::atomic<uint64_t> TempSequence{0};

class Descriptor
{
	int Value;

public:
	explicit Descriptor(int fd) : Value(fd) {}
	~Descriptor() { Close(); }
	Descriptor(const Descriptor &) = delete;
	Descriptor &operator=(const Descriptor &) = delete;
	int Get() const { return Value; }
	int Release()
	{
		const int fd = Value;
		Value = -1;
		return fd;
	}
	bool Close()
	{
		const int fd = Release();
		return fd == -1 || close(fd) == 0;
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
		std::string Name;
		struct stat Info{};
		bool Owned = false;
		bool Complete = false;
		int Unnamed = -1;
		int Source = -1;
	};

	explicit State(int count, bool unnamedOnly, bool openSources)
		: Count(count), UnnamedOnly(unnamedOnly), OpenSources(openSources)
	{
#ifdef TESTING
		if (const char *delay = std::getenv("FAR2L_TEST_SMALL_COPY_DELAY_MS"))
			Delay = std::chrono::milliseconds(std::clamp(std::atoi(delay), 0, 1000));
		if (const char *failure = std::getenv("FAR2L_TEST_SMALL_COPY_FAILURE"))
			Failure = failure;
		UseLink = std::getenv("FAR2L_TEST_SMALL_COPY_USE_LINK") != nullptr;
#endif
		if (UseLink)
			UseUnnamed = false;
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
		if (fstat(source.Get(), &before) != 0 || !S_ISREG(before.st_mode)
				|| static_cast<uint64_t>(before.st_dev) != file.Device
				|| static_cast<uint64_t>(before.st_ino) != file.Inode
				|| static_cast<uint64_t>(before.st_size) != file.Size || before.st_mode != file.Mode)
			return;
		if (OpenSources) {
			stage.Info = before;
			stage.Source = source.Release();
			return;
		}
		if (!Transfer(source.Get(), buffer, file.Size, false) || fstat(source.Get(), &after) != 0
				|| after.st_size != before.st_size || !SameTime(after.st_mtim, before.st_mtim)
				|| !SameTime(after.st_ctim, before.st_ctim) || Cancel.load(std::memory_order_relaxed))
			return;

		const mode_t createMode = file.CopyMode ? (file.Mode | S_IWUSR) & 0777 : 0644;
		int fd = -1;
#if defined(__linux__) && defined(O_TMPFILE) && defined(AT_EMPTY_PATH)
		if (UseUnnamed.load(std::memory_order_relaxed)) {
			fd = openat(Folder, ".", O_WRONLY | O_CLOEXEC | O_TMPFILE, createMode);
			if (fd == -1 && (errno == EOPNOTSUPP || errno == EINVAL || errno == EISDIR || errno == ENOSYS))
				UseUnnamed.store(false, std::memory_order_relaxed);
		}
#endif
		const bool unnamed = fd != -1;
		if (!unnamed && UnnamedOnly)
			return;
		if (!unnamed)
			fd = openat(Folder, stage.Name.c_str(), O_WRONLY | O_CLOEXEC | O_CREAT | O_EXCL, createMode);
		Descriptor target(fd);
		if (target.Get() == -1)
			return;
		int result;
		do {
			result = fstat(target.Get(), &stage.Info);
		} while (result == -1 && errno == EINTR);
		if (result != 0) {
			if (!unnamed)
				unlinkat(Folder, stage.Name.c_str(), 0);
			return;
		}
		stage.Owned = !unnamed;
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
		const timespec times[2] = {{}, file.ModificationTime};
		if (futimens(target.Get(), times) != 0)
			return;
		if (unnamed)
			stage.Unnamed = target.Release();
		else {
			if (!target.Close())
				return;
#ifdef TESTING
			if (InjectedFailure("close", file.Name))
				return;
#endif
		}
		stage.Complete = true;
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
			else if (stage.Owned && Owns(stage, stage.Name.c_str()))
				unlinkat(Folder, stage.Name.c_str(), 0);
		}
		Stages.clear();
		if (Folder != -1)
			close(Folder);
		Folder = -1;
	}

	const int Count;
	const bool UnnamedOnly;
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
	bool UseLink = false;
	std::atomic<bool> UseUnnamed{true};
	bool Unsupported = false;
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

SmallFileCopy::SmallFileCopy(int workers) : Limit(std::clamp(workers, 0, MaxWorkers)), UnnamedOnly(workers == -1)
{
#if defined(__APPLE__)
	OpenSources = true;
#ifdef TESTING
	OpenSources = std::getenv("FAR2L_TEST_SMALL_COPY_USE_LINK") == nullptr;
#endif
	UnnamedOnly = false;
	if (workers == -1 && OpenSources)
		Limit = 4;
#elif defined(__linux__) && defined(O_TMPFILE) && defined(AT_EMPTY_PATH)
	if (UnnamedOnly)
		Limit = 4;
#endif
}
SmallFileCopy::~SmallFileCopy() = default;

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
			Data = std::make_unique<State>(count, UnnamedOnly, OpenSources);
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
	if (state.Unsupported || (UnnamedOnly && !state.UseUnnamed.load(std::memory_order_relaxed))) {
		Limit = 0;
		return false;
	}
	state.Stages.resize(files.size());
	if (!OpenSources) {
		state.Folder = open(directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (state.Folder == -1 || fstat(state.Folder, &state.FolderInfo) != 0)
			return false;
		state.Path = directory;
		for (auto &stage : state.Stages)
			stage.Name = TemporaryPrefix + std::to_string(getpid()) + "-" + std::to_string(++TempSequence);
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
#ifdef __APPLE__
	if (OpenSources) {
		const auto ready = std::find_if(state.Stages.begin(), state.Stages.end(),
				[](const auto &stage) { return stage.Source >= 0; });
		if (ready != state.Stages.end() && !state.DescriptorsExhausted.load(std::memory_order_relaxed)) {
			// Check that the ordinary transfer can still open its destination.
			const Descriptor spare(fcntl(ready->Source, F_DUPFD_CLOEXEC, 0));
			if (spare.Get() == -1 && (errno == EMFILE || errno == ENFILE))
				state.DescriptorsExhausted.store(true, std::memory_order_relaxed);
		}
		if (state.DescriptorsExhausted.load(std::memory_order_relaxed)) {
			state.Clear();
			Limit = 0;
			return false;
		}
	}
#endif
	return !cancelled() && (OpenSources || state.SameFolder());
}

bool SmallFileCopy::Publish(size_t index)
{
	if (OpenSources)
		return false;
	State &state = *Data;
	auto &stage = state.Stages[index];
	if (state.Unsupported || !stage.Complete || !state.SameFolder())
		return false;
	const char *target = (*state.Files)[index].Name.c_str();
#if defined(__linux__) && defined(O_TMPFILE) && defined(AT_EMPTY_PATH)
	if (stage.Unnamed != -1) {
		int result = linkat(stage.Unnamed, "", state.Folder, target, AT_EMPTY_PATH);
		if (result != 0 && (errno == ENOENT || errno == EPERM || errno == EACCES)) {
			char path[64];
			snprintf(path, sizeof(path), "/proc/self/fd/%d", stage.Unnamed);
			result = linkat(AT_FDCWD, path, state.Folder, target, AT_SYMLINK_FOLLOW);
		}
		const int error = errno;
		bool closed = close(stage.Unnamed) == 0;
		stage.Unnamed = -1;
#ifdef TESTING
		if (state.InjectedFailure("close", (*state.Files)[index].Name))
			closed = false;
#endif
		if (result == 0 || state.Owns(stage, target)) {
			if (closed)
				return true;
			if (state.Owns(stage, target))
				unlinkat(state.Folder, target, 0);
		} else if (error == ENOENT || error == EPERM || error == EOPNOTSUPP) {
			state.UseUnnamed.store(false, std::memory_order_relaxed);
		}
		return false;
	}
#endif
	const char *source = stage.Name.c_str();
	if (!stage.Owned || !state.Owns(stage, source))
		return false;
	if (!state.UseLink) {
		if (RenameNoReplaceAt(state.Folder, source, state.Folder, target) == 0) {
			stage.Owned = false;
			return true;
		}
		if (errno != ENOSYS && errno != ENOTSUP && errno != EOPNOTSUPP && errno != EINVAL)
			return state.Owns(stage, target);
		state.UseLink = true;
	}
	if (linkat(state.Folder, source, state.Folder, target, 0) != 0) {
		const int error = errno;
		if (state.Owns(stage, target))
			return true;
		if (error == ENOSYS || error == ENOTSUP || error == EOPNOTSUPP || error == EPERM)
			state.Unsupported = true;
		return false;
	}
	if (unlinkat(state.Folder, source, 0) == 0)
		stage.Owned = false;
	return true;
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
	if (source.Get() == -1 || lstat((*Data->Files)[index].Source.c_str(), &current) != 0
			|| !SameInode(stage.Info, current) || !SameTime(stage.Info.st_ctim, current.st_ctim))
		return -1;
	return source.Release();
}

void SmallFileCopy::Clear()
{
	if (Data)
		Data->Clear();
}
