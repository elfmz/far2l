#include "headers.hpp"
#include "FileLinkDetector.hpp"

#include "mix/pathmix.hpp"
#include "mix/cvtname.hpp"
#include <vector>

namespace
{
struct TokenRange
{
	size_t Start;
	size_t End;
	size_t Cursor;
};

struct LocationSuffix
{
	size_t PathLength;
	int Line;
	int Column;
};

bool IsTokenDelimiter(const wchar_t *line, size_t pos)
{
	const wchar_t ch = line[pos];
	if (iswspace(ch)) {
		size_t backslashes = 0;
		while (pos > backslashes && line[pos - backslashes - 1] == L'\\')
			++backslashes;
		return !(backslashes & 1);
	}
	return wcschr(L"\"'`<>[]{}(),;", ch) != nullptr;
}

bool FindTokenAtCursor(const wchar_t *line, size_t lineLength, int cursorPos, TokenRange &range)
{
	if (!line || !lineLength || cursorPos < 0)
		return false;

	const size_t cursor = std::min(static_cast<size_t>(cursorPos), lineLength - 1);
	if (IsTokenDelimiter(line, cursor))
		return false;

	range.Start = cursor;
	range.End = cursor + 1;
	while (range.Start > 0 && !IsTokenDelimiter(line, range.Start - 1))
		--range.Start;
	while (range.End < lineLength && !IsTokenDelimiter(line, range.End))
		++range.End;
	range.Cursor = cursor - range.Start;
	return true;
}

std::wstring UnescapePathToken(const std::wstring &token)
{
	std::wstring result;
	result.reserve(token.size());

	for (size_t i = 0; i < token.size(); ) {
		if (token[i] != L'\\') {
			result.push_back(token[i++]);
			continue;
		}

		size_t runEnd = i;
		while (runEnd < token.size() && token[runEnd] == L'\\')
			++runEnd;
		const size_t count = runEnd - i;
		if (runEnd < token.size() && iswspace(token[runEnd]) && (count & 1)) {
			result.append(count - 1, L'\\');
			result.push_back(token[runEnd]);
			i = runEnd + 1;
		} else {
			result.append(count, L'\\');
			i = runEnd;
		}
	}

	return result;
}

bool ParsePositiveInt(const std::wstring &text, size_t start, size_t end, int &value)
{
	if (start == end)
		return false;
	int result = 0;
	for (size_t i = start; i < end; ++i) {
		if (text[i] < L'0' || text[i] > L'9')
			return false;
		const int digit = text[i] - L'0';
		if (result > (INT_MAX - digit) / 10)
			return false;
		result = result * 10 + digit;
	}
	if (result <= 0)
		return false;
	value = result;
	return true;
}

std::vector<LocationSuffix> ParseLocationSuffix(const std::wstring &token, size_t cursorPos)
{
	std::vector<LocationSuffix> suffixes;
	size_t suffixEnd = token.size();
	if (suffixEnd && token[suffixEnd - 1] == L':')
		--suffixEnd;
	if (!suffixEnd)
		return suffixes;

	const size_t lastColon = token.rfind(L':', suffixEnd - 1);
	if (lastColon == std::wstring::npos)
		return suffixes;

	int trailingNumber = 0;
	if (!ParsePositiveInt(token, lastColon + 1, suffixEnd, trailingNumber))
		return suffixes;

	const size_t previousColon = lastColon ? token.rfind(L':', lastColon - 1) : std::wstring::npos;
	if (previousColon != std::wstring::npos) {
		int lineNumber = 0;
		if (ParsePositiveInt(token, previousColon + 1, lastColon, lineNumber)
				&& cursorPos < previousColon)
			suffixes.push_back({previousColon, lineNumber, trailingNumber});
	}

	if (cursorPos < lastColon)
		suffixes.push_back({lastColon, trailingNumber, -1});
	return suffixes;
}

FARString ResolveRelativePath(const std::wstring &path, const FARString &editedFilePath, bool editedPathIsDirectory)
{
	FARString fullPath;
	if (IsAbsolutePath(path.c_str())) {
		ConvertNameToFull(path.c_str(), fullPath);
		return fullPath;
	}

	FARString base = editedFilePath;
	if (editedPathIsDirectory) {
		AddEndSlash(base);
	} else {
		if (!CutToSlash(base, true))
			apiGetCurrentDirectory(base);
		AddEndSlash(base);
	}
	base.Append(path.c_str(), path.size());
	ConvertNameToFull(base.CPtr(), fullPath);
	return fullPath;
}

bool IsExistingFile(const FARString &path)
{
	const DWORD attr = apiGetFileAttributes(path.CPtr());
	return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}
}

FileLinkTarget FileLinkDetector::Get(const wchar_t *line, size_t lineLength, int cursorPos) const
{
	FileLinkTarget target;
	TokenRange range{};
	if (!FindTokenAtCursor(line, lineLength, cursorPos, range))
		return target;

	const std::wstring rawToken(line + range.Start, range.End - range.Start);
	const std::wstring token = UnescapePathToken(rawToken);
	if (token.empty())
		return target;

	FARString fullPath = ResolveRelativePath(token, m_EditedFilePath, m_EditedPathIsDirectory);
	if (IsExistingFile(fullPath)) {
		target.Path = std::move(fullPath);
		return target;
	}

	for (const auto &suffix : ParseLocationSuffix(rawToken, range.Cursor)) {
		const std::wstring path = UnescapePathToken(rawToken.substr(0, suffix.PathLength));
		fullPath = ResolveRelativePath(path, m_EditedFilePath, m_EditedPathIsDirectory);
		if (IsExistingFile(fullPath)) {
			target.Path = std::move(fullPath);
			target.Line = suffix.Line;
			target.Column = suffix.Column;
			return target;
		}
	}
	return target;
}
