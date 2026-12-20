#include "pcolorer.h"
#include <utils.h>
#include "CerrLogger.h"
#include "FarEditorSet.h"

FarEditorSet* editorSet = nullptr;
PluginStartupInfo Info;
FarStandardFunctions FSF;
UnicodeString* PluginPath = nullptr;

static bool inEventProcess = false;
static bool inInputProcess = false;
static bool isSynchroPending = false;

enum PluginMenuItem { ColorerMenu, SpellingMenu, PluginMenuCount };

std::unique_ptr<CerrLogger> logger;

SHAREDSYMBOL void PluginModuleOpen(const char* path)
{
  const UnicodeString module(path);
  int pos = module.lastIndexOf('/');
  pos = module.lastIndexOf('/', 0, pos);
  PluginPath = new UnicodeString(UnicodeString(module, 0, pos));

  logger = std::make_unique<CerrLogger>();
  Log::registerLogger(*logger);
}

uUnicodeString GetConfigPath(const UnicodeString& sub)
{
  struct stat s{};
  auto path = std::make_unique<UnicodeString>(*PluginPath);
  path->append(sub);
  if (stat(path->getChars(), &s) == -1) {
    std::wstring str(path->getWChars());
    if (TranslateInstallPath_Lib2Share(str)) {
      path->setLength(0);
      path->append(str.c_str());
    }
  }
  return path;
}

/**
  Returns message from FAR current language.
*/
const wchar_t* GetMsg(int msg)
{
  return (Info.GetMsg(Info.ModuleNumber, msg));
}

/**
  Plugin initialization and creation of editor set support class.
*/
SHAREDSYMBOL void WINAPI SetStartupInfoW(const struct PluginStartupInfo* fei)
{
  Info = *fei;
  FSF = *fei->FSF;
  Info.FSF = &FSF;

  editorSet = nullptr;
  inEventProcess = 0;
}

/**
  Plugin strings in FAR interface.
*/
SHAREDSYMBOL void WINAPI GetPluginInfoW(struct PluginInfo* nInfo)
{
  static const wchar_t* pluginMenuStrings[PluginMenuCount];
  memset(nInfo, 0, sizeof(*nInfo));
	nInfo->SysID = 0xD2F36B62;
  nInfo->Flags = PF_EDITOR | PF_VIEWER | PF_DISABLEPANELS;
  nInfo->StructSize = sizeof(*nInfo);
  nInfo->PluginConfigStringsNumber = 1;
  nInfo->PluginMenuStringsNumber = PluginMenuCount;
  pluginMenuStrings[ColorerMenu] = GetMsg(mName);
  pluginMenuStrings[SpellingMenu] = GetMsg(mSpellTitle);
  nInfo->PluginConfigStrings = &pluginMenuStrings[ColorerMenu];
  nInfo->PluginMenuStrings = pluginMenuStrings;
}

/**
  On FAR exit. Destroys all internal structures.
*/
SHAREDSYMBOL void WINAPI ExitFARW()
{
  delete editorSet;
}

/**
  Open plugin configuration of actions dialog.
*/
SHAREDSYMBOL HANDLE WINAPI OpenPluginW(int OpenFrom, INT_PTR Item)
{
  const bool fromEditorF11 = OpenFrom == OPEN_EDITOR;
  const bool fromViewerF11 = OpenFrom == OPEN_VIEWER;
  const bool inEditor = fromEditorF11 || OpenFrom == (OPEN_FROMMACRO | MACROAREA_EDITOR);
  const bool inViewer = fromViewerF11 || OpenFrom == (OPEN_FROMMACRO | MACROAREA_VIEWER);
  // Item is an F11 menu index only for a plain editor/viewer origin.
  // callplugin() passes its numeric argument as Item, which is not a menu selection.
  const bool spellingFromF11 = (fromEditorF11 || fromViewerF11) && Item == SpellingMenu;
  if (inEditor || inViewer) {
    if (spellingFromF11 && inViewer) {
      const wchar_t* items[] = {GetMsg(mSpellTitle), GetMsg(mSpellEditorOnly)};
      Info.Message(Info.ModuleNumber, FMSG_MB_OK, L"spellcheck", items, 2, 0);
    }
    else {
      if (!editorSet) {
        editorSet = new FarEditorSet();
      }
      if (spellingFromF11) {
        editorSet->openSpellingMenu();
      }
      else {
        editorSet->openMenu(inEditor);
      }
    }
  }

  return INVALID_HANDLE_VALUE;
}

/**
  Configures plugin.
*/
SHAREDSYMBOL int WINAPI ConfigureW(int ItemNumber)
{
  if (!editorSet) {
    editorSet = new FarEditorSet();
  }
  else {
    // ReadSettings need for plugin off mode
    editorSet->ReadSettings();
  }
  editorSet->configure(false);
  return 1;
}

/**
  Processes FAR editor events and
  makes text colorizing here.
*/
SHAREDSYMBOL int WINAPI ProcessEditorEventW(int Event, void* Param)
{
  if (inEventProcess) {
    return 0;
  }

  inEventProcess = true;

  if (!editorSet) {
    editorSet = new FarEditorSet();
  }

  int result = editorSet->editorEvent(Event, Param);

  inEventProcess = false;
  return result;
}

SHAREDSYMBOL int WINAPI ProcessViewerEventW(int Event, void* Param)
{
  if (inEventProcess) {
    return 0;
  }

  inEventProcess = true;
  if (!editorSet) {
    editorSet = new FarEditorSet();
  }
  int result = editorSet->viewerEvent(Event, Param);
  inEventProcess = false;
  return result;
}

SHAREDSYMBOL int WINAPI ProcessEditorInputW(const INPUT_RECORD* ir)
{
  if (inEventProcess || inInputProcess) {
    return 0;
  }

  inInputProcess = true;
  if (!editorSet) {
    editorSet = new FarEditorSet();
  }

  int result = editorSet->editorInput(ir);

  inInputProcess = false;

  return result;
}

void colorerRequestSynchro()
{
  if (!isSynchroPending) {
    isSynchroPending = true;
    Info.AdvControl(Info.ModuleNumber, ACTL_SYNCHRO, nullptr, (void *)(LONG_PTR)FCTL_SYNCHRO_IDLE);
  }
}

SHAREDSYMBOL int WINAPI ProcessSynchroEventW(int Event, void* Param)
{
  (void) Param;
  if (Event == SE_COMMONSYNCHRO) {
    isSynchroPending = false;
    if (editorSet) {
      editorSet->onSynchroTick();
    }
  }
  return 0;
}


/* ***** BEGIN LICENSE BLOCK *****
 * Copyright (C) 1999-2009 Cail Lomecb <irusskih at gmail dot com>.
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License
 * along with this program; If not, see <http://www.gnu.org/licenses/>.
 * ***** END LICENSE BLOCK ***** */
