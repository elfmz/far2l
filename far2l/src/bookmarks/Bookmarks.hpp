#pragma once
#include <KeyFileHelper.h>
#include <optional>
#include "FARString.hpp"

void CheckForImportLegacyShortcuts();

constexpr int BookmarkHotkeyCount = 10;

struct Bookmark
{
	FARString Path, Plugin, PluginFile, PluginData, Name;

	bool Empty() const { return Path.IsEmpty() && Plugin.IsEmpty(); }
	bool SameDestination(const Bookmark &other) const;
	bool operator==(const Bookmark &other) const;
	FARString ExpandedPath() const;
};

using BookmarkList = std::vector<Bookmark>;

class Bookmarks
{
	KeyFileReadHelper _kfh;

public:
	Bookmarks();

	BookmarkList Get(int index) const;
	static std::optional<int> Add(int index, const Bookmark &bookmark, const Bookmark *displayed = nullptr);
	static bool Replace(int index, const BookmarkList &original, const BookmarkList &updated);
	static bool Swap(int index, int other, const BookmarkList &displayed, const BookmarkList &otherDisplayed);
};

FARString BookmarkDisplayName(const Bookmark &bookmark);
enum class BookmarkSelection { Empty, Cancelled, Selected };
// On success the selected bookmark contains its expanded path.
BookmarkSelection SelectBookmark(int index, Bookmark &bookmark);
bool DeleteBookmark(int index, const BookmarkList &bookmarks);
void ShowBookmarksMenu(int Pos = 0);
