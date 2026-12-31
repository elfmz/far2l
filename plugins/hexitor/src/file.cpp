/**************************************************************************
 *  Hexitor plug-in for FAR 3.0 modifed by m32 2024 for far2l             *
 *  Copyright (C) 2010-2014 by Artem Senichev <artemsen@gmail.com>        *
 *  https://sourceforge.net/projects/farplugs/                            *
 *                                                                        *
 *  This program is free software: you can redistribute it and/or modify  *
 *  it under the terms of the GNU General Public License as published by  *
 *  the Free Software Foundation, either version 3 of the License, or     *
 *  (at your option) any later version.                                   *
 *                                                                        *
 *  This program is distributed in the hope that it will be useful,       *
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *  GNU General Public License for more details.                          *
 *                                                                        *
 *  You should have received a copy of the GNU General Public License     *
 *  along with this program.  If not, see <http://www.gnu.org/licenses/>. *
 **************************************************************************/

#include "file.h"
#include <ScopeHelpers.h>
#include <FileVersion.h>
#include <functional>
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <WinPortStageIO.h>
#include <cstdlib>
#include <memory>
#include <sys/file.h>
#include <unistd.h>
#include <vector>

namespace {

// flock coordinates cooperating writers. Also pin the last version recorded
// after our own write and compare the bytes about to be replaced. A writer
// ignoring the lock can still race the final check and pwrite on POSIX.
struct WriteGuard
{
	struct stat version;
	int prior;
	vector<BYTE>& actual;
	vector<BYTE>& expected;
	const StageIO& io;
	bool truncated = false;

	bool check(int fd) const
	{
		struct stat current{};
		if (fstat(fd, &current)) return false;
		if (current.st_nlink == 1 && SameFileVersion(version, current)) return true;
		errno = ESTALE;
		return false;
	}

	bool matches(int fd, off_t pos, size_t count) const
	{
		const ssize_t n = std::min<off_t>(count, version.st_size - pos);
		if (n > 0) {
			if (pread(fd, actual.data(), n, pos) != n || pread(prior, expected.data(), n, pos) != n
					|| std::memcmp(actual.data(), expected.data(), n)) {
				errno = ESTALE;
				return false;
			}
		}
		return check(fd);
	}

	bool record(int fd, off_t size)
	{
		struct stat current{};
		if (fstat(fd, &current)) return false;
		if (current.st_size != size || current.st_nlink != 1 || current.st_mode != version.st_mode
				|| current.st_uid != version.st_uid || current.st_gid != version.st_gid) {
			errno = ESTALE;
			return false;
		}
		version = current;
		return true;
	}

	bool resize(int fd, off_t size)
	{
		// A shrinking truncate also discards data. Compare the whole tail.
		for (off_t pos = size; pos < version.st_size;) {
			const auto n = std::min<off_t>(version.st_size - pos, actual.size());
			if (!matches(fd, pos, n)) return false;
			pos += n;
		}
		if (!check(fd)) return false;
		if (version.st_size == size) return true;
		if (io.truncate_file(fd, size)) return false;
		// Record the mutation even if validation fails before any data was written.
		truncated = true;
		return record(fd, size);
	}
};

// Only Hexitor opts in to overwriting an existing inode. A staged replacement
// cannot retain a foreign owner without chown permission.
bool copy_bytes(int input, int output, off_t size, vector<BYTE>& buffer, off_t& written,
		const std::function<bool()>& proceed = {}, WriteGuard* guard = nullptr)
{
	while (written < size) {
		if (proceed && !proceed()) return false;
		const size_t count = std::min<off_t>(size - written, buffer.size());
		const ssize_t n = pread(input, buffer.data(), count, written);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			if (!n) errno = EIO;
			return false;
		}
		for (ssize_t pos = 0; pos < n;) {
			if (guard && !guard->matches(output, written, n - pos)) return false;
			const ssize_t done = pwrite(output, buffer.data() + pos, n - pos, written);
			if (done < 0 && errno == EINTR) continue;
			if (done <= 0) {
				if (!done) errno = EIO;
				return false;
			}
			pos += done;
			written += done;
			if (guard && !guard->record(output, std::max(guard->version.st_size, written))) return false;
		}
	}
	return true;
}

// Roll back only our own partial image: a prefix of the verified copy followed
// by the untouched tail of the old file. A concurrent edit must survive.
bool matches_write(int fd, int staged, int backup, off_t written, off_t size,
		vector<BYTE>& buffer, vector<BYTE>& expected)
{
	struct stat start{}, end{};
	if (fstat(fd, &start) || start.st_size != size || start.st_nlink != 1) return false;
	for (off_t pos = 0; pos < size;) {
		const bool prefix = pos < written;
		const ssize_t count = std::min<off_t>((prefix ? written : size) - pos, buffer.size());
		if (pread(fd, buffer.data(), count, pos) != count
				|| pread(prefix ? staged : backup, expected.data(), count, pos) != count
				|| std::memcmp(buffer.data(), expected.data(), count)) return false;
		pos += count;
	}
	return !fstat(fd, &end) && SameFileVersion(start, end);
}

} // namespace

file::file()
:	_rw_mode(true),
	_handle(INVALID_HANDLE_VALUE),
	_size(0)
{
}


file::~file()
{
	close();
}


DWORD file::open(const wchar_t* file_name)
{
	assert(file_name && *file_name);
	assert(_handle == INVALID_HANDLE_VALUE);

	close();
	if (!file_name || !*file_name)
		return ERROR_INVALID_NAME;

	_name = file_name;

	DWORD rc = ERROR_SUCCESS;

	//Open source file (with write mode)
	_rw_mode = true;
	if (open_file(_rw_mode, _handle) != ERROR_SUCCESS) {
		//Try to open file in Read Only mode
		_rw_mode = false;
		rc = open_file(_rw_mode, _handle);
	}

	if (rc == ERROR_SUCCESS)
		rc = get_file_size(_handle, _size);

	return rc;
}


void file::close()
{
	if (_handle != INVALID_HANDLE_VALUE) {
		CloseHandle(_handle);
		_handle = INVALID_HANDLE_VALUE;
	}
}


DWORD file::switch_mode()
{
	if (is_read_only(_name.c_str()))
		clear_read_only(_name.c_str());

	HANDLE fh = INVALID_HANDLE_VALUE;

	DWORD rc = ERROR_SUCCESS;

	rc = open_file(!_rw_mode, fh);
	if (rc == ERROR_SUCCESS)
		rc = get_file_size(fh, _size);
	else
		CloseHandle(fh);
	if (rc == ERROR_SUCCESS) {
		close();
		_rw_mode = !_rw_mode;
		_handle = fh;
	}

	return rc;
}


DWORD file::read(const UINT64 offset, vector<BYTE>& buffer, const size_t sz) const
{
	assert(_handle != INVALID_HANDLE_VALUE);
	assert(sz && sz < 1024 * 1024);
	assert(offset < _size);

	DWORD rc = set_position(offset);

	if (rc == ERROR_SUCCESS) {
		buffer.resize(sz);
		DWORD length = 0;
		if (!ReadFile(_handle, &buffer.front(), static_cast<DWORD>(sz), &length, nullptr))
			rc = GetLastError();
		buffer.resize(length);
	}

	return rc;
}


DWORD file::save(const map<UINT64, BYTE>& upd_data)
{
	assert(_handle != INVALID_HANDLE_VALUE);
	assert(_rw_mode);

	DWORD rc = ERROR_SUCCESS;

	for (map<UINT64, BYTE>::const_iterator it = upd_data.begin(); rc == ERROR_SUCCESS && it != upd_data.end(); ++it) {
		rc = set_position(it->first);
		if (rc == ERROR_SUCCESS) {
			DWORD bytes_written = 0;
			if (!WriteFile(_handle, &it->second, 1, &bytes_written, nullptr))
				rc = GetLastError();
		}
	}

	return rc;
}


DWORD file::save_as(const wchar_t* file_name, const map<UINT64, BYTE>& upd_data, LPPROGRESS_ROUTINE progress_routine, LPVOID data,
		const ApprovedDestination* confirmation, const StageIO* operations)
{
	assert(file_name && *file_name);
	assert(_handle != INVALID_HANDLE_VALUE);

	// Compare against the open file, even if its original name has changed.
	struct stat source{}, target{};
	const int source_fd = WINPORT(GetFileDescriptor)(_handle);
	if (fstat(source_fd, &source) != 0)
		return errno;
	if (source.st_size < 0 || static_cast<UINT64>(source.st_size) != _size)
		return EIO;
	if (!upd_data.empty() && upd_data.rbegin()->first >= _size)
		return ERROR_INVALID_PARAMETER;

	std::string destination = Wide2MB(file_name);
	if (destination.empty()) return ERROR_INVALID_NAME;
	if (destination.front() != '/') {
		std::unique_ptr<char, decltype(&free)> cwd(realpath(".", nullptr), &free);
		if (!cwd) return errno;
		destination = std::string(cwd.get()) + "/" + destination;
	}
	const std::string requested_path = destination;
	const auto io = operations ? *operations : WinPortStageIO();
	ApprovedDestination approved;
	if (!approved.CaptureRegularFile(destination, target, io))
		return errno;
	if (approved.exists && source.st_dev == target.st_dev && source.st_ino == target.st_ino)
		return ERROR_INVALID_PARAMETER;

	const auto& decision = confirmation ? *confirmation : approved;
	StagedFile local(destination, decision, {}, io);
	std::unique_ptr<StagedFile> temporary;
	if (!local && decision.exists && (errno == EACCES || errno == EPERM || errno == EROFS)) {
		const auto parent = InMyTemp();
		if (parent.empty()) return EACCES;
		temporary = std::make_unique<StagedFile>(destination, decision, parent, io);
	}
	StagedFile& stage = temporary ? *temporary : local;
	if (!stage) return errno;
	FDScope out(sdc_open(stage.Path().c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, temporary ? 0600u : 0644u));
	if (!out.Valid()) return errno;

	// Same-size rewrites can share a timestamp. Replay the edits on a fresh
	// read and check the staged bytes before publishing, even if stat matches.
	LARGE_INTEGER total{};
	total.QuadPart = source.st_size;
	constexpr size_t block_size = 64 * 1024;
	std::vector<BYTE> buffer(block_size), staged_bytes(block_size);
	for (bool verify : {false, true}) {
		const DWORD rc = set_position(0);
		if (rc != ERROR_SUCCESS) return rc;
		if (verify && lseek(out, 0, SEEK_SET) == -1) return errno;

		auto edit = upd_data.begin();
		LARGE_INTEGER done{};
		while (done.QuadPart < source.st_size) {
			if (progress_routine && progress_routine(total, verify ? total : done, total, done,
					verify ? 2 : 1, 0, nullptr, nullptr, data) == PROGRESS_CANCEL)
				return ERROR_CANCELLED;

			const UINT64 offset = done.QuadPart;
			const DWORD requested = static_cast<DWORD>(std::min<UINT64>(block_size, _size - offset));
			DWORD count = 0;
			if (!ReadFile(_handle, buffer.data(), requested, &count, nullptr)) {
				const DWORD error = GetLastError();
				return error ? error : EIO;
			}
			if (!count) return EIO;
			while (edit != upd_data.end() && edit->first < offset + count) {
				buffer[edit->first - offset] = edit->second;
				++edit;
			}
			if (verify) {
				if (ReadAll(out, staged_bytes.data(), count) != count) return EIO;
				if (std::memcmp(buffer.data(), staged_bytes.data(), count) != 0) return ESTALE;
			} else if (WriteAll(out, buffer.data(), count) != count) {
				return errno ? errno : ERROR_WRITE_FAULT;
			}
			done.QuadPart += count;
		}
	}

	struct stat completed{};
	if (fstat(out, &completed) != 0) return errno;
	if (completed.st_size != source.st_size) return EIO;
	if (fsync(out) != 0 || ::close(out.Detach()) != 0)
		return errno;

	// Open before publication so a failed reopen also leaves the editor and
	// destination unchanged. The open handle follows the rename.
	file replacement;
	const DWORD opened = replacement.open(StrMB2Wide(stage.Path()).c_str());
	if (opened != ERROR_SUCCESS) return opened;
	replacement._name = file_name;
	struct stat current{};
	if (fstat(source_fd, &current) != 0) return errno;
	if (!SameFileVersion(source, current)) return ESTALE;
	if (requested_path != destination) {
		std::unique_ptr<char, decltype(&free)> current_target(io.resolve(requested_path.c_str(), nullptr), &free);
		if (!current_target || current_target.get() != destination) return ESTALE;
	}
	auto save_shared = [&](int directory) {
		// In-place writes would also affect other hard links and can clear
		// special mode bits. Leave those destinations untouched.
		if (target.st_nlink != 1 || (target.st_mode & (S_ISUID | S_ISGID))) {
			errno = EPERM;
			return false;
		}
		file shared;
		const DWORD rc = shared.open(file_name);
		if (rc || !shared.writable()) {
			errno = rc ? rc : EACCES;
			return false;
		}
		const int fd = WINPORT(GetFileDescriptor)(shared._handle);
		const int staged = WINPORT(GetFileDescriptor)(replacement._handle);
		if (flock(fd, LOCK_EX | LOCK_NB)) return false;
		struct Unlock {
			int fd;
			~Unlock() { ErrnoSaver saved; flock(fd, LOCK_UN); }
		} unlock{fd};
		auto approved_files = [&](const struct stat& last) {
			struct stat opened{}, named{}, pending{}, input{};
			if (fstat(fd, &opened) || sdc_stat(requested_path.c_str(), &named)
					|| fstat(staged, &pending) || fstat(source_fd, &input)) return false;
			// Applying the original ACL and mode can legitimately change ctime.
			if (opened.st_nlink == 1 && SameFileVersion(last, opened) && SameFileVersion(opened, named)
					&& SameFileVersion(source, input) && pending.st_dev == completed.st_dev
					&& pending.st_ino == completed.st_ino && pending.st_size == completed.st_size
					&& pending.st_mtim.tv_sec == completed.st_mtim.tv_sec
					&& pending.st_mtim.tv_nsec == completed.st_mtim.tv_nsec) return true;
			errno = ESTALE;
			return false;
		};
		if (!approved_files(target)) return false;
		FDScope backup(openat(directory, "previous", O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
		if (!backup.Valid()) return false;
		struct Cleanup {
			int directory;
			bool keep = false;
			~Cleanup() { ErrnoSaver saved; if (!keep) unlinkat(directory, "previous", 0); }
		} cleanup{directory};
		auto proceed = [&]() {
			if (!progress_routine || progress_routine(total, total, total, total,
					2, 0, nullptr, nullptr, data) != PROGRESS_CANCEL) return true;
			errno = ECANCELED;
			return false;
		};
		off_t saved = 0;
		if (!copy_bytes(fd, backup, target.st_size, buffer, saved, proceed)
				|| fsync(backup) || !approved_files(target)) return false;

		// Keep the editor handle available for rollback, including a late
		// error reported by close on the write descriptor.
		FDScope writer(fcntl(fd, F_DUPFD_CLOEXEC, 0));
		if (!writer.Valid()) return false;
		off_t written = 0;
		vector<BYTE> existing(block_size);
		WriteGuard guard{target, backup, existing, staged_bytes, io};
		auto check_write = [&]() {
			// A cancellation prompt can yield to another writer.
			return proceed() && approved_files(guard.version);
		};
		const bool complete = copy_bytes(staged, writer, completed.st_size, buffer, written, check_write, &guard)
				&& guard.resize(writer, completed.st_size);
		int error = complete && !fsync(writer) ? 0 : errno;
		if (::close(writer.Detach()) && !error) error = errno;
		struct stat named{}, final{};
		if (!error && (!guard.check(fd) || fstat(fd, &final) || sdc_stat(requested_path.c_str(), &named)
				|| !SameFileVersion(final, named) || final.st_nlink != 1
				|| final.st_size != completed.st_size
				|| !matches_write(fd, staged, backup, written, written, buffer, staged_bytes))) error = ESTALE;
		if (error) {
			off_t restored = 0;
			const bool truncated = guard.truncated;
			const off_t length = truncated ? written : std::max(written, target.st_size);
			// Never rewrite an untouched tail on a cancelled or short save.
			const off_t restore_size = truncated ? target.st_size : std::min(written, target.st_size);
			guard.prior = staged;
			if ((written || truncated)
					&& (!guard.check(fd) || !matches_write(fd, staged, backup, written, length, buffer, staged_bytes)
						|| !copy_bytes(backup, fd, restore_size, buffer, restored, {}, &guard)
						|| !guard.resize(fd, target.st_size) || fsync(fd) || !guard.check(fd)
						|| !matches_write(fd, staged, backup, 0, target.st_size, buffer, staged_bytes))) {
				cleanup.keep = true;
				fprintf(stderr, "Hexitor: original retained in %s/previous\n",
						stage.Path().substr(0, stage.Path().rfind('/')).c_str());
			}
			errno = error;
			return false;
		}
		std::swap(replacement._handle, shared._handle);
		replacement._rw_mode = true;
		return true;
	};
	if (temporary) {
		if (!save_shared(stage.DirectoryFD())) return errno;
	} else if (!stage.Publish(false, save_shared)) return errno;
	if (stage.PublishedByCopy()) {
		// Exclusive-copy fallback created a different inode.
		replacement.close();
		const DWORD reopened = replacement.open(file_name);
		if (reopened != ERROR_SUCCESS) return reopened;
	}

	// A successful rename is already visible. A late directory sync error
	// cannot undo that commit or turn it into a retryable copy failure.
	FDScope parent(::open(destination.substr(0, destination.rfind('/') + 1).c_str(),
			O_RDONLY | O_DIRECTORY | O_CLOEXEC));
	if (parent.Valid() && fsync(parent) != 0 && errno != EINVAL && errno != ENOTSUP)
		perror("Hexitor: directory sync");

	_name.swap(replacement._name);
	std::swap(_handle, replacement._handle);
	_rw_mode = replacement._rw_mode;
	_size = replacement._size;
	return ERROR_SUCCESS;
}


DWORD file::open_file(const bool rw_mode, HANDLE& fh) const
{
	DWORD rc = ERROR_SUCCESS;

	const DWORD access_mode = rw_mode ? (GENERIC_WRITE | GENERIC_READ) : GENERIC_READ;
	const DWORD share_mode =  rw_mode ? FILE_SHARE_READ : (FILE_SHARE_READ | FILE_SHARE_WRITE);

	fh = CreateFile(_name.c_str(), access_mode, share_mode, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
	if (fh == INVALID_HANDLE_VALUE)
		rc = GetLastError();

	return rc;
}


DWORD file::get_file_size(const HANDLE fh, UINT64& sz) const
{
	assert(fh != INVALID_HANDLE_VALUE);

	DWORD rc = ERROR_SUCCESS;

	LARGE_INTEGER file_size;
	if (GetFileSizeEx(fh, &file_size))
		sz = file_size.QuadPart;
	else
		rc = GetLastError();

	return rc;
}


DWORD file::set_position(const UINT64 offset) const
{
	assert(_handle != INVALID_HANDLE_VALUE);
	assert(!offset || offset < _size);

	DWORD rc = ERROR_SUCCESS;

	LARGE_INTEGER file_position;
	file_position.QuadPart = offset;
	if (!SetFilePointerEx(_handle, file_position, nullptr, FILE_BEGIN))
		rc = GetLastError();

	return rc;
}


bool file::file_exist(const wchar_t* file_name, ApprovedDestination& approved)
{
	assert(file_name && *file_name);
	struct stat target{};
	approved = {};
	if (sdc_stat(Wide2MB(file_name).c_str(), &target) != 0) return false;
	approved = ApprovedDestination::Version(target);
	return true;
}


bool file::is_read_only(const wchar_t* file_name)
{
	assert(file_name && *file_name);
	const DWORD attr = GetFileAttributes(file_name);
	return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_READONLY);
}


int file::clear_read_only(const wchar_t* file_name)
{
	assert(file_name && *file_name);

	DWORD attr = GetFileAttributes(file_name);
	if (attr == INVALID_FILE_ATTRIBUTES)
		return GetLastError();

	if (attr & FILE_ATTRIBUTE_READONLY) {
		attr ^= FILE_ATTRIBUTE_READONLY;
		if (!SetFileAttributes(file_name, attr))
			return GetLastError();
	}

	return ERROR_SUCCESS;
}
