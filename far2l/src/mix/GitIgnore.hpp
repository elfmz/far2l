#pragma once

#include <memory>
#include <string>

// Applies per-directory .gitignore rules during one local file search.
class GitIgnoreFilter
{
	struct Impl;
	std::unique_ptr<Impl> _impl;

public:
	GitIgnoreFilter();
	~GitIgnoreFilter();
	bool SetDirectory(const std::string &path);
	bool IsIgnored(const std::string &name, bool directory) const;
};
