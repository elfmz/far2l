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
#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <WinPortStageIO.h>
#include <cstdlib>
#include <memory>
#include <unistd.h>
#include <vector>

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
		const ApprovedDestination* confirmation)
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
	ApprovedDestination approved;
	if (sdc_lstat(destination.c_str(), &target) == 0) {
		if (!S_ISREG(target.st_mode) ||
				(source.st_dev == target.st_dev && source.st_ino == target.st_ino))
			return ERROR_INVALID_PARAMETER;
		// Check write permission through WinPort's configured access policy,
		// without truncating the file that the user approved.
		FDScope writable(sdc_open(destination.c_str(), O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW));
		if (!writable.Valid()) return errno;
		struct stat opened_target{};
		if (fstat(writable, &opened_target) != 0) return errno;
		if (!SameFileVersion(target, opened_target)) return ESTALE;
		approved = ApprovedDestination::Version(target);
	} else if (errno != ENOENT) {
		return errno;
	}

	StagedFile stage(destination, confirmation ? *confirmation : approved, {}, WinPortStageIO());
	if (!stage) return errno;
	FDScope out(sdc_open(stage.Path().c_str(), O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0644u));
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
	if (!stage.Publish()) return errno;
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
	if (sdc_lstat(Wide2MB(file_name).c_str(), &target) != 0) return false;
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
