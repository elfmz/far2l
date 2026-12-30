/*
mkdir.cpp

Создание каталога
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

#include "mkdir.hpp"
#include "lang.hpp"
#include "filepanels.hpp"
#include "panel.hpp"
#include "treelist.hpp"
#include "ctrlobj.hpp"
#include "udlist.hpp"
#include "message.hpp"
#include "config.hpp"
#include "dialog.hpp"
#include "pathmix.hpp"
#include "strmix.hpp"
#include "dirmix.hpp"
#include "DlgGuid.hpp"

enum
{
	MKDIR_BORDER,
	MKDIR_TEXT,
	MKDIR_EDIT,
	MKDIR_SEPARATOR0,
	MKDIR_CHECKBOX,
	MKDIR_SEPARATOR2,
	MKDIR_OK,
	MKDIR_CANCEL,
};

LONG_PTR WINAPI MkDirDlgProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2)
{
	switch (Msg) {
		case DN_CLOSE: {
			if (Param1 == MKDIR_OK) {
				FARString strDirName =
						reinterpret_cast<LPCWSTR>(SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, MKDIR_EDIT, 0));
				Opt.MultiMakeDir = (SendDlgMessage(hDlg, DM_GETCHECK, MKDIR_CHECKBOX, 0) == BSTATE_CHECKED);

				// Сохраняем пробелы в одиночном элементе списка.
				if (Opt.MultiMakeDir && !strDirName.ContainsAnyOf(";,\"")) {
					QuoteSpaceOnly(strDirName);
				}

				UserDefinedList *pDirList =
						reinterpret_cast<UserDefinedList *>(SendDlgMessage(hDlg, DM_GETDLGDATA, 0, 0));

				if (strDirName.IsEmpty() || (Opt.MultiMakeDir && !pDirList->Set(strDirName))) {
					Message(MSG_WARNING, 1, Msg::Warning, Msg::IncorrectDirList, Msg::Ok);
					return FALSE;
				}
			}
		} break;
	}

	return DefDlgProc(hDlg, Msg, Param1, Param2);
}

static bool CreateMissingParents(FARString &name)
{
	wchar_t *path = name.GetBuffer();
	if (HasPathPrefix(path))
		path+= 4;

	bool created = false;
	for (wchar_t *part = path; *part; ++part) {
		if (!IsSlash(*part))
			continue;

		const wchar_t next = part[1];
		part[1] = 0;
		if (apiGetFileAttributes(path) == INVALID_FILE_ATTRIBUTES && apiCreateDirectory(path, nullptr)) {
			TreeList::AddTreeName(path);
			created = true;
		}
		part[1] = next;
	}
	name.ReleaseBuffer();
	return created;
}

void ShellMakeDir(Panel *SrcPanel)
{
	FARString strDirName;
	FARString strOriginalDirName;
	UserDefinedList DirList(0, 0, ULF_UNIQUE);
	DialogDataEx MkDirDlgData[] = {
		{DI_DOUBLEBOX, 3, 1, 72, 8, {}, 0, Msg::MakeFolderTitle},
		{DI_TEXT,      5, 2, 0,  2, {}, 0, Msg::CreateFolder },
		{DI_EDIT,      5, 3, 70, 3, {(DWORD_PTR)L"NewFolder"}, DIF_FOCUS | DIF_EDITEXPAND | DIF_HISTORY | DIF_USELASTHISTORY | DIF_EDITPATH, L""},
		{DI_TEXT,      0, 4, 0,  4, {}, DIF_SEPARATOR, L""},
		{DI_CHECKBOX,  5, 5, 0,  5, {(DWORD_PTR)Opt.MultiMakeDir}, 0, Msg::MultiMakeDir},
		{DI_TEXT,      0, 6, 0,  6, {}, DIF_SEPARATOR, L""},
		{DI_BUTTON,    0, 7, 0,  7, {}, DIF_DEFAULT | DIF_CENTERGROUP, Msg::Ok},
		{DI_BUTTON,    0, 7, 0,  7, {}, DIF_CENTERGROUP, Msg::Cancel}
	};
	MakeDialogItemsEx(MkDirDlgData, MkDirDlg);
	Dialog Dlg(MkDirDlg, ARRAYSIZE(MkDirDlg), MkDirDlgProc, reinterpret_cast<LONG_PTR>(&DirList));
	Dlg.SetPosition(-1, -1, 76, 10);
	Dlg.SetHelp(L"MakeFolder");
	Dlg.SetId(MakeFolderId);
	Dlg.Process();

	if (Dlg.GetExitCode() == MKDIR_OK) {
		const size_t DirCount = Opt.MultiMakeDir ? DirList.GetTotal() : 1;

		for (size_t DI = 0; DI != DirCount; ++DI) {
			const wchar_t *OneDir = Opt.MultiMakeDir ? DirList.Get(DI) : MkDirDlg[MKDIR_EDIT].strData.CPtr();
			const bool isLast = DI + 1 == DirCount;
			strDirName = OneDir;
			strOriginalDirName = strDirName;

			// Unquote(DirName);
			DeleteEndSlash(strDirName, true);
			BOOL created = apiCreateDirectory(strDirName, nullptr);
			bool parentCreated = false;
			if (!created) {
				const DWORD error = WINPORT(GetLastError)();
				if (error != ERROR_ALREADY_EXISTS) {
					parentCreated = CreateMissingParents(strDirName);
					if (parentCreated || error == ERROR_FILE_NOT_FOUND)
						created = apiCreateDirectory(strDirName, nullptr);
					else
						WINPORT(SetLastError)(error);
				}
			}

			bool bSkip = false;
			while (!created) {
				int LastError = WINPORT(GetLastError)();

				if (LastError == ERROR_ALREADY_EXISTS) {
					Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::Error, Msg::CannotCreateFolder,
							strOriginalDirName, Msg::Ok);
					bSkip = !isLast;
					break; // Jump to directory always if it existed before creation attempt
				} else if (LastError == ERROR_INVALID_NAME || LastError == ERROR_DIRECTORY) {

					if (isLast) {
						Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::Error, Msg::CannotCreateFolder,
								strOriginalDirName, Msg::Ok);
						bSkip = false;
					}
					else
						bSkip = (0==Message(MSG_WARNING | MSG_ERRORTYPE, 2, Msg::Error, Msg::CannotCreateFolder,
											strOriginalDirName, Msg::Skip, Msg::Cancel));

					if (parentCreated || bSkip)
						break;
					else
						return;
				} else {
					int ret;

					if (isLast) {
						ret = Message(MSG_WARNING | MSG_ERRORTYPE, 2, Msg::Error, Msg::CannotCreateFolder,
								strOriginalDirName, Msg::Retry, Msg::Cancel);
					} else {
						ret = Message(MSG_WARNING | MSG_ERRORTYPE, 3, Msg::Error, Msg::CannotCreateFolder,
								strOriginalDirName, Msg::Retry, Msg::Skip, Msg::Cancel);
						bSkip = ret == 1;
					}

					if (ret) {
						if (parentCreated || bSkip)
							break;
						else
							return;
					}
				}
				created = apiCreateDirectory(strDirName, nullptr);
			}

			if (created)
				TreeList::AddTreeName(strDirName);
			else if (!bSkip)
				break;
		}

		SrcPanel->Update(UPDATE_KEEP_SELECTION);

		if (!strDirName.IsEmpty()) {
			size_t pos;

			if (FindSlash(pos, strDirName))
				strDirName.Truncate(pos);

			if (!SrcPanel->GoToFile(strDirName) && strDirName.At(strDirName.GetLength() - 1) == L'.') {
				strDirName.Truncate(strDirName.GetLength() - 1);
				SrcPanel->GoToFile(strDirName);
			}
		}

		SrcPanel->Redraw();
		Panel *AnotherPanel = CtrlObject->Cp()->GetAnotherPanel(SrcPanel);
		int AnotherType = AnotherPanel->GetType();

		if (AnotherPanel->NeedUpdatePanel(SrcPanel) || AnotherType == QVIEW_PANEL) {
			AnotherPanel->Update(UPDATE_KEEP_SELECTION | UPDATE_SECONDARY);
			AnotherPanel->Redraw();
		}
	}
}
