/*
ffolders.cpp

Folder shortcuts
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

#include "Bookmarks.hpp"
#include "keys.hpp"
#include "lang.hpp"
#include "vmenu.hpp"
#include "ctrlobj.hpp"
#include "filepanels.hpp"
#include "panel.hpp"
#include "message.hpp"
#include "pathmix.hpp"
#include "strmix.hpp"
#include "interf.hpp"
#include "dialog.hpp"
#include "DialogBuilder.hpp"
#include <optional>

static const wchar_t HelpBookmarks[] = L"Bookmarks";

FARString BookmarkDisplayName(const Bookmark &bookmark)
{
	if (!bookmark.Name.IsEmpty())
		return bookmark.Name;

	FARString path = bookmark.PluginFile;
	if (!path.IsEmpty())
		path += WGOOD_SLASH;
	path += bookmark.ExpandedPath();

	if (path.IsEmpty() && !bookmark.Plugin.IsEmpty()) {
		path = L"@";
		path += bookmark.Plugin;
	}
	return path;
}

static bool SaveBookmarkChanges(int index, const BookmarkList &original, const BookmarkList &updated,
		Bookmark *draft = nullptr)
{
	if (Bookmarks::Replace(index, original, updated))
		return true;

	if (draft) {
		DialogBuilder recovery(Msg::Error, HelpBookmarks);
		recovery.AddText(Msg::BookmarkUpdateFailed);
		recovery.AddText(Msg::FSShortcut);
		recovery.AddEditField(&draft->Path, 50, nullptr, DIF_READONLY | DIF_SELECTONENTRY);
		recovery.AddText(Msg::FSShortcutName);
		recovery.AddEditField(&draft->Name, 50, nullptr, DIF_READONLY | DIF_SELECTONENTRY);
		recovery.AddSeparator();
		int buttonId;
		auto button = recovery.AddButton(Msg::Ok, buttonId);
		button->DefaultButton = TRUE;
		button->Flags |= DIF_CENTERGROUP;
		recovery.ShowDialog();
	} else {
		Message(MSG_WARNING, 1, Msg::Error, Msg::BookmarkUpdateFailed, Msg::Ok);
	}
	return false;
}

enum class BookmarkEditResult { Cancelled, Saved, Failed };

static BookmarkEditResult EditBookmark(int index, const BookmarkList &bookmarks, int selected)
{
	Bookmark draft = bookmarks.empty() ? Bookmark{} : bookmarks[selected];
	const FARString originalPath = draft.Path;
	DialogBuilder builder(Msg::BookmarksTitle, HelpBookmarks);
	builder.AddText(Msg::FSShortcut);
	builder.AddEditField(&draft.Path, 50, L"FS_Path", DIF_EDITPATH);
	builder.AddText(Msg::FSShortcutName);
	builder.AddEditField(&draft.Name, 50);
	builder.AddOKCancel();

	if (!builder.ShowDialog())
		return BookmarkEditResult::Cancelled;

	Bookmark bookmark = draft;
	if (bookmark.Path != originalPath) {
		Unquote(bookmark.Path);
		if (!IsLocalRootPath(bookmark.Path))
			DeleteEndSlash(bookmark.Path);

		if (bookmark.Plugin.IsEmpty() && apiGetFileAttributes(bookmark.ExpandedPath()) == INVALID_FILE_ATTRIBUTES) {
			WINPORT(SetLastError)(ERROR_PATH_NOT_FOUND);
			if (Message(MSG_WARNING | MSG_ERRORTYPE, 2, Msg::Error, bookmark.Path,
						Msg::SaveThisShortcut, Msg::Yes, Msg::No))
				return BookmarkEditResult::Cancelled;
		}
	}

	auto updated = bookmarks;
	if (updated.empty()) {
		if (!bookmark.Empty())
			updated.push_back(bookmark);
	} else if (bookmark.Empty()) {
		updated.erase(updated.begin() + selected);
	} else {
		updated[selected] = bookmark;
	}

	return SaveBookmarkChanges(index, bookmarks, updated, &draft)
			? BookmarkEditResult::Saved : BookmarkEditResult::Failed;
}

struct BookmarkPickerResult
{
	int position;
	bool refresh = false;
};

static BookmarkPickerResult RunBookmarkPicker(int index, const BookmarkList &bookmarks,
		std::optional<int> editPosition = {})
{
	FARString title;
	title.Format(L"%ls (%d)", Msg::BookmarksTitle.CPtr(), index);
	VMenu menu(title, nullptr, 0, ScrY - 4);
	menu.SetFlags(VMENU_WRAPMODE | VMENU_SHOWAMPERSAND);
	menu.SetHelp(HelpBookmarks);
	menu.SetPosition(-1, -1, 0, 0);
	if (editPosition)
		menu.SetBottomTitle(Msg::BookmarkBottom);

	const int count = int(bookmarks.size());
	const int initialPosition = std::min(editPosition.value_or(0), count - 1);
	for (int i = 0; i < count; ++i) {
		MenuItemEx item;
		item.strName = BookmarkDisplayName(bookmarks[i]);
		item.SetSelect(i == initialPosition);
		menu.AddItem(&item);
	}
	if (!count) {
		MenuItemEx item;
		item.strName = Msg::ShortcutNone;
		menu.AddItem(&item);
	}

	if (!editPosition) {
		menu.Process();
		return {menu.Modal::GetExitCode()};
	}

	menu.Show();
	while (!menu.Done()) {
		const auto key = menu.ReadInput();
		const int selected = menu.GetSelectPos();
		if (selected < 0) {
			menu.ProcessInput();
			continue;
		}

		switch (key) {
			case KEY_INS:
			case KEY_NUMPAD0:
			case KEY_CTRLN:
				if (const auto saved = CtrlObject->Cp()->ActivePanel->SaveShortcutFolder(index))
					return {*saved, true};
				Message(MSG_WARNING, 1, Msg::Error, Msg::BookmarkUpdateFailed, Msg::Ok);
				break;

			case KEY_F4:
				if (EditBookmark(index, bookmarks, selected) != BookmarkEditResult::Cancelled)
					return {selected, true};
				break;

			case KEY_DEL:
			case KEY_NUMDEL:
				if (count) {
					auto updated = bookmarks;
					updated.erase(updated.begin() + selected);
					SaveBookmarkChanges(index, bookmarks, updated);
					return {selected, true};
				}
				break;

			case KEY_SHIFTUP:
			case KEY_SHIFTNUMPAD8:
			case KEY_SHIFTNUMPAD2:
			case KEY_SHIFTDOWN: {
				const int other = selected + (key == KEY_SHIFTUP || key == KEY_SHIFTNUMPAD8 ? -1 : 1);
				if (other >= 0 && other < count) {
					auto updated = bookmarks;
					std::swap(updated[selected], updated[other]);
					return {SaveBookmarkChanges(index, bookmarks, updated) ? other : selected, true};
				}
				break;
			}

			default:
				menu.ProcessInput();
				break;
		}
	}
	return {menu.Modal::GetExitCode()};
}

BookmarkSelection SelectBookmark(int index, Bookmark &bookmark)
{
	auto bookmarks = Bookmarks().Get(index);
	if (bookmarks.empty())
		return BookmarkSelection::Empty;

	const int selected = bookmarks.size() == 1 ? 0 : RunBookmarkPicker(index, bookmarks).position;
	if (selected < 0)
		return BookmarkSelection::Cancelled;

	auto &choice = bookmarks[selected];
	choice.Path = choice.ExpandedPath();
	if (choice.Empty())
		return BookmarkSelection::Empty;

	bookmark = std::move(choice);
	return BookmarkSelection::Selected;
}

static Bookmark ManageBookmarks(int index)
{
	for (int selected = 0;;) {
		auto bookmarks = Bookmarks().Get(index);
		const auto result = RunBookmarkPicker(index, bookmarks, selected);
		if (!result.refresh)
			return result.position >= 0 && !bookmarks.empty() ? std::move(bookmarks[result.position]) : Bookmark{};
		selected = result.position;
	}
}

bool DeleteBookmark(int index, const BookmarkList &bookmarks)
{
	if (bookmarks.size() <= 1)
		return SaveBookmarkChanges(index, bookmarks, {});

	ManageBookmarks(index);
	return true;
}

static int RunBookmarksMenu(int pos, Bookmark &choice)
{
	Bookmarks bookmarks;
	VMenu menu(Msg::BookmarksTitle, nullptr, 0, ScrY - 4);
	menu.SetFlags(VMENU_WRAPMODE);
	menu.SetHelp(HelpBookmarks);
	menu.SetPosition(-1, -1, 0, 0);
	menu.SetBottomTitle(Msg::BookmarkBottom);

	for (int index = 0;; ++index) {
		const auto entries = bookmarks.Get(index);
		FARString name = entries.empty() ? FARString(Msg::ShortcutNone) : BookmarkDisplayName(entries.front());
		ReplaceStrings(name, L"&", L"&&", -1);

		MenuItemEx item;
		if (index < BookmarkHotkeyCount) {
			item.strName.Format(L"[%ls | Ctrl+Alt] + &%d   %ls", Msg::RightCtrl.CPtr(), index, name.CPtr());
			if (entries.size() > 1)
				item.Flags |= MIF_SUBMENU;
		} else {
			item.strName = name;
		}
		item.SetSelect(index == pos);
		menu.AddItem(&item);

		if (index >= BookmarkHotkeyCount && entries.empty())
			break;
	}

	menu.Show();
	while (!menu.Done()) {
		const auto key = menu.ReadInput();
		const int selected = menu.GetSelectPos();
		if (selected < 0) {
			menu.ProcessInput();
			continue;
		}
		switch (key) {
			case KEY_SHIFTUP:
			case KEY_SHIFTNUMPAD8:
			case KEY_SHIFTNUMPAD2:
			case KEY_SHIFTDOWN: {
				const int other = selected + (key == KEY_SHIFTUP || key == KEY_SHIFTNUMPAD8 ? -1 : 1);
				if (other >= 0 && other < menu.GetItemCount())
					return Bookmarks::Swap(selected, other, bookmarks.Get(selected), bookmarks.Get(other))
							? other : selected;
				break;
			}

			case KEY_DEL:
			case KEY_NUMDEL:
				DeleteBookmark(selected, bookmarks.Get(selected));
				return selected;

			case KEY_INS:
			case KEY_NUMPAD0:
			case KEY_CTRLN: {
				const auto entries = bookmarks.Get(selected);
				const Bookmark empty;
				const auto *displayed = selected < BookmarkHotkeyCount ? nullptr
						: entries.empty() ? &empty : &entries.front();
				if (!CtrlObject->Cp()->ActivePanel->SaveShortcutFolder(selected, displayed))
					Message(MSG_WARNING, 1, Msg::Error, Msg::BookmarkUpdateFailed, Msg::Ok);
				return selected;
			}

			case KEY_F4: {
				const auto entries = bookmarks.Get(selected);
				if (entries.size() > 1) {
					ManageBookmarks(selected);
					return selected;
				}
				if (EditBookmark(selected, entries, 0) != BookmarkEditResult::Cancelled)
					return selected;
				break;
			}

			case KEY_RIGHT:
			case KEY_NUMPAD6:
				if (selected < BookmarkHotkeyCount) {
					ManageBookmarks(selected);
					return selected;
				}
				menu.ProcessInput();
				break;

			default:
				menu.ProcessInput();
				break;
		}
	}

	const int index = menu.Modal::GetExitCode();
	if (index < 0)
		return -1;

	auto entries = bookmarks.Get(index);
	if (entries.size() > 1) {
		choice = ManageBookmarks(index);
		if (choice.Empty())
			return index;
	} else if (!entries.empty()) {
		choice = std::move(entries.front());
	}
	return -1;
}

void ShowBookmarksMenu(int pos)
{
	Bookmark choice;
	while (pos >= 0)
		pos = RunBookmarksMenu(pos, choice);

	choice.Path = choice.ExpandedPath();
	if (!choice.Empty())
		CtrlObject->Cp()->ActivePanel->ExecShortcutFolder(choice);
}
