/*
scantree.cpp

Сканирование текущего каталога и, опционально, подкаталогов на
предмет имен файлов
*/
/*
Copyright (c) 1996 Eugene Roshal
Copyright (c) 2000 Far Group
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.
3. The name of the authors may not be used to endorse or promote products
   derived from this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES
OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY DIRECT, INDIRECT,
INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT
NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF
THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

#include "headers.hpp"

#include "scantree.hpp"
#include "syslog.hpp"
#include "config.hpp"
#include "pathmix.hpp"
#include "processname.hpp"
#include "sudo.h"

ScanTree::ScanTree(int RetUpDir, int Recurse, int ScanJunction)
{
	Flags.Change(FSCANTREE_RETUPDIR, RetUpDir);
	Flags.Change(FSCANTREE_RECUR, Recurse);
	Flags.Change(FSCANTREE_SCANSYMLINK, (ScanJunction == -1 ? Opt.ScanJunction : ScanJunction));
}

void ScanTree::SetFindPath(const wchar_t *Path, const wchar_t *Mask, const DWORD NewScanFlags, const wchar_t *ExcludeSubDirMask)
{
	Flags.Flags = (Flags.Flags & 0x0000FFFF) | (NewScanFlags & 0xFFFF0000);
	strFindPath = *Path ? Path : L".";
	strFindMask = wcscmp(Mask, L"*") ? Mask : L"";

	fmpExclSubTree.Reset();
	if (ExcludeSubDirMask && *ExcludeSubDirMask) {
		fmpExclSubTree.Set(ExcludeSubDirMask, FMF_ADDASTERISK);
	}

	ScanDirStack.clear();
	EnumerationError = 0;

	if (strFindPath != WGOOD_SLASH) {
		DeleteEndSlash(strFindPath);
	}

	ScanDirStack.emplace_back();
	ConvertNameToReal(strFindPath.c_str(), ScanDirStack.back().RealPath);

	StartEnumSubdir();
}

void ScanTree::CheckForEnterSubdir(FAR_FIND_DATA_EX *fdata)
{
	if ((fdata->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0 || !Flags.Check(FSCANTREE_RECUR))
		return;

	if ((fdata->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0
		&& (fmpExclSubTree.Compare(fdata->strFileName, false)
				|| (MaxDepth > 0 && ScanDirStack.size() > static_cast<size_t>(MaxDepth))) )
	{
        fdata->dwFileAttributes |= FILE_ATTRIBUTE_PINNED; //mark as potentially expandable since skipped by settings
		return;
	}

	if ((fdata->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 && !Flags.Check(FSCANTREE_SCANSYMLINK))
		return;

	const bool InsideSymlink =
			(fdata->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0 || IsInsideSymlink();

	ScanDirStack.emplace_back();
	strFindPath.append(fdata->strFileName.CPtr(), fdata->strFileName.GetLength());

	if (fdata->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
		ConvertNameToReal(strFindPath.c_str(), ScanDirStack.back().RealPath);

		// check if converted path points to same location is already scanned or to parent path of already scanned location
		// NB: in original FAR here was exact-match check all paths (not only symlinks)
		// that caused excessive scan from FS root cuz in Linux links pointing to / are usual situation unlike Windows
		// NB2: There're two recursive protection checks, excessive on first look:
		// Check by path: if real path is equal OR represents parent of some previously scanned path
		// Check by inode: inode matches some previously scanned inode
		// while check-by-path 'includes' check-by-node functionality, later is needed cuz in some
		// complex cases realpath() fails with error like ELOOP fails resulting path be unresolved,
		// so check-by-inode works as last resort to avoid unlimited recursion scan in such cases.
		const auto &RealPath = ScanDirStack.back().RealPath;
		for (auto it = ScanDirStack.rbegin();;) {
			if (ScanDirStack.rend() == ++it)
				break;
			const auto &IthPath = it->RealPath;
			if ((it->UnixDevice == fdata->UnixDevice && it->UnixNode == fdata->UnixNode)
					|| (IthPath.Begins(RealPath)
							&& (IthPath.GetLength() == RealPath.GetLength() || IthPath.At(RealPath.GetLength()) == GOOD_SLASH
									|| RealPath.GetLength() == 1))) {	// recursion! revert state changes made so far and bail out
				ScanDirStack.pop_back();
				strFindPath.resize(strFindPath.size() - fdata->strFileName.GetLength());
				return;
			}
		}
	} else
		ScanDirStack.back().RealPath = strFindPath;

	ScanDirStack.back().UnixDevice = fdata->UnixDevice;
	ScanDirStack.back().UnixNode = fdata->UnixNode;
	ScanDirStack.back().InsideSymlink = InsideSymlink;

	StartEnumSubdir();
}

bool ScanTree::ChildOpenDenied() const
{
	return ScanDirStack.size() > 1 && ScanDirStack.back().OpenDenied;
}

void ScanTree::StartEnumSubdir()
{
	if (!strFindPath.empty() && strFindPath.back() != LGOOD_SLASH)
		strFindPath+= LGOOD_SLASH;

	DWORD WinPortFindFlags = 0;
	if (Flags.Check(FSCANTREE_NOLINKS))
		WinPortFindFlags|= FIND_FILE_FLAG_NO_LINKS;
	if (Flags.Check(FSCANTREE_NOFILES))
		WinPortFindFlags|= FIND_FILE_FLAG_NO_FILES;
	if (Flags.Check(FSCANTREE_NODEVICES))
		WinPortFindFlags|= FIND_FILE_FLAG_NO_DEVICES;
	if (Flags.Check(FSCANTREE_CASE_INSENSITIVE))
		WinPortFindFlags|= FIND_FILE_FLAG_CASE_INSENSITIVE;
	if (Flags.Check(FSCANTREE_ALLOW_UNORDERED))
		WinPortFindFlags|= FIND_FILE_FLAG_ALLOW_UNORDERED;
	if (Flags.Check(FSCANTREE_REGULAR_NAMES))
		WinPortFindFlags|= FIND_FILE_FLAG_REGULAR_NAMES;
	if (Flags.Check(FSCANTREE_STOP_ON_ERROR))
		WinPortFindFlags|= FIND_FILE_FLAG_EMPTY_AS_EOF;

	strFindPath+= L'*';		// append temporary asterisk

	ScanDirStack.back().Enumer.reset(
			new FindFile(strFindPath.c_str(), Flags.Check(FSCANTREE_SCANSYMLINK), WinPortFindFlags));
	ScanDirStack.back().OpenDenied = ScanDirStack.back().Enumer->AccessDenied();

	strFindPath.pop_back();		// strip asterisk
}

void ScanTree::LeaveSubdir()
{
	if (!ScanDirStack.empty()) {
		ScanDirStack.pop_back();
		size_t p = strFindPath.rfind(GOOD_SLASH, strFindPath.size() - 2);
		if (p != std::string::npos) {
			strFindPath.resize(p + 1);
		}

	} else
		fprintf(stderr, "ScanTree::LeaveSubdir() invoked on empty stack!\n");
}

bool ScanTree::ScanDir::GetNext(FAR_FIND_DATA_EX *fdata, bool FilesFirst, bool StopOnError)
{
	if (Enumer)
		for (;;) {
			if (!Enumer->Get(*fdata)) {
				const int error = errno;
				Enumer.reset();
				if (StopOnError && error && error != ERROR_NO_MORE_FILES) {
					Error = error;
					return false;
				}
				break;
			}
			if (!FilesFirst || (fdata->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0)
				return true;

			Postponed.emplace_back(std::move(*fdata));
		}

	if (!Postponed.empty()) {
		*fdata = std::move(Postponed.front());
		Postponed.pop_front();
		return true;
	}

	return false;
}

bool ScanTree::GetNextName(FAR_FIND_DATA_EX *fdata, FARString &strFullName, const ExcludeEntry &exclude)
{
	Flags.Clear(FSCANTREE_SECONDDIRNAME);

	for (;;) {
		if (ScanDirStack.empty() || EnumerationError)
			return false;

		// The caller may have just restored search/read permission. Never
		// restart a stream that has already returned entries.
		if (Flags.Check(FSCANTREE_RETRY_CHILD_ACCESS) && ChildOpenDenied()) {
			struct stat current{};
			if (sdc_stat(Wide2MB(strFindPath.c_str()).c_str(), &current)) {
				EnumerationError = errno;
				return false;
			}
			if (uint64_t(current.st_dev) != ScanDirStack.back().UnixDevice
					|| uint64_t(current.st_ino) != ScanDirStack.back().UnixNode) {
				EnumerationError = ESTALE;
				return false;
			}
			StartEnumSubdir();
		}

		if (!ScanDirStack.back().GetNext(fdata, Flags.Check(FSCANTREE_FILESFIRST),
				Flags.Check(FSCANTREE_STOP_ON_ERROR))) {
			EnumerationError = ScanDirStack.back().Error;
			if (EnumerationError)
				return false;
			if (!Flags.Check(FSCANTREE_RETUPDIR) || ScanDirStack.size() == 1) {
				LeaveSubdir();
				continue;
			}

			strFullName = strFindPath;
			DeleteEndSlash(strFullName);
			apiGetFindDataEx(strFullName, *fdata);
			LeaveSubdir();
			Flags.Set(FSCANTREE_SECONDDIRNAME);
			return true;
		}

		if (exclude && exclude(ScanDirStack.back().RealPath, *fdata))
			continue;

		const bool Matched = strFindMask.empty() || CmpName(strFindMask.c_str(), fdata->strFileName, false);
		if (Matched) {
			strFullName = strFindPath;
			strFullName+= fdata->strFileName;
		}

		CheckForEnterSubdir(fdata);

		if (Matched)
			return true;
	}
}

void ScanTree::SkipDir()
{
	LeaveSubdir();
}
