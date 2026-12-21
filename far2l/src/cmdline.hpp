#pragma once

/*
cmdline.hpp

Командная строка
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

#include "scrobj.hpp"
#include "edit.hpp"
#include <WinCompat.h>
#include "FARString.hpp"
#include <vector>

enum
{
	FCMDOBJ_LOCKUPDATEPANEL = 0x00010000,
};

struct PushPopRecord
{
	FARString strName;

	const PushPopRecord &operator=(const PushPopRecord &rhs)
	{
		strName = rhs.strName;
		return *this;
	}
};

class CommandLine : public ScreenObject
{
private:
	struct HereDocDelimiter
	{
		FARString text;
		bool strip_tabs;
	};

	EditControl CmdStr;
	ConsoleForkScope BackgroundConsole;
	FARString strCurDir;
	FARString strLastCmdStr;
	FARString strLastCompletionCmdStr;
	int LastCmdPartLength;
	int PushDirStackSize;
	std::vector<FARString> m_multilineLines;
	std::vector<HereDocDelimiter> m_hereDocDelimiters;
	int m_multilineExtraLines;
	int m_multilineActiveLine;

	// yank-last-arg (Alt+.) cycling state:
	// YankLastArgDepth == -1 means not cycling, otherwise it is the depth in
	// commands history of the currently inserted argument, and
	// YankLastArgPos/YankLastArgLen describe its region in the command line.
	int YankLastArgDepth = -1;
	int YankLastArgPos = 0;
	int YankLastArgLen = 0;

private:
	virtual void DisplayObject();
	int CmdExecute(const wchar_t *CmdLine, bool SeparateWindow, bool DirectRun, bool WaitForIdle = false,
			bool Silent = false, bool RunAs = false);
	void GetPrompt(FARString &strDestStr);
	BOOL IntChDir(const wchar_t *CmdLine, int ClosePlugin, bool Silent = false);
	bool ProcessOSCommands(const wchar_t *CmdLine, bool SeparateWindow, bool &PrintCommand);
	void ProcessTabCompletion();
	void DrawComboBoxMark(wchar_t MarkChar, int y);
	void ChangeDirFromHistory(bool PluginPath, int SelectType, FARString strDir, FARString strFile=L"");
	void CheckForKeyPressAfterCmd(int r);

	void ProcessKey_ClearTerminalHistory();
	void ProcessKey_YankLastArg(bool Reverse = false);
	void ProcessKey_ShowFolderTree();
	void ProcessKey_ShowFolderHistory();
	void ProcessKey_ShowCommandsHistory();
	int ProcessKey_Enter(FarKey Key);
	int ExecuteCommand(const FARString &strStr, FarKey Key);
	int ProcessKeyIfVisible(FarKey Key);
	bool IsContinuationLine(const FARString &line) const;
	bool AddHereDocDelimiters(const FARString &line);
	bool IsHereDocTerminator(const FARString &line) const;
	FARString BuildMultilineCommand(const FARString &line) const;
	void ContinueMultilineInput(const FARString &line);
	bool MoveMultilineLine(int delta);
	void SetActiveMultilineLine(int line, int cursor_pos);
	void SyncActiveMultilineLine();
	void UpdateMultilineLayout();
	void ApplyMultilineText(const FARString &text, BOOL Redraw);
	void ClearMultilineState();
	void SetMultilineExtraLines(int extra_lines);
	int GetMaxVisibleMultilineLines() const;
	int GetMultilineLineOffset(int line) const;
	int GetMultilineViewTop(int &visible_lines) const;
	void GetMultilinePrompt(int line, FARString &prompt);
	void AddHistory(const wchar_t *Str);

public:
	CommandLine();
	virtual ~CommandLine();
	void SetVisible(bool Visible);

public:
	virtual int ProcessKey(FarKey Key);
	virtual int ProcessMouse(MOUSE_EVENT_RECORD *MouseEvent);
	virtual int64_t VMProcess(MacroOpcode OpCode, void *vParam = nullptr, int64_t iParam = 0);
	virtual void ResizeConsole();

	virtual void Show();

	std::string GetConsoleLog(HANDLE con_hnd, bool colored);
	int GetCurDir(FARString &strCurDir);
	BOOL SetCurDir(const wchar_t *CurDir);

	void GetString(FARString &strStr);
	bool IsNotEmpty() const;
	bool IsMultiline() const { return !m_multilineLines.empty(); }
	void SetString(const wchar_t *Str, BOOL Redraw = TRUE);
	void InsertString(const wchar_t *Str);

	void ExecString(const wchar_t *Str, bool SeparateWindow = false, bool DirectRun = false,
			bool WaitForIdle = false, bool Silent = false, bool RunAs = false);

	bool ProcessFarCommands(const wchar_t *CmdLine);

	void SwitchToBackgroundTerminal(size_t vt_index);

	void ShowViewEditHistory();

	void SetCurPos(int Pos, int LeftPos = 0);
	int GetCurPos();
	int GetLeftPos() { return CmdStr.GetLeftPos(); };
	int GetExtraLines() const;

	void SetPersistentBlocks(int Mode);
	void SetDelRemovesBlocks(int Mode);
	void SetAutoComplete(int Mode);
	void SetWaitKeypress(int Mode);

	void GetSelString(FARString &strStr) { CmdStr.GetSelString(strStr); };
	void GetSelection(int &Start, int &End);
	void Select(int Start, int End);

	void SaveBackground();
	void ShowBackground(bool showanyway = false);
	void LockUpdatePanel(int Mode) { Flags.Change(FCMDOBJ_LOCKUPDATEPANEL, Mode); };

	void EnableAC() { return CmdStr.EnableAC(); }
	void DisableAC() { return CmdStr.DisableAC(); }
	void RevertAC() { return CmdStr.RevertAC(); }

	void RedrawWithoutComboBoxMark();

	HANDLE GetBackgroundConsole();
};

struct CmdLineVisibleScope
{
	CmdLineVisibleScope();
	~CmdLineVisibleScope();
};
