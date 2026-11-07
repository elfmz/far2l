#include "GitIgnore.hpp"
#include <cstdio>
#include <cstdlib>
#include <fcntl.h>
#include <fnmatch.h>
#include <locale.h>
#include <string_view>
#include <sys/stat.h>
#include <unordered_map>
#include <unistd.h>
#include <utility>
#include <vector>

namespace
{
std::string Join(const std::string &parent, const std::string &name)
{
	return parent == "/" ? parent + name : parent + "/" + name;
}

bool IsGlobstar(const std::string &component)
{
	return component.size() >= 2 && component.find_first_not_of('*') == std::string::npos;
}

struct Rule
{
	std::string basename;
	std::vector<std::string> path;
	bool negated = false;
	bool directoryOnly = false;

	bool Matches(const std::string &name, std::string_view relative) const
	{
		if (path.empty())
			return fnmatch(basename.c_str(), name.c_str(), 0) == 0;

		// Ordinary globs match one component. A whole ** component can absorb
		// additional directories when the rest of the pattern does not match.
		size_t pattern = 0, start = 0;
		size_t globstar = std::string::npos, retry = 0;
		while (start < relative.size()) {
			if (pattern < path.size() && IsGlobstar(path[pattern])) {
				if (pattern + 1 == path.size())
					return true; // A trailing /** matches descendants only.
				globstar = pattern++;
				retry = start;
				continue;
			}

			const size_t slash = relative.find('/', start);
			const bool last = slash == std::string_view::npos;
			const std::string component = last ? std::string{} : std::string(relative.substr(start, slash - start));
			if (pattern < path.size() && fnmatch(path[pattern].c_str(), last ? name.c_str() : component.c_str(), 0) == 0) {
				++pattern;
				start = last ? relative.size() : slash + 1;
				continue;
			}

			if (globstar == std::string::npos)
				return false;
			const size_t next = relative.find('/', retry);
			if (next == std::string_view::npos)
				return false;
			retry = start = next + 1;
			pattern = globstar + 1;
		}

		return pattern == path.size();
	}
};

bool IsEscaped(std::string_view pattern, size_t pos)
{
	const size_t end = pos;
	while (pos && pattern[pos - 1] == '\\')
		--pos;
	return (end - pos) % 2 != 0;
}

size_t ClassEnd(std::string_view pattern, size_t start)
{
	size_t pos = start + 1;
	if (pos < pattern.size() && (pattern[pos] == '!' || pattern[pos] == '^'))
		++pos;
	if (pos < pattern.size() && pattern[pos] == ']')
		++pos;
	for (; pos < pattern.size(); ++pos) {
		if (pattern[pos] == ']')
			return pos;
		if (pattern[pos] == '\\')
			++pos;
		else if (pattern.substr(pos, 2) == "[:") {
			const auto end = pattern.find(":]", pos + 2);
			if (end == std::string_view::npos)
				return end;
			pos = end + 1;
		}
	}
	return std::string_view::npos;
}

void AddRule(std::vector<Rule> &rules, std::string_view line)
{
	if (!line.empty() && line.back() == '\n')
		line.remove_suffix(1);
	if (!line.empty() && line.back() == '\r')
		line.remove_suffix(1);
	while (!line.empty() && line.back() == ' ' && !IsEscaped(line, line.size() - 1))
		line.remove_suffix(1);
	if (line.empty() || line.front() == '#' || line.find('\0') != std::string_view::npos)
		return;

	Rule rule;
	if (line.front() == '!') {
		rule.negated = true;
		line.remove_prefix(1);
	}
	if (!line.empty() && line.back() == '/') {
		rule.directoryOnly = true;
		line.remove_suffix(1);
	}
	if (line.empty())
		return;

	const bool anchored = line.front() == '/';
	if (anchored)
		line.remove_prefix(1);
	size_t start = 0;
	for (size_t pos = 0; pos < line.size(); ++pos) {
		if (line[pos] == '[' && !IsEscaped(line, pos)) {
			pos = ClassEnd(line, pos);
			if (pos == std::string_view::npos)
				return;
		} else if (line[pos] == '/') {
			const size_t end = pos - IsEscaped(line, pos);
			if (end == start)
				return;
			rule.path.emplace_back(line.substr(start, end - start));
			start = pos + 1;
		}
	}
	if (!anchored && line.find('/') == std::string_view::npos) {
		rule.basename = line;
	} else {
		if (start == line.size())
			return;
		rule.path.emplace_back(line.substr(start));
		// A single anchored component, including /**, is just a basename
		// pattern restricted to direct children.
		if (rule.path.size() == 1 && IsGlobstar(rule.path.front()))
			rule.path.front() = "*";
	}
	rules.push_back(std::move(rule));
}

std::vector<Rule> ReadRules(const std::string &directory)
{
	std::vector<Rule> rules;
	const int fd = open(Join(directory, ".gitignore").c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return rules;

	struct stat info{};
	FILE *file = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) ? fdopen(fd, "r") : nullptr;
	if (!file) {
		close(fd);
		return rules;
	}

	char *line = nullptr;
	size_t capacity = 0;
	ssize_t length;
	bool firstLine = true;
	while ((length = getline(&line, &capacity, file)) >= 0) {
		std::string_view rule(line, length);
		// Git accepts a UTF-8 BOM at the start of the first line.
		if (firstLine && rule.substr(0, 3) == "\xef\xbb\xbf")
			rule.remove_prefix(3);
		firstLine = false;
		AddRule(rules, rule);
	}
	free(line);
	fclose(file);
	return rules;
}

struct Directory
{
	const std::string *path = nullptr;
	const Directory *inherited = nullptr;
	std::vector<Rule> rules;
	size_t prefixLength = 0;
	bool inRepository = false;
	bool inMetadata = false;
};

// Git's wildcards and character classes operate on bytes in the C locale.
struct ScopedMatchLocale
{
	const locale_t previous;

	explicit ScopedMatchLocale(locale_t locale) : previous(locale ? uselocale(locale) : nullptr) {}
	~ScopedMatchLocale()
	{
		if (previous)
			uselocale(previous);
	}
};
}

struct GitIgnoreFilter::Impl
{
	std::unordered_map<std::string, Directory> directories;
	std::unordered_map<std::string, const Directory *> resolved;
	const Directory *current = nullptr;
	const locale_t matchLocale = newlocale(LC_CTYPE_MASK | LC_COLLATE_MASK, "C", nullptr);

	~Impl()
	{
		if (matchLocale)
			freelocale(matchLocale);
	}

	const Directory &GetDirectory(const std::string &path)
	{
		auto [it, inserted] = directories.try_emplace(path);
		auto &directory = it->second;
		if (!inserted)
			return directory;

		directory.path = &it->first;
		if (path != "/") {
			const size_t slash = path.rfind('/');
			const auto &parent = GetDirectory(path.substr(0, slash ? slash : 1));
			directory.inRepository = parent.inRepository;
			directory.inMetadata = parent.inMetadata
					|| (parent.inRepository && path.compare(slash + 1, std::string::npos, ".git") == 0);
			directory.inherited = parent.rules.empty() ? parent.inherited : &parent;
		}

		if (!directory.inMetadata) {
			struct stat marker{};
			if (lstat(Join(path, ".git").c_str(), &marker) == 0
					&& (S_ISDIR(marker.st_mode) || S_ISREG(marker.st_mode))) {
				directory.inRepository = true;
				directory.inherited = nullptr;
			}
			if (directory.inRepository)
				directory.rules = ReadRules(path);
		}
		directory.prefixLength = path == "/" ? 1 : path.size() + 1;
		return directory;
	}

	const Directory *Resolve(const std::string &parent)
	{
		auto [it, inserted] = resolved.try_emplace(parent, nullptr);
		if (inserted) {
			if (char *physical = realpath(parent.c_str(), nullptr)) {
				const std::string path(physical);
				free(physical);
				it->second = &GetDirectory(path);
			}
		}
		return it->second;
	}
};

GitIgnoreFilter::GitIgnoreFilter() : _impl(new Impl)
{
}

GitIgnoreFilter::~GitIgnoreFilter() = default;

bool GitIgnoreFilter::SetDirectory(const std::string &path)
{
	_impl->current = _impl->Resolve(path);
	return _impl->current && _impl->current->inRepository;
}

bool GitIgnoreFilter::IsIgnored(const std::string &name, bool directory) const
{
	const auto *context = _impl->current;
	if (!context || !context->inRepository)
		return false;
	if (context->inMetadata || name == ".git")
		return true;
	if (context->rules.empty() && !context->inherited)
		return false;

	const ScopedMatchLocale locale(_impl->matchLocale);
	std::string path;
	for (const Directory *scope = context; scope; scope = scope->inherited) {
		for (auto it = scope->rules.rbegin(); it != scope->rules.rend(); ++it) {
			if (it->directoryOnly && !directory)
				continue;
			std::string_view relative;
			if (!it->path.empty()) {
				if (path.empty())
					path = Join(*context->path, name);
				relative = std::string_view(path).substr(scope->prefixLength);
			}
			if (it->Matches(name, relative))
				return !it->negated;
		}
	}
	return false;
}
