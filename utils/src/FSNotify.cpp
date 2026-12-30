#include <set>
#include <vector>
#include <atomic>
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
# include <sys/types.h>
# include <sys/event.h>
# include <sys/time.h>
#elif defined(__HAIKU__)
#elif defined(__gnu_hurd__)
#elif !defined(__CYGWIN__)
# include <sys/inotify.h>
#endif
#include <pthread.h>
#include <limits.h>
#include <dirent.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <os_call.hpp>
#include <fcntl.h>

#include "FSNotify.h"
#include "ScopeHelpers.h"
#include <utils.h>
#include "../../WinPort/WinCompat.h"

#if defined(__linux__) || defined(__APPLE__)

// A panel polls its own directory. Keep notifications queued in the kernel
// between polls, including while the panel is enumerating that directory.
class DirectoryWatch final : public IFSNotify
{
	const std::string _path;
	struct stat _identity{};
	int _fd = -1;
#ifdef __APPLE__
	int _directory = -1;
#endif
	mutable bool _valid = false;
	bool _usePathWatch = false;
	mutable bool _changed = false;

	bool SameDirectory() const noexcept
	{
		struct stat current{};
		return stat(_path.c_str(), &current) == 0 && S_ISDIR(current.st_mode)
			&& current.st_dev == _identity.st_dev && current.st_ino == _identity.st_ino;
	}

	bool ReadChanges() const noexcept
	{
		if (!_valid)
			return false;
#ifdef __APPLE__
		const struct timespec no_wait{};
		struct kevent event{};
		const int count = kevent(_fd, nullptr, 0, &event, 1, &no_wait);
		if (count > 0) {
			_changed = true;
			if ((event.flags & (EV_EOF | EV_ERROR)) || (event.fflags & (NOTE_DELETE | NOTE_RENAME | NOTE_REVOKE)))
				_valid = false;
		} else if (count < 0 && errno != EINTR) {
			_valid = false;
		}
		return count >= 0;
#else
		char buffer[4096];
		// Bound work per poll even if another process continuously modifies the directory.
		for (int attempt = 0; attempt < 4; ++attempt) {
			const ssize_t bytes = read(_fd, buffer, sizeof(buffer));
			if (bytes < 0 && errno == EINTR)
				continue;
			if (bytes < 0 && errno == EAGAIN)
				return true;
			if (bytes <= 0) {
				_valid = false;
				return false;
			}
			_changed = true;
			for (ssize_t offset = 0; bytes - offset >= static_cast<ssize_t>(sizeof(inotify_event)); ) {
				struct inotify_event event;
				memcpy(&event, buffer + offset, sizeof(event));
				if (event.mask & (IN_IGNORED | IN_Q_OVERFLOW | IN_UNMOUNT | IN_DELETE_SELF | IN_MOVE_SELF)) {
					_valid = false;
					return false;
				}
				offset += static_cast<ssize_t>(sizeof(event)) + event.len;
			}
		}
		return false;
#endif
	}

public:
	DirectoryWatch(const std::string &path, FSNotifyWhat what) : _path(path)
	{
#ifdef __APPLE__
		_directory = open(path.c_str(), O_EVTONLY | O_DIRECTORY | O_CLOEXEC);
		if (_directory == -1 || fstat(_directory, &_identity) != 0)
			return;
		_fd = kqueue();
		if (_fd == -1 || fcntl(_fd, F_SETFD, FD_CLOEXEC) == -1)
			return;

		unsigned int flags = NOTE_DELETE | NOTE_LINK | NOTE_RENAME | NOTE_REVOKE;
		if (what == FSNW_NAMES_AND_STATS)
			flags |= NOTE_EXTEND | NOTE_WRITE | NOTE_ATTRIB;
		struct kevent event;
		EV_SET(&event, _directory, EVFILT_VNODE, EV_ADD | EV_CLEAR, flags, 0, nullptr);
		if (kevent(_fd, &event, 1, nullptr, 0, nullptr) == -1)
			return;
#else
#ifdef O_PATH
		constexpr int access_mode = O_PATH;
#else
		constexpr int access_mode = O_RDONLY;
#endif
		FDScope directory(open(path.c_str(), access_mode | O_DIRECTORY | O_CLOEXEC));
		if (!directory.Valid() || fstat(directory, &_identity) != 0)
			return;
		_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
		if (_fd == -1)
			return;

		uint32_t mask = IN_ONLYDIR | IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE;
		if (what == FSNW_NAMES_AND_STATS)
			mask |= IN_MODIFY | IN_ATTRIB;
		// Register the exact directory described by _identity, even if a
		// symlink in the original path changes while installing the watch.
		const auto pinned = std::string("/proc/self/fd/") + std::to_string(int(directory));
		if (inotify_add_watch(_fd, pinned.c_str(), mask) == -1) {
			// A chroot can lack procfs. A pathname watch still supports idle
			// refresh, but it must be recreated on each panel scan.
			_usePathWatch = (errno == ENOENT || errno == ENOTDIR || errno == EACCES
					|| errno == EPERM || errno == ELOOP) && SameDirectory();
			return;
		}
#endif
		_valid = SameDirectory();
	}

	~DirectoryWatch() override
	{
		if (_fd != -1)
			close(_fd);
#ifdef __APPLE__
		if (_directory != -1)
			close(_directory);
#endif
	}

	bool Valid() const noexcept { return _valid; }
	bool UsePathWatch() const noexcept { return _usePathWatch; }

	bool Check() const noexcept override
	{
		ReadChanges();
		return _changed || !_valid;
	}

	bool Reset() noexcept override
	{
		_valid = ReadChanges() && _valid && SameDirectory();
		_changed = false;
		return _valid;
	}
};

#endif

#if defined(__CYGWIN__) || defined(__HAIKU__)

class FSNotify : public IFSNotify
{ // dummy implementation that doesnt watch for changes
	public:
		FSNotify(const std::string &pathname, bool watch_subtree, FSNotifyWhat what) {}
		virtual bool Check() const noexcept { return false; }
};

#else

class FSNotify : public IFSNotify
{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
	std::vector<struct kevent> _events;
#endif
	std::vector<int> _watches;
	pthread_t _watcher;
	int _fd;
	FSNotifyWhat _what;
	std::atomic<bool> _watching{false};
	std::atomic<bool> _change_notified{false};
	int _pipe[2];


	void AddWatch(const char *path)
	{
		int w;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
		w = open(path, O_RDONLY | O_CLOEXEC);
		if (w != -1) {
			u_int fflags = NOTE_DELETE | NOTE_LINK | NOTE_RENAME;
			if (_what == FSNW_NAMES_AND_STATS)
				fflags|= NOTE_EXTEND | NOTE_WRITE | NOTE_ATTRIB;
			_events.emplace_back();
			EV_SET(&_events.back(), w, EVFILT_VNODE, EV_ADD | EV_ENABLE | EV_ONESHOT, fflags, 0, 0);
		}
#else
		uint32_t mask = IN_DELETE | IN_DELETE_SELF | IN_MOVE_SELF | IN_MOVED_FROM | IN_MOVED_TO | IN_CREATE;
		if (_what == FSNW_NAMES_AND_STATS)
			mask|= IN_MODIFY | IN_ATTRIB;

		w = inotify_add_watch(_fd, path, mask);
#endif
		if (w != -1)
			_watches.emplace_back(w);
		else
			fprintf(stderr, "FSNotify::AddWatch('%s') - error %u\n", path, errno);
	}

	void AddWatchRecursive(const std::string &path, int level)
	{
		DIR *dir = opendir(path.c_str());
		if (!dir)
			return;

		std::vector<std::string> subdirs;
		for (;;) {
			struct dirent *de = readdir(dir);
			if (!de) break;
			if (de->d_type == DT_DIR && strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0)
				subdirs.emplace_back(de->d_name);
		}
		closedir(dir);

		// first set watches on all at current level, and only then recurse deeper
		std::string subpath = path;
		if (!subpath.empty() && subpath.back() != '/')
			subpath+= '/';
		size_t subpath_base_len = subpath.size();

		for (const auto &subdir : subdirs) {
			subpath.resize(subpath_base_len);
			subpath+= subdir;
			AddWatch(subpath.c_str());
		}

		if (level < 128 && _watches.size() < 0x100) {
			for (const auto &subdir : subdirs) {
				subpath.resize(subpath_base_len);
				subpath+= subdir;
				AddWatchRecursive(subpath, level + 1);
			}
		}
	}

	static void *sWatcherProc(void *p)
	{
		((FSNotify *)p)->WatcherProc();
		return nullptr;
	}

	void WatcherProc()
	{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
		struct kevent ev = {};
		int nev = kevent(_fd, &_events[0], _events.size(), &ev, 1, nullptr);
		if (nev > 0) {
			if (ev.ident != _pipe[0]) {
				_change_notified = true;
			}
		}
#else
		union {
			struct inotify_event ie;
			char space[ sizeof(struct inotify_event) + NAME_MAX + 10 ];
		} buf = {};

		fd_set rfds;
		for (;;) {
			FD_ZERO(&rfds);
			FD_SET(_fd, &rfds);
			FD_SET(_pipe[0], &rfds);
			int r = select(std::max(_fd, _pipe[0]) + 1, &rfds, nullptr, nullptr, nullptr);
			if (!_watching)
				break;

			if (FD_ISSET(_fd, &rfds)) {
				r = read(_fd, &buf, sizeof(buf) - 1);
				if (r > 0) {
					//fprintf(stderr, "WatcherProc: triggered by %s\n", buf.ie.name);
					_change_notified = true;

				} else if (errno != EAGAIN && errno != EINTR) {
					fprintf(stderr, "WatcherProc: event read error %u\n", errno);
					break;
				}
			}
			if (FD_ISSET(_pipe[0], &rfds)) {
				if (read(_pipe[0], &buf, 1) <= 0) {
					if (errno != EAGAIN && errno != EINTR)  {
						fprintf(stderr, "WatcherProc: pipe read error %u\n", errno);
						break;
					}
				}
			}
		}
#endif
	}

public:
	FSNotify(const std::string &pathname, bool watch_subtree, FSNotifyWhat what)
		:
		_watcher(0), _fd(-1), _what(what)
	{
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
		_fd = kqueue();
		if (_fd == -1)
			return;
#else
		_fd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
		if (_fd == -1)
			return;
#endif

		AddWatch(pathname.c_str());
		if (watch_subtree) {
			AddWatchRecursive(pathname, 0);
		}

		if (!_watches.empty() && pipe_cloexec(_pipe) == 0) {
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
			_events.emplace_back();
			EV_SET(&_events.back(), _pipe[0], EVFILT_READ, EV_ADD | EV_ENABLE | EV_ONESHOT, 0, 0, 0);
#endif
			_watching = true;
			if (pthread_create(&_watcher, nullptr, sWatcherProc, this) == 0) {
				fprintf(stderr, "FSNotify: watching %lu entries for '%s'\n",
					(unsigned long)_watches.size(), pathname.c_str());

			} else {
				fprintf(stderr, "FSNotify: pthread error %u for '%s'\n", errno, pathname.c_str());
				close(_pipe[0]);
				close(_pipe[1]);
				_watching = false;
			}

		} else {
			fprintf(stderr, "FSNotify: not watching '%s'\n", pathname.c_str());
		}
	}

	virtual ~FSNotify()
	{
		if (_watching) {
			_watching = false;

			if (os_call_ssize(write, _pipe[1], (const void*)&_pipe[1], (size_t)1) != 1)
				fprintf(stderr, "~FSNotify: pipe write error %u\n", errno);

			CheckedCloseFD(_pipe[1]);
			pthread_join(_watcher, nullptr);
			CheckedCloseFD(_pipe[0]);
		}

#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__) || defined(__DragonFly__)
		for (auto w : _watches) {
			close(w);
		}
		_watches.clear();
		_events.clear();
		if (_fd != -1) {
			close(_fd);
			_fd = -1;
		}
#else
		if (_fd != -1) {
			for (auto w : _watches)
				inotify_rm_watch(_fd, w);
			close(_fd);
			_fd = -1;
		}
#endif
//		fprintf(stderr, "~FSNotify\n");
	}

	virtual bool Check() const noexcept
	{
		return _change_notified;
	}
};

#endif

IFSNotify *IFSNotify_Create(const std::string &pathname, bool watch_subtree, FSNotifyWhat what)
{
#if defined(__linux__) || defined(__APPLE__)
	if (!watch_subtree) {
		auto *watch = new DirectoryWatch(pathname, what);
		if (watch->Valid())
			return watch;
		const bool usePathWatch = watch->UsePathWatch();
		delete watch;
		if (!usePathWatch) return nullptr;
	}
#endif
	return new FSNotify(pathname, watch_subtree, what);
}
