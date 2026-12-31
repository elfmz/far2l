/*
dizlist.cpp

Описания файлов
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

#include "dizlist.hpp"
#include "InterThreadCall.hpp"
#include "lang.hpp"
#include "savescr.hpp"
#include "TPreRedrawFunc.hpp"
#include "interf.hpp"
#include "keyboard.hpp"
#include "message.hpp"
#include "config.hpp"
#include "pathmix.hpp"
#include "strmix.hpp"
#include "filestr.hpp"
#include "codepage.hpp"
#include "cache.hpp"
#include "CopyDestination.hpp"
#include <mutex>

bool DizList::NameLess::operator()(std::wstring_view a, std::wstring_view b) const
{
	const int cmp = StrCmpNI(a.data(), b.data(), std::min(a.size(), b.size()));
	return cmp ? cmp < 0 : a.size() < b.size();
}

DizList::DizList()
	:
	DizData(nullptr),
	DizCount(0),
	Modified(false),
	OrigCodePage(CP_AUTODETECT),
	AnsiBuf(nullptr)
{}

DizList::~DizList()
{
	Reset();

	free(AnsiBuf);
}

void DizList::Reset()
{
	FailedWrite.clear();
	FailedChanges = 0;
	PartialWrite = false;
	RewriteVisible = false;
	Changes.clear();
	Index.clear();
	if (DizData) {
		for (int I = 0; I < DizCount; I++)
			free(DizData[I].DizText);

		free(DizData);
	}

	DizData = nullptr;
	DizCount = 0;

	Modified = false;
	OrigCodePage = CP_AUTODETECT;
}

void DizList::PR_ReadingMsg()
{
	Message(0, 0, L"", Msg::ReadingDiz);
}

// Other panels and background jobs may hold independent lists for this file.
// Track damaged versions by inode so aliases cannot bypass the repair guard.
static std::mutex DizFailureMutex;
static std::map<std::pair<dev_t, ino_t>, struct stat> DizFailures;

static void DizRecordFailure(const struct stat &version)
{
	std::lock_guard<std::mutex> lock(DizFailureMutex);
	DizFailures[{version.st_dev, version.st_ino}] = version;
}

static void DizFinishRepair(const struct stat &version)
{
	std::lock_guard<std::mutex> lock(DizFailureMutex);
	auto it = DizFailures.find({version.st_dev, version.st_ino});
	if (it != DizFailures.end() && SameCopyVersion(it->second, version))
		DizFailures.erase(it);
}

static bool DizCanRead(int fd)
{
	std::lock_guard<std::mutex> lock(DizFailureMutex);
	if (DizFailures.empty()) return true;
	struct stat current{};
	if (fstat(fd, &current)) return false;
	auto it = DizFailures.find({current.st_dev, current.st_ino});
	if (it == DizFailures.end()) return true;
	if (it->second.st_size >= 0 && !SameCopyVersion(current, it->second)) {
		DizFailures.erase(it);
		return true;
	}
	errno = ESTALE;
	return false;
}

bool DizList::Read(const wchar_t *Path, const wchar_t *DizName, bool silent)
{
	Reset();
	std::unique_ptr<TPreRedrawFuncGuard> preRedrawFuncGuard;
	if (!silent)
		preRedrawFuncGuard.reset(new TPreRedrawFuncGuard(DizList::PR_ReadingMsg));
	const wchar_t *NamePtr = Opt.Diz.strListNames;

	for (;;) {
		if (DizName) {
			strDizFileName = DizName;
		} else {
			strDizFileName = Path;

			if (!PathCanHoldRegularFile(strDizFileName))
				break;

			FARString strArgName;

			if (!(NamePtr = GetCommaWord(NamePtr, strArgName)))
				break;

			AddEndSlash(strDizFileName);
			strDizFileName+= strArgName;
		}

		File DizFile;
		FAR_FIND_DATA_EX FindData;
		if (apiGetFindDataEx(strDizFileName, FindData, FIND_FILE_FLAG_CASE_INSENSITIVE)) {
			// FindFile reports the matched basename, including its on-disk case.
			strDizFileName.Truncate(PointToName(strDizFileName) - strDizFileName.CPtr());
			strDizFileName += PointToName(FindData.strFileName);
			if (!DizFile.Open(strDizFileName, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING))
				return false;
			if (!DizCanRead(DizFile.Descriptor())) return false;
			GetFileString GetStr(DizFile);
			wchar_t *DizText;
			int DizLength;
			clock_t StartTime = GetProcessUptimeMSec();
			UINT CodePage = CP_AUTODETECT;
			bool bSigFound = false;

			if (!ReadFileSignature(DizFile, CodePage, bSigFound))
				return false;
			if (!bSigFound)
				CodePage = Opt.Diz.AnsiByDefault ? CP_ACP : CP_OEMCP;

			while (GetStr.GetString(&DizText, CodePage, DizLength) > 0) {
				if (!silent && !(DizCount & 127) && GetProcessUptimeMSec() - StartTime > 1000) {
					SetCursorType(FALSE, 0);
					PR_ReadingMsg();

					if (CheckForEsc())
						break;
				}

				RemoveTrailingSpaces(DizText);

				if (*DizText && !AddRecord(DizText)) return false;
			}

			if (GetStr.HasReadError() || (silent && !GetStr.IsConversionValid()))
				return false;
			if (silent) {
				INT64 offset = 0;
				UINT64 size = 0;
				if (!DizFile.GetPointer(offset) || !DizFile.GetSize(size) || offset < 0
						|| static_cast<UINT64>(offset) != size || size != FindData.nFileSize)
					return false;
			}
			OrigCodePage = CodePage;
			Modified = false;
			return DizFile.Close();
		}

		if (errno != ENOENT && errno != ERROR_NO_MORE_FILES)
			return false;
		if (DizName)
			break;
	}

	Modified = false;
	strDizFileName.Clear();
	return true;
}

bool DizList::AddRecord(const wchar_t *DizText)
{
	DizRecord *NewDizData = DizData;

	if (!(DizCount & 15))
		NewDizData = (DizRecord *)realloc(DizData, (DizCount + 16 + 1) * sizeof(*DizData));

	if (!NewDizData)
		return false;

	DizData = NewDizData;
	DizData[DizCount].DizLength = StrLength(DizText);
	DizData[DizCount].DizText = (wchar_t *)malloc((DizData[DizCount].DizLength + 1) * sizeof(wchar_t));

	if (!DizData[DizCount].DizText)
		return false;

	wcscpy(DizData[DizCount].DizText, DizText);
	DizData[DizCount].NameStart = 0;
	DizData[DizCount].NameLength = 0;

	if (*DizText == L'\"') {
		DizText++;
		DizData[DizCount].NameStart++;

		while (*DizText && *DizText != L'\"') {
			DizText++;
			DizData[DizCount].NameLength++;
		}
	} else {
		while (!IsSpaceOrEos(*DizText)) {
			DizText++;
			DizData[DizCount].NameLength++;
		}
	}

	auto &record = DizData[DizCount];
	record.Deleted = false;
	if (record.NameLength)
		Index.emplace(std::wstring_view(record.DizText + record.NameStart, record.NameLength), DizCount);
	Modified = true;
	DizCount++;
	return true;
}

const wchar_t *DizList::GetDizTextAddr(const wchar_t *Name, const int64_t FileSize)
{
	const wchar_t *DizText = nullptr;
	int TextPos;
	int DizPos = GetDizPosEx(Name, &TextPos);

	if (DizPos != -1) {
		DizText = DizData[DizPos].DizText + TextPos;

		while (*DizText && IsSpace(*DizText))
			DizText++;

		if (iswdigit(*DizText)) {
			wchar_t SizeText[30];
			const wchar_t *DizPtr = DizText;
			bool SkipSize = true;
			swprintf(SizeText, ARRAYSIZE(SizeText), L"%llu", FileSize);

			for (int I = 0; SizeText[I]; DizPtr++) {
				if (*DizPtr != L',' && *DizPtr != L'.') {
					if (SizeText[I++] != *DizPtr) {
						SkipSize = false;
						break;
					}
				}
			}

			if (SkipSize && IsSpace(*DizPtr)) {
				DizText = DizPtr;

				while (*DizText && IsSpace(*DizText))
					DizText++;
			}
		}
	}

	return DizText;
}

int DizList::GetDizPosEx(const wchar_t *Name, int *TextPos)
{
	int DizPos = GetDizPos(Name, TextPos);

	// если файл описаний был в OEM/ANSI то имена файлов могут не совпадать с юникодными
	if (DizPos == -1 && !IsUnicodeOrUtfCodePage(OrigCodePage) && OrigCodePage != CP_AUTODETECT) {
		int len = StrLength(Name);
		char *tmp = (char *)malloc(len + 1);

		if (!tmp)
			return -1;

		free(AnsiBuf);
		AnsiBuf = tmp;
		WINPORT(WideCharToMultiByte)(OrigCodePage, 0, Name, len, AnsiBuf, len, nullptr, nullptr);
		AnsiBuf[len] = 0;
		FARString strRecoded(AnsiBuf, OrigCodePage);

		if (strRecoded == Name)
			return -1;

		return GetDizPos(strRecoded, TextPos);
	}

	return DizPos;
}

int DizList::GetDizPos(const wchar_t *Name, int *TextPos)
{
	if (!DizData || !*Name)
		return -1;

	auto it = Index.find(Name);
	if (it == Index.end() && !wcschr(Name, L'.'))
		it = Index.find(std::wstring(Name) + L'.');
	if (it == Index.end()) return -1;
	const auto &record = DizData[it->second];
	if (TextPos) {
		*TextPos = record.NameStart + record.NameLength;
		if (record.NameStart && record.DizText[*TextPos] == L'"') ++*TextPos;
	}
	return it->second;
}

int DizList::RecordEnd(int pos) const
{
	while (++pos < DizCount) {
		const auto *text = DizData[pos].DizText;
		if (*text && !IsSpace(*text)) break;
	}
	return pos;
}

bool DizList::DeleteDiz(const wchar_t *Name)
{
	int DizPos = GetDizPosEx(Name, nullptr);

	if (DizPos == -1)
		return false;

	const auto &record = DizData[DizPos];
	// GetDizPosEx may have matched a different spelling via the original code page.
	const std::wstring_view key(record.DizText + record.NameStart, record.NameLength);
	auto range = Index.equal_range(key);
	if (range.first == range.second) return false;
	auto next = range.first;
	++next;
	Changes.push_back({std::wstring(key), -1, DizPos, next == range.second ? -1 : next->second,
			Index.count(key)});
	Index.erase(range.first);
	const int end = RecordEnd(DizPos);
	while (DizPos < end) DizData[DizPos++].Deleted = true;

	Modified = true;
	return true;
}

bool DizList::RenameSaved(const wchar_t *Name, const DizList &committed)
{
	// The destination merge already removed this key. Retire only its
	// pending edits, without issuing another deletion against a duplicate.
	if (PartialWrite) return false;
	// A pending deletion has already removed its row from the lookup index.
	const int pos = GetDizPosEx(Name, nullptr);
	std::wstring_view key(Name);
	if (pos >= 0) {
		const auto &row = DizData[pos];
		key = std::wstring_view(row.DizText + row.NameStart, row.NameLength);
	}
	NameLess less;
	// Follow replaced row numbers backwards. A lookup can change spelling
	// (for example "new." to "new") without changing the edited record.
	std::vector<bool> retired(Changes.size());
	std::map<int, bool> ancestors;
	if (pos >= 0) ancestors.emplace(pos, true);
	for (size_t i = Changes.size(); i-- > 0;) {
		const auto &change = Changes[i];
		if (!ancestors.count(change.record) && (less(change.name, key) || less(key, change.name)))
			continue;
		retired[i] = true;
		if (change.original >= 0) ancestors.emplace(change.original, true);
	}
	size_t kept = 0, applied = 0;
	for (size_t i = 0; i < Changes.size(); ++i) {
		if (retired[i]) continue;
		if (i < FailedChanges) ++applied;
		if (kept != i) Changes[kept] = std::move(Changes[i]);
		++kept;
	}
	Changes.resize(kept);
	FailedChanges = applied;
	// Panel items may still borrow the original strings. Leave their storage
	// intact and append refreshed rows without shifting unrelated edits.
	const auto previous = Index.equal_range(key);
	for (auto it = previous.first; it != previous.second; ++it) {
		const int end = RecordEnd(it->second);
		for (int i = it->second; i < end; ++i) DizData[i].Deleted = true;
	}
	Index.erase(previous.first, previous.second);
	const auto saved = committed.Index.equal_range(key);
	for (auto it = saved.first; it != saved.second; ++it) {
		const int end = committed.RecordEnd(it->second);
		for (int i = it->second; i < end; ++i)
			if (!AddRecord(committed.DizData[i].DizText)) return false;
	}
	Modified = !Changes.empty();
	return !Modified;
}

static bool DizWriteError(const wchar_t *path, const std::string &recovery = {})
{
	if (recovery.empty())
		Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::Error, Msg::CannotUpdateDiz, path, Msg::Ok);
	else
		Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::Error, Msg::CannotUpdateDiz, path,
				StrMB2Wide(recovery).c_str(), Msg::Ok);
	return false;
}

bool DizList::CanRepair() const
{
	struct stat current{};
	if (sdc_stat(strDizFileName.GetMB().c_str(), &current)) return false;
	return SameCopyVersion(current, PartialVersion);
}

bool DizList::SameRecord(int pos, const DizList &other, int otherPos) const
{
	// Match Read: trim each line and omit empty continuations. Keep leading
	// whitespace and the retained strings themselves intact.
	auto nextLine = [](const DizRecord *data, int &index, int end) {
		while (index < end) {
			const auto &row = data[index++];
			std::wstring_view line(row.DizText, row.DizLength);
			while (!line.empty() && (IsSpace(line.back()) || IsEol(line.back())))
				line.remove_suffix(1);
			if (!line.empty()) return line;
		}
		return std::wstring_view{};
	};
	const int end = RecordEnd(pos), otherEnd = other.RecordEnd(otherPos);
	while (pos < end || otherPos < otherEnd) {
		if (nextLine(DizData, pos, end) != nextLine(other.DizData, otherPos, otherEnd)) return false;
	}
	return true;
}

bool DizList::Flush(const wchar_t *Path, const wchar_t *DizName, bool keepMerged)
{
	if (!Modified) return true;
	// Plugin exports write a complete description list to a new temporary file.
	if (DizName || !Path || !*Path) return Write(Path, DizName);

	// Serialize the read/merge/write transaction with panel edits and other jobs.
	// No worker holds a filesystem lock while Far is displaying an error dialog.
	return InterThreadCall<bool>([&]() {
		// The background copy's sudo region belongs to the worker thread.
		SudoClientRegion region;
		DizList latest;
		if (PartialWrite) {
			// A partial overwrite may still parse as valid text. Rebuild from
			// the complete merge, but do not overwrite a later external edit.
			if (!CanRepair()) {
				errno = ESTALE;
				return DizWriteError(Path);
			}
			latest.strDizFileName = strDizFileName;
			latest.PartialVersion = PartialVersion;
			latest.OrigCodePage = OrigCodePage;
			// Even a zero-record image needs to repair a partially written BOM.
			latest.Modified = true;
			for (const auto &line : FailedWrite)
				if (!latest.AddRecord(line.c_str())) return DizWriteError(Path);
		} else if (!latest.Read(Path, nullptr, true)) {
			return DizWriteError(Path);
		}
		// Once a full rewrite reaches the named file, sync or close can still
		// fail. Never replay that prefix: rereading normalizes trailing spaces
		// and a repeated delete would remove the next duplicate.
		const size_t first = FailedChanges;
		if (first && latest.DizCount) latest.Modified = true;
		// Replay edits in order. A surviving duplicate is not an update to a deleted record.
		for (size_t index = first; index < Changes.size(); ++index) {
			const auto &change = Changes[index];
			// A second panel may already have removed the selected duplicate.
			// Compare its text and continuation lines before replaying a deletion.
			if (change.original >= 0) {
				auto it = latest.Index.find(change.name);
				if (it != latest.Index.end()) {
					const auto count = latest.Index.count(change.name);
					if (count == change.count && SameRecord(change.original, latest, it->second)) {
						latest.DeleteDiz(change.name.c_str());
					} else if (count + 1 != change.count || change.next < 0
							|| !SameRecord(change.next, latest, it->second)) {
						errno = ESTALE;
						return DizWriteError(Path);
					}
				}
			} else {
				latest.DeleteDiz(change.name.c_str());
			}
			if (change.record < 0)
				continue;
			for (int i = change.record; i < DizCount; ++i) {
				const auto *text = DizData[i].DizText;
				if (i != change.record && *text && !IsSpace(*text))
					break;
				if (!latest.AddRecord(text)) return DizWriteError(Path);
			}
		}
		if (PartialWrite && !CanRepair()) {
			errno = ESTALE;
			return DizWriteError(Path);
		}
		if (!latest.Write(Path, nullptr, PartialWrite)) {
			if (latest.PartialWrite) {
				PartialWrite = true;
				PartialVersion = latest.PartialVersion;
				strDizFileName = latest.strDizFileName;
				OrigCodePage = latest.OrigCodePage;
				FailedChanges = Changes.size();
				FailedWrite.clear();
				for (int i = 0; i < latest.DizCount; ++i)
					if (!latest.DizData[i].Deleted) FailedWrite.emplace_back(latest.DizData[i].DizText);
			} else if (latest.RewriteVisible) {
				FailedChanges = Changes.size();
			}
			return false;
		}
		if (PartialWrite) DizFinishRepair(PartialVersion);
		PartialWrite = false;
		FailedWrite.clear();
		FailedChanges = 0;
		latest.GetDizName(strDizFileName);
		// Only the copy operation's private destination list opts in. A panel
		// must keep its borrowed strings alive until its next refresh.
		if (keepMerged) {
			std::swap(DizData, latest.DizData);
			std::swap(DizCount, latest.DizCount);
			Index.swap(latest.Index);
			OrigCodePage = latest.OrigCodePage;
		}
		Modified = false;
		Changes.clear();
		return true;
	});
}

bool DizList::Write(const wchar_t *Path, const wchar_t *DizName, bool repair)
{
	if (!Modified)
		return true;

	if (DizName) {
		strDizFileName = DizName;
	} else if (strDizFileName.IsEmpty()) {
		if (!DizData || !Path)
			return DizWriteError(Path ? Path : L"");

		strDizFileName = Path;
		AddEndSlash(strDizFileName);
		FARString strArgName;
		GetCommaWord(Opt.Diz.strListNames, strArgName);
		strDizFileName+= strArgName;
	}

	DWORD FileAttr = apiGetFileAttributes(strDizFileName);
	if (FileAttr == INVALID_FILE_ATTRIBUTES && errno != ENOENT)
		return DizWriteError(strDizFileName);

	if (FileAttr != INVALID_FILE_ATTRIBUTES) {
		if (FileAttr & FILE_ATTRIBUTE_READONLY) {
			if (Opt.Diz.ROUpdate) {
				// Do not change the approved inode's ctime before a repair.
				if (repair || apiSetFileAttributes(strDizFileName, FileAttr)) {
					FileAttr^= FILE_ATTRIBUTE_READONLY;
				}
			}
		}

		if (FileAttr & FILE_ATTRIBUTE_READONLY) {
			Message(MSG_WARNING, 1, Msg::Error, Msg::CannotUpdateDiz, Msg::CannotUpdateRODiz, Msg::Ok);
			return false;
		}
	}

	SaveDestination destination;
	bool AnyError = false;

	bool EmptyDiz = true;
	if (DizCount || repair) {
		File DizFile;
		if (!DizFile.AdoptLocalDescriptor(destination.Open(strDizFileName.GetMB(),
				FileAttr == INVALID_FILE_ATTRIBUTES, repair ? &PartialVersion : nullptr)))
			return DizWriteError(strDizFileName);
		UINT CodePage = Opt.Diz.SaveInUTF ? CP_UTF8 : (Opt.Diz.AnsiByDefault ? CP_ACP : CP_OEMCP);

		CachedWrite Cache(DizFile);

		if (CodePage == CP_UTF8) {
			DWORD dwSignature = SIGN_UTF8;
			if (!Cache.Write(&dwSignature, 3)) {
				AnyError = true;
			}
		}

		for (int I = 0; I < DizCount && !AnyError; I++) {
			const auto &entry = DizData[I];
			if (entry.Deleted) continue;
			const auto size = WINPORT(WideCharToMultiByte)(CodePage, 0, entry.DizText,
					entry.DizLength + 1, nullptr, 0, nullptr, nullptr);
			std::unique_ptr<char[]> text(size > 0 ? new (std::nothrow) char[size] : nullptr);
			if (!text || WINPORT(WideCharToMultiByte)(CodePage, 0, entry.DizText,
					entry.DizLength + 1, text.get(), size, nullptr, nullptr) != size) {
				AnyError = true;
				break;
			}
			if (size > 1) {
				AnyError = !Cache.Write(text.get(), size - 1) || !Cache.Write("\r\n", 2);
				EmptyDiz = false;
			}
		}

		if (!AnyError && !Cache.Flush()) AnyError = true;
		if (!DizFile.Close()) AnyError = true;
	}

	if (AnyError || ((repair || !EmptyDiz || destination.InPlace()) && !destination.Publish())) {
		PartialWrite = destination.Partial();
		RewriteVisible = destination.RewriteVisible();
		PartialVersion = destination.PartialVersion();
		// Record this before displaying a dialog that can dispatch other jobs.
		if (PartialWrite) DizRecordFailure(PartialVersion);
		return DizWriteError(strDizFileName, destination.RecoveryPath());
	}
	if (!EmptyDiz) {
		if (FileAttr == INVALID_FILE_ATTRIBUTES) {
			FileAttr = FILE_ATTRIBUTE_ARCHIVE | (Opt.Diz.SetHidden ? FILE_ATTRIBUTE_HIDDEN : 0);
		}
		apiSetFileAttributes(strDizFileName, FileAttr);
	} else if (!repair && !destination.InPlace() && FileAttr != INVALID_FILE_ATTRIBUTES
			&& !apiDeleteFile(strDizFileName)) {
		return DizWriteError(strDizFileName);
	}

	Modified = false;
	Changes.clear();
	return true;
}

bool DizList::AddDizText(const wchar_t *Name, const wchar_t *DizText)
{
	const bool replaced = DeleteDiz(Name);
	FARString strQuotedName = Name;
	QuoteSpaceOnly(strQuotedName);
	FormatString FString;
	FString << fmt::LeftAlign() << fmt::Expand(Opt.Diz.StartPos > 1 ? Opt.Diz.StartPos - 2 : 0)
			<< strQuotedName << L" " << DizText;
	if (!AddRecord(FString)) return false;
	if (replaced)
		Changes.back().record = DizCount - 1;
	else
		Changes.push_back({Name, DizCount - 1});
	return true;
}

bool DizList::CopyDiz(const wchar_t *Name, const wchar_t *DestName, DizList *DestDiz)
{
	int TextPos;
	int DizPos = GetDizPosEx(Name, &TextPos);

	if (DizPos == -1)
		return false;

	while (IsSpace(DizData[DizPos].DizText[TextPos]))
		TextPos++;

	if (!DestDiz->AddDizText(DestName, &DizData[DizPos].DizText[TextPos])) return false;

	while (++DizPos < DizCount) {
		if (*DizData[DizPos].DizText && !IsSpace(DizData[DizPos].DizText[0]))
			break;

		if (!DestDiz->AddRecord(DizData[DizPos].DizText)) return false;
	}

	return true;
}

void DizList::GetDizName(FARString &strDizName)
{
	strDizName = strDizFileName;
}
