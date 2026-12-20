#include "FarEditorSet.h"
#include "FarViewer.h"
#include <KeyFileHelper.h>
#include <ScopeHelpers.h>
#include <WideMB.h>
#include <farcolor.h>
#include <farkeys.h>
#include <fcntl.h>
#include <os_call.hpp>
#include <sys/file.h>
#include <sys/stat.h>
#include <utils.h>
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <new>
#include <optional>
#include "FarHrcSettings.h"
#include "tools.h"

const std::string cSectionName = "Settings";
const char cSpellFileDictionaries[] = "Dictionaries";
const char cSpellFilePlainText[] = "PlainText";
// registry keys
const char cRegEnabled[] = "Enabled";
const char cRegHrdName[] = "HrdName";
const char cRegHrdNameTm[] = "HrdNameTm";
const char cRegCatalog[] = "Catalog";
const char cRegCrossDraw[] = "CrossDraw";
const char cRegPairsDraw[] = "PairsDraw";
const char cRegSyntaxDraw[] = "SyntaxDraw";
const char cRegSpellingEnabled[] = "SpellingEnabled";
const char cRegLiveSpelling[] = "LiveSpelling";
const char cRegSpellStringLiterals[] = "SpellStringLiterals";
const char cRegSpellLanguage[] = "SpellLanguage";
const char cRegSpellExcludeMask[] = "SpellExcludeMask";
const char cRegViewerColoring[] = "ViewerColoring";
const char cRegOldOutLine[] = "OldOutlineView";
const char cRegTrueMod[] = "TrueMod";
const char cRegChangeBgEditor[] = "ChangeBgEditor";
const char cRegUserHrdPath[] = "UserHrdPath";
const char cRegUserHrcPath[] = "UserHrcPath";
const char cRegUserHrcSettingsPath[] = "UserHrcSettingsPath";

// values of registry keys by default
const bool cEnabledDefault = true;
const wchar_t cHrdNameDefault[] = L"default";
const wchar_t cHrdNameTmDefault[] = L"default";
const wchar_t cCatalogDefault[] = L"";
const int cCrossDrawDefault = 2;
const bool cPairsDrawDefault = true;
const bool cSyntaxDrawDefault = true;
const bool cSpellingEnabledDefault = true;
const bool cLiveSpellingDefault = true;
const bool cSpellStringLiteralsDefault = false;
const char cSpellLanguageDefault[] = "en_US,ru_RU";
const wchar_t cSpellExcludeMaskDefault[] =
    L"*.log,*.log[.-][0-9]*,*.trc,*.trc[.-][0-9]*,*.trace,*.trace[.-][0-9]*,"
    L"*.out,*.out[.-][0-9]*,*.err,*.err[.-][0-9]*,syslog,syslog[.-][0-9]*,"
    L"messages,messages[.-][0-9]*";
const int cViewerColoringDefault = VIEWER_COLORING_QUICK_VIEW;
const bool cOldOutLineDefault = true;
const bool cTrueMod = true;
const bool cChangeBgEditor = false;
const wchar_t cUserHrdPathDefault[] = L"";
const wchar_t cUserHrcPathDefault[] = L"";
const wchar_t cUserHrcSettingsPathDefault[] = L"";

const UnicodeString DConsole("console");
const UnicodeString DRgb("rgb");
const UnicodeString Ddefault("<default>");
const UnicodeString DAutodetect("autodetect");

namespace
{
std::string spellFileSection(const std::wstring& path)
{
  // Encode the full path so INI delimiters and whitespace in filenames are safe.
  constexpr char hex[] = "0123456789abcdef";
  const auto bytes = StrWide2MB(path);
  std::string section;
  section.reserve(bytes.size() * 2);
  for (unsigned char byte : bytes) {
    section += hex[byte >> 4];
    section += hex[byte & 15];
  }
  return section;
}

bool sameFileVersion(const struct stat& a, const struct stat& b)
{
  return a.st_dev == b.st_dev && a.st_ino == b.st_ino && a.st_mode == b.st_mode && a.st_size == b.st_size &&
      a.st_mtim.tv_sec == b.st_mtim.tv_sec && a.st_mtim.tv_nsec == b.st_mtim.tv_nsec &&
      a.st_ctim.tv_sec == b.st_ctim.tv_sec && a.st_ctim.tv_nsec == b.st_ctim.tv_nsec;
}

std::string keyFileTarget(const std::string& path)
{
  // Keep KeyFileHelper's behavior of updating the destination of a symlink.
  const std::unique_ptr<char, decltype(&free)> resolved(realpath(path.c_str(), nullptr), free);
  return resolved ? resolved.get() : path;
}

int settingsSaveError(const std::string& path)
{
  struct stat entry {};
  if (lstat(path.c_str(), &entry) == 0 && S_ISLNK(entry.st_mode) &&
      stat(path.c_str(), &entry) == -1 && (errno == ENOENT || errno == ENOTDIR)) {
    return mSettingsDanglingLink;
  }
  return mSettingsSaveFailed;
}

struct KeyFileSnapshot {
  struct stat version {};
  bool exists = false;
  std::string contents;
};

bool readKeyFileSnapshot(const std::string& target, KeyFileSnapshot& snapshot)
{
  snapshot.exists = lstat(target.c_str(), &snapshot.version) == 0;
  if (!snapshot.exists) {
    return errno == ENOENT;
  }
  if (!S_ISREG(snapshot.version.st_mode)) {
    return false;
  }
  FDScope source(target.c_str(), O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
  struct stat opened {};
  if (!source.Valid() || fstat(source, &opened) != 0 || !sameFileVersion(snapshot.version, opened) ||
      opened.st_size < 0 || static_cast<std::uintmax_t>(opened.st_size) > snapshot.contents.max_size()) {
    return false;
  }
  try {
    snapshot.contents.resize(static_cast<size_t>(opened.st_size));
  } catch (const std::bad_alloc&) {
    return false;
  }
  return ReadAll(source, snapshot.contents.data(), snapshot.contents.size()) == snapshot.contents.size() &&
      fstat(source, &opened) == 0 && sameFileVersion(snapshot.version, opened);
}

template<class Update>
bool updateKeyFile(const std::string& path, Update update)
{
  const auto target = keyFileTarget(path);
  const auto slash = target.rfind('/');
  const auto directory = slash == std::string::npos ? std::string() : target.substr(0, slash + 1);
  constexpr int lockFlags = O_CREAT | O_RDWR | O_CLOEXEC;
  FDScope lock((target + ".lock").c_str(), lockFlags, 0600);
  // A resolved symlink target can already use the filesystem's full basename length.
  if (!lock.Valid() && errno == ENAMETOOLONG) {
    lock = open((directory + ".colorer-settings.lock").c_str(), lockFlags, 0600);
  }
  if (!lock.Valid() || flock(lock, LOCK_EX | LOCK_NB) != 0) {
    return false;
  }
  for (int attempt = 0; attempt < 2; ++attempt) {
    KeyFileSnapshot original;
    if (!readKeyFileSnapshot(target, original)) {
      return false;
    }

    // Any destructor retry can only modify the temporary file.
    std::string staged = directory + ".colorer.XXXXXX";
    FDScope snapshot(mkstemp(staged.data()));
    if (!snapshot.Valid()) {
      return false;
    }
    UnlinkScope cleanup(staged);
    if (WriteAll(snapshot, original.contents.data(), original.contents.size()) != original.contents.size() ||
        (original.exists && fchmod(snapshot, (original.version.st_mode | 0600) & 0777) != 0)) {
      return false;
    }
    snapshot.CheckedClose();
    {
      KeyFileHelper file(staged, KeyFileReadMode::Strict);
      if (!file.IsLoaded()) {
        return false;
      }
      update(file);
      if (!file.Save(false)) {
        return false;
      }
    }

    if (!original.exists) {
      if (os_call_int(link, staged.c_str(), target.c_str()) == 0) {
        return true;
      }
      if (errno == EEXIST) {
        continue; // Merge with the file the other writer created.
      }
      return false;
    }

    struct stat current {};
    if (lstat(target.c_str(), &current) != 0 || !sameFileVersion(original.version, current) ||
        os_call_int(rename, staged.c_str(), target.c_str()) != 0) {
      return false;
    }
    cleanup = "";
    return true;
  }
  return false;
}

bool saveKeyFileOption(const std::string& path, const std::string& section,
                       const std::string& name, const std::optional<std::string>& value)
{
  return updateKeyFile(path, [&](KeyFileHelper& file) {
    if (value) {
      file.SetString(section, name, *value);
    }
    else {
      file.RemoveKey(section, name);
      if (const auto* options = file.GetSectionValues(section); options && options->empty()) {
        file.RemoveSection(section);
      }
    }
  });
}

}

FarEditorSet::FarEditorSet()
{
  settingsIni = InMyConfig("plugins/colorer/config.ini");
  spellingIni = InMyConfig("plugins/colorer/spelling.ini");
  applySpellingSettings(KeyFileValues{});
  ReloadBase();
}

FarEditorSet::~FarEditorSet()
{
  dropAllEditors(false);
  farViewerInstances.clear();
}

void FarEditorSet::openMenu(bool fullMenu)
{
  const std::array<int, 12> iMenuItems {
      mListTypes,    mMatchPair,      mSelectBlock, mSelectPair,      mListFunctions, mFindErrors,
      mSelectRegion, mLocateFunction, -1,           mUpdateHighlight, mReloadBase,    mConfigure};

  try {
    FarMenuItem menuElements[6] {};
    if (!Opt.rEnabled) {
      menuElements[0].Text = GetMsg(mConfigure);
      menuElements[0].Selected = 1;

      if (Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE, GetMsg(mName), nullptr, L"menu",
                    nullptr, nullptr, menuElements, 1) == 0)
      {
        ReadSettings();
        configure(true);
      }

      return;
    }

    if (!fullMenu) {
      std::wstring buf1 = GetMsg(mViewerColoring);
      buf1 += L" ";
      buf1 += GetMsg(mViewerColoringDisabled);
      std::wstring buf2 = GetMsg(mViewerColoring);
      buf2 += L" ";
      buf2 += GetMsg(mViewerColoringQuickView);
      std::wstring buf3 = GetMsg(mViewerColoring);
      buf3 += L" ";
      buf3 += GetMsg(mViewerColoringAll);
      menuElements[0].Text = buf1.c_str();
      menuElements[1].Text = buf2.c_str();
      menuElements[2].Text = buf3.c_str();
      menuElements[Opt.viewerColoring].Checked = 1;
      menuElements[3].Separator = 1;
      menuElements[4].Text = GetMsg(mReloadBase);
      menuElements[5].Text = GetMsg(mConfigure);
      menuElements[0].Selected = 1;
      int res = Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE, GetMsg(mName), nullptr,
                          L"menu", nullptr, nullptr, menuElements, 6);
      switch (res) {
        case 0:
        case 1:
        case 2:
          if (Opt.viewerColoring != res) {
            Opt.viewerColoring = res;
            farViewerInstances.clear();
          }
          break;
        case 4:
          ReloadBase();
          break;
        case 5:
          configure(true);
          break;
      }
      return;
    }

    FarMenuItemEx editorMenu[iMenuItems.size()] {};
    for (size_t i = 0; i < iMenuItems.size(); ++i) {
      const int action = iMenuItems[i];
      if (action == -1) {
        editorMenu[i].Flags = MIF_SEPARATOR;
      }
      else {
        editorMenu[i].Text = GetMsg(action);
      }
    }

    editorMenu[0].Flags |= MIF_SELECTED;

    FarEditor* editor = getCurrentEditor();
    if (!editor) {
      throw Exception("Can't find current editor in array.");
    }
    int res = Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE | FMENU_USEEXT,
                        GetMsg(mName), nullptr, L"menu", nullptr, nullptr,
                        reinterpret_cast<const FarMenuItem*>(editorMenu), iMenuItems.size());
    switch (res < 0 ? -1 : iMenuItems[res]) {
      case mListTypes:
        chooseType();
        break;
      case mMatchPair:
        editor->matchPair();
        break;
      case mSelectBlock:
        editor->selectBlock();
        break;
      case mSelectPair:
        editor->selectPair();
        break;
      case mListFunctions:
        editor->listFunctions();
        break;
      case mFindErrors:
        editor->listErrors();
        break;
      case mSelectRegion:
        editor->selectRegion();
        break;
      case mLocateFunction:
        editor->locateFunction();
        break;
      case mUpdateHighlight:
        editor->updateHighlighting();
        break;
      case mReloadBase:
        ReloadBase();
        break;
      case mConfigure:
        configure(true);
        break;
    }
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());
    UnicodeString msg("openMenu: ");
    msg.append(e.what());
    showExceptionMessage(&msg);
    disableColorer();
  }
}

void FarEditorSet::openSpellingMenu()
{
  if (!Opt.rEnabled) {
    openMenu();
    return;
  }

  try {
    auto* editor = getCurrentEditor();
    if (!editor) {
      editor = addCurrentEditor();
    }

    const auto prepareSpelling = [this, editor](const std::wstring& path) {
      if (isSpellingExcluded(path)) {
        spellChecker.prepare(Opt.spellLanguage, true);
      }
      else {
        syncSpellFileOptions(*editor, path);
        editor->prepareSpelling();
      }
    };
    const auto checked = [](bool enabled) -> DWORD { return enabled ? MIF_CHECKED : MIF_NONE; };
    // Space and Insert toggle the checkboxes and leave the menu open. Enter toggles and closes it.
    const int breakKeys[] = {VK_SPACE, VK_INSERT, 0};
    int selected = -1;

    while (true) {
      if (!readSpellingSettings()) {
        editor->showSpellMessage(mSpellSettingsReadFailed, MB2Wide(spellingIni.c_str()).c_str());
        return;
      }
      const auto path = getCurrentFilePath();
      const bool excluded = isSpellingExcluded(path);
      if (!excluded) {
        syncSpellFileOptions(*editor, path);
      }
      const bool canCorrect = Opt.spellingEnabled && !excluded;
      const DWORD fileFlags = excluded ? MIF_DISABLE : MIF_NONE;
      const bool plainText = !excluded && editor->getSpellAsPlainText();
      const struct {
        int message;
        DWORD flags;
        bool toggle = false;
      } actions[] = {
          {mSpellCorrect, canCorrect ? MIF_NONE : MIF_DISABLE},
          {mSpellThisFileGroup, MIF_SEPARATOR},
          {mSpellPlainText, fileFlags | checked(plainText), true},
          {mSpellLanguage, fileFlags},
          {mSpellAllFilesGroup, MIF_SEPARATOR},
          {mSpellEnable, checked(Opt.spellingEnabled), true},
          {mSpellLive, checked(Opt.liveSpelling) | (Opt.spellingEnabled ? MIF_NONE : MIF_DISABLE), true},
          {mSpellStringLiterals, checked(Opt.checkStringLiterals), true},
          {mSpellDefaultLanguage, MIF_NONE},
          {mSpellExcludeMask, MIF_NONE},
      };
      const int defaultAction = canCorrect ? mSpellCorrect : mSpellEnable;
      const int selectedAction = selected >= 0 && !(actions[selected].flags & (MIF_DISABLE | MIF_SEPARATOR))
          ? actions[selected].message : defaultAction;
      std::array<FarMenuItemEx, std::size(actions)> menu {};
      for (size_t i = 0; i < menu.size(); ++i) {
        menu[i].Flags = actions[i].flags | (actions[i].message == selectedAction ? MIF_SELECTED : MIF_NONE);
        menu[i].Text = GetMsg(actions[i].message);
      }

      const auto* status = excluded || canCorrect ? spellingMenuStatus(*editor, excluded) : nullptr;
      int breakCode = -1;
      const int choice = Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE | FMENU_USEEXT,
                                   GetMsg(mSpellTitle), status, L"spellcheck",
                                   breakKeys, &breakCode, reinterpret_cast<const FarMenuItem*>(menu.data()),
                                   menu.size());
      if (choice < 0 || static_cast<size_t>(choice) >= menu.size()) {
        return;
      }

      selected = choice;
      if (path != getCurrentFilePath()) {
        continue;
      }
      const bool keepOpen = breakCode >= 0;
      const auto& action = actions[choice];
      if ((action.flags & (MIF_DISABLE | MIF_SEPARATOR)) || (keepOpen && !action.toggle)) {
        if (keepOpen) {
          continue;
        }
        return;
      }

      bool changed;
      switch (action.message) {
        case mSpellCorrect:
          if (!readSpellingSettings() || !Opt.spellingEnabled || isSpellingExcluded(path)) {
            continue;
          }
          syncSpellFileOptions(*editor, path);
          editor->correctSpelling();
          return;
        case mSpellPlainText:
          changed = togglePlainTextSpelling(*editor, path);
          break;
        case mSpellEnable:
          changed = toggleSpellingSetting(*editor, Opt.spellingEnabled, cRegSpellingEnabled);
          if (changed && readSpellingSettings() && Opt.spellingEnabled) {
            prepareSpelling(path);
          }
          break;
        case mSpellLive:
          changed = toggleSpellingSetting(*editor, Opt.liveSpelling, cRegLiveSpelling);
          if (changed && readSpellingSettings() && Opt.spellingEnabled && Opt.liveSpelling) {
            prepareSpelling(path);
          }
          break;
        case mSpellStringLiterals:
          changed = toggleSpellingSetting(*editor, Opt.checkStringLiterals, cRegSpellStringLiterals);
          break;
        case mSpellLanguage:
          chooseSpellLanguage(*editor, &path);
          continue;
        case mSpellDefaultLanguage:
          chooseSpellLanguage(*editor, nullptr);
          continue;
        case mSpellExcludeMask:
          configureSpellExclusions(*editor);
          continue;
        default:
          return;
      }
      if (changed) {
        Info.EditorControl(ECTL_REDRAW, nullptr);
      }
      if (!keepOpen) {
        return;
      }
    }
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());
    UnicodeString msg("openSpellingMenu: ");
    msg.append(e.what());
    showExceptionMessage(&msg);
    disableColorer();
  }
}

const wchar_t* FarEditorSet::spellingMenuStatus(const FarEditor& editor, bool excluded) const
{
  if (excluded) {
    return GetMsg(mSpellExcludedByMask);
  }
  if (!Opt.spellingEnabled) {
    return nullptr;
  }
  switch (editor.spellingStatus()) {
    case SpellChecker::Status::Ready:
      return spellChecker.unavailableDictionaries().empty() ? nullptr : GetMsg(mSpellPartialStatus);
    case SpellChecker::Status::LibraryUnavailable:
      return GetMsg(mSpellLibraryStatus);
    case SpellChecker::Status::DictionaryUnavailable:
      return GetMsg(mSpellDictionaryStatus);
  }
  return nullptr;
}

bool FarEditorSet::togglePlainTextSpelling(FarEditor& editor, const std::wstring& path)
{
  const bool enabled = !editor.getSpellAsPlainText();
  const auto section = spellFileSection(path);
  if (section.empty()) {
    editor.setSpellAsPlainText(enabled);
    return true;
  }
  return saveSpellOption(editor, section, cSpellFilePlainText,
                         enabled ? std::optional<std::string>("1") : std::nullopt);
}

bool FarEditorSet::toggleSpellingSetting(FarEditor& editor, bool option, const char* key)
{
  return saveSpellOption(editor, cSectionName, key, option ? "0" : "1");
}

bool FarEditorSet::saveSpellOption(const FarEditor& editor, const std::string& section, const char* key,
                                   const std::optional<std::string>& value) const
{
  if (saveKeyFileOption(spellingIni, section, key, value)) {
    return true;
  }
  editor.showSpellMessage(settingsSaveError(spellingIni), MB2Wide(spellingIni.c_str()).c_str());
  return false;
}

void FarEditorSet::configureSpellExclusions(FarEditor& editor)
{
  // InputBox has no plugin number, so qualify the help topic with the module path.
  const auto helpTopic = std::wstring(L"<") + Info.ModuleName + L">spellcheck??Exclusions";
  auto mask = Opt.spellExcludeMask;
  std::wstring input(std::max<size_t>(4096, mask.size() + 1), L'\0');
  while (Info.InputBox(GetMsg(mSpellExcludeMaskTitle), GetMsg(mSpellExcludeMaskPrompt), nullptr,
                       mask.c_str(), input.data(), static_cast<int>(input.size() - 1), helpTopic.c_str(),
                       FIB_ENABLEEMPTY | FIB_BUTTONS)) {
    mask = trim(input.data());
    if (mask.empty() ||
        FSF.ProcessName(mask.c_str(), nullptr, 0, PN_CHECKMASK | PN_SHOWERRORMESSAGE)) {
      if (mask != Opt.spellExcludeMask &&
          saveSpellOption(editor, cSectionName, cRegSpellExcludeMask, StrWide2MB(mask))) {
        Info.EditorControl(ECTL_REDRAW, nullptr);
      }
      return;
    }
  }
}

void FarEditorSet::chooseSpellLanguage(FarEditor& editor, const std::wstring* path)
{
  const bool forFile = path != nullptr;
  const auto current = forFile ? editor.getSpellLanguageOverride() : Opt.spellLanguage;
  const auto status = spellChecker.prepare(current.empty() ? Opt.spellLanguage : current, true);
  auto tags = spellChecker.listDictionaries();
  const auto& unavailable = spellChecker.unavailableDictionaries();
  const bool systemLocale = current == SpellChecker::SystemLocale;
  const auto explicitTags = systemLocale ? std::vector<std::string>{} : SpellChecker::dictionaryTags(current);
  // Keep saved choices visible even if their providers are temporarily unavailable.
  tags.insert(tags.end(), explicitTags.begin(), explicitTags.end());
  tags.insert(tags.end(), unavailable.begin(), unavailable.end());
  std::sort(tags.begin(), tags.end());
  tags.erase(std::unique(tags.begin(), tags.end()), tags.end());
  constexpr int locale = 0;
  constexpr int inherit = 1;
  constexpr int firstDictionary = 3;
  const int breakKeys[] = {VK_SPACE, 0};
  std::vector<FarMenuItemEx> items(firstDictionary + tags.size());
  const auto dictionaryLabel = [](const wchar_t* title, const std::string& language) {
    std::wstring names;
    for (const auto& tag : SpellChecker::dictionaryTags(language)) {
      if (!names.empty()) {
        names += L", ";
      }
      names += MB2Wide(tag.c_str());
    }
    return std::wstring(title) + L" (" + names + L")";
  };
  const auto localeLabel = dictionaryLabel(GetMsg(mSpellSystemLocale), SpellChecker::SystemLocale);
  const auto defaultLabel = dictionaryLabel(GetMsg(mSpellUseDefault), Opt.spellLanguage);
  const bool inheritsDefault = !systemLocale && explicitTags.empty();
  items[locale] = {systemLocale ? MIF_CHECKED : MIF_NONE, localeLabel.c_str(), 0, 0, 0};
  items[inherit] = {forFile ? (inheritsDefault ? MIF_CHECKED : MIF_NONE) : MIF_HIDDEN,
                    defaultLabel.c_str(), 0, 0, 0};
  items[firstDictionary - 1].Flags = MIF_SEPARATOR;
  int cursor = forFile && current.empty() ? inherit : locale;
  std::vector<std::wstring> labels;
  labels.reserve(tags.size());
  for (size_t i = 0; i < tags.size(); ++i) {
    const auto& tag = tags[i];
    auto& label = labels.emplace_back(MB2Wide(tag.c_str()));
    if (std::find(unavailable.begin(), unavailable.end(), tag) != unavailable.end()) {
      label += L" ";
      label += GetMsg(mSpellUnavailableLabel);
    }
    const int row = firstDictionary + static_cast<int>(i);
    items[row].Text = label.c_str();
    if (std::find(explicitTags.begin(), explicitTags.end(), tag) != explicitTags.end()) {
      items[row].Flags = MIF_CHECKED;
      if (cursor < firstDictionary) {
        cursor = row;
      }
    }
  }

  const auto checkOnly = [&](int row) {
    for (auto& item : items) {
      item.Flags &= ~MIF_CHECKED;
    }
    items[row].Flags |= MIF_CHECKED;
  };
  bool usedSpace = false;
  while (true) {
    items[cursor].Flags |= MIF_SELECTED;
    int breakCode = -1;
    const int choice = Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE | FMENU_USEEXT,
                                 GetMsg(forFile ? mSpellFileTitle : mSpellDefaultTitle),
                                 GetMsg(status == SpellChecker::Status::LibraryUnavailable ?
                                        mSpellLibraryStatus : mSpellLanguagePrompt),
                                 L"spellcheck", breakKeys, &breakCode,
                                 reinterpret_cast<const FarMenuItem*>(items.data()), items.size());
    items[cursor].Flags &= ~MIF_SELECTED;
    if (choice < 0) {
      return;
    }
    if (breakCode == -1) {
      if (!usedSpace) {
        if (items[choice].Flags & MIF_CHECKED) {
          Info.EditorControl(ECTL_REDRAW, nullptr);
          return;
        }
        checkOnly(choice);
      }
      break;
    }
    usedSpace = true;
    cursor = choice;
    if (choice < firstDictionary) {
      checkOnly(choice);
    }
    else {
      items[locale].Flags &= ~MIF_CHECKED;
      items[inherit].Flags &= ~MIF_CHECKED;
      items[choice].Flags ^= MIF_CHECKED;
      if (std::none_of(items.begin() + firstDictionary, items.end(),
                       [](const FarMenuItemEx& item) { return item.Flags & MIF_CHECKED; })) {
        items[forFile ? inherit : locale].Flags |= MIF_CHECKED;
      }
    }
  }

  std::string language;
  if (items[locale].Flags & MIF_CHECKED) {
    language = SpellChecker::SystemLocale;
  }
  for (size_t i = 0; i < tags.size(); ++i) {
    if (items[firstDictionary + i].Flags & MIF_CHECKED) {
      if (!language.empty()) {
        language += ',';
      }
      language += tags[i];
    }
  }
  if (forFile && *path != getCurrentFilePath()) {
    return;
  }
  if (language != current) {
    if (forFile) {
      const auto section = spellFileSection(*path);
      if (section.empty()) {
        editor.setSpellLanguageOverride(language);
      }
      else if (!saveSpellOption(editor, section, cSpellFileDictionaries,
                                language.empty() ? std::nullopt : std::optional(language))) {
        return;
      }
    }
    else if (!saveSpellOption(editor, cSectionName, cRegSpellLanguage, language)) {
      return;
    }
  }
  if (readSpellingSettings()) {
    if (forFile) {
      syncSpellFileOptions(editor, *path);
    }
    const auto& selectedLanguage = forFile ? editor.getSpellLanguageOverride() : Opt.spellLanguage;
    spellChecker.prepare(selectedLanguage.empty() ? Opt.spellLanguage : selectedLanguage, true);
  }
  Info.EditorControl(ECTL_REDRAW, nullptr);
}

int FarEditorSet::getCountFileTypeAndGroup() const
{
  int num = 0;
  UnicodeString group;
  FileType* type = nullptr;
  auto& hrcParser = parserFactory->getHrcLibrary();

  for (int idx = 0;; idx++, num++) {
    type = hrcParser.enumerateFileTypes(idx);

    if (type == nullptr) {
      break;
    }

    if (group.compare(type->getGroup()) != 0) {
      num++;
    }

    group = type->getGroup();
  }
  return num;
}

FileType* FarEditorSet::getFileTypeByIndex(int idx) const
{
  FileType* type = nullptr;
  UnicodeString group;
  auto& hrcParser = parserFactory->getHrcLibrary();
  for (int i = 0; idx >= 0; idx--, i++) {
    type = hrcParser.enumerateFileTypes(i);

    if (!type) {
      break;
    }

    if (group.compare(type->getGroup()) != 0) {
      idx--;
    }
    group = type->getGroup();
  }

  return type;
}

void FarEditorSet::FillTypeMenu(ChooseTypeMenu* Menu, const FileType* CurFileType) const
{
  UnicodeString group = DAutodetect;
  FileType* type = nullptr;
  auto& hrcParser = parserFactory->getHrcLibrary();

  if (!CurFileType) {
    Menu->SetSelected(1);
  }

  for (int idx = 0;; idx++) {
    type = hrcParser.enumerateFileTypes(idx);

    if (type == nullptr) {
      break;
    }

    if (group.compare(type->getGroup()) != 0) {
      Menu->AddGroup(UStr::to_stdwstr(type->getGroup()).c_str());
      group = type->getGroup();
    }

    int i;
    const UnicodeString* v = type->getParamValue(DFavorite);
    if (v && v->equals(&DTrue))
      i = Menu->AddFavorite(type);
    else
      i = Menu->AddItem(type);
    if (type == CurFileType) {
      Menu->SetSelected(i);
    }
  }
}

inline wchar_t __cdecl Upper(wchar_t Ch)
{
  WINPORT(CharUpperBuff)(&Ch, 1);
  return Ch;
}

LONG_PTR WINAPI KeyDialogProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2)
{
  int key = Param2;

  if (Msg == DN_KEY && key != KEY_F1) {
    if (key == KEY_ESC || key == KEY_ENTER || key == KEY_NUMENTER) {
      return FALSE;
    }

    if (key > 31) {
      wchar_t wkey[2];

      if (key > 128) {
        FSF.FarKeyToName(key, wkey, 2);
        wchar_t* c = FSF.XLat(wkey, 0, 1, 0);
        key = FSF.FarNameToKey(c);
      }

      if (key < 0xFFFF)
        key = Upper((wchar_t) (key & 0x0000FFFF)) | (key & (~0x0000FFFF));

      if ((key >= 48 && key <= 57) || (key >= 65 && key <= 90)) {
        FSF.FarKeyToName(key, wkey, 2);
        Info.SendDlgMessage(hDlg, DM_SETTEXTPTR, 2, (LONG_PTR) wkey);
      }
      return TRUE;
    }
  }

  return Info.DefDlgProc(hDlg, Msg, Param1, Param2);
}

void FarEditorSet::chooseType()
{
  FarEditor* fe = getCurrentEditor();
  if (!fe) {
    return;
  }

  ChooseTypeMenu menu(GetMsg(mAutoDetect), GetMsg(mFavorites));
  FillTypeMenu(&menu, fe->getFileType());

  wchar_t bottom[20];
  swprintf(bottom, 20, GetMsg(mTotalTypes), parserFactory->getHrcLibrary().getFileTypesCount());
  int BreakKeys[4] = {VK_INSERT, VK_DELETE, VK_F4, 0};
  int BreakCode;
  while (true) {
    int i =
        Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE | FMENU_AUTOHIGHLIGHT | FMENU_USEEXT,
                  GetMsg(mSelectSyntax), bottom, L"filetypechoose", BreakKeys, &BreakCode,
                  (const struct FarMenuItem*) menu.getItems(), menu.getItemsCount());

    if (i >= 0) {
      if (BreakCode == 0) {
        if (i != 0 && !menu.IsFavorite(i)) {
          auto f = menu.GetFileType(i);
          menu.MoveToFavorites(i);
          addParamAndValue(f, DFavorite, DTrue);
        }
        else {
          menu.SetSelected(i);
        }
      }
      else if (BreakCode == 1) {
        if (i != 0 && menu.IsFavorite(i))
          menu.DelFromFavorites(i);
        else
          menu.SetSelected(i);
      }
      else if (BreakCode == 2) {
        if (i == 0) {
          menu.SetSelected(i);
          continue;
        }

        std::array<FarDialogItem, 3> KeyAssignDlgData {
            {
             {DI_DOUBLEBOX, 3, 1, 30, 4, 0, {}, 0, 0, GetMsg(mKeyAssignDialogTitle), 0},
             {DI_TEXT, -1, 2, 0, 2, 0, {}, 0, 0, GetMsg(mKeyAssignTextTitle), 0},
             {DI_EDIT, 5, 3, 28, 3, 0, {}, 0, 0, L"", 0},
             }
        };

        const UnicodeString* v = menu.GetFileType(i)->getParamValue(DHotkey);
        if (v && v->length()) {
          KeyAssignDlgData[2].PtrData = v->getWChars();
        }

        HANDLE hDlg =
            Info.DialogInit(Info.ModuleNumber, -1, -1, 34, 6, L"keyassign", KeyAssignDlgData.data(),
                            KeyAssignDlgData.size(), 0, 0, KeyDialogProc, (LONG_PTR) this);
        int res = Info.DialogRun(hDlg);

        if (res != -1) {
          KeyAssignDlgData[2].PtrData =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, 2, 0));
          const auto ftype = menu.GetFileType(i);
          auto param_name = UnicodeString(DHotkey);
          auto hotkey = UnicodeString(KeyAssignDlgData[2].PtrData);
          addParamAndValue(ftype, param_name, hotkey);
          menu.RefreshItemCaption(i);
        }
        menu.SetSelected(i);
        Info.DialogFree(hDlg);
      }
      else {
        if (i == 0) {
          const auto s = getCurrentFileName();
          fe->chooseFileType(s.get());
          break;
        }
        fe->setFileType(menu.GetFileType(i));
        break;
      }
    }
    else
      break;
  }

  FarHrcSettings p(this, parserFactory.get());
  p.writeUserProfile();
}

const UnicodeString* FarEditorSet::getHRDescription(const UnicodeString& name,
                                                    const UnicodeString& _hrdClass) const
{
  const UnicodeString* descr = nullptr;
  if (parserFactory) {
    const HrdNode& node = parserFactory->getHrdNode(_hrdClass, name);
    descr = &node.hrd_description;
  }

  if (descr == nullptr) {
    descr = &name;
  }

  return descr;
}

LONG_PTR WINAPI SettingDialogProc(HANDLE hDlg, int Msg, int Param1, LONG_PTR Param2)
{
  FarEditorSet* fes = (FarEditorSet*) Info.SendDlgMessage(hDlg, DM_GETDLGDATA, 0, 0);

  switch (Msg) {
    case DN_BTNCLICK:
      switch (Param1) {
        case IDX_HRD_SELECT: {
          fes->sTempHrdName = std::make_unique<UnicodeString>(
              *fes->chooseHRDName(fes->sTempHrdName.get(), DConsole));

          const UnicodeString* descr = fes->getHRDescription(*fes->sTempHrdName, DConsole);
          Info.SendDlgMessage(hDlg, DM_SETTEXTPTR, IDX_HRD_SELECT, (LONG_PTR) descr->getWChars());
          return true;
        }
        case IDX_HRD_SELECT_TM: {
          fes->sTempHrdNameTm =
              std::make_unique<UnicodeString>(*fes->chooseHRDName(fes->sTempHrdNameTm.get(), DRgb));

          const UnicodeString* descr = fes->getHRDescription(*fes->sTempHrdNameTm, DRgb);
          Info.SendDlgMessage(hDlg, DM_SETTEXTPTR, IDX_HRD_SELECT_TM,
                              (LONG_PTR) descr->getWChars());
          return true;
        }
        case IDX_RELOAD_ALL: {
          Info.SendDlgMessage(hDlg, DM_SHOWDIALOG, false, 0);
          const wchar_t* catalog =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_CATALOG_EDIT, 0));
          const wchar_t* userhrd =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRD_EDIT, 0));
          const wchar_t* userhrc =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRC_EDIT, 0));
          const wchar_t* userhrc_settings = trim((wchar_t*) Info.SendDlgMessage(
              hDlg, DM_GETCONSTTEXTPTR, IDX_USER_HRC_SETTINGS_EDIT, 0));
          bool trumod = Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_TRUEMOD, 0) &&
              fes->checkConsoleExtendedColors();
          fes->TestLoadBase(catalog, userhrd, userhrc, userhrc_settings, true,
                            trumod ? FarEditorSet::HRCM_BOTH : FarEditorSet::HRCM_CONSOLE);
          Info.SendDlgMessage(hDlg, DM_SHOWDIALOG, true, 0);
          return true;
        }
        case IDX_HRC_SETTING: {
          fes->configureHrc();
          return true;
        }
        case IDX_OK:
          const wchar_t* temp =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_CATALOG_EDIT, 0));
          const wchar_t* userhrd =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRD_EDIT, 0));
          const wchar_t* userhrc =
              trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRC_EDIT, 0));
          const wchar_t* userhrc_settings = trim((wchar_t*) Info.SendDlgMessage(
              hDlg, DM_GETCONSTTEXTPTR, IDX_USER_HRC_SETTINGS_EDIT, 0));
          bool trumod = Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_TRUEMOD, 0) &&
              fes->checkConsoleExtendedColors();
          int k = (int) Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_ENABLED, 0);

          if (fes->GetCatalogPath()->compare(UnicodeString(temp)) ||
              fes->GetUserHrdPath()->compare(UnicodeString(userhrd)) ||
              (!fes->GetPluginStatus() && k) || (trumod == true))
          {
            if (fes->TestLoadBase(temp, userhrd, userhrc, userhrc_settings, false,
                                  trumod ? FarEditorSet::HRCM_BOTH : FarEditorSet::HRCM_CONSOLE))
            {
              return false;
            }
            else {
              return true;
            }
          }

          return false;
      }
  }

  return Info.DefDlgProc(hDlg, Msg, Param1, Param2);
}

void FarEditorSet::configure(bool fromEditor)
{
  try {
    std::array<FarDialogItem, 29> fdi {
        {
         {DI_DOUBLEBOX, 3, 1, 55, 24, 0, {}, 0, 0, L"", 0},            //  IDX_BOX,
            {DI_CHECKBOX, 5, 2, 0, 0, TRUE, {}, 0, 0, L"", 0},            //  IDX_DISABLED,
            {DI_CHECKBOX, 5, 3, 0, 0, FALSE, {}, DIF_3STATE, 0, L"", 0},  //  IDX_CROSS,
            {DI_CHECKBOX, 5, 4, 0, 0, FALSE, {}, 0, 0, L"", 0},           //  IDX_PAIRS,
            {DI_CHECKBOX, 5, 5, 0, 0, FALSE, {}, 0, 0, L"", 0},           //  IDX_SYNTAX,
            {DI_CHECKBOX, 5, 6, 0, 0, FALSE, {}, 0, 0, L"", 0},           //  IDX_OLDOUTLINE,
            {DI_CHECKBOX, 5, 7, 0, 0, TRUE, {}, 0, 0, L"", 0},            //  IDX_CHANGE_BG,
            {DI_TEXT, 5, 8, 0, 8, FALSE, {}, 0, 0, L"", 0},               //  IDX_HRD,
            {DI_BUTTON, 20, 8, 0, 0, FALSE, {}, 0, 0, L"", 0},            //  IDX_HRD_SELECT,
            {DI_TEXT, 5, 9, 0, 9, FALSE, {}, 0, 0, L"", 0},               //  IDX_CATALOG,
            {DI_EDIT,
             6,
             10,
             52,
             5,
             FALSE,
             {(DWORD_PTR) L"catalog"},
             DIF_HISTORY,
             0,
             L"",
             0},                                               //  IDX_CATALOG_EDIT
            {DI_TEXT, 5, 11, 0, 11, FALSE, {}, 0, 0, L"", 0},  //  IDX_USERHRC,
            {DI_EDIT,
             6,
             12,
             52,
             5,
             FALSE,
             {(DWORD_PTR) L"userhrc"},
             DIF_HISTORY,
             0,
             L"",
             0},                                               //  IDX_USERHRC_EDIT
            {DI_TEXT, 5, 13, 0, 13, FALSE, {}, 0, 0, L"", 0},  //  IDX_USERHRD,
            {DI_EDIT,
             6,
             14,
             52,
             5,
             FALSE,
             {(DWORD_PTR) L"userhrd"},
             DIF_HISTORY,
             0,
             L"",
             0},                                               //  IDX_USERHRD_EDIT
            {DI_TEXT, 5, 15, 0, 15, FALSE, {}, 0, 0, L"", 0},  //  IDX_USER_HRC_SETTINGS,
            {DI_EDIT,
             6,
             16,
             52,
             5,
             FALSE,
             {(DWORD_PTR) L"userhrcset"},
             DIF_HISTORY,
             0,
             L"",
             0},                                                    //  IDX_USER_HRC_SETTINGS_EDIT
            {DI_TEXT, 5, 17, 0, 17, FALSE, {}, 0, 0, L"", 0},  //  IDX_VIEWER_COLORING_LABEL,
            {DI_COMBOBOX, 25, 17, 52, 17, FALSE, {}, DIF_LISTWRAPMODE | DIF_DROPDOWNLIST, 0, L"",
             0},                                                    // IDX_VIEWER_COLORING,
            {DI_SINGLEBOX, 4, 18, 54, 18, TRUE, {}, 0, 0, L"", 0},  //  IDX_TM_BOX,
            {DI_CHECKBOX, 5, 19, 0, 0, TRUE, {}, 0, 0, L"", 0},     //  IDX_TRUEMOD,
            {DI_TEXT, 20, 19, 0, 19, TRUE, {}, 0, 0, L"", 0},       //  IDX_TMMESSAGE,
            {DI_TEXT, 5, 20, 0, 20, FALSE, {}, 0, 0, L"", 0},       //  IDX_HRD_TM,
            {DI_BUTTON, 20, 20, 0, 0, FALSE, {}, 0, 0, L"", 0},     //  IDX_HRD_SELECT_TM,
            {DI_SINGLEBOX, 4, 21, 54, 21, TRUE, {}, 0, 0, L"", 0},  //  IDX_TM_BOX_OFF,
            {DI_BUTTON, 5, 22, 0, 0, FALSE, {}, 0, 0, L"", 0},      //  IDX_RELOAD_ALL,
            {DI_BUTTON, 30, 22, 0, 0, FALSE, {}, 0, 0, L"", 0},     //  IDX_HRC_SETTING,
            {DI_BUTTON, 35, 23, 0, 0, FALSE, {}, 0, TRUE, L"", 0},  //  IDX_OK,
            {DI_BUTTON, 45, 23, 0, 0, FALSE, {}, 0, 0, L"", 0}      //  IDX_CANCEL,
        }
    };  // type, x1, y1, x2, y2, focus, sel, fl, def, data, maxlen

    fdi[IDX_BOX].PtrData = GetMsg(mSetup);
    fdi[IDX_ENABLED].PtrData = GetMsg(mTurnOff);
    fdi[IDX_ENABLED].Param.Selected = Opt.rEnabled;
    fdi[IDX_TRUEMOD].PtrData = GetMsg(mTrueMod);
    fdi[IDX_TRUEMOD].Param.Selected = Opt.TrueModOn;
    fdi[IDX_CROSS].PtrData = GetMsg(mCross);
    fdi[IDX_CROSS].Param.Selected = Opt.drawCross;
    fdi[IDX_PAIRS].PtrData = GetMsg(mPairs);
    fdi[IDX_PAIRS].Param.Selected = Opt.drawPairs;
    fdi[IDX_SYNTAX].PtrData = GetMsg(mSyntax);
    fdi[IDX_SYNTAX].Param.Selected = Opt.drawSyntax;
    fdi[IDX_VIEWER_COLORING_LABEL].PtrData = GetMsg(mViewerColoring);
    std::array<FarListItem, 3> viewerColoringItems {};
    viewerColoringItems[VIEWER_COLORING_DISABLED].Text = GetMsg(mViewerColoringDisabled);
    viewerColoringItems[VIEWER_COLORING_QUICK_VIEW].Text = GetMsg(mViewerColoringQuickView);
    viewerColoringItems[VIEWER_COLORING_ALL].Text = GetMsg(mViewerColoringAll);
    viewerColoringItems[Opt.viewerColoring].Flags = LIF_SELECTED;
    FarList viewerColoringList {viewerColoringItems.size(), viewerColoringItems.data()};
    fdi[IDX_VIEWER_COLORING].Param.ListItems = &viewerColoringList;
    fdi[IDX_OLDOUTLINE].PtrData = GetMsg(mOldOutline);
    fdi[IDX_OLDOUTLINE].Param.Selected = Opt.oldOutline;
    fdi[IDX_CATALOG].PtrData = GetMsg(mCatalogFile);
    fdi[IDX_CATALOG_EDIT].PtrData = Opt.catalogPath.getWChars();
    fdi[IDX_USERHRC].PtrData = GetMsg(mUserHrcFile);
    fdi[IDX_USERHRC_EDIT].PtrData = Opt.userHrcPath.getWChars();
    fdi[IDX_USERHRD].PtrData = GetMsg(mUserHrdFile);
    fdi[IDX_USERHRD_EDIT].PtrData = Opt.userHrdPath.getWChars();
    fdi[IDX_USER_HRC_SETTINGS].PtrData = GetMsg(mUserHrcSettings);
    fdi[IDX_USER_HRC_SETTINGS_EDIT].PtrData = Opt.userHrcSettingsPath.getWChars();
    fdi[IDX_HRD].PtrData = GetMsg(mHRDName);

    const UnicodeString* descr = nullptr;
    sTempHrdName = std::make_unique<UnicodeString>(Opt.hrdName);

    descr = getHRDescription(*sTempHrdName, DConsole);
    fdi[IDX_HRD_SELECT].PtrData = descr->getWChars();

    const UnicodeString* descr2 = nullptr;
    sTempHrdNameTm = std::make_unique<UnicodeString>(Opt.hrdNameTm);
    descr2 = getHRDescription(*sTempHrdNameTm, DRgb);

    fdi[IDX_HRD_TM].PtrData = GetMsg(mHRDNameTrueMod);
    fdi[IDX_HRD_SELECT_TM].PtrData = descr2->getWChars();
    fdi[IDX_CHANGE_BG].PtrData = GetMsg(mChangeBackgroundEditor);
    fdi[IDX_CHANGE_BG].Param.Selected = Opt.ChangeBgEditor;
    fdi[IDX_RELOAD_ALL].PtrData = GetMsg(mReloadAll);
    fdi[IDX_HRC_SETTING].PtrData = GetMsg(mUserHrcSetting);
    fdi[IDX_OK].PtrData = GetMsg(mOk);
    fdi[IDX_CANCEL].PtrData = GetMsg(mCancel);
    fdi[IDX_TM_BOX].PtrData = GetMsg(mTrueModSetting);

    if (!checkConsoleExtendedColors() && fromEditor) {
      fdi[IDX_HRD_SELECT_TM].Flags = DIF_DISABLE;
      fdi[IDX_TRUEMOD].Flags = DIF_DISABLE;
      fdi[IDX_TMMESSAGE].PtrData = GetMsg(mNoFarTM);
    }
    /*
     * Dialog activation
     */
    HANDLE hDlg = Info.DialogInit(Info.ModuleNumber, -1, -1, 58, 26, L"config", fdi.data(),
                                  fdi.size(), 0, 0, SettingDialogProc, (LONG_PTR) this);
    int i = Info.DialogRun(hDlg);

    if (i == IDX_OK) {
      const auto previous = Opt;
      fdi[IDX_CATALOG_EDIT].PtrData =
          trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_CATALOG_EDIT, 0));
      fdi[IDX_USERHRD_EDIT].PtrData =
          trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRD_EDIT, 0));
      fdi[IDX_USERHRC_EDIT].PtrData =
          trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USERHRC_EDIT, 0));
      fdi[IDX_USER_HRC_SETTINGS_EDIT].PtrData = trim(
          (wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_USER_HRC_SETTINGS_EDIT, 0));
      // check whether or not to reload the base
      int k = false;

      if (Opt.catalogPath.compare(UnicodeString(fdi[IDX_CATALOG_EDIT].PtrData)) ||
          Opt.userHrdPath.compare(UnicodeString(fdi[IDX_USERHRD_EDIT].PtrData)) ||
          Opt.userHrcPath.compare(UnicodeString(fdi[IDX_USERHRC_EDIT].PtrData)) ||
          Opt.userHrcSettingsPath.compare(UnicodeString(fdi[IDX_USER_HRC_SETTINGS_EDIT].PtrData)) ||
          Opt.hrdName.compare(*sTempHrdName) || Opt.hrdNameTm.compare(*sTempHrdNameTm))
      {
        k = true;
      }

      fdi[IDX_ENABLED].Param.Selected =
          (int) Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_ENABLED, 0);
      Opt.drawCross = (int) Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_CROSS, 0);
      Opt.drawPairs = !!Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_PAIRS, 0);
      Opt.drawSyntax = !!Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_SYNTAX, 0);
      Opt.viewerColoring = std::clamp(
          static_cast<int>(Info.SendDlgMessage(hDlg, DM_LISTGETCURPOS, IDX_VIEWER_COLORING, 0)),
          static_cast<int>(VIEWER_COLORING_DISABLED), static_cast<int>(VIEWER_COLORING_ALL));
      Opt.oldOutline = !!Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_OLDOUTLINE, 0);
      Opt.ChangeBgEditor = !!Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_CHANGE_BG, 0);
      Opt.TrueModOn = !!Info.SendDlgMessage(hDlg, DM_GETCHECK, IDX_TRUEMOD, 0);
      Opt.hrdName = UnicodeString(*sTempHrdName);
      Opt.hrdNameTm = UnicodeString(*sTempHrdNameTm);
      Opt.catalogPath = UnicodeString(fdi[IDX_CATALOG_EDIT].PtrData);
      Opt.userHrdPath = UnicodeString(fdi[IDX_USERHRD_EDIT].PtrData);
      Opt.userHrcPath = UnicodeString(fdi[IDX_USERHRC_EDIT].PtrData);
      Opt.userHrcSettingsPath = UnicodeString(fdi[IDX_USER_HRC_SETTINGS_EDIT].PtrData);

      Opt.rEnabled = fdi[IDX_ENABLED].Param.Selected || (!previous.rEnabled && k);
      if (!SaveSettings()) {
        Opt = previous;
        const auto path = MB2Wide(settingsIni.c_str());
        const wchar_t* items[] = {GetMsg(mName), GetMsg(settingsSaveError(settingsIni)), path.c_str()};
        Info.Message(Info.ModuleNumber, FMSG_MB_OK, L"config", items, std::size(items), 0);
      }
      else if (previous.rEnabled && !Opt.rEnabled) {
        disableColorer(false);
      }
      else if (Opt.rEnabled != previous.rEnabled || k || Opt.TrueModOn != previous.TrueModOn) {
        ReloadBase();
      }
      else {
        ApplySettingsToEditors();
        SetBgEditor();
      }
    }

    Info.DialogFree(hDlg);

  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());

    UnicodeString msg("configure: ");
    msg.append(UnicodeString(e.what()));
    showExceptionMessage(&msg);
    disableColorer();
  }
}

const UnicodeString* FarEditorSet::chooseHRDName(const UnicodeString* current,
                                                 const UnicodeString& _hrdClass) const
{
  if (parserFactory == nullptr) {
    return current;
  }

  std::vector<const HrdNode*> nodes = parserFactory->enumHrdInstances(_hrdClass);
  std::vector<const UnicodeString*> names;
  std::vector<FarMenuItem> menuElements;
  menuElements.resize(nodes.size());
  int i = 0;
  for (const auto node : nodes) {
    const UnicodeString* name = &node->hrd_name;
    const UnicodeString* descr = &node->hrd_description;

    names.push_back(name);
    if (!descr->length()) {
      descr = name;
    }

    menuElements[i].Text = descr->getWChars();

    if (current->equals(name)) {
      menuElements[i].Selected = 1;
    }
    i++;
  }

  const int result = Info.Menu(Info.ModuleNumber, -1, -1, 0, FMENU_WRAPMODE | FMENU_AUTOHIGHLIGHT,
                               GetMsg(mSelectHRD), nullptr, L"hrd", nullptr, nullptr,
                               menuElements.data(), menuElements.size());

  if (result == -1) {
    return current;
  }

  return &(parserFactory->getHrdNode(_hrdClass, *names[result]).hrd_name);
}

void FarEditorSet::onSynchroTick()
{
  if (!Opt.rEnabled) {
    return;
  }
  FarEditor* editor = getCurrentEditor();
  if (editor && editor->backgroundParseTick()) {
    colorerRequestSynchro();
  }
}

int FarEditorSet::editorInput(const INPUT_RECORD* ir)
{
  if (Opt.rEnabled) {
    FarEditor* editor = getCurrentEditor();
    if (editor) {
      return editor->editorInput(ir);
    }
  }
  return 0;
}

int FarEditorSet::editorEvent(int Event, void* Param)
{
  // check whether all the editors cleaned
  if (!Opt.rEnabled && !farEditorInstances.empty() && Event == EE_GOTFOCUS) {
    dropCurrentEditor(true);
    return 0;
  }

  if (!Opt.rEnabled) {
    return 0;
  }

  try {
    FarEditor* editor = nullptr;
    switch (Event) {
      case EE_REDRAW: {
        editor = getCurrentEditor();
        if (editor) {
          return editor->editorEvent(Event, Param, shouldUnderlineSpelling(*editor));
        }
        else {
          return 0;
        }
      }
      case EE_GOTFOCUS: {
        if (!getCurrentEditor()) {
          editor = addCurrentEditor();
          return editor->editorEvent(EE_REDRAW, EEREDRAW_CHANGE, shouldUnderlineSpelling(*editor));
        }
        return 0;
      }
      case EE_READ: {
        addCurrentEditor();
        return 0;
      }
      case EE_CLOSE: {
        auto it = farEditorInstances.find(*((int*) Param));
        if (it != farEditorInstances.end()) {
          farEditorInstances.erase(it);
        }
        return 0;
      }
    }
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());

    UnicodeString msg("editorEvent: ");
    msg.append(UnicodeString(e.what()));
    showExceptionMessage(&msg);
    disableColorer();
  }

  return 0;
}

int FarEditorSet::viewerEvent(int Event, void* Param)
{
  if (Event == VE_CLOSE) {
    if (Param) {
      farViewerInstances.erase(*static_cast<int*>(Param));
    }
    return 0;
  }

  if (!Opt.rEnabled || !Opt.drawSyntax || Opt.viewerColoring == VIEWER_COLORING_DISABLED ||
      !parserFactory || !regionMapper)
  {
    return 0;
  }

  try {
    ViewerInfo vi {sizeof(vi)};
    if (!Info.ViewerControl(VCTL_GETINFO, &vi)) {
      return 0;
    }
    if (Event == VE_READ) {
      farViewerInstances.erase(vi.ViewerID);
    }
    else if (Event == VE_REDRAW && !vi.CurMode.Hex && !vi.CurMode.Processed &&
             (Opt.viewerColoring == VIEWER_COLORING_ALL ||
              (Opt.viewerColoring == VIEWER_COLORING_QUICK_VIEW &&
               (vi.Options & VOPT_QUICKVIEW))))
    {
      auto& viewer = farViewerInstances[vi.ViewerID];
      if (!viewer) {
        viewer = std::make_unique<FarViewer>(&Info, parserFactory.get(), regionMapper.get(),
                                             useExtendedColors);
      }
      viewer->colorize(vi);
    }
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());
  }

  return 0;
}

bool FarEditorSet::TestLoadBase(const wchar_t* catalogPath, const wchar_t* userHrdPath,
                                const wchar_t* userHrcPath, const wchar_t* userHrcSettingsPath,
                                const int full, const HRC_MODE hrc_mode)
{
  bool res = true;
  const wchar_t* marr[2] = {GetMsg(mName), GetMsg(mReloading)};
  HANDLE scr = Info.SaveScreen(0, 0, -1, -1);
  Info.Message(Info.ModuleNumber, 0, nullptr, &marr[0], 2, 0);

  std::unique_ptr<ParserFactory> parserFactoryLocal;
  std::unique_ptr<StyledHRDMapper> regionMapperLocal;

  auto catalogPathS = PathToFullS(catalogPath, false);
  auto userHrdPathS = PathToFullS(userHrdPath, false);
  auto userHrcPathS = PathToFullS(userHrcPath, false);
  auto userHrcSettingsPathS = PathToFullS(userHrcSettingsPath, false);

  uUnicodeString tpath;
  if (!catalogPathS || !catalogPathS->length()) {
    tpath = GetConfigPath(UnicodeString(FarCatalogXml));
  }
  else {
    tpath = std::make_unique<UnicodeString>(*catalogPathS.get());
  }

  try {
    parserFactoryLocal = std::make_unique<ParserFactory>();
    FarHrcSettings p(this, parserFactoryLocal.get());
    p.applySettings(tpath.get(), userHrdPathS.get(), userHrcPathS.get(), userHrcSettingsPathS.get());

    if (hrc_mode == HRCM_CONSOLE || hrc_mode == HRCM_BOTH) {
      try {
        regionMapperLocal = parserFactoryLocal->createStyledMapper(&DConsole, sTempHrdName.get());
      } catch (ParserFactoryException& e) {
        COLORER_LOG_ERROR("%", e.what());
        regionMapperLocal = parserFactoryLocal->createStyledMapper(&DConsole, nullptr);
      }
      regionMapperLocal = nullptr;
    }

    if (hrc_mode == HRCM_RGB || hrc_mode == HRCM_BOTH) {
      try {
        regionMapperLocal = parserFactoryLocal->createStyledMapper(&DRgb, sTempHrdNameTm.get());
      } catch (ParserFactoryException& e) {
        COLORER_LOG_ERROR("%", e.what());
        regionMapperLocal = parserFactoryLocal->createStyledMapper(&DRgb, nullptr);
      }
    }
    Info.RestoreScreen(scr);
    if (full) {
      HrcLibrary& hrcLibraryLocal = parserFactoryLocal->getHrcLibrary();
      for (int idx = 0;; idx++) {
        FileType* type = hrcLibraryLocal.enumerateFileTypes(idx);

        if (type == nullptr) {
          break;
        }

        UnicodeString tname;

        tname.append(type->getGroup());
        tname.append(": ");

        tname.append(type->getDescription());
        marr[1] = tname.getWChars();
        scr = Info.SaveScreen(0, 0, -1, -1);
        Info.Message(Info.ModuleNumber, 0, nullptr, &marr[0], 2, 0);
        type->getBaseScheme();
        Info.RestoreScreen(scr);
      }
    }
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());
    auto error_mes = UnicodeString(e.what());
    showExceptionMessage(&error_mes);
    Info.RestoreScreen(scr);
    res = false;
  }

  return res;
}

void FarEditorSet::ReloadBase()
{
  ReadSettings();
  if (!Opt.rEnabled) {
    return;
  }

  const wchar_t* marr[2] = {GetMsg(mName), GetMsg(mReloading)};
  HANDLE scr = Info.SaveScreen(0, 0, -1, -1);
  Info.Message(Info.ModuleNumber, 0, nullptr, &marr[0], 2, 0);

  dropAllEditors(true);
  farViewerInstances.clear();
  regionMapper = nullptr;

  useExtendedColors = checkConsoleExtendedColors() && Opt.TrueModOn;
  if (useExtendedColors) {
    hrdClass = DRgb;
    hrdName = Opt.hrdNameTm;
  }
  else {
    hrdClass = DConsole;
    hrdName = Opt.hrdName;
  }

  try {
    parserFactory = std::make_unique<ParserFactory>();
    FarHrcSettings p(this, parserFactory.get());
    p.applySettings(sCatalogPathExp.get(), sUserHrdPathExp.get(), sUserHrcPathExp.get(),
                    sUserHrcSettingsPathExp.get());

    HrcLibrary& hrcLibrary = parserFactory->getHrcLibrary();
    defaultType = hrcLibrary.getFileType("default");

    try {
      regionMapper = parserFactory->createStyledMapper(&hrdClass, &hrdName);
    } catch (ParserFactoryException& e) {
      COLORER_LOG_ERROR("%", e.what());
      regionMapper = parserFactory->createStyledMapper(&hrdClass, nullptr);
    }
    // устанавливаем фон редактора при каждой перезагрузке схем.
    SetBgEditor();
  } catch (Exception& e) {
    COLORER_LOG_ERROR("%", e.what());
    auto error_mes = UnicodeString(e.what());
    showExceptionMessage(&error_mes);
    disableColorer();
  }

  Info.RestoreScreen(scr);
}

FarEditor* FarEditorSet::addCurrentEditor()
{
  if (viewFirst == 1) {
    viewFirst = 2;
    ReloadBase();
  }

  EditorInfo ei {};
  Info.EditorControl(ECTL_GETINFO, &ei);

  auto* editor = new FarEditor(&Info, parserFactory.get(), spellChecker, Opt.checkStringLiterals,
                               Opt.spellLanguage);
  farEditorInstances.emplace(ei.EditorID, editor);
  const auto path = getCurrentFilePath();
  const UnicodeString fullName(path.c_str());
  const UnicodeString name(fullName, fullName.lastIndexOf('/') + 1);
  editor->chooseFileType(&name);
  editor->setTrueMod(useExtendedColors);
  editor->setRegionMapper(regionMapper.get());
  editor->setDrawCross(Opt.drawCross);
  editor->setDrawPairs(Opt.drawPairs);
  editor->setDrawSyntax(Opt.drawSyntax);
  editor->setOutlineStyle(Opt.oldOutline);

  return editor;
}

uUnicodeString FarEditorSet::getCurrentFileName()
{
  const auto path = getCurrentFilePath();
  const UnicodeString fullName(path.c_str());
  return std::make_unique<UnicodeString>(fullName, fullName.lastIndexOf('/') + 1);
}

std::wstring FarEditorSet::getCurrentFilePath()
{
  const size_t size = Info.EditorControl(ECTL_GETFILENAME, nullptr);
  if (!size) {
    return {};
  }
  std::wstring path(size, L'\0');
  Info.EditorControl(ECTL_GETFILENAME, path.data());
  path.resize(size - 1);
  return path;
}

bool FarEditorSet::readSpellingSettings()
{
  try {
    struct stat entry {};
    if (lstat(spellingIni.c_str(), &entry) != 0) {
      if (errno != ENOENT) {
        return false;
      }
      if (spellingSettings) {
        applySpellingSettings(KeyFileValues{});
        spellingSettings.reset();
      }
      return true;
    }
    if (S_ISLNK(entry.st_mode) && stat(spellingIni.c_str(), &entry) != 0) {
      return false;
    }
    if (spellingSettings && sameFileVersion(entry, spellingSettings->LoadedFileStat())) {
      return true;
    }

    auto settings = std::make_unique<KeyFileReadHelper>(spellingIni, KeyFileReadMode::Strict);
    if (!settings->IsLoaded() || stat(spellingIni.c_str(), &entry) != 0 ||
        !sameFileVersion(entry, settings->LoadedFileStat())) {
      return false;
    }
    const auto* global = settings->GetSectionValues(cSectionName);
    const KeyFileValues defaults;
    applySpellingSettings(global ? *global : defaults);
    spellingSettings = std::move(settings);
    return true;
  } catch (const std::bad_alloc&) {
    return false;
  }
}

void FarEditorSet::applySpellingSettings(const KeyFileValues& settings)
{
  auto language = settings.GetString(cRegSpellLanguage, cSpellLanguageDefault);
  if (language.empty()) {
    language = cSpellLanguageDefault;
  }
  auto exclusions = settings.GetString(cRegSpellExcludeMask, cSpellExcludeMaskDefault);
  Opt.spellingEnabled = settings.GetInt(cRegSpellingEnabled, cSpellingEnabledDefault) != 0;
  Opt.liveSpelling = settings.GetInt(cRegLiveSpelling, cLiveSpellingDefault) != 0;
  Opt.checkStringLiterals = settings.GetInt(cRegSpellStringLiterals, cSpellStringLiteralsDefault) != 0;
  Opt.spellLanguage = std::move(language);
  Opt.spellExcludeMask = std::move(exclusions);
  lastSpellExcludePath.clear();
  lastSpellExcluded = false;
  ++spellingSettingsVersion;
}

void FarEditorSet::syncSpellFileOptions(FarEditor& editor, const std::wstring& path)
{
  if (editor.hasSpellFileOptions(path, spellingSettingsVersion)) {
    return;
  }
  if (spellingSettings && !path.empty()) {
    const auto section = spellFileSection(path);
    editor.setSpellFileOptions(path, spellingSettingsVersion,
                               spellingSettings->GetString(section, cSpellFileDictionaries),
                               spellingSettings->GetInt(section, cSpellFilePlainText) != 0);
  }
  else {
    editor.setSpellFileOptions(path, spellingSettingsVersion);
  }
}

bool FarEditorSet::isSpellingExcluded(const std::wstring& path)
{
  if (Opt.spellExcludeMask.empty()) {
    return false;
  }
  if (path != lastSpellExcludePath) {
    lastSpellExcludePath = path;
    lastSpellExcluded = !path.empty() &&
        FSF.ProcessName(Opt.spellExcludeMask.c_str(), lastSpellExcludePath.data(), 0, PN_CMPNAMELIST | PN_SKIPPATH) != 0;
  }
  return lastSpellExcluded;
}

bool FarEditorSet::shouldUnderlineSpelling(FarEditor& editor)
{
  if (!readSpellingSettings() || !Opt.spellingEnabled || !Opt.liveSpelling) {
    return false;
  }
  const auto path = getCurrentFilePath();
  if (isSpellingExcluded(path)) {
    return false;
  }
  syncSpellFileOptions(editor, path);
  return true;
}

FarEditor* FarEditorSet::getCurrentEditor()
{
  EditorInfo ei {};
  Info.EditorControl(ECTL_GETINFO, &ei);
  auto if_editor = farEditorInstances.find(ei.EditorID);
  if (if_editor != farEditorInstances.end()) {
    return if_editor->second.get();
  }
  return nullptr;
}

const wchar_t* FarEditorSet::GetMsg(int msg)
{
  return (Info.GetMsg(Info.ModuleNumber, msg));
}

void FarEditorSet::disableColorer(bool saveSetting)
{
  Opt.rEnabled = false;
  if (saveSetting && !saveKeyFileOption(settingsIni, cSectionName, cRegEnabled, "0")) {
    COLORER_LOG_ERROR("Cannot save the Colorer enabled setting");
  }
  dropCurrentEditor(true);
  farViewerInstances.clear();

  regionMapper.reset();
  parserFactory.reset();
}

void FarEditorSet::ApplySettingsToEditors()
{
  farViewerInstances.clear();
  for (auto fe = farEditorInstances.begin(); fe != farEditorInstances.end(); ++fe) {
    fe->second->setTrueMod(useExtendedColors);
    fe->second->setDrawCross(Opt.drawCross);
    fe->second->setDrawPairs(Opt.drawPairs);
    fe->second->setDrawSyntax(Opt.drawSyntax);
    fe->second->setOutlineStyle(Opt.oldOutline);
  }
}

void FarEditorSet::dropCurrentEditor(bool clean)
{
  EditorInfo ei {};
  Info.EditorControl(ECTL_GETINFO, &ei);
  auto it = farEditorInstances.find(ei.EditorID);
  if (it != farEditorInstances.end()) {
    if (clean) {
      it->second->cleanEditor();
    }
    farEditorInstances.erase(it);
    Info.EditorControl(ECTL_REDRAW, nullptr);
  }
}

void FarEditorSet::dropAllEditors(bool clean)
{
  if (clean) {
    // мы не имеем доступа к другим редакторам, кроме текущего
    dropCurrentEditor(clean);
  }

  farEditorInstances.clear();
}

void FarEditorSet::ReadSettings()
{
  KeyFileReadSection kfh(settingsIni, cSectionName);
  const std::wstring hrdName = kfh.GetString(cRegHrdName, cHrdNameDefault);
  const std::wstring hrdNameTm = kfh.GetString(cRegHrdNameTm, cHrdNameTmDefault);
  const std::wstring catalogPath = kfh.GetString(cRegCatalog, cCatalogDefault);
  const std::wstring userHrdPath = kfh.GetString(cRegUserHrdPath, cUserHrdPathDefault);
  const std::wstring userHrcPath = kfh.GetString(cRegUserHrcPath, cUserHrcPathDefault);
  const std::wstring userHrcSettingsPath =
      kfh.GetString(cRegUserHrcSettingsPath, cUserHrcSettingsPathDefault);

  Opt.hrdName = UnicodeString(hrdName.c_str());
  Opt.hrdNameTm = UnicodeString(hrdNameTm.c_str());
  Opt.catalogPath = UnicodeString(catalogPath.c_str());
  sCatalogPathExp = PathToFullS(catalogPath.c_str(), false);
  if (!sCatalogPathExp || !sCatalogPathExp->length()) {
    sCatalogPathExp = GetConfigPath(UnicodeString(FarCatalogXml));
  }

  Opt.userHrdPath = UnicodeString(userHrdPath.c_str());
  sUserHrdPathExp = PathToFullS(userHrdPath.c_str(), false);
  Opt.userHrcPath = UnicodeString(userHrcPath.c_str());
  sUserHrcPathExp = PathToFullS(userHrcPath.c_str(), false);
  Opt.userHrcSettingsPath = UnicodeString(userHrcSettingsPath.c_str());
  sUserHrcSettingsPathExp = PathToFullS(userHrcSettingsPath.c_str(), false);

  // two '!' disable "VS C++ Compiler Warning (level 3) C4800" and slightly faster code
  Opt.rEnabled = !!kfh.GetInt(cRegEnabled, cEnabledDefault);
  Opt.drawCross = kfh.GetInt(cRegCrossDraw, cCrossDrawDefault);
  Opt.drawPairs = !!kfh.GetInt(cRegPairsDraw, cPairsDrawDefault);
  Opt.drawSyntax = !!kfh.GetInt(cRegSyntaxDraw, cSyntaxDrawDefault);
  Opt.viewerColoring = std::clamp(kfh.GetInt(cRegViewerColoring, cViewerColoringDefault),
                                  static_cast<int>(VIEWER_COLORING_DISABLED),
                                  static_cast<int>(VIEWER_COLORING_ALL));
  Opt.oldOutline = !!kfh.GetInt(cRegOldOutLine, cOldOutLineDefault);
  Opt.TrueModOn = !!kfh.GetInt(cRegTrueMod, cTrueMod);
  Opt.ChangeBgEditor = !!kfh.GetInt(cRegChangeBgEditor, cChangeBgEditor);
}

bool FarEditorSet::SaveSettings() const
{
  return updateKeyFile(settingsIni, [this](KeyFileHelper& kfh) {
    kfh.SetInt(cSectionName, cRegEnabled, Opt.rEnabled);
    kfh.SetString(cSectionName, cRegHrdName, Opt.hrdName.getWChars());
    kfh.SetString(cSectionName, cRegHrdNameTm, Opt.hrdNameTm.getWChars());
    kfh.SetString(cSectionName, cRegCatalog, Opt.catalogPath.getWChars());
    kfh.SetInt(cSectionName, cRegCrossDraw, Opt.drawCross);
    kfh.SetInt(cSectionName, cRegPairsDraw, Opt.drawPairs);
    kfh.SetInt(cSectionName, cRegSyntaxDraw, Opt.drawSyntax);
    kfh.SetInt(cSectionName, cRegViewerColoring, Opt.viewerColoring);
    kfh.SetInt(cSectionName, cRegOldOutLine, Opt.oldOutline);
    kfh.SetInt(cSectionName, cRegTrueMod, Opt.TrueModOn);
    kfh.SetInt(cSectionName, cRegChangeBgEditor, Opt.ChangeBgEditor);
    kfh.SetString(cSectionName, cRegUserHrdPath, Opt.userHrdPath.getWChars());
    kfh.SetString(cSectionName, cRegUserHrcPath, Opt.userHrcPath.getWChars());
    kfh.SetString(cSectionName, cRegUserHrcSettingsPath, Opt.userHrcSettingsPath.getWChars());
  });
}

bool FarEditorSet::checkConsoleExtendedColors()
{
  // GetConsoleColorPalette returns:
  //   4  - true color is disabled (norgb or a basic terminal);
  //   8  - 256-color terminal (far2l still emits true-color sequences
  //        and lets the terminal approximate them);
  //   24 - true color is explicitly supported.
  // far2l uses true-color palette attributes by default, so the only
  // case where Colorer should disable TrueMod is the 4-bpp "no rgb" one.
  return WINPORT(GetConsoleColorPalette)(NULL) >= 8;
}

namespace {
  // Internal far2l true-color flags (from WinPort/WinCompat.h)
  constexpr uint64_t FAR2L_FOREGROUND_TRUECOLOR = 0x0100;
  constexpr uint64_t FAR2L_BACKGROUND_TRUECOLOR = 0x0200;

  // Colorer stores HRD colors in HTML 0xRRGGBB form, while far2l keeps
  // 24-bit RGB fields in Windows/COLORREF order (0xBBGGRR).
  inline uint64_t ColorerRgbToFar(uint32_t rgb)
  {
    return (uint64_t(rgb & 0x000000FF) << 16)
         | (uint64_t(rgb & 0x0000FF00))
         | (uint64_t(rgb & 0x00FF0000) >> 16);
  }
}

bool FarEditorSet::SetBgEditor() const
{
  if (!Opt.rEnabled || !Opt.ChangeBgEditor)
    return false;

  const StyledRegion* def_text =
      StyledRegion::cast(regionMapper->getRegionDefine(UnicodeString("def:Text")));
  if (!def_text)
    return false;

  uint64_t c = 0;

  if (useExtendedColors) {
    // Preserve the 16-color fallback of the original palette entry and
    // overlay the true-color foreground/background from the current HRD.
    Info.AdvControl(Info.ModuleNumber, ACTL_GETCOLOR, (void*)COL_EDITORTEXT, &c);
    c &= 0x00FF; // keep only the indexed foreground/background part

    const auto fore = static_cast<uint32_t>(def_text->fore);
    const auto back = static_cast<uint32_t>(def_text->back);

    c |= (ColorerRgbToFar(fore) << 16) | FAR2L_FOREGROUND_TRUECOLOR;
    c |= (ColorerRgbToFar(back) << 40) | FAR2L_BACKGROUND_TRUECOLOR;
  }
  else {
    c = (static_cast<uint64_t>(def_text->back) << 4) + def_text->fore;
  }

  FarSetColors fsc {FCLR_REDRAW, COL_EDITORTEXT, 1, &c};
  return !!Info.AdvControl(Info.ModuleNumber, ACTL_SETARRAYCOLOR, &fsc, nullptr);
}

UnicodeString FarEditorSet::getParamDefValue(const FileType* type, const UnicodeString& param) const
{
  const UnicodeString* value = type->getParamDefaultValue(param);
  if (value == nullptr)
    value = defaultType->getParamValue(param);
  ASSERT_MSG(value != nullptr, "no value for '%ls'", param.getWChars());
  UnicodeString p("<default-");
  p.append(*value);
  p.append(">");
  return p;
}

FarList* FarEditorSet::buildHrcList() const
{
  const int num = getCountFileTypeAndGroup();
  UnicodeString group;
  const FileType* type = nullptr;

  auto* hrcList = new FarListItem[num] {};

  auto& hrcParser = parserFactory->getHrcLibrary();
  for (int idx = 0, i = 0;; idx++, i++) {
    type = hrcParser.enumerateFileTypes(idx);

    if (type == nullptr) {
      break;
    }

    if (group.compare(type->getGroup()) != 0) {
      hrcList[i].Flags = LIF_SEPARATOR;
      i++;
    }

    group = type->getGroup();

    hrcList[i].Text = new wchar_t[256];
    swprintf((wchar_t*) hrcList[i].Text, 255, L"%ls: %ls", group.getWChars(),
             type->getDescription().getWChars());
  }

  hrcList[1].Flags = LIF_SELECTED;
  auto* ListItems = new FarList {num, hrcList};
  return ListItems;
}

FarList* FarEditorSet::buildParamsList(const FileType* type) const
{
  // max count params
  const size_t size = type->getParamCount() + defaultType->getParamCount();
  auto* fparam = new FarListItem[size] {};

  int count = 0;
  std::vector<UnicodeString> params = defaultType->enumParams();
  for (const auto& paramname : params) {
    fparam[count++].Text = wcsdup(paramname.getWChars());
  }
  params = type->enumParams();
  for (const auto& paramname : params) {
    if (defaultType->getParamValue(paramname) == nullptr) {
      fparam[count++].Text = wcsdup(paramname.getWChars());
    }
  }

  fparam[0].Flags = LIF_SELECTED;
  auto* lparam = new FarList {count, fparam};
  return lparam;
}

void FarEditorSet::ChangeParamValueListType(HANDLE hDlg, const bool dropdownlist)
{
  struct FarDialogItem* DialogItem =
      (FarDialogItem*) malloc(Info.SendDlgMessage(hDlg, DM_GETDLGITEM, IDX_CH_PARAM_VALUE_LIST, 0));

  Info.SendDlgMessage(hDlg, DM_GETDLGITEM, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) DialogItem);
  DialogItem->Flags = DIF_LISTWRAPMODE;
  if (dropdownlist) {
    DialogItem->Flags |= DIF_DROPDOWNLIST;
  }
  Info.SendDlgMessage(hDlg, DM_SETDLGITEM, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) DialogItem);

  free(DialogItem);
}

void FarEditorSet::setCrossValueListToCombobox(const FileType* type, HANDLE hDlg)
{
  const UnicodeString* value = type->getParamUserValue(DShowCross);
  const UnicodeString def_value = getParamDefValue(type, DShowCross);

  std::array<FarListItem, 5> fcross {};
  fcross[0].Text = DNone.getWChars();
  fcross[1].Text = DVertical.getWChars();
  fcross[2].Text = DHorizontal.getWChars();
  fcross[3].Text = DBoth.getWChars();
  fcross[4].Text = def_value.getWChars();
  FarList lcross {fcross.size(), fcross.data()};

  int ret = 4;
  if ((value == nullptr) || !value->length()) {
    ret = 4;
  }
  else {
    if (value->equals(&DNone)) {
      ret = 0;
    }
    else if (value->equals(&DVertical)) {
      ret = 1;
    }
    else if (value->equals(&DHorizontal)) {
      ret = 2;
    }
    else if (value->equals(&DBoth)) {
      ret = 3;
    }
  }
  fcross[ret].Flags = LIF_SELECTED;
  ChangeParamValueListType(hDlg, true);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) &lcross);
}

void FarEditorSet::setCrossPosValueListToCombobox(const FileType* type, const HANDLE hDlg)
{
  const UnicodeString* value = type->getParamUserValue(DCrossZorder);
  const UnicodeString def_value = getParamDefValue(type, DCrossZorder);

  std::array<FarListItem, 3> fcross {};
  fcross[0].Text = DBottom.getWChars();
  fcross[1].Text = DTop.getWChars();
  fcross[2].Text = def_value.getWChars();
  FarList lcross {fcross.size(), fcross.data()};

  int ret = 2;
  if ((value == nullptr) || !value->length()) {
    ret = 2;
  }
  else {
    if (value->equals(&DBottom)) {
      ret = 0;
    }
    else if (value->equals(&DTop)) {
      ret = 1;
    }
  }
  fcross[ret].Flags = LIF_SELECTED;
  ChangeParamValueListType(hDlg, true);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) &lcross);
}

void FarEditorSet::setYNListValueToCombobox(const FileType* type, HANDLE hDlg, const UnicodeString& param)
{
  const UnicodeString* value = type->getParamUserValue(param);
  const UnicodeString def_value = getParamDefValue(type, param);

  std::array<FarListItem, 3> fcross {};
  fcross[0].Text = DNo.getWChars();
  fcross[1].Text = DYes.getWChars();
  fcross[2].Text = def_value.getWChars();
  FarList lcross {fcross.size(), fcross.data()};

  int ret = 2;
  if ((value == nullptr) || !value->length()) {
    ret = 2;
  }
  else {
    if (value->equals(&DNo)) {
      ret = 0;
    }
    else if (value->equals(&DYes)) {
      ret = 1;
    }
  }
  fcross[ret].Flags = LIF_SELECTED;
  ChangeParamValueListType(hDlg, true);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) &lcross);
}

void FarEditorSet::setTFListValueToCombobox(const FileType* type, HANDLE hDlg, const UnicodeString& param)
{
  const UnicodeString* value = type->getParamUserValue(param);
  const UnicodeString def_value = getParamDefValue(type, param);

  std::array<FarListItem, 3> fcross {};
  fcross[0].Text = DFalse.getWChars();
  fcross[1].Text = DTrue.getWChars();
  fcross[2].Text = def_value.getWChars();
  FarList lcross {fcross.size(), fcross.data()};

  int ret = 2;
  if ((value == nullptr) || !value->length()) {
    ret = 2;
  }
  else {
    if (value->equals(&DFalse)) {
      ret = 0;
    }
    else if (value->equals(&DTrue)) {
      ret = 1;
    }
  }
  fcross[ret].Flags = LIF_SELECTED;
  ChangeParamValueListType(hDlg, true);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) &lcross);
}

void FarEditorSet::setCustomListValueToCombobox(const FileType* type, HANDLE hDlg,
                                                const UnicodeString& param)
{
  const UnicodeString* value = type->getParamUserValue(param);
  const UnicodeString def_value = getParamDefValue(type, param);

  std::array<FarListItem, 1> fcross {};
  fcross[0].Text = def_value.getWChars();
  FarList lcross {fcross.size(), fcross.data()};

  fcross[0].Flags = LIF_SELECTED;
  ChangeParamValueListType(hDlg, false);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_VALUE_LIST, (LONG_PTR) &lcross);

  if (value) {
    Info.SendDlgMessage(hDlg, DM_SETTEXTPTR, IDX_CH_PARAM_VALUE_LIST,
                        (LONG_PTR) value->getWChars());
  }
}

FileType* FarEditorSet::getCurrentTypeInDialog(HANDLE hDlg) const
{
  int k = (int) Info.SendDlgMessage(hDlg, DM_LISTGETCURPOS, IDX_CH_SCHEMAS, 0);
  return getFileTypeByIndex(k);
}

void FarEditorSet::OnChangeHrc(HANDLE hDlg)
{
  if (menuid != -1) {
    SaveChangedValueParam(hDlg);
  }
  const FileType* type = getCurrentTypeInDialog(hDlg);
  FarList* List = buildParamsList(type);
  Info.SendDlgMessage(hDlg, DM_LISTSET, IDX_CH_PARAM_LIST, (LONG_PTR) List);
  for (int i = 0; i < List->ItemsNumber; i++) {
    delete[] List->Items[i].Text;
  }
  delete[] List->Items;
  delete List;
  OnChangeParam(hDlg, 0);
}

void FarEditorSet::SaveChangedValueParam(HANDLE hDlg)
{
  FarListGetItem List {menuid};
  Info.SendDlgMessage(hDlg, DM_LISTGETITEM, IDX_CH_PARAM_LIST, (LONG_PTR) &List);

  // param name
  UnicodeString p(List.Item.Text);
  // param value
  UnicodeString v(
      trim((wchar_t*) Info.SendDlgMessage(hDlg, DM_GETCONSTTEXTPTR, IDX_CH_PARAM_VALUE_LIST, 0)));
  FileType* type = getCurrentTypeInDialog(hDlg);
  const UnicodeString* value = type->getParamUserValue(p);
  const UnicodeString def_value = getParamDefValue(type, p);
  if (v.compare(def_value) == 0) {
    if (value != nullptr)
      type->setParamValue(p, nullptr);
  }
  else if (value == nullptr || v.compare(*value) != 0) {  // changed
    addParamAndValue(type, p, v);
  }
}

void FarEditorSet::OnChangeParam(HANDLE hDlg, int idx)
{
  if (menuid != idx && menuid != -1) {
    SaveChangedValueParam(hDlg);
  }
  FileType* type = getCurrentTypeInDialog(hDlg);
  FarListGetItem List {idx};
  Info.SendDlgMessage(hDlg, DM_LISTGETITEM, IDX_CH_PARAM_LIST, (LONG_PTR) &List);

  menuid = idx;
  UnicodeString p(List.Item.Text);

  const UnicodeString* value = type->getParamDescription(p);
  if (value == nullptr) {
    value = defaultType->getParamDescription(p);
  }
  if (value) {
    Info.SendDlgMessage(hDlg, DM_SETTEXTPTR, IDX_CH_DESCRIPTION, (LONG_PTR) value->getWChars());
  }

  COORD c;
  c.X = 0;
  Info.SendDlgMessage(hDlg, DM_SETCURSORPOS, IDX_CH_DESCRIPTION, (LONG_PTR) &c);
  if (p.equals(&DShowCross)) {
    setCrossValueListToCombobox(type, hDlg);
  }
  else {
    if (p.equals(&DCrossZorder)) {
      setCrossPosValueListToCombobox(type, hDlg);
    }
    else if (p.equals(&DMaxLen) || p.equals(&DBackparse) || p.equals(&DDefFore) ||
             p.equals(&DDefBack) || p.equals(&DFirstLines) || p.equals(&DFirstLineBytes) ||
             p.equals(&DHotkey))
    {
      setCustomListValueToCombobox(type, hDlg, UnicodeString(List.Item.Text));
    }
    else if (p.equals(&DFullback)) {
      setYNListValueToCombobox(type, hDlg, UnicodeString(List.Item.Text));
    }
    else
      setTFListValueToCombobox(type, hDlg, UnicodeString(List.Item.Text));
  }
}

void FarEditorSet::OnSaveHrcParams(HANDLE hDlg)
{
  SaveChangedValueParam(hDlg);
  FarHrcSettings p(this, parserFactory.get());
  p.writeUserProfile();
}

LONG_PTR WINAPI SettingHrcDialogProc(HANDLE hDlg, const int Msg, const int Param1,
                                     const LONG_PTR Param2)
{
  FarEditorSet* fes = (FarEditorSet*) Info.SendDlgMessage(hDlg, DM_GETDLGDATA, 0, 0);

  switch (Msg) {
    case DN_GOTFOCUS: {
      if (fes->dialogFirstFocus) {
        fes->menuid = -1;
        fes->OnChangeHrc(hDlg);
        fes->dialogFirstFocus = false;
      }
      return false;
    }
    case DN_BTNCLICK:
      switch (Param1) {
        case IDX_CH_OK:
          fes->OnSaveHrcParams(hDlg);
          return false;
      }
      break;
    case DN_EDITCHANGE:
      switch (Param1) {
        case IDX_CH_SCHEMAS:
          fes->menuid = -1;
          fes->OnChangeHrc(hDlg);
          return true;
      }
      break;
    case DN_LISTCHANGE:
      switch (Param1) {
        case IDX_CH_PARAM_LIST:
          fes->OnChangeParam(hDlg, (int) Param2);
          return true;
      }
      break;
  }

  return Info.DefDlgProc(hDlg, Msg, Param1, Param2);
}

void FarEditorSet::configureHrc()
{
  if (!Opt.rEnabled)
    return;

  std::array<FarDialogItem, 9> fdi {
      {
       {DI_DOUBLEBOX, 2, 1, 56, 21, 0, {}, 0, 0, L"", 0},      //  IDX_CH_BOX,
          {DI_TEXT, 3, 3, 0, 3, FALSE, {}, 0, 0, L"", 0},         //  IDX_CH_CAPTIONLIST,
          {DI_COMBOBOX, 10, 3, 54, 2, FALSE, {}, 0, 0, L"", 0},   //  IDX_CH_SCHEMAS,
          {DI_LISTBOX, 3, 4, 30, 17, TRUE, {}, 0, 0, L"", 0},     //  IDX_CH_PARAM_LIST,
          {DI_TEXT, 32, 5, 0, 5, FALSE, {}, 0, 0, L"", 0},        //  IDX_CH_PARAM_VALUE_CAPTION
          {DI_COMBOBOX, 32, 6, 54, 6, FALSE, {}, 0, 0, L"", 0},   //  IDX_CH_PARAM_VALUE_LIST
          {DI_EDIT, 4, 18, 54, 18, FALSE, {}, 0, 0, L"", 0},      //  IDX_CH_DESCRIPTION,
          {DI_BUTTON, 37, 20, 0, 0, FALSE, {}, 0, TRUE, L"", 0},  //  IDX_OK,
          {DI_BUTTON, 45, 20, 0, 0, FALSE, {}, 0, 0, L"", 0}      //  IDX_CANCEL,
      }
  };  // type, x1, y1, x2, y2, focus, sel, fl, def, data, maxlen

  fdi[IDX_CH_BOX].PtrData = GetMsg(mUserHrcSettingDialog);
  fdi[IDX_CH_CAPTIONLIST].PtrData = GetMsg(mListSyntax);
  FarList* l = buildHrcList();
  fdi[IDX_CH_SCHEMAS].Param.ListItems = l;
  fdi[IDX_CH_SCHEMAS].Flags = DIF_LISTWRAPMODE | DIF_DROPDOWNLIST;
  fdi[IDX_CH_OK].PtrData = GetMsg(mOk);
  fdi[IDX_CH_CANCEL].PtrData = GetMsg(mCancel);
  fdi[IDX_CH_PARAM_LIST].PtrData = GetMsg(mParamList);
  fdi[IDX_CH_PARAM_VALUE_CAPTION].PtrData = GetMsg(mParamValue);
  fdi[IDX_CH_DESCRIPTION].Flags = DIF_READONLY;

  fdi[IDX_CH_PARAM_LIST].Flags = DIF_LISTWRAPMODE | DIF_LISTNOCLOSE;
  fdi[IDX_CH_PARAM_VALUE_LIST].Flags = DIF_LISTWRAPMODE;

  dialogFirstFocus = true;
  HANDLE hDlg = Info.DialogInit(Info.ModuleNumber, -1, -1, 59, 23, L"confighrc", fdi.data(),
                                fdi.size(), 0, 0, SettingHrcDialogProc, (LONG_PTR) this);
  Info.DialogRun(hDlg);

  for (int idx = 0; idx < l->ItemsNumber; idx++) {
    delete[] l->Items[idx].Text;
  }
  delete[] l->Items;
  delete l;

  Info.DialogFree(hDlg);
}

void FarEditorSet::addParamAndValue(FileType* filetype, const UnicodeString& name,
                                    const UnicodeString& value, const FileType* def_filetype)
{
  if (filetype->getParamValue(name) == nullptr) {
    const UnicodeString* default_value;
    if (def_filetype) {
      default_value = def_filetype->getParamValue(name);
    }
    else {
      default_value = defaultType->getParamValue(name);
    }
    filetype->addParam(name, *default_value);
  }
  filetype->setParamValue(name, &value);
}

void FarEditorSet::showExceptionMessage(const UnicodeString* message)
{
  auto str_mes = UStr::to_stdwstr(message);
  const wchar_t* exceptionMessage[3] = {GetMsg(mName), str_mes.c_str(), GetMsg(mDie)};
  Info.Message(Info.ModuleNumber, FMSG_WARNING, L"exception", &exceptionMessage[0],
               std::size(exceptionMessage), 1);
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
