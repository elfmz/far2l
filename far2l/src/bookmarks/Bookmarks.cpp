/*
Bookmarks.cpp

Folder shortcuts
*/

#include "headers.hpp"

#include "Bookmarks.hpp"
#include <ScopeHelpers.h>
#include <fcntl.h>
#include <os_call.hpp>
#include <sys/file.h>

static std::string BookmarkFileName()
{
	return InMyConfig("settings/bookmarks.ini");
}

static std::string ResolveBookmarkFileName(const std::string &filename)
{
	char resolved[PATH_MAX];
	if (realpath(filename.c_str(), resolved))
		return resolved;

	const auto slash = filename.rfind('/');
	if (errno == ENOENT && slash != std::string::npos
			&& realpath(filename.substr(0, slash + 1).c_str(), resolved))
		return std::string(resolved) + filename.substr(slash);
	return {};
}

bool Bookmark::SameDestination(const Bookmark &other) const
{
	return Path == other.Path && Plugin == other.Plugin && PluginFile == other.PluginFile
			&& PluginData == other.PluginData;
}

bool Bookmark::operator==(const Bookmark &other) const
{
	return Name == other.Name && SameDestination(other);
}

FARString Bookmark::ExpandedPath() const
{
	FARString path;
	if (!Path.IsEmpty())
		apiExpandEnvironmentStrings(Path, path);
	return path;
}

static BookmarkList ReadBookmarks(const KeyFileReadHelper &file, int index)
{
	const auto section = ToDec(index);
	BookmarkList bookmarks;

	// Keep the first bookmark in the same section as in older profiles.
	for (size_t offset = 0;; ++offset) {
		const auto entry = offset == 0 ? section : section + "/" + ToDec(offset);
		if (offset != 0 && !file.HasSection(entry))
			break;

		Bookmark bookmark{file.GetString(entry, "Path"), file.GetString(entry, "Plugin"),
				file.GetString(entry, "PluginFile"), file.GetString(entry, "PluginData"),
				file.GetString(entry, "Name")};
		if (!bookmark.Empty())
			bookmarks.emplace_back(std::move(bookmark));

		if (index >= BookmarkHotkeyCount)
			break;
	}
	return bookmarks;
}

static void WriteBookmarks(KeyFileHelper &file, int index, const BookmarkList &bookmarks)
{
	const auto section = ToDec(index);
	file.RemoveSection(section);
	if (index < BookmarkHotkeyCount)
		file.RemoveSectionsAt(section);

	for (size_t offset = 0; offset < bookmarks.size(); ++offset) {
		const auto entry = offset == 0 ? section : section + "/" + ToDec(offset);
		const auto &bookmark = bookmarks[offset];
		file.SetString(entry, "Path", bookmark.Path.GetMB());
		file.SetString(entry, "Plugin", bookmark.Plugin.GetMB());
		file.SetString(entry, "PluginFile", bookmark.PluginFile.GetMB());
		file.SetString(entry, "PluginData", bookmark.PluginData.GetMB());
		if (!bookmark.Name.IsEmpty())
			file.SetString(entry, "Name", bookmark.Name.GetMB());
	}
}

static void CompactUnnumberedBookmarks(KeyFileHelper &file, int index)
{
	int destination = index, misses = 0;
	for (int source = index + 1; misses < BookmarkHotkeyCount; ++source) {
		if (ReadBookmarks(file, source).empty()) {
			++misses;
			continue;
		}
		file.RemoveSection(ToDec(destination));
		file.RenameSection(ToDec(source), ToDec(destination), false);
		++destination;
		misses = 0;
	}
}

static bool CanInsertAt(const KeyFileReadHelper &file, int index)
{
	for (int slot = BookmarkHotkeyCount; slot < index; ++slot) {
		if (ReadBookmarks(file, slot).empty())
			return false;
	}
	return true;
}

template <typename Update>
static bool UpdateBookmarks(Update update)
{
	const auto configuredPath = BookmarkFileName();
	const auto filename = ResolveBookmarkFileName(configuredPath);
	if (filename.empty())
		return false;

	FDScope lock((filename + ".lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (!lock.Valid() || os_call_int(flock, int(lock), LOCK_EX) == -1
			|| ResolveBookmarkFileName(configuredPath) != filename)
		return false;

	std::vector<std::pair<std::string, KeyFileValues>> expected;
	{
		KeyFileHelper file(filename);
		if (!file.IsLoaded()) {
			struct stat st{};
			if (lstat(filename.c_str(), &st) == 0 || errno != ENOENT)
				return false;
		}
		if (!update(file))
			return false;
		for (const auto &section : file.EnumSections())
			expected.emplace_back(section, *file.GetSectionValues(section));
	}

	// The file helper saves on destruction. Verify that write while still holding the lock.
	const KeyFileReadHelper saved(filename);
	return saved.IsLoaded() && saved.SectionsCount() == expected.size()
			&& std::all_of(expected.begin(), expected.end(), [&](const auto &section) {
		const auto *values = saved.GetSectionValues(section.first);
		return values && *values == section.second;
	});
}

Bookmarks::Bookmarks()
	: _kfh(BookmarkFileName())
{
}

BookmarkList Bookmarks::Get(int index) const
{
	return ReadBookmarks(_kfh, index);
}

std::optional<int> Bookmarks::Add(int index, const Bookmark &bookmark, const Bookmark *displayed)
{
	if (bookmark.Empty())
		return {};

	int position = 0;
	const bool saved = UpdateBookmarks([&](KeyFileHelper &file) {
		auto bookmarks = ReadBookmarks(file, index);
		if (displayed && (bookmarks.empty() ? !displayed->Empty() : !(bookmarks.front() == *displayed)))
			return false;
		if (bookmarks.empty() && !CanInsertAt(file, index))
			return false;

		const auto existing = std::find_if(bookmarks.begin(), bookmarks.end(), [&](const Bookmark &entry) {
			return entry.SameDestination(bookmark);
		});
		if (existing != bookmarks.end()) {
			position = int(existing - bookmarks.begin());
			return true;
		}

		if (index >= BookmarkHotkeyCount)
			bookmarks.clear();
		position = int(bookmarks.size());
		bookmarks.push_back(bookmark);
		WriteBookmarks(file, index, bookmarks);
		return true;
	});
	return saved ? std::optional<int>(position) : std::nullopt;
}

bool Bookmarks::Replace(int index, const BookmarkList &original, const BookmarkList &updated)
{
	if (original == updated)
		return true;

	return UpdateBookmarks([&](KeyFileHelper &file) {
		if (ReadBookmarks(file, index) != original || (original.empty() && !CanInsertAt(file, index)))
			return false;

		WriteBookmarks(file, index, updated);
		if (index >= BookmarkHotkeyCount && updated.empty())
			CompactUnnumberedBookmarks(file, index);
		return true;
	});
}

bool Bookmarks::Swap(int index, int other, const BookmarkList &displayed, const BookmarkList &otherDisplayed)
{
	return UpdateBookmarks([&](KeyFileHelper &file) {
		if (ReadBookmarks(file, index) != displayed || ReadBookmarks(file, other) != otherDisplayed)
			return false;
		if (displayed.empty()
				|| (other >= BookmarkHotkeyCount && displayed.size() > 1)
				|| (index >= BookmarkHotkeyCount && other >= BookmarkHotkeyCount && otherDisplayed.empty())
				|| (index >= BookmarkHotkeyCount && otherDisplayed.size() > 1))
			return false;

		WriteBookmarks(file, other, displayed);
		WriteBookmarks(file, index, otherDisplayed);
		if (index >= BookmarkHotkeyCount && otherDisplayed.empty())
			CompactUnnumberedBookmarks(file, index);
		return true;
	});
}
