/*
	SmartRename - плагин для far2l: переименование файлов по шаблону с макросами.

	Вызов: F11 -> "Переименование файлов..."
	Макросы в шаблоне: [N] - старое имя без расширения, [E] - старое расширение,
	[C] - порядковый номер (начальное число задаётся в диалоге),
	[RN's/шаблон/замена/флаги'] - regex-замена в имени без расширения.
	Кнопка "Просмотр" (по умолчанию) показывает список "старое имя -> новое имя"
	до переименования; в просмотре "Выполнить" переименовывает, а "Отмена"
	(по умолчанию) возвращает к шаблону.
	Флаг "Безопасная логика интерфейса" (включён по умолчанию) задаёт эти
	дефолты; при выключении дефолтная кнопка и в диалоге, и в просмотре —
	"Выполнить" ("Переименовать"). Флаг переключается в конфигурации плагина:
	Опции (F9) -> Параметры внешних модулей -> Переименование файлов.
	Обрабатываются выделенные файлы, если выделения нет - файл под курсором.
*/

#define _FAR_NO_NAMELESS_UNIONS
#include "farplug-wide.h"
#include "WinCompat.h"

#include <utils.h>
#include <KeyFileHelper.h>

#include <algorithm>
#include <cstdlib>
#include <regex>
#include <string>
#include <vector>

#define INI_LOCATION InMyConfig("plugins/smartrename/config.ini")
#define INI_SECTION  "Settings"

#define SMARTRENAME_VERSION L"2.2.0"

static PluginStartupInfo g_info;
static FarStandardFunctions g_fsf;
static std::wstring g_template = L"[N].[E]";
static int g_start = 1;
static int g_width = 1;
// "Безопасная логика интерфейса": вкл — дефолт Просмотр/Отмена, выкл — Выполнить
static bool g_safe_ui = true;

// порядок строк должен совпадать с порядком строк в configs/plug/*.lng
enum {
	MMenu,
	MTitle,
	MOk,
	MTemplateLabel,
	MStartLabel,
	MHint,
	MCount,
	MRenameBtn,
	MCancelBtn,
	MBadInput,
	MNotFilePanel,
	MNoFile,
	MNoFileHint,
	MRenamed,
	MUnchanged,
	MFailed,
	MBadRegex,
	MPreviewBtn,
	MPreviewTitle,
	MWidthLabel,
	MExecuteBtn,
	MSafeLabel,
	MConfigTitle,
};

static const wchar_t *GetMsg(int id)
{
	return g_info.GetMsg(g_info.ModuleNumber, id);
}

static void ShowMessage(DWORD flags, const std::vector<std::wstring> &lines)
{
	std::vector<const wchar_t *> items;
	items.push_back(GetMsg(MTitle));
	for (const auto &line : lines)
		items.push_back(line.c_str());
	items.push_back(GetMsg(MOk));
	g_info.Message(g_info.ModuleNumber, flags, nullptr, items.data(), (int)items.size(), 1);
}

static void SplitName(const std::wstring &name, std::wstring &base, std::wstring &ext)
{
	const size_t dot = name.find_last_of(L'.');
	if (dot == std::wstring::npos || dot == 0) {
		base = name;
		ext.clear();
	} else {
		base = name.substr(0, dot);
		ext = name.substr(dot + 1);
	}
}

struct TemplatePart {
	enum Kind { Text, BaseName, Extension, Counter, RegexSubst } kind = Text;
	std::wstring text;      // Text: литерал; RegexSubst: строка замены
	std::wregex regex;      // RegexSubst
	std::regex_constants::match_flag_type fmt = std::regex_constants::format_default;
	bool sep_dot = false;   // Extension: точка-разделитель из литерала перед [E]
};

// Разбор sed-выражения s/шаблон/замена/флаги. Разделитель — любой символ после s
// (обычно '/'); внутри шаблона/замены его можно экранировать как \<разделитель>.
// Флаги: i — без учёта регистра, g — заменять все совпадения (иначе только первое).
static bool ParseSed(const std::wstring &expr, TemplatePart &part)
{
	if (expr.size() < 3 || expr[0] != L's')
		return false;
	const wchar_t delim = expr[1];

	std::vector<std::wstring> fields;
	std::wstring cur;
	for (size_t i = 2; i < expr.size(); ++i) {
		const wchar_t c = expr[i];
		if (c == L'\\' && i + 1 < expr.size() && expr[i + 1] == delim) {
			cur += delim;
			++i;
		} else if (c == L'\\' && i + 1 < expr.size() && expr[i + 1] == L'\\' && delim != L'\\') {
			// чётная серия слэшей не экранирует разделитель: в шаблоне
			// пара остаётся парой (её разберёт regex), в замене — один слэш
			cur += (fields.size() == 1) ? L"\\" : L"\\\\";
			++i;
		} else if (c == delim) {
			fields.push_back(cur);
			cur.clear();
		} else {
			cur += c;
		}
	}
	fields.push_back(cur);

	if (fields.size() < 2 || fields.size() > 3)
		return false;

	bool icase = false, global = false;
	if (fields.size() == 3) {
		for (wchar_t f : fields[2]) {
			if (f == L'i')
				icase = true;
			else if (f == L'g')
				global = true;
			else
				return false;
		}
	}

	try {
		std::regex_constants::syntax_option_type opts = std::regex_constants::ECMAScript;
		if (icase)
			opts |= std::regex_constants::icase;
		part.regex.assign(fields[0], opts);
	} catch (const std::regex_error &) {
		return false;
	}
	part.text = fields[1];
	part.fmt = global ? std::regex_constants::format_default : std::regex_constants::format_first_only;
	part.kind = TemplatePart::RegexSubst;
	return true;
}

// Компилирует шаблон один раз; false — если какое-то regex-выражение неверно.
static bool CompileTemplate(const std::wstring &tpl, std::vector<TemplatePart> &parts)
{
	parts.clear();
	std::wstring lit;
	auto flush = [&]() {
		if (!lit.empty()) {
			TemplatePart p;
			p.kind = TemplatePart::Text;
			p.text = lit;
			parts.push_back(std::move(p));
			lit.clear();
		}
	};

	for (size_t i = 0; i < tpl.size(); ++i) {
		const wchar_t c = tpl[i];
		if (c == L'[') {
			if (i + 3 < tpl.size()
					&& (tpl[i + 1] == L'R' || tpl[i + 1] == L'r')
					&& (tpl[i + 2] == L'N' || tpl[i + 2] == L'n')
					&& tpl[i + 3] == L'\'') {
				const size_t close = tpl.find(L"']", i + 4);
				if (close != std::wstring::npos) {
					TemplatePart p;
					if (!ParseSed(tpl.substr(i + 4, close - (i + 4)), p))
						return false;
					flush();
					parts.push_back(std::move(p));
					i = close + 1;
					continue;
				}
			}
			if (i + 2 < tpl.size() && tpl[i + 2] == L']') {
				const wchar_t m = tpl[i + 1];
				TemplatePart::Kind k = TemplatePart::Text;
				if (m == L'N' || m == L'n')
					k = TemplatePart::BaseName;
				else if (m == L'E' || m == L'e')
					k = TemplatePart::Extension;
				else if (m == L'C' || m == L'c')
					k = TemplatePart::Counter;
				if (k != TemplatePart::Text) {
					TemplatePart p;
					p.kind = k;
					// точка перед [E] — разделитель расширения, а не литерал:
					// если расширения нет, она опускается вместе с пустым [E]
					if (k == TemplatePart::Extension && !lit.empty() && lit.back() == L'.') {
						lit.pop_back();
						p.sep_dot = true;
					}
					flush();
					parts.push_back(std::move(p));
					i += 2;
					continue;
				}
			}
		}
		lit += c;
	}
	flush();
	return true;
}

static std::wstring ExpandParts(const std::vector<TemplatePart> &parts,
	const std::wstring &base, const std::wstring &ext, int number, int width)
{
	std::wstring out;
	for (const auto &p : parts) {
		switch (p.kind) {
			case TemplatePart::Text:       out += p.text; break;
			case TemplatePart::BaseName:   out += base; break;
			case TemplatePart::Extension:
				if (!ext.empty()) {
					if (p.sep_dot)
						out += L'.';
					out += ext;
				}
				break;
			case TemplatePart::Counter: {
				std::wstring num = std::to_wstring(number);
				if (width > (int)num.size())
					num.insert(0, width - num.size(), L'0');
				out += num;
				break;
			}
			case TemplatePart::RegexSubst: out += std::regex_replace(base, p.regex, p.text, p.fmt); break;
		}
	}
	return out;
}

static std::wstring GetPanelDir()
{
	const int size = g_info.Control(PANEL_ACTIVE, FCTL_GETPANELDIR, 0, 0);
	if (size <= 0)
		return std::wstring();
	std::vector<wchar_t> buf(size);
	g_info.Control(PANEL_ACTIVE, FCTL_GETPANELDIR, size, (LONG_PTR)buf.data());
	return std::wstring(buf.data());
}

static std::wstring GetItemName(bool selected, int index)
{
	const int cmd = selected ? FCTL_GETSELECTEDPANELITEM : FCTL_GETCURRENTPANELITEM;
	const int size = g_info.Control(PANEL_ACTIVE, cmd, index, 0);
	if (size <= 0)
		return std::wstring();

	std::wstring name;
	PluginPanelItem *item = (PluginPanelItem *)malloc(size);
	if (item) {
		g_info.Control(PANEL_ACTIVE, cmd, index, (LONG_PTR)item);
		if (item->FindData.lpwszFileName)
			name = item->FindData.lpwszFileName;
		free(item);
	}
	return name;
}

static bool ParseNumber(const wchar_t *s, int &value)
{
	if (!s)
		return false;
	// masked edit pads unfilled positions with spaces
	while (*s == L' ' || *s == L'\t')
		++s;
	const wchar_t *digits = s;
	while (*s >= L'0' && *s <= L'9')
		++s;
	if (s == digits)
		return false;
	while (*s == L' ' || *s == L'\t')
		++s;
	if (*s)
		return false;
	value = (int)wcstol(digits, nullptr, 10);
	return true;
}

enum AskAction { AskCancel, AskRename, AskPreview };

// индексы элементов диалога шаблона
enum {
	IDX_TEMPLATE = 2, IDX_WIDTH = 4, IDX_START = 6,
	BTN_RENAME = 10, BTN_PREVIEW = 11
};

static AskAction AskTemplate(int count, std::wstring &tpl, int &start, int &width)
{
	const std::wstring count_text = std::wstring(GetMsg(MCount)) + L" " + std::to_wstring(count);
	const std::wstring start_text = std::to_wstring(start);
	const std::wstring width_text = std::to_wstring(width);
	const std::wstring title_text = std::wstring(GetMsg(MTitle)) + L" " + SMARTRENAME_VERSION;

	FarDialogItem items[] = {
		{DI_DOUBLEBOX, 3, 1, 62, 9, 0, {}, DIF_NONE,      0, title_text.c_str(), 0},
		{DI_TEXT,      5, 2,  0, 2, 0, {}, DIF_NONE,      0, GetMsg(MTemplateLabel), 0},
		{DI_EDIT,      5, 3, 60, 3, 0, {}, DIF_HISTORY,   0, tpl.c_str(), 0},
		{DI_TEXT,      5, 4,  0, 4, 0, {}, DIF_NONE,      0, GetMsg(MWidthLabel), 0},
		{DI_FIXEDIT,  19, 4, 21, 4, 0, {}, DIF_MASKEDIT,  0, width_text.c_str(), 0},
		{DI_TEXT,     24, 4,  0, 4, 0, {}, DIF_NONE,      0, GetMsg(MStartLabel), 0},
		{DI_FIXEDIT,  41, 4, 50, 4, 0, {}, DIF_MASKEDIT,  0, start_text.c_str(), 0},
		{DI_TEXT,      5, 5,  0, 5, 0, {}, DIF_NONE,      0, GetMsg(MHint), 0},
		{DI_TEXT,      5, 6,  0, 6, 0, {}, DIF_NONE,      0, count_text.c_str(), 0},
		{DI_TEXT,      5, 7,  0, 7, 0, {}, DIF_SEPARATOR, 0, L"", 0},
		{DI_BUTTON,    0, 8,  0, 8, 0, {}, DIF_CENTERGROUP, g_safe_ui ? 0 : 1, GetMsg(MRenameBtn), 0},
		{DI_BUTTON,    0, 8,  0, 8, 0, {}, DIF_CENTERGROUP, g_safe_ui ? 1 : 0, GetMsg(MPreviewBtn), 0},
		{DI_BUTTON,    0, 8,  0, 8, 0, {}, DIF_CENTERGROUP, 0, GetMsg(MCancelBtn), 0},
	};
	items[IDX_TEMPLATE].Param.History = L"SmartRenameTemplate";
	items[IDX_START].Param.Mask = L"999999999";
	items[IDX_WIDTH].Param.Mask = L"99";

	HANDLE dlg = g_info.DialogInit(g_info.ModuleNumber, -1, -1, 66, 11, L"Contents",
		items, (int)(sizeof(items) / sizeof(items[0])), 0, 0, nullptr, 0);
	if (dlg == INVALID_HANDLE_VALUE)
		return AskCancel;

	AskAction action = AskCancel;
	const int result = g_info.DialogRun(dlg);
	if (result == BTN_RENAME || result == BTN_PREVIEW) {
		const wchar_t *t = (const wchar_t *)g_info.SendDlgMessage(dlg, DM_GETCONSTTEXTPTR, IDX_TEMPLATE, 0);
		const wchar_t *s = (const wchar_t *)g_info.SendDlgMessage(dlg, DM_GETCONSTTEXTPTR, IDX_START, 0);
		const wchar_t *w = (const wchar_t *)g_info.SendDlgMessage(dlg, DM_GETCONSTTEXTPTR, IDX_WIDTH, 0);
		int number = 0, wnum = 0;
		if (t && *t && ParseNumber(s, number) && ParseNumber(w, wnum)) {
			tpl = t;
			start = number;
			width = wnum;
			action = (result == BTN_RENAME) ? AskRename : AskPreview;
		} else {
			ShowMessage(FMSG_WARNING, {GetMsg(MBadInput)});
		}
	}
	g_info.DialogFree(dlg);
	return action;
}

// индексы кнопок окна просмотра
enum { PREVIEW_EXECUTE = 2, PREVIEW_CANCEL = 3 };

// Окно со списком "старое имя -> новое имя" для всех обрабатываемых файлов.
// "Выполнить" запускает переименование (true); "Отмена" — кнопка по умолчанию
// (Enter), возвращает к диалогу шаблона (false).
static bool ShowPreview(const std::vector<TemplatePart> &parts, int start, int width, bool selected, int count)
{
	std::vector<std::wstring> lines;
	for (int i = 0; i < count; ++i) {
		const std::wstring name = GetItemName(selected, i);
		if (name.empty() || name == L".." || name == L".")
			continue;
		std::wstring base, ext;
		SplitName(name, base, ext);
		const std::wstring newname = ExpandParts(parts, base, ext, start + i, width);
		lines.push_back(name + L" \x2192 " + newname);
	}

	std::vector<FarListItem> listitems(lines.size());
	size_t maxlen = 0;
	for (size_t i = 0; i < lines.size(); ++i) {
		listitems[i].Flags = 0;
		listitems[i].Text = lines[i].c_str();
		listitems[i].Reserved[0] = listitems[i].Reserved[1] = listitems[i].Reserved[2] = 0;
		if (lines[i].size() > maxlen)
			maxlen = lines[i].size();
	}
	FarList farlist = {(int)listitems.size(), listitems.data()};

	// DI_LISTBOX рисует свою рамку (2 строки), поэтому под контент нужно +2 строки
	const int content = std::max(1, std::min((int)lines.size(), 16));
	const int dlgwidth = (int)std::min<size_t>(std::max<size_t>(maxlen + 10, 44), 78);
	const int height = content + 7;
	FarDialogItem items[] = {
		{DI_DOUBLEBOX, 3, 1, dlgwidth - 2, height - 2, 0, {}, DIF_NONE, 0, GetMsg(MPreviewTitle), 0},
		{DI_LISTBOX,   5, 2, dlgwidth - 4, height - 4, 1, {}, DIF_NONE, 0, L"", 0},
		{DI_BUTTON,    0, height - 3, 0, height - 3, 0, {}, DIF_CENTERGROUP, g_safe_ui ? 0 : 1, GetMsg(MExecuteBtn), 0},
		{DI_BUTTON,    0, height - 3, 0, height - 3, 0, {}, DIF_CENTERGROUP, g_safe_ui ? 1 : 0, GetMsg(MCancelBtn), 0},
	};
	items[1].Param.ListItems = &farlist;

	HANDLE dlg = g_info.DialogInit(g_info.ModuleNumber, -1, -1, dlgwidth, height, L"Contents",
		items, (int)(sizeof(items) / sizeof(items[0])), 0, 0, nullptr, 0);
	bool execute = false;
	if (dlg != INVALID_HANDLE_VALUE) {
		execute = (g_info.DialogRun(dlg) == PREVIEW_EXECUTE);
		g_info.DialogFree(dlg);
	}
	return execute;
}

// индексы элементов диалога конфигурации
enum { CFG_SAFE = 1, CFG_OK = 3 };

// Диалог конфигурации: Опции (F9) -> Параметры внешних модулей -> Переименование файлов.
// Флаг "Безопасная логика интерфейса" применяется по OK и сохраняется в ini.
static void ShowConfigDlg()
{
	const std::wstring title_text = std::wstring(GetMsg(MConfigTitle)) + L" " + SMARTRENAME_VERSION;
	FarDialogItem items[] = {
		{DI_DOUBLEBOX, 3, 1, 56, 6, 0, {}, DIF_NONE,      0, title_text.c_str(), 0},
		{DI_CHECKBOX,  5, 3,  0, 3, 0, {}, DIF_NONE,      0, GetMsg(MSafeLabel), 0},
		{DI_TEXT,      5, 4,  0, 4, 0, {}, DIF_SEPARATOR, 0, L"", 0},
		{DI_BUTTON,    0, 5,  0, 5, 0, {}, DIF_CENTERGROUP, 1, GetMsg(MOk), 0},
		{DI_BUTTON,    0, 5,  0, 5, 0, {}, DIF_CENTERGROUP, 0, GetMsg(MCancelBtn), 0},
	};
	items[CFG_SAFE].Param.Selected = g_safe_ui ? 1 : 0;

	HANDLE dlg = g_info.DialogInit(g_info.ModuleNumber, -1, -1, 60, 8, L"Contents",
		items, (int)(sizeof(items) / sizeof(items[0])), 0, 0, nullptr, 0);
	if (dlg == INVALID_HANDLE_VALUE)
		return;
	if (g_info.DialogRun(dlg) == CFG_OK) {
		g_safe_ui = g_info.SendDlgMessage(dlg, DM_GETCHECK, CFG_SAFE, 0) != 0;
		KeyFileHelper kfh(INI_LOCATION);
		kfh.SetInt(INI_SECTION, "SafeUI", g_safe_ui ? 1 : 0);
	}
	g_info.DialogFree(dlg);
}

static void RenameFiles()
{
	PanelInfo pi = {};
	g_info.Control(PANEL_ACTIVE, FCTL_GETPANELINFO, 0, (LONG_PTR)&pi);
	if (pi.PanelType != PTYPE_FILEPANEL || pi.Plugin) {
		ShowMessage(FMSG_WARNING, {GetMsg(MNotFilePanel)});
		return;
	}

	const bool selected = pi.SelectedItemsNumber > 0;
	const int count = selected ? pi.SelectedItemsNumber : 1;

	if (!selected) {
		const std::wstring name = GetItemName(false, 0);
		if (name.empty() || name == L".." || name == L".") {
			ShowMessage(FMSG_WARNING, {GetMsg(MNoFile), GetMsg(MNoFileHint)});
			return;
		}
	}

	std::wstring tpl = g_template;
	int start = g_start;
	int width = g_width;
	std::vector<TemplatePart> parts;
	for (;;) {
		const AskAction action = AskTemplate(count, tpl, start, width);
		if (action == AskCancel)
			return;
		if (!CompileTemplate(tpl, parts)) {
			ShowMessage(FMSG_WARNING, {GetMsg(MBadRegex)});
			return;
		}
		if (action == AskPreview) {
			if (ShowPreview(parts, start, width, selected, count))
				break; // "Выполнить" в просмотре
			continue; // "Отмена" — вернуться к шаблону
		}
		break; // AskRename
	}

	const std::wstring dir = GetPanelDir();
	std::wstring prefix = dir;
	if (!prefix.empty() && prefix.back() != L'/')
		prefix += L'/';

	int renamed = 0, unchanged = 0, failed = 0;
	for (int i = 0; i < count; ++i) {
		const std::wstring name = GetItemName(selected, i);
		if (name.empty() || name == L".." || name == L".")
			continue;

		std::wstring base, ext;
		SplitName(name, base, ext);
		const std::wstring newname = ExpandParts(parts, base, ext, start + i, width);

		if (newname == name) {
			++unchanged;
			continue;
		}
		if (newname.empty() || newname == L"." || newname == L".."
				|| newname.find(L'/') != std::wstring::npos) {
			++failed;
			continue;
		}

		const std::wstring from = prefix + name;
		const std::wstring to = prefix + newname;
		// без MOVEFILE_REPLACE_EXISTING: занятое целевое имя не перезаписывается
		if (MoveFileEx(from.c_str(), to.c_str(), 0))
			++renamed;
		else
			++failed;
	}

	g_template = tpl;
	g_start = start;
	g_width = width;
	KeyFileHelper kfh(INI_LOCATION);
	kfh.SetString(INI_SECTION, "Template", tpl.c_str());
	kfh.SetInt(INI_SECTION, "StartNumber", start);
	kfh.SetInt(INI_SECTION, "NumberWidth", width);

	g_info.Control(PANEL_ACTIVE, FCTL_UPDATEPANEL, 0, 0);
	g_info.Control(PANEL_ACTIVE, FCTL_REDRAWPANEL, 0, 0);

	std::vector<std::wstring> lines;
	lines.push_back(std::wstring(GetMsg(MRenamed)) + L" " + std::to_wstring(renamed));
	if (unchanged)
		lines.push_back(std::wstring(GetMsg(MUnchanged)) + L" " + std::to_wstring(unchanged));
	if (failed)
		lines.push_back(std::wstring(GetMsg(MFailed)) + L" " + std::to_wstring(failed));
	ShowMessage(failed ? FMSG_WARNING : 0, lines);
}

SHAREDSYMBOL void WINAPI SetStartupInfoW(const struct PluginStartupInfo *Info)
{
	g_info = *Info;
	g_fsf = *Info->FSF;
	g_info.FSF = &g_fsf;

	KeyFileReadSection kfh(INI_LOCATION, INI_SECTION);
	g_template = kfh.GetString("Template", L"[N].[E]");
	g_start = kfh.GetInt("StartNumber", 1);
	if (g_start < 0)
		g_start = 1;
	g_width = kfh.GetInt("NumberWidth", 1);
	if (g_width < 0)
		g_width = 1;
	g_safe_ui = kfh.GetInt("SafeUI", 1) != 0;
}

SHAREDSYMBOL void WINAPI GetPluginInfoW(struct PluginInfo *Info)
{
	Info->StructSize = sizeof(*Info);
	Info->Flags = 0;
	static const wchar_t *menu_strings[1];
	menu_strings[0] = GetMsg(MMenu);
	Info->PluginMenuStrings = menu_strings;
	Info->PluginMenuStringsNumber = 1;
	static const wchar_t *config_strings[1];
	config_strings[0] = GetMsg(MTitle);
	Info->PluginConfigStrings = config_strings;
	Info->PluginConfigStringsNumber = 1;
}

SHAREDSYMBOL HANDLE WINAPI OpenPluginW(int OpenFrom, INT_PTR Item)
{
	if (OpenFrom == OPEN_PLUGINSMENU)
		RenameFiles();
	return INVALID_HANDLE_VALUE;
}

SHAREDSYMBOL int WINAPI ConfigureW(int ItemNumber)
{
	ShowConfigDlg();
	return FALSE;
}

SHAREDSYMBOL int WINAPI GetMinFarVersionW()
{
	return FARMANAGERVERSION;
}
