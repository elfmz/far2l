/*
usermenu.cpp

User menu и есть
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

#include "lang.hpp"
#include "keys.hpp"
#include "filepanels.hpp"
#include "panel.hpp"
#include "cmdline.hpp"
#include "vmenu.hpp"
#include "dialog.hpp"
#include "fileedit.hpp"
#include "ctrlobj.hpp"
#include "manager.hpp"
#include "constitle.hpp"
#include "message.hpp"
#include "usermenu.hpp"
#include "filetype.hpp"
#include "fnparce.hpp"
#include "execute.hpp"
#include "pathmix.hpp"
#include "strmix.hpp"
#include "panelmix.hpp"
#include "filestr.hpp"
#include "mix.hpp"
#include "savescr.hpp"
#include "syslog.hpp"
#include "interf.hpp"
#include "cache.hpp"
#include <vector>

/*
	Идея в следующем.
	1. Строки в реестре хранятся как и раньше, т.к. CommandXXX
	2. Для DI_MEMOEDIT мы из только преобразовываем в один массив
*/

static std::unique_ptr<ConfigReader> s_cfg_reader;

// Коды выхода из меню (Exit codes)
enum
{
	EC_CLOSE_LEVEL      = -1,		// Выйти из меню на один уровень вверх
	EC_CLOSE_MENU       = -2,		// Выйти из меню по SHIFT+F10
	EC_PARENT_MENU      = -3,		// Показать меню родительского каталога
	EC_MAIN_MENU        = -4,		// Показать главное меню
	EC_COMMAND_SELECTED = -5,		// Выбрана команда - закрыть меню и обновить папку
};

static int PrepareHotKey(FARString &strHotKey)
{
	int FuncNum = 0;

	if (strHotKey.GetLength() > 1) {
		// если хоткей больше 1 символа, считаем это случаем "F?", причем при кривизне всегда будет "F1"
		FuncNum = _wtoi(strHotKey.CPtr() + 1);

		if (FuncNum < 1 || FuncNum > 24) {
			FuncNum = 1;
			strHotKey = L"F1";
		}
	} else {
		// при наличии "&" продублируем
		if (strHotKey.At(0) == L'&')
			strHotKey+= L"&";
	}

	return FuncNum;
}

static void
MenuRegToFile(const wchar_t *MenuKey, File &MenuFile, CachedWrite &CW, bool SingleItemMenu = false)
{
	for (int i = 0;; i++) {
		const std::string &strItemKey = StrPrintf("%ls/Item%d", MenuKey, i);
		s_cfg_reader->SelectSection(strItemKey);
		FARString strLabel;
		if (!s_cfg_reader->GetString(strLabel, "Label", L"")) {
			break;
		}

		FARString strHotKey = s_cfg_reader->GetString("HotKey", L"");
		bool SubMenu = s_cfg_reader->GetInt("Submenu", 0) != 0;
		CW.Write(strHotKey.CPtr(), static_cast<DWORD>(strHotKey.GetLength() * sizeof(WCHAR)));
		CW.Write(L":  ", 3 * sizeof(WCHAR));
		CW.Write(strLabel.CPtr(), static_cast<DWORD>(strLabel.GetLength() * sizeof(WCHAR)));
		CW.Write(L"\r\n", 2 * sizeof(WCHAR));

		if (SubMenu) {
			CW.Write(L"{\r\n", 3 * sizeof(WCHAR));
			MenuRegToFile(FARString(strItemKey), MenuFile, CW, false);
			CW.Write(L"}\r\n", 3 * sizeof(WCHAR));
		} else {
			for (int i = 0;; i++) {
				FARString strCommand;
				if (!s_cfg_reader->GetString(strCommand, StrPrintf("Command%d", i), L"")) {
					break;
				}

				CW.Write(L"    ", 4 * sizeof(WCHAR));
				CW.Write(strCommand.CPtr(), static_cast<DWORD>(strCommand.GetLength() * sizeof(WCHAR)));
				CW.Write(L"\r\n", 2 * sizeof(WCHAR));
			}
		}
	}
}

static bool ReadMenuLines(File &file, UINT &codePage, std::vector<std::wstring> &lines)
{
	bool readError = false;
	if (!GetFileFormat(file, codePage, nullptr, true, &readError)) {
		if (readError) return false;
		codePage = CP_UTF8;
	}

	GetFileString reader(file);
	LPWSTR line = nullptr;
	int length = 0;
	int result;
	while ((result = reader.GetString(&line, codePage, length)) > 0) {
		RemoveTrailingSpaces(line);
		lines.emplace_back(line);
	}
	return result == 0 && !reader.HasReadError() && reader.IsConversionValid();
}

static void ImportMenuLines(const wchar_t *MenuKey, std::vector<std::wstring> &lines, size_t &index,
		bool SingleItemMenu, UINT MenuCP)
{
	int KeyNumber = -1, CommandNumber = 0;

	while (index < lines.size()) {
		auto *MenuStr = lines[index++].data();
		FARString strItemKey;

		if (!SingleItemMenu)
			strItemKey.Format(L"%ls/Item%d", MenuKey, KeyNumber);
		else
			strItemKey = MenuKey;

		if (!*MenuStr)
			continue;

		if (*MenuStr == L'{' && KeyNumber >= 0) {
			ImportMenuLines(strItemKey, lines, index, false, MenuCP);
			continue;
		}

		if (*MenuStr == L'}')
			break;

		if (!IsSpace(*MenuStr)) {
			wchar_t *ChPtr = nullptr;

			if (!(ChPtr = wcschr(MenuStr, L':')))
				continue;

			if (!SingleItemMenu) {
				strItemKey.Format(L"%ls/Item%d", MenuKey, ++KeyNumber);
			} else {
				strItemKey = MenuKey;
				++KeyNumber;
			}

			*ChPtr = 0;
			FARString strHotKey = MenuStr;
			FARString strLabel = ChPtr + 1;
			RemoveLeadingSpaces(strLabel);
			bool SubMenu = index < lines.size() && !lines[index].empty() && lines[index].front() == L'{';

			// Support for old 1.x separator format
			if (MenuCP == CP_OEMCP && strHotKey == L"-" && strLabel.IsEmpty()) {
				strHotKey+= L"-";
			}

			ConfigWriter cfg_writer(strItemKey.GetMB());
			cfg_writer.SetString("HotKey", strHotKey);
			cfg_writer.SetString("Label", strLabel);
			cfg_writer.SetInt("Submenu", SubMenu);
			// CloseSameRegKey();
			CommandNumber = 0;
		} else {
			if (KeyNumber >= 0) {
				RemoveLeadingSpaces(MenuStr);
				const std::string &strLineName = StrPrintf("Command%d", CommandNumber);
				++CommandNumber;
				ConfigWriter(strItemKey.GetMB()).SetString(strLineName, MenuStr);
			}
		}

		ConfigReaderScope::Update(s_cfg_reader);

		SingleItemMenu = false;
	}
}

static bool MenuFileToReg(const FARString &key, File &file, bool single = false)
{
	// A refill error can occur inside a submenu or while looking ahead.
	// Keep the live configuration untouched until the entire input is available.
	std::vector<std::wstring> lines;
	UINT codePage = CP_WIDE_LE;
	const bool complete = ReadMenuLines(file, codePage, lines);
	if (!file.Close() || !complete) return false;
	ConfigWriter(key.GetMB()).RemoveSection();
	ConfigReaderScope::Update(s_cfg_reader);
	size_t index = 0;
	ImportMenuLines(key, lines, index, single, codePage);
	return true;
}

void UserMenu::Present(bool ChoiceMenuType)
{
	UserMenu Menu(ChoiceMenuType);
}

UserMenu::UserMenu(bool ChoiceMenuType)
	:
	grs(s_cfg_reader)
{
	ProcessUserMenu(ChoiceMenuType);
}

UserMenu::~UserMenu() {}

void UserMenu::ProcessUserMenu(bool ChoiceMenuType)
{
	// Путь к текущему каталогу с файлом LocalMenuFileName
	FARString strMenuFilePath;
	CtrlObject->CmdLine->GetCurDir(strMenuFilePath);
	// по умолчанию меню - это FarMenu.ini
	MenuMode = MM_LOCAL;
	FARString strLocalMenuKey;
	strLocalMenuKey.Format(L"UserMenu/LocalMenu%lu", (unsigned long)GetProcessUptimeMSec());
	{
		ConfigWriter(strLocalMenuKey.GetMB()).RemoveSection();
	}
	ConfigReaderScope::Update(s_cfg_reader);
	MenuModified = MenuNeedRefresh = false;

	if (ChoiceMenuType) {
		int EditChoice = Message(0, 3, Msg::UserMenuTitle, Msg::ChooseMenuType, Msg::ChooseMenuMain,
				Msg::ChooseMenuLocal, Msg::Cancel);

		if (EditChoice < 0 || EditChoice == 2)
			return;

		if (!EditChoice) {
			MenuMode = MM_FAR;
			strMenuFilePath = g_strFarPath;
		}
	}

	// основной цикл обработки
	const wchar_t *LocalMenuFileName = L"FarMenu.ini";
	bool FirstRun = true;
	int ExitCode = 0;

	while ((ExitCode != EC_CLOSE_LEVEL) && (ExitCode != EC_CLOSE_MENU) && (ExitCode != EC_COMMAND_SELECTED)) {
		FARString strMenuFileFullPath = strMenuFilePath;
		AddEndSlash(strMenuFileFullPath);
		strMenuFileFullPath+= LocalMenuFileName;

		if (MenuMode != MM_MAIN) {
			// Пытаемся открыть файл на локальном диске
			File MenuFile;
			bool FileOpened = PathCanHoldRegularFile(strMenuFilePath)
					? MenuFile.Open(strMenuFileFullPath, GENERIC_READ, FILE_SHARE_READ, nullptr,
							OPEN_EXISTING)
					: false;
			if (FileOpened) {
				// сливаем содержимое в реестр "на запасной путь" и оттуда будем пользовать
				if (!MenuFileToReg(strLocalMenuKey, MenuFile)) {
					Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::UserMenuTitle, Msg::CopyReadError,
							strMenuFileFullPath, Msg::Ok);
					return;
				}
			} else {
				// Файл не открылся. Смотрим дальше.
				if (MenuMode == MM_FAR)		// был в %FARHOME%?
				{
					MenuMode = MM_MAIN;		// ...реестр
				} else {
					if (!ChoiceMenuType) {
						if (!FirstRun) {
							// подымаемся выше...
							size_t pos;

							if (FindLastSlash(pos, strMenuFilePath)) {
								strMenuFilePath.Truncate(pos--);

								if (strMenuFilePath.At(pos) != L':')
									continue;
							}
						}

						FirstRun = false;
						strMenuFilePath = g_strFarPath;
						MenuMode = MM_FAR;
						continue;
					}
				}
			}
		}

		FARString strMenuRootKey = (MenuMode == MM_MAIN) ? L"UserMenu/MainMenu" : strLocalMenuKey;
		int PrevMacroMode = CtrlObject->Macro.GetMode();
		int _CurrentFrame = FrameManager->GetCurrentFrame()->GetType();
		CtrlObject->Macro.SetMode(MACRO_USERMENU);
		// вызываем меню
		ExitCode = ProcessSingleMenu(strMenuRootKey, 0, strMenuRootKey);

		if (_CurrentFrame == FrameManager->GetCurrentFrame()->GetType())	//???
			CtrlObject->Macro.SetMode(PrevMacroMode);

		// обработка локального меню...
		if (MenuMode != MM_MAIN) {
			// ...запишем изменения обратно в файл
			if (MenuModified) {
				DWORD FileAttr = apiGetFileAttributes(strMenuFileFullPath);

				if (FileAttr != INVALID_FILE_ATTRIBUTES) {
					if (FileAttr & FILE_ATTRIBUTE_READONLY) {
						int AskOverwrite;
						AskOverwrite = Message(MSG_WARNING, 2, Msg::UserMenuTitle, LocalMenuFileName,
								Msg::EditRO, Msg::EditOvr, Msg::Yes, Msg::No);

						if (!AskOverwrite)
							apiSetFileAttributes(strMenuFileFullPath, FileAttr & ~FILE_ATTRIBUTE_READONLY);
					}

					if (FileAttr & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
						apiSetFileAttributes(strMenuFileFullPath, FILE_ATTRIBUTE_NORMAL);
				}

				File MenuFile;
				// Don't use CreationDisposition=CREATE_ALWAYS here - it's kills alternate streams
				if (MenuFile.Open(strMenuFileFullPath, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
							FileAttr == INVALID_FILE_ATTRIBUTES ? CREATE_NEW : TRUNCATE_EXISTING)) {
					CachedWrite CW(MenuFile);
					WCHAR Data = SIGN_WIDE_LE;
					CW.Write(&Data, sizeof(WCHAR));
					MenuRegToFile(strLocalMenuKey, MenuFile, CW);
					CW.Flush();
					UINT64 Size = 0;
					MenuFile.GetSize(Size);
					MenuFile.Close();

					// если файл FarMenu.ini пуст, то удалим его
					if (Size < 3)		// 2 for BOM
					{
						apiDeleteFile(strMenuFileFullPath);
					} else if (FileAttr != INVALID_FILE_ATTRIBUTES) {
						apiSetFileAttributes(strMenuFileFullPath, FileAttr);
					}
				}
			}

			// ...почистим реестр.
			{
				ConfigWriter(strLocalMenuKey.GetMB()).RemoveSection();
			}
			ConfigReaderScope::Update(s_cfg_reader);
		}

		// что было после вызова меню?
		switch (ExitCode) {
				// Показать меню родительского каталога
			case EC_PARENT_MENU: {
				if (MenuMode == MM_LOCAL) {
					size_t pos;

					if (FindLastSlash(pos, strMenuFilePath)) {
						strMenuFilePath.Truncate(pos--);

						if (strMenuFilePath.At(pos) != L':')
							continue;
					}

					strMenuFilePath = g_strFarPath;
					MenuMode = MM_FAR;
				} else {
					MenuMode = MM_MAIN;
				}

				break;
			}
			// Показать главное меню
			case EC_MAIN_MENU: {
				// $ 14.07.2000 VVM: Shift+F2 переключает Главное меню/локальное в цикле
				switch (MenuMode) {
					case MM_LOCAL: {
						strMenuFilePath = g_strFarPath;
						MenuMode = MM_FAR;
						break;
					}
					case MM_FAR: {
						MenuMode = MM_MAIN;
						break;
					}
					default:	// MM_MAIN
					{
						CtrlObject->CmdLine->GetCurDir(strMenuFilePath);
						MenuMode = MM_LOCAL;
					}
				}

				break;
			}
		}
	}

	if (FrameManager->IsPanelsActive() && (ExitCode == EC_COMMAND_SELECTED || MenuModified))
		ShellUpdatePanels(CtrlObject->Cp()->ActivePanel, FALSE);
}

// заполнение меню
static int
FillUserMenu(VMenu &UserMenu, const wchar_t *MenuKey, int MenuPos, int *FuncPos, const wchar_t *Name)
{
	UserMenu.DeleteItems();
	int NumLines = 0;

	for (NumLines = 0;; NumLines++) {
		s_cfg_reader->SelectSectionFmt("%ls/Item%d", MenuKey, NumLines);
		if (!s_cfg_reader->HasSection())
			break;

		MenuItemEx UserMenuItem;
		UserMenuItem.Clear();
		FARString strHotKey = s_cfg_reader->GetString("HotKey", L"");
		FARString strLabel = s_cfg_reader->GetString("Label", L"");
		int FuncNum = 0;

		// сепаратором является случай, когда хоткей == "--"
		if (!StrCmp(strHotKey, L"--")) {
			UserMenuItem.Flags|= LIF_SEPARATOR;
			UserMenuItem.Flags&= ~LIF_SELECTED;
			UserMenuItem.strName = strLabel;

			if (NumLines == MenuPos) {
				MenuPos++;
			}
		} else {
			SubstFileName(strLabel, Name, nullptr, nullptr, TRUE);
			apiExpandEnvironmentStrings(strLabel, strLabel);
			FuncNum = PrepareHotKey(strHotKey);
			int Offset = strHotKey.At(0) == L'&' ? 5 : 4;
			FormatString FString;
			FString << ((!strHotKey.IsEmpty() && !FuncNum) ? L"&" : L"") << fmt::LeftAlign()
					<< fmt::Size(Offset) << strHotKey;
			UserMenuItem.strName = std::move(FString.strValue());
			UserMenuItem.strName+= strLabel;

			if (s_cfg_reader->GetInt("Submenu", 0) != 0) {
				UserMenuItem.Flags|= MIF_SUBMENU;
			}

			UserMenuItem.SetSelect(NumLines == MenuPos);
			UserMenuItem.Flags &= ~LIF_SEPARATOR;
		}

		int ItemPos = UserMenu.AddItem(&UserMenuItem);

		if (FuncNum > 0) {
			FuncPos[FuncNum - 1] = ItemPos;
		}
	}

#if 0
	// Extra empty item
	MenuItemEx UserMenuItem;
	UserMenuItem.Clear();
	UserMenuItem.SetSelect(NumLines == MenuPos);
	UserMenu.AddItem(&UserMenuItem);
#endif
	return NumLines;
}

// обработка единичного меню
int UserMenu::ProcessSingleMenu(const wchar_t *MenuKey, int MenuPos, const wchar_t *MenuRootKey,
		const wchar_t *Title)
{
	MenuItemEx UserMenuItem;

	for (;;) {
		UserMenuItem.Clear();
		int NumLine = 0, ExitCode, FuncPos[24];

		// очистка F-хоткеев
		for (size_t I = 0; I < ARRAYSIZE(FuncPos); I++)
			FuncPos[I] = -1;

		FARString strName;
		CtrlObject->Cp()->ActivePanel->GetCurName(strName);
		/* $ 24.07.2000 VVM + При показе главного меню в заголовок добавляет тип - FAR/Registry */
		FARString strMenuTitle;

		if (Title && *Title)
			strMenuTitle = Title;
		else {
			switch (MenuMode) {
				case MM_LOCAL:
					strMenuTitle = Msg::LocalMenuTitle;
					break;
				case MM_FAR: {
					strMenuTitle = Msg::MainMenuTitle;
					strMenuTitle+= L" (";
					strMenuTitle+= Msg::MainMenuFAR;
					strMenuTitle+= L")";
				} break;
				default: {
					strMenuTitle = Msg::MainMenuTitle;
					const wchar_t *Ptr = Msg::MainMenuREG;

					if (*Ptr) {
						strMenuTitle+= L" (";
						strMenuTitle+= Ptr;
						strMenuTitle+= L")";
					}
				}
			}
		}

		{
			VMenu UserMenu(strMenuTitle, nullptr, 0, ScrY - 4);
			UserMenu.SetFlags(VMENU_WRAPMODE);
			UserMenu.SetHelp(L"UserMenu");
			UserMenu.SetPosition(-1, -1, 0, 0);
			UserMenu.SetBottomTitle(Msg::MainMenuBottomTitle);
			// NumLine=FillUserMenu(UserMenu,MenuKey,MenuPos,FuncPos,Name);
			MenuNeedRefresh = true;

			while (!UserMenu.Done()) {
				if (MenuNeedRefresh) {
					UserMenu.Hide();	// спрячем
					// "изнасилуем" (перезаполним :-)
					NumLine = FillUserMenu(UserMenu, MenuKey, MenuPos, FuncPos, strName);
					// заставим манагер менюхи корректно отрисовать ширину и
					// высоту, а заодно и скорректировать вертикальные позиции
					UserMenu.SetPosition(-1, -1, -1, -1);
					UserMenu.Show();
					MenuNeedRefresh = false;
				}

				FarKey Key = UserMenu.ReadInput();
				MenuPos = UserMenu.GetSelectPos();

				if ((unsigned int)Key >= KEY_F1 && (unsigned int)Key <= KEY_F24) {
					int FuncItemPos;

					if ((FuncItemPos = FuncPos[Key - KEY_F1]) != -1) {
						UserMenu.Modal::SetExitCode(FuncItemPos);
						continue;
					}
				} else if (Key == L' ')		// исключаем пробел из "хоткеев"!
					continue;

				switch (Key) {
						/* $ 24.08.2001 VVM + Стрелки вправо/влево открывают/закрывают подменю соответственно */
					case KEY_RIGHT:
					case KEY_NUMPAD6:
					case KEY_MSWHEEL_RIGHT: {
						s_cfg_reader->SelectSectionFmt("%ls/Item%d", MenuKey, MenuPos);
						if (s_cfg_reader->GetInt("Submenu", 0) != 0)
							UserMenu.SetExitCode(MenuPos);

						break;
					}
					case KEY_LEFT:
					case KEY_NUMPAD4:
					case KEY_MSWHEEL_LEFT:

						if (Title && *Title)
							UserMenu.SetExitCode(-1);

						break;
					case KEY_NUMDEL:
					case KEY_DEL:
						if (NumLine && MenuPos > -1 && MenuPos < NumLine)
							DeleteMenuRecord(MenuKey, MenuPos);

						break;
					case KEY_INS:
					case KEY_CTRLN:
					case KEY_F4:
					case KEY_SHIFTF4:
					case KEY_NUMPAD0: {
						bool bInsertNew = (Key == KEY_INS || Key == KEY_NUMPAD0 || Key == KEY_CTRLN);

						if (!bInsertNew && (MenuPos >= NumLine || MenuPos < 0))
							break;
						if (bInsertNew && MenuPos < 0)
							MenuPos = 0;

						EditMenu(MenuKey, MenuPos, NumLine, bInsertNew);
					}
						break;
					case KEY_CTRLUP:
					case KEY_CTRLDOWN:
					case KEY_CTRLNUMPAD8:
					case KEY_CTRLNUMPAD2: {
						int Pos = UserMenu.GetSelectPos();

						if (Pos != UserMenu.GetItemCount()) {
							if (!((Key == KEY_CTRLUP || Key == KEY_CTRLNUMPAD8) && !Pos)
									&& !((Key == KEY_CTRLDOWN || Key == KEY_CTRLNUMPAD2)
											&& Pos == UserMenu.GetItemCount() - 1)) {
								MenuPos = Pos + ((Key == KEY_CTRLUP || Key == KEY_CTRLNUMPAD8) ? -1 : +1);
								MoveMenuItem(MenuKey, Pos, MenuPos);
							}
						}
					} break;
					// case KEY_ALTSHIFTF4:  // редактировать только текущий пункт (если субменю - то все субменю)
					case KEY_CTRLF4:	// редактировать все меню
					{
						(*FrameManager)[0]->Unlock();
						FARString strMenuFileName;
						File MenuFile;
						if (!FarMkTempEx(strMenuFileName)
								|| (!MenuFile.Open(strMenuFileName, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
										CREATE_ALWAYS))) {
							break;
						}

						FARString strCurrentKey;

						if (Key == KEY_ALTSHIFTF4)
							strCurrentKey.Format(L"%ls/Item%d", MenuKey, MenuPos);
						else
							strCurrentKey = MenuRootKey;
						CachedWrite CW(MenuFile);
						WCHAR Data = SIGN_WIDE_LE;
						CW.Write(&Data, sizeof(WCHAR));
						MenuRegToFile(strCurrentKey, MenuFile, CW, Key == KEY_ALTSHIFTF4);
						CW.Flush();
						MenuNeedRefresh = true;
						MenuFile.Close();
						{
							ConsoleTitle *OldTitle = new ConsoleTitle;
							FARString strFileName = strMenuFileName;
							FileEditor ShellEditor(std::make_shared<FileHolder>(strFileName),
									CP_WIDE_LE, FFILEEDIT_DISABLEHISTORY, -1, -1, nullptr);
							delete OldTitle;
							ShellEditor.SetDynamicallyBorn(false);
							FrameManager->ExecuteModalEV();

							if (!ShellEditor.IsFileChanged()) {
								apiDeleteFile(strMenuFileName);
								if (Key == KEY_ALTSHIFTF4) break;
								return 0;
							}
						}
						if (!MenuFile.Open(strMenuFileName, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING)
								|| !MenuFileToReg(strCurrentKey, MenuFile, Key == KEY_ALTSHIFTF4)) {
							Message(MSG_WARNING | MSG_ERRORTYPE, 1, Msg::UserMenuTitle, Msg::CopyReadError,
									strMenuFileName, Msg::Ok);
							break;
						}
						apiDeleteFile(strMenuFileName);
						MenuModified = true;
						UserMenu.Hide();

						if (Key == KEY_ALTSHIFTF4)	// для текущего пункта меню закрывать не надо
							break;

						return 0;	// Закрыть меню
					}
					/*
						$ 28.06.2000 tran
						выход из пользовательского меню по ShiftF10 из любого уровня
						вложенности просто задаем ExitCode -1, и возвращаем FALSE -
						по FALSE оно и выйдет откуда угодно
					*/
					case KEY_SHIFTF10:
						// UserMenu.SetExitCode(-1);
						return (EC_CLOSE_MENU);
					case KEY_SHIFTF2:	// Показать главное меню
						return (EC_MAIN_MENU);
					case KEY_BS:		// Показать меню из родительского каталога только в MM_LOCAL режиме

						if (MenuMode != MM_MAIN)
							return (EC_PARENT_MENU);

					default:
						UserMenu.ProcessInput();

						if (Key == KEY_F1)
							MenuNeedRefresh = true;

						break;
				}	// switch(Key)
			}		// while (!UserMenu.Done())

			ExitCode = UserMenu.Modal::GetExitCode();
		}

		if (ExitCode < 0 || ExitCode >= NumLine)
			return (EC_CLOSE_LEVEL);	// вверх на один уровень

		FARString strCurrentKey;
		strCurrentKey.Format(L"%ls/Item%d", MenuKey, ExitCode);
		s_cfg_reader->SelectSection(strCurrentKey);
		int SubMenu = s_cfg_reader->GetInt("Submenu", 0);

		if (SubMenu) {
			/* $ 20.08.2001 VVM + При вложенных меню показывает заголовки предыдущих */
			FARString strSubMenuKey, strSubMenuTitle, strSubMenuLabel;
			strSubMenuKey.Format(L"%ls/Item%d", MenuKey, ExitCode);
			s_cfg_reader->SelectSection(strSubMenuKey);
			if (s_cfg_reader->GetString(strSubMenuLabel, "Label", L"")) {
				SubstFileName(strSubMenuLabel, strName, nullptr, nullptr, TRUE);
				apiExpandEnvironmentStrings(strSubMenuLabel, strSubMenuLabel);
				size_t pos;

				if (strSubMenuLabel.Pos(pos, L'&'))
					strSubMenuLabel.LShift(1, pos);

				if (Title && *Title) {
					strSubMenuTitle = Title;
					strSubMenuTitle+= L" -> ";
					strSubMenuTitle+= strSubMenuLabel;
				} else
					strSubMenuTitle = strSubMenuLabel;
			}

			/* $ 14.07.2000 VVM ! Если закрыли подменю, то остаться. Инече передать управление выше */
			MenuPos = ProcessSingleMenu(strSubMenuKey, 0, MenuRootKey, strSubMenuTitle);

			if (MenuPos != EC_CLOSE_LEVEL)
				return (MenuPos);

			MenuPos = ExitCode;
			continue;
		}

		/* $ 01.05.2001 IS Отключим до лучших времен */
		// int LeftVisible,RightVisible,PanelsHidden=0;
		int CurLine = 0;
		FARString strCmdLineDir;
		CtrlObject->CmdLine->GetCurDir(strCmdLineDir);
		FARString strOldCmdLine;
		CtrlObject->CmdLine->GetString(strOldCmdLine);
		int OldCmdLineCurPos = CtrlObject->CmdLine->GetCurPos();
		int OldCmdLineLeftPos = CtrlObject->CmdLine->GetLeftPos();
		int OldCmdLineSelStart, OldCmdLineSelEnd;
		CtrlObject->CmdLine->GetSelection(OldCmdLineSelStart, OldCmdLineSelEnd);
		CtrlObject->CmdLine->LockUpdatePanel(TRUE);

		Panel *ActivePanel = CtrlObject->Cp()->ActivePanel;

		// Цикл исполнения команд меню (CommandX)
		for (;;) {
			FormatString strLineName;
			FARString strCommand, strListName, strAnotherListName;
			strLineName << L"Command" << CurLine;

			s_cfg_reader->SelectSection(strCurrentKey);
			if (!s_cfg_reader->GetString(strCommand, FARString(strLineName).GetMB(), L""))
				break;

			if (!((!StrCmpNI(strCommand, L"REM", 3) && IsSpaceOrEos(strCommand.At(3)))
						|| !StrCmpNI(strCommand, L"::", 2))) {
				/*
					Осталось корректно обработать ситуацию, например:
					if exist !#!\!^!.! far:edit < diff -c -p !#!\!^!.! !\!.!
					Т.е. сначала "вычислить" кусок "if exist !#!\!^!.!", ну а если
					выполнится, то делать дальше.
					Или еще пример,
					if exist ..\a.bat D:\FAR\170\DIFF.MY\mkdiff.bat !?&Номер патча?!
					ЭТО выполняется всегда, т.к. парсинг всей строки идет, а надо
					проверить фазу "if exist ..\a.bat", а уж потом делать выводы...
				*/
				{
					/* $ 01.05.2001 IS Отключим до лучших времен */
					/*
					if (!PanelsHidden)
					{
						LeftVisible=CtrlObject->Cp()->LeftPanel->IsVisible();
						RightVisible=CtrlObject->Cp()->RightPanel->IsVisible();
						CtrlObject->Cp()->LeftPanel->Hide();
						CtrlObject->Cp()->RightPanel->Hide();
						CtrlObject->Cp()->LeftPanel->SetUpdateMode(FALSE);
						CtrlObject->Cp()->RightPanel->SetUpdateMode(FALSE);
						PanelsHidden=TRUE;
					}
					*/
					//;
					/*int PreserveLFN=*/SubstFileName(strCommand, strName, &strListName, &strAnotherListName,
							FALSE, strCmdLineDir);
					bool ListFileUsed = !strListName.IsEmpty() || !strAnotherListName.IsEmpty();

					{
						// PreserveLongName PreserveName(PreserveLFN);
						RemoveExternalSpaces(strCommand);

						if (!strCommand.IsEmpty()) {
							bool isSilent = false;

							if (strCommand.At(0) == L'@') {
								strCommand.LShift(1);
								isSilent = true;
							}

							// ProcessOSAliases(strCommand);
							if (CtrlObject->CmdLine->ProcessFarCommands(strCommand))	// far commands always not silent
								;
							else if (!isSilent) {
								if (!ActivePanel->ProcessPluginEvent(FE_COMMAND, (void *)strCommand.CPtr())) {
									CtrlObject->CmdLine->ExecString(strCommand, FALSE, 0, 0, ListFileUsed);
								}
							} else {
								SaveScreen SaveScr;
								CtrlObject->Cp()->LeftPanel->CloseFile();
								CtrlObject->Cp()->RightPanel->CloseFile();
								Execute(strCommand, 0, 0, ListFileUsed, true);
							}
							//							WaitForClose(strName);
						}
					}
				}
			}	// strCommand != "REM"

			if (!strListName.IsEmpty())
				QueueDeleteOnClose(strListName);

			if (!strAnotherListName.IsEmpty())
				QueueDeleteOnClose(strAnotherListName);

			CurLine++;
		}	// while (1)

		CtrlObject->CmdLine->LockUpdatePanel(FALSE);

		if (!strOldCmdLine.IsEmpty())		// восстановим сохраненную командную строку
		{
			CtrlObject->CmdLine->SetString(strOldCmdLine, FrameManager->IsPanelsActive());
			CtrlObject->CmdLine->SetCurPos(OldCmdLineCurPos, OldCmdLineLeftPos);
			CtrlObject->CmdLine->Select(OldCmdLineSelStart, OldCmdLineSelEnd);
		}

		/* $ 01.05.2001 IS Отключим до лучших времен */
		/*
		if (PanelsHidden)
		{
			CtrlObject->Cp()->LeftPanel->SetUpdateMode(TRUE);
			CtrlObject->Cp()->RightPanel->SetUpdateMode(TRUE);
			CtrlObject->Cp()->LeftPanel->Update(UPDATE_KEEP_SELECTION);
			CtrlObject->Cp()->RightPanel->Update(UPDATE_KEEP_SELECTION);
			if (RightVisible)
				CtrlObject->Cp()->RightPanel->Show();
			if (LeftVisible)
				CtrlObject->Cp()->LeftPanel->Show();
		}
		*/
		/* $ 14.07.2000 VVM ! Закрыть меню */
		/* $ 25.04.2001 DJ - сообщаем, что была выполнена команда (нужно перерисовать панели) */
		return (EC_COMMAND_SELECTED);
	}
}

enum EditMenuItems
{
	EM_DOUBLEBOX,
	EM_HOTKEY_TEXT,
	EM_HOTKEY_EDIT,
	EM_LABEL_TEXT,
	EM_LABEL_EDIT,
	EM_SEPARATOR1,
	EM_COMMANDS_TEXT,
	EM_MEMOEDIT,
	EM_SEPARATOR2,
	EM_BUTTON_OK,
	EM_BUTTON_CANCEL,
};

LONG_PTR WINAPI EditMenuDlgProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2)
{
	switch (Msg) {
		case DN_CLOSE:

			if (Param1 == EM_BUTTON_OK) {
				BOOL Result = TRUE;
				LPCWSTR HotKey = reinterpret_cast<LPCWSTR>(
						SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, EM_HOTKEY_EDIT, 0));
				LPCWSTR Label =
						reinterpret_cast<LPCWSTR>(SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, EM_LABEL_EDIT, 0));
				int FocusPos = -1;

				if (StrCmp(HotKey, L"--")) {
					if (!*Label) {
						FocusPos = EM_LABEL_EDIT;
					} else if (StrLength(HotKey) > 1) {
						FocusPos = EM_HOTKEY_EDIT;

						if (Upper(*HotKey) == L'F') {
							int FuncNum = _wtoi(HotKey + 1);

							if (FuncNum > 0 && FuncNum < 25)
								FocusPos = -1;
						}
					}
				}

				if (FocusPos != -1) {
					Message(MSG_WARNING, 1, Msg::UserMenuTitle,
							((*Label ? Msg::UserMenuInvalidInputHotKey : Msg::UserMenuInvalidInputLabel)),
							Msg::Ok);
					SendDlgMessage(hDlg, DM_SETFOCUS, FocusPos, 0);
					Result = FALSE;
				}

				return Result;
			}

			break;
	}

	return DefDlgProc(hDlg, Msg, Param1, Param2);
}

bool UserMenu::EditMenu(const wchar_t *MenuKey, int EditPos, int TotalRecords, bool Create)
{
	bool Result = false;
	FormatString strItemKey;
	strItemKey << MenuKey << L"/Item" << EditPos;
	MenuNeedRefresh = true;
	bool SubMenu = false, Continue = true;

	s_cfg_reader->SelectSection(strItemKey);

	if (Create) {
		switch (Message(0, 2, Msg::UserMenuTitle, Msg::AskInsertMenuOrCommand, Msg::MenuInsertCommand,
				Msg::MenuInsertMenu)) {
			case -1:
			case -2:
				Continue = false;
			case 1:
				SubMenu = true;
		}
	} else {
		SubMenu = s_cfg_reader->GetInt("Submenu", 0) != 0;
	}

	if (Continue) {
		const int DLG_X = 76, DLG_Y = SubMenu ? 10 : 22;
		DWORD State = SubMenu ? DIF_HIDDEN | DIF_DISABLE : 0;
		DialogDataEx EditDlgData[] = {
				{DI_DOUBLEBOX, 3, 1, DLG_X - 4, (short)(DLG_Y - 2), {}, 0, (SubMenu ? Msg::EditSubmenuTitle : Msg::EditMenuTitle)},
				{DI_TEXT,      5, 2, 0, 2, {}, 0, Msg::EditMenuHotKey},
				{DI_FIXEDIT,   5, 3, 7, 3, {}, DIF_FOCUS, L""},
				{DI_TEXT,      5, 4, 0, 4, {}, 0, Msg::EditMenuLabel},
				{DI_EDIT,      5, 5, DLG_X - 6, 5, {}, 0, L""},

				{DI_TEXT,      3, 6, 0, 6, {}, DIF_SEPARATOR | State, L""},
				{DI_TEXT,      5, 7, 0, 7, {}, State, Msg::EditMenuCommands},
				{DI_MEMOEDIT,  5, 8, DLG_X - 6, 17, {}, DIF_EDITPATH | State, L""},
				{DI_TEXT,   3, (short)(DLG_Y - 4), 0, (short)(DLG_Y - 4), {}, DIF_SEPARATOR, L""},
				{DI_BUTTON, 0, (short)(DLG_Y - 3), 0, (short)(DLG_Y - 3), {}, DIF_DEFAULT | DIF_CENTERGROUP, Msg::Ok},
				{DI_BUTTON, 0, (short)(DLG_Y - 3), 0, (short)(DLG_Y - 3), {}, DIF_CENTERGROUP, Msg::Cancel}
			};
		MakeDialogItemsEx(EditDlgData, EditDlg);
		static const wchar_t kUserMenuMemoFilename[] = L"Far2lUserMenu.bash";
		EditDlg[EM_MEMOEDIT].UserData = (DWORD_PTR)kUserMenuMemoFilename;

		if (!Create) {
			EditDlg[EM_HOTKEY_EDIT].strData = s_cfg_reader->GetString("HotKey", L"");
			EditDlg[EM_LABEL_EDIT].strData = s_cfg_reader->GetString("Label", L"");
			/*
				...
				здесь добавка строк из "Command%d" в EMR_MEMOEDIT
				...
			*/
			FARString strBuffer, strCommand;
			int CommandNumber = 0;

			while (s_cfg_reader->GetString(strCommand, StrPrintf("Command%d", CommandNumber), L"")) {
				strBuffer+= strCommand;
				strBuffer+= L"\n";	//??? "\n\r"
				CommandNumber++;
			}

			EditDlg[EM_MEMOEDIT].strData = strBuffer;	//???
		}

		Dialog Dlg(EditDlg, ARRAYSIZE(EditDlg), EditMenuDlgProc);
		Dlg.SetHelp(L"UserMenu");
		Dlg.SetPosition(-1, -1, DLG_X, DLG_Y);
		Dlg.Process();

		if (Dlg.GetExitCode() == EM_BUTTON_OK) {
			MenuModified = true;
			{
				ConfigWriter cfg_writer;
				cfg_writer.SelectSectionFmt("%ls/Item%u", MenuKey, (unsigned int)EditPos);

				if (Create) {
					cfg_writer.ReserveIndexedSection(StrPrintf("%ls/Item", MenuKey).c_str(),
							(unsigned int)EditPos);
				}

				cfg_writer.SetString("HotKey", EditDlg[EM_HOTKEY_EDIT].strData.CPtr());
				cfg_writer.SetString("Label", EditDlg[EM_LABEL_EDIT].strData.CPtr());
				cfg_writer.SetInt("Submenu", SubMenu ? 1 : 0);

					if (!SubMenu) {
						/*
						...
						здесь преобразование содержимого итема EMR_MEMOEDIT в "Command%d"
						...
						*/
						const FARString &memoText = EditDlg[EM_MEMOEDIT].strData;
						std::vector<FARString> lines;
						lines.reserve(32);

						FARString line;
						const wchar_t *src = memoText.CPtr();
						size_t len = memoText.GetLength();
						for (size_t i = 0; i < len; ++i) {
							wchar_t ch = src[i];
							if (ch == L'\r') {
								if (i + 1 < len && src[i + 1] == L'\n')
									continue;
								lines.push_back(line);
								line.Clear();
								continue;
							}
							if (ch == L'\n') {
								lines.push_back(line);
								line.Clear();
								continue;
							}
							line+= ch;
						}
						lines.push_back(line);

						int lastNonEmpty = -1;
						for (int i = (int)lines.size() - 1; i >= 0; --i) {
							if (!lines[i].IsEmpty()) {
								lastNonEmpty = i;
								break;
							}
						}

						FARString tmp;
						for (int i = 0;; ++i) {
							const std::string &strCommandName = StrPrintf("Command%d", i);
							if (lastNonEmpty >= 0 && i <= lastNonEmpty) {
								cfg_writer.SetString(strCommandName, lines[i].CPtr());
							} else {
								if (s_cfg_reader->GetString(tmp, strCommandName, L""))
									cfg_writer.RemoveKey(strCommandName);
								else
									break;
							}
						}
					}
				}

			ConfigReaderScope::Update(s_cfg_reader);
			Result = true;
		}
	}

	return Result;
}

int UserMenu::DeleteMenuRecord(const wchar_t *MenuKey, int DeletePos)
{
	FormatString strRegKey;
	strRegKey << MenuKey << L"/Item" << DeletePos;
	s_cfg_reader->SelectSection(strRegKey);
	FARString strRecText = s_cfg_reader->GetString("Label", L"");
	int SubMenu = s_cfg_reader->GetInt("Submenu", 0);
	FARString strItemName = strRecText;
	InsertQuote(strItemName);

	if (Message(MSG_WARNING, 2, Msg::UserMenuTitle,
				(!SubMenu ? Msg::AskDeleteMenuItem : Msg::AskDeleteSubMenuItem), strItemName, Msg::Delete,
				Msg::Cancel))
		return FALSE;

	MenuModified = MenuNeedRefresh = true;
	strRegKey.Clear();
	strRegKey << MenuKey << L"/Item";
	FARString DefragPrefix(strRegKey);
	strRegKey << DeletePos;
	{
		ConfigWriter cfg_writer(FARString(strRegKey).GetMB());
		cfg_writer.RemoveSection();
		cfg_writer.DefragIndexedSections(DefragPrefix.GetMB().c_str());
	}
	ConfigReaderScope::Update(s_cfg_reader);
	return TRUE;
}

bool UserMenu::MoveMenuItem(const wchar_t *MenuKey, int Pos, int NewPos)
{
	if (Pos != NewPos) {
		ConfigWriter().MoveIndexedSection(StrPrintf("%ls/Item", MenuKey).c_str(), Pos, NewPos);
		MenuModified = MenuNeedRefresh = true;
	}
	ConfigReaderScope::Update(s_cfg_reader);
	return true;
}
