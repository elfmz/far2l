#pragma once
#include <unordered_set>

/*
copy.hpp

class ShellCopy - Копирование файлов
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

#include "CopyBufferSizer.hpp"
#include "dizlist.hpp"
#include "udlist.hpp"
#include "flink.hpp"
class Panel;
class CopyProgress;
class FileFilter;

#include <WinCompat.h>
#include "FARString.hpp"
#include <cstdint>
#include <ctime>
#include <functional>
#include <memory>
#include <optional>
#include <sys/stat.h>
#include <vector>

enum COPY_CODES
{
	COPY_CANCEL,
	COPY_NEXT,
	COPY_NOFILTER,		// не считать размеры, т.к. файл не прошел по фильтру
	COPY_FAILURE,
	COPY_FAILUREREAD,
	COPY_SUCCESS,
	COPY_SUCCESS_MOVE,
	COPY_RETRY,
	COPY_SOURCE_RETAINED,  // Append/resume succeeded, but source removal was skipped.
};

enum COPY_SYMLINK
{
	COPY_SYMLINK_ASIS   = 0,
	COPY_SYMLINK_SMART  = 1,	// Copy symbolics links content instead of making new links
	COPY_SYMLINK_ASFILE = 2		// Copy remote (to this copy operation) symbolics links content,
	//                                                 make relative links for local ones
};

struct COPY_FLAGS
{
	inline COPY_FLAGS() { memset(this, 0, sizeof(*this)); }

	bool CURRENTONLY    : 1;		// Только текущий?
	bool ONLYNEWERFILES : 1;		// Copy only newer files
	bool OVERWRITENEXT  : 1;		// Overwrite all
	bool LINK           : 1;		// создание линков
	bool MOVE           : 1;		// перенос/переименование
	bool DIZREAD        : 1;		//
	bool COPYACCESSMODE : 1;		// [x] Copy files access mode
	bool WRITETHROUGH   : 1;		// disable write cache
	bool COPYXATTR      : 1;		// copy extended attributes
	bool SPARSEFILES    : 1;		// allow producing sparse files
	bool USECOW         : 1;		// enable COW functionality if FS supports it
	bool COPYLASTTIME   : 1;		// При копировании в несколько каталогов устанавливается для последнего.
	bool UPDATEPPANEL   : 1;		// необходимо обновить пассивную панель
	COPY_SYMLINK SYMLINK : 2;
	DWORD ErrorMessageFlags;		//  MSG_WARNING | MSG_ERRORTYPE [| MSG_DISPLAYNOTIFY if Opt.NotifOpt.OnFileOperation ]
};

struct ShellCopyProgressState
{
	long OldCalcTime{0};
	int TotalFiles{0};
	int TotalFilesToProcess{0};
	clock_t CopyStartTime{0};
	int OrigScrX{0};
	int OrigScrY{0};
	uint64_t TotalCopySize{0};
	uint64_t TotalCopiedSize{0};
	uint64_t CurCopiedSize{0};
	uint64_t TotalSkippedSize{0};
	uint64_t CurResumeOffset{0};
	uint64_t TotalResumeOffset{0};
	size_t CountTarget{0};
	bool ShowTotalCopySize{false};
	FARString strTotalCopySizeText;
	clock_t ProgressUpdateTime{0};
	CopyProgress *Progress{nullptr};
};

class ShellCopyFileExtendedAttributes
{
	FileExtendedAttributes _xattr;
	FemaleBool _query;

public:
	ShellCopyFileExtendedAttributes(File &f);
	bool NoAttributesToCopy() const { return _query == FB_YES && _xattr.empty(); }
	void PreserveAccessAcl() { _xattr.erase("system.posix_acl_access"); }
	void ApplyToCopied(File &f);
};

struct ShellCopyBuffer
{
	ShellCopyBuffer();
	~ShellCopyBuffer();

	const DWORD Capacity;

	DWORD Size;

private:
	std::unique_ptr<char[]> Buffer;

public:
	char *Ptr = nullptr;
	bool EnsureAllocated();
};

struct VerifiedMove
{
	FARString Destination;
	struct stat SourceEntry, Source, Target;
	bool RefreshPublishedTarget();
};

class CopyDestination;

class ShellFileTransfer
{
	const wchar_t *_SrcName;
	const FARString &_strDestName;
	ShellCopyBuffer &_CopyBuffer;
	COPY_FLAGS &_Flags;
	ShellCopyProgressState &_ProgressState;
	const FAR_FIND_DATA_EX &_SrcData;

	clock_t _Stopwatch = 0;
	int64_t _AppendPos = -1;
	uint64_t _ResumeOffset = 0;
	DWORD _DstFlags    = 0;
	DWORD _ModeToCreateWith = 0;
	struct stat _MoveSourceEntry{};
	std::optional<struct stat> _MoveSourceAtOpen;
	std::optional<struct stat> _MoveResumeSource;
	mode_t _ResumeTargetMode = 0;
	std::optional<VerifiedMove> _EmptyMoveResume;
	class ResumeDestinationMode;
	std::unique_ptr<ResumeDestinationMode> _ResumePermissions;

	File _SrcFile, _DestFile, _ResumeTargetReader;
	bool _LastWriteWasHole = false;
	bool _SourceAtEnd = false;
	bool _WroteDestination = false;
	bool _TrySparseSeek = true;
	uint64_t _SparseProbeAfter = 0;
	bool _Done             = false;
	bool _UseCOW;
	bool _DiscardOnFailure;
	CopyBufferSizer _BufferSizer;
	std::unique_ptr<ShellCopyFileExtendedAttributes> _XAttrCopyPtr;

	void Undo();
	struct stat VerifyMoveResume(off_t length, const FAR_FIND_DATA_EX *approved = nullptr);
	void RetryCancel(const wchar_t *Text, const wchar_t *Object);
	DWORD PieceWrite(const void *Data, DWORD Size);
	DWORD PieceWriteHole(DWORD Size);
	DWORD SkipSourceHole();
	DWORD PieceCopy();

public:
	ShellFileTransfer(const wchar_t *SrcName, const FAR_FIND_DATA_EX &SrcData, const FARString &strDestName,
			CopyDestination &output, bool Append, bool Resume,
			ShellCopyBuffer &CopyBuffer, COPY_FLAGS &Flags, ShellCopyProgressState &ProgressState,
			const std::function<int()> &TakeSource, const FAR_FIND_DATA_EX *resumeTarget);
	~ShellFileTransfer();

	std::optional<VerifiedMove> Do(bool copyResumeAccessMode);
};

class ShellCopy
{
	COPY_FLAGS Flags;
	std::optional<VerifiedMove> MoveBeforeDelete;
	ShellCopyProgressState ProgressState;
	Panel *SrcPanel, *DestPanel;
	int SrcPanelMode, DestPanelMode;
	DizList DestDiz;
	DizList SourceDiz;
	std::vector<FARString> PendingDizDeletes;
	std::vector<FARString> PendingDizRenames;
	FARString strDestDizPath;
	bool SharedDizDirectory = false;
	FARString strCopiedName;
	FARString strRenamedName;
	FARString strRenamedFilesPath;
	int OvrMode;
	int ReadOnlyOvrMode;
	int ReadOnlyDelMode;
	int SkipMode;	// ...для пропуска при копировании залоченных файлов.
	int SkipDeleteMode;
	int SelectedFolderNameLength;
	UserDefinedList DestList;
	// тип создаваемого репарспоинта.
	// при AltF6 будет то, что выбрал юзер в диалоге,
	// в остальных случаях - RP_EXACTCOPY - как у источника
	ReparsePointTypes RPT;
	ShellCopyBuffer CopyBuffer;
	FileFilter *Filter{nullptr};
	bool UseFilter{false};
	bool CaseInsensitiveFS{false};
	bool Background{false};
	bool FrameLocked{false};
	bool UpdateDiz{false};
	bool CopyTotalsCalculated{false};
	FARString SourceDir;
	std::vector<FARString> OperationItems;
	std::unordered_set<std::wstring> CompletedSelection;
	bool TrackSelection = false;
	void CompleteSelection(const FARString &name);
	void ApplyCompletedSelection();
	std::vector<FARString> OperationDestinations;
	struct TreeUpdate
	{
		enum Type { Add, Delete, Rename } type;
		FARString source;
		FARString destination;
	};
	std::vector<TreeUpdate> TreeUpdates;

	std::vector<FARString> SelectedPanelItems;
	struct CopiedDirectory
	{
		std::string Path;
		FILETIME ftUnixAccessTime;
		FILETIME ftUnixModificationTime;
		DWORD dwUnixMode;
	};

	std::vector<CopiedDirectory> DirectoriesAttributes;
	void EnqueueDirectoryAttributes(const FAR_FIND_DATA_EX &SrcData, FARString &strDest);
	void SetEnqueuedDirectoriesAttributes();

	bool IsSymlinkTargetAlsoCopied(const wchar_t *SymLink);

	std::optional<COPY_CODES> TryRenameDirectory(const wchar_t *destination);
	COPY_CODES CopyFileTree(const wchar_t *Dest);
	COPY_CODES ShellCopyOneFile(const wchar_t *Src, const FAR_FIND_DATA_EX &SrcData, FARString &strDest,
			int KeepPathPos, int Rename, const std::function<int()> &TakeSource = {});
	bool CopyAsSymlink(const wchar_t *source, const wchar_t *destination, DWORD attributes);
	COPY_CODES ShellCopyOneFileNoRetry(const wchar_t *Src, const FAR_FIND_DATA_EX &SrcData,
			FARString &strDest, int KeepPathPos, int Rename, const std::function<int()> &TakeSource);

	int ShellCopyFile(const wchar_t *SrcName, const FAR_FIND_DATA_EX &SrcData, FARString &strDestName,
			int Append, int Resume, const std::function<int()> &TakeSource, const struct stat *hardLinkTarget,
			const FAR_FIND_DATA_EX *resumeTarget = nullptr, bool copyResumeAccessMode = false);

	int DeleteAfterMove(const wchar_t *Name, DWORD Attr);
	void SetDestDizPath(const wchar_t *DestPath);
	int AskOverwrite(const FAR_FIND_DATA_EX &SrcData, const wchar_t *SrcName, const wchar_t *DestName,
			DWORD DestAttr, bool SameName, bool Rename, bool AskAppend, bool &Append, 
			bool askResume, bool& Resume,
			FARString &strNewName,
			int &RetCode);
	bool CalcTotalSize();

	bool CmpFullNames(const wchar_t *Src, const wchar_t *Dest) const;
	bool CmpNames(const wchar_t *Src, const wchar_t *Dest) const;
	void PerformCopy(int Move, bool AddSlash, int SelCount, bool FolderPresent,
			DWORD FileAttr, FARString strSelName, bool ShowCopyTime);
	void AddTreeName(const wchar_t *name);
	void DeleteTreeName(const wchar_t *name);
	void RenameTreeName(const wchar_t *source, const wchar_t *destination);
	void ApplyTreeUpdates();
	void CreatePath(FARString &path);
	bool CopyDiz(const wchar_t *source, const wchar_t *destination);
	const FARString &DizDestination(const FARString &source) const;
	bool SameDizDirectory() const;
	void FinishDizMove(const FARString &source, const FARString &destination);
	void FlushDiz();
	void UnlockFrame();
	void Start(const std::shared_ptr<ShellCopy> &self, Panel *SrcPanel, int Move, int Link,
			int CurrentOnly, int Ask, int &ToPlugin, const wchar_t *PluginDestPath, bool ToSubdir);
	ShellCopy();
	friend LONG_PTR WINAPI CopyDlgProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2);

	COPY_CODES CreateSymLink(const char *ExistingName, const wchar_t *NewName, const FAR_FIND_DATA_EX &SrcData);
	COPY_CODES CopySymLink(const wchar_t *ExistingName, const wchar_t *NewName, const FAR_FIND_DATA_EX &SrcData);

public:
	static void Execute(Panel *SrcPanel, int Move, int Link, int CurrentOnly, int Ask, int &ToPlugin,
			const wchar_t *PluginDestPath, bool ToSubdir = false);
	~ShellCopy();
};

bool HasBackgroundFileOperation();
using BackgroundFileOperationId = uint64_t;
struct BackgroundFileOperationInfo
{
	BackgroundFileOperationId id;
	FARString text;
};
void GetBackgroundFileOperations(std::vector<BackgroundFileOperationInfo> &operations);
bool GetBackgroundFileOperationProgress(BackgroundFileOperationId id, FARString &text);
void ShowBackgroundFileOperation(BackgroundFileOperationId id);
void AbortAndWaitForBackgroundFileOperations();

LONG_PTR WINAPI CopyDlgProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2);
