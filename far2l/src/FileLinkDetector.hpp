#pragma once

#include <cstddef>
#include "FARString.hpp"

struct FileLinkTarget
{
	FARString Path;
	int Line{-1};
	int Column{-1};

	explicit operator bool() const { return !Path.IsEmpty(); }
};

class FileLinkDetector
{
	FARString m_EditedFilePath;
	bool m_EditedPathIsDirectory;

public:
	explicit FileLinkDetector(const wchar_t *editedFilePath, bool editedPathIsDirectory = false)
			: m_EditedFilePath(editedFilePath), m_EditedPathIsDirectory(editedPathIsDirectory) {}

	FileLinkTarget Get(const wchar_t *line, size_t lineLength, int cursorPos) const;
};
