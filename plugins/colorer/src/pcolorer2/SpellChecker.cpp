#include "SpellChecker.h"
#include <WideMB.h>
#include <colorer/Common.h>
#include <utils.h>
#include <algorithm>
#include <clocale>
#include <cstdlib>
#include <cwctype>
#include <dlfcn.h>
#include <fstream>
#include <sys/stat.h>
#include <sys/types.h>
#include <unordered_map>

namespace
{
struct EnchantBroker;
struct EnchantDict;
using DictDescribe = void (*)(const char*, const char*, const char*, const char*, void*);

bool isLetter(wchar_t ch)
{
  return ch <= 0xffff ? Character::isLetter(ch) : std::iswalpha(ch);
}

bool isUpper(wchar_t ch)
{
  return ch <= 0xffff ? Character::isUpperCase(ch) : std::iswupper(ch);
}

bool isLower(wchar_t ch)
{
  return ch <= 0xffff ? Character::isLowerCase(ch) : std::iswlower(ch);
}

bool shortAllCaps(std::wstring_view text, size_t start, size_t end)
{
  if (end <= start || end - start > 5) {
    return false;
  }
  return std::all_of(text.begin() + static_cast<std::ptrdiff_t>(start),
                     text.begin() + static_cast<std::ptrdiff_t>(end), isUpper);
}

bool hasCyrillicLetters(std::wstring_view text)
{
  return std::any_of(text.begin(), text.end(), [](wchar_t ch) {
    return ((ch >= 0x0400 && ch <= 0x052f) || (ch >= 0x1c80 && ch <= 0x1c8f) ||
            (ch >= 0xa640 && ch <= 0xa69f)) && isLetter(ch);
  });
}

bool isMark(wchar_t ch)
{
  if (ch < 0x80 || ch > 0xffff) {
    return false;
  }
  const auto category = Character::getCategory(ch);
  return category == CHAR_CATEGORY_Mc || category == CHAR_CATEGORY_Me || category == CHAR_CATEGORY_Mn;
}

// RFC 3986 scheme characters after the leading letter. The word scanner stops at
// '+', '-', and '.', so a scheme such as myproto+https is otherwise split.
bool isSchemeChar(wchar_t ch)
{
  return (ch >= L'A' && ch <= L'Z') || (ch >= L'a' && ch <= L'z') || (ch >= L'0' && ch <= L'9') ||
         ch == L'+' || ch == L'-' || ch == L'.';
}

bool isUrl(std::wstring_view text, size_t start, size_t end, size_t& schemeEnd, bool& schemeUrl)
{
  if (text.substr(start, 4) == L"www.") {
    return true;
  }
  // Words advance left to right. A later word that still ends inside this run
  // shares the same scheme end, so the run is scanned only once.
  if (end >= schemeEnd) {
    schemeEnd = end;
    while (schemeEnd < text.size() && isSchemeChar(text[schemeEnd])) {
      ++schemeEnd;
    }
    schemeUrl = text.substr(schemeEnd, 3) == L"://";
  }
  return schemeUrl;
}

std::string localeTag(const char* locale)
{
  std::string tag = locale ? locale : "";
  tag = tag.substr(0, tag.find_first_of(".@"));
  const auto language = tag.substr(0, tag.find_first_of("_-"));
  // POSIX locale names start with a language code. A bare codeset (e.g. UTF-8) has none.
  if (language.size() < 2 || language.size() > 3 ||
      language.find_first_not_of("abcdefghijklmnopqrstuvwxyz") != std::string::npos ||
      (tag.size() != language.size() && tag.size() < language.size() + 3)) {
    return {};
  }
  return tag;
}

std::string localeLanguage()
{
  for (int category : {LC_MESSAGES, LC_CTYPE}) {
    if (auto tag = localeTag(std::setlocale(category, nullptr)); !tag.empty()) {
      return tag;
    }
  }
  if (auto tag = localeTag(std::getenv("LANG")); !tag.empty()) {
    return tag;
  }
  return "en_US";
}

template <typename Function>
bool loadSymbol(void* library, Function& function, const char* name)
{
  function = reinterpret_cast<Function>(dlsym(library, name));
  return function != nullptr;
}

// Characters that glue to a word, so an identifier is not checked in parts.
bool sticksLeft(wchar_t ch)
{
  return std::iswdigit(ch) || ch == L'_' || ch == L'@' || ch == L'#' || ch == L'\\';
}

bool sticksRight(wchar_t ch)
{
  return std::iswdigit(ch) || ch == L'_';
}
}

void appendSpellWords(std::vector<SpellWord>& words, std::wstring_view text, size_t limit, size_t offset,
                      std::optional<wchar_t> leftContext, std::optional<wchar_t> rightContext)
{
  limit = std::min(limit, text.size());
  size_t schemeEnd = 0;
  bool schemeUrl = false;
  for (size_t pos = 0; pos < limit;) {
    if (!isLetter(text[pos])) {
      ++pos;
      continue;
    }

    const size_t start = pos++;
    // Inspect the boundary character to detect words that extend past the limit.
    while (pos < text.size() && pos <= limit) {
      const auto ch = text[pos];
      if (!isLetter(ch) && !isMark(ch) &&
          !((ch == L'\'' || ch == L'\u2019') && pos + 1 < text.size() && isLetter(text[pos + 1]))) {
        break;
      }
      ++pos;
    }

    if (isUrl(text, start, pos, schemeEnd, schemeUrl)) {
      while (pos < limit && !std::iswspace(text[pos]) &&
             text[pos] != L'>' && text[pos] != L')' && text[pos] != L'`' && text[pos] != L'"') {
        ++pos;
      }
    }
    else if (pos <= limit && pos - start <= 128 &&
             // At a run edge the context carries the real neighbor; nullopt is a hard boundary.
             (start > 0 ? !sticksLeft(text[start - 1]) : (!leftContext || !sticksLeft(*leftContext))) &&
             (pos < text.size() ? !sticksRight(text[pos]) : (!rightContext || !sticksRight(*rightContext)))) {
      words.push_back({static_cast<int>(offset + start), static_cast<int>(offset + pos)});
    }
  }
}

const SpellWord* partAtCaret(const std::vector<SpellWord>& parts, int caret, int tokenEnd)
{
  const SpellWord* ending = nullptr;
  for (const auto& part : parts) {
    if (part.start <= caret && caret < part.end) {
      return &part;
    }
    if (caret == tokenEnd && part.end == caret) {
      ending = &part;
    }
  }
  return ending;
}

void splitSpellWord(std::vector<SpellWord>& parts, std::wstring_view line, SpellWord word)
{
  const auto start = static_cast<size_t>(word.start);
  const auto end = static_cast<size_t>(word.end);
  size_t part = start;
  for (size_t i = start + 1; i <= end; ++i) {
    const bool done = i == end;
    const bool camel = !done && isLower(line[i - 1]) && isUpper(line[i]);
    const bool acronym = !done && i + 1 < end && isUpper(line[i - 1]) && isUpper(line[i]) &&
                         isLower(line[i + 1]);
    if (!done && !camel && !acronym) {
      continue;
    }
    if (i - part > 1 && !shortAllCaps(line, part, i)) {
      parts.push_back({static_cast<int>(part), static_cast<int>(i)});
    }
    part = i;
  }
}

struct SpellChecker::Enchant
{
  void* library = nullptr;
  EnchantBroker* broker = nullptr;
  std::vector<EnchantDict*> dictionaries;
  EnchantBroker* (*init)() = nullptr;
  void (*freeBroker)(EnchantBroker*) = nullptr;
  EnchantDict* (*requestDict)(EnchantBroker*, const char*) = nullptr;
  void (*addToSession)(EnchantDict*, const char*, ssize_t) = nullptr;
  void (*listDicts)(EnchantBroker*, DictDescribe, void*) = nullptr;
  void (*freeDict)(EnchantBroker*, EnchantDict*) = nullptr;
  int (*checkWord)(EnchantDict*, const char*, ssize_t) = nullptr;
  char** (*suggest)(EnchantDict*, const char*, ssize_t, size_t*) = nullptr;
  void (*freeList)(EnchantDict*, char**) = nullptr;
  std::unordered_map<std::string, int> checkedWords;

  ~Enchant()
  {
    clearDictionaries();
    if (broker) {
      freeBroker(broker);
    }
    if (library) {
      dlclose(library);
    }
  }

  void clearDictionaries()
  {
    for (auto* dict : dictionaries) {
      freeDict(broker, dict);
    }
    dictionaries.clear();
    checkedWords.clear();
  }

  void resetLibrary()
  {
    if (broker) {
      freeBroker(broker);
      broker = nullptr;
    }
    if (library) {
      dlclose(library);
      library = nullptr;
    }
    init = nullptr;
    freeBroker = nullptr;
    requestDict = nullptr;
    addToSession = nullptr;
    listDicts = nullptr;
    freeDict = nullptr;
    checkWord = nullptr;
    suggest = nullptr;
    freeList = nullptr;
  }

  bool openLibrary(const char* name)
  {
    library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
      return false;
    }
    if (loadSymbol(library, init, "enchant_broker_init") &&
        loadSymbol(library, freeBroker, "enchant_broker_free") &&
        loadSymbol(library, requestDict, "enchant_broker_request_dict") &&
        loadSymbol(library, addToSession, "enchant_dict_add_to_session") &&
        loadSymbol(library, listDicts, "enchant_broker_list_dicts") &&
        loadSymbol(library, freeDict, "enchant_broker_free_dict") &&
        loadSymbol(library, checkWord, "enchant_dict_check") &&
        loadSymbol(library, suggest, "enchant_dict_suggest") &&
        loadSymbol(library, freeList, "enchant_dict_free_string_list") &&
        (broker = init())) {
      return true;
    }
    resetLibrary();
    return false;
  }

  bool load()
  {
#ifdef __APPLE__
    const char* names[] = {
        "libenchant-2.2.dylib",
        "/opt/homebrew/opt/enchant/lib/libenchant-2.2.dylib",
        "/usr/local/opt/enchant/lib/libenchant-2.2.dylib",
        "/opt/local/lib/libenchant-2.2.dylib"};
#else
    const char* names[] = {"libenchant-2.so.2"};
#endif
    const char* configuredPath = std::getenv("FARCOLORER_ENCHANT_LIBRARY");
    if (configuredPath && *configuredPath) {
      return *configuredPath == '/' && openLibrary(configuredPath);
    }
    for (const char* name : names) {
      if (openLibrary(name)) {
        return true;
      }
    }
    return false;
  }
};

SpellChecker::SpellChecker(const char* bundledWordsPath, const std::string& userWordsPath)
{
  for (const char* path : {bundledWordsPath, userWordsPath.c_str()}) {
    struct stat entry {};
    if (stat(path, &entry) != 0 || !S_ISREG(entry.st_mode)) {
      continue;
    }
    std::ifstream file(path);
    bool firstLine = true;
    for (std::string word; std::getline(file, word); firstLine = false) {
      if (firstLine && word.compare(0, 3, "\xef\xbb\xbf") == 0) {
        word.erase(0, 3);
      }
      StrTrim(word, " \t\r");
      if (!word.empty() && word.front() != '#') {
        sessionWords.push_back(std::move(word));
      }
    }
  }
}

SpellChecker::~SpellChecker() = default;

std::vector<std::string> SpellChecker::dictionaryTags(const std::string& language)
{
  if (language == SystemLocale) {
    return {localeLanguage()};
  }
  std::vector<std::string> tags;
  StrExplode(tags, language, ",");
  return tags;
}

std::vector<std::string> SpellChecker::listDictionaries() const
{
  std::vector<std::string> tags;
  if (!enchant) {
    return tags;
  }
  enchant->listDicts(enchant->broker, [](const char* tag, const char*, const char*, const char*,
                                      void* data) {
    if (tag && *tag) {
      static_cast<std::vector<std::string>*>(data)->emplace_back(tag);
    }
  }, &tags);
  return tags;
}

SpellChecker::Status SpellChecker::prepare(std::string_view newLanguage, bool retry)
{
  const bool allAvailable = enchant && !enchant->dictionaries.empty() && unavailable.empty();
  if (!language || *language != newLanguage || (retry && !allAvailable)) {
    language = newLanguage;
    unavailable.clear();
    if (enchant) {
      // Keep provider modules loaded across language changes and dictionary retries.
      enchant->clearDictionaries();
    }
    else {
      auto backend = std::make_unique<Enchant>();
      if (!backend->load()) {
        return Status::LibraryUnavailable;
      }
      enchant = std::move(backend);
    }
    // A combined Enchant dictionary can apply one language's exclusions to the others.
    for (const auto& tag : dictionaryTags(*language)) {
      if (auto* dict = enchant->requestDict(enchant->broker, tag.c_str())) {
        enchant->dictionaries.push_back(dict);
      }
      else {
        unavailable.push_back(tag);
      }
    }
    if (!enchant->dictionaries.empty()) {
      for (const auto& word : sessionWords) {
        enchant->addToSession(enchant->dictionaries.front(), word.c_str(), word.size());
      }
    }
  }
  if (!enchant) {
    return Status::LibraryUnavailable;
  }
  return enchant->dictionaries.empty() ? Status::DictionaryUnavailable : Status::Ready;
}

int SpellChecker::check(std::wstring_view word)
{
  std::string utf8;
  Wide2MB_UnescapedAppend(word.data(), word.size(), utf8);
  auto& cache = enchant->checkedWords;
  const auto found = cache.find(utf8);
  if (found != cache.end()) {
    return found->second;
  }

  int result = 1;
  for (auto* dict : enchant->dictionaries) {
    const int checked = enchant->checkWord(dict, utf8.c_str(), utf8.size());
    if (checked == 0) {
      result = 0;
      break;
    }
    if (checked < 0) {
      result = checked;
    }
  }
  if (result >= 0) {
    if (cache.size() >= 4096) {
      cache.clear();
    }
    cache.emplace(std::move(utf8), result);
  }
  return result;
}

std::vector<std::wstring> SpellChecker::suggestions(std::wstring_view word) const
{
  std::string utf8;
  Wide2MB_UnescapedAppend(word.data(), word.size(), utf8);
  std::vector<std::wstring> result;
  for (auto* dict : enchant->dictionaries) {
    size_t count = 0;
    char** list = enchant->suggest(dict, utf8.c_str(), utf8.size(), &count);
    const auto free = [this, dict](char** values) { enchant->freeList(dict, values); };
    const std::unique_ptr<char*, decltype(free)> ownedList(list, free);

    for (size_t i = 0; list && i < count; ++i) {
      std::wstring suggestion = MB2Wide(list[i]);
      if (!suggestion.empty() && suggestion != word &&
          suggestion.find_first_of(L"\r\n\t") == std::wstring::npos &&
          std::find(result.begin(), result.end(), suggestion) == result.end()) {
        result.emplace_back(std::move(suggestion));
      }
    }
  }
  if (enchant->dictionaries.size() > 1 && hasCyrillicLetters(word)) {
    const auto firstOther = std::stable_partition(result.begin(), result.end(), hasCyrillicLetters);
    if (firstOther != result.begin()) {
      result.erase(firstOther, result.end());
    }
  }
  return result;
}
