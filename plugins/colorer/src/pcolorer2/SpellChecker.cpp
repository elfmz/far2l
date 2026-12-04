#include "SpellChecker.h"
#include <WideMB.h>
#include <colorer/Common.h>
#include <utils.h>
#include <algorithm>
#include <clocale>
#include <cstdlib>
#include <cwctype>
#include <dlfcn.h>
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

bool isUrl(std::wstring_view text, size_t start, size_t end)
{
  return text.substr(end, 3) == L"://" || text.substr(start, 4) == L"www.";
}

std::string localeLanguage()
{
  for (int category : {LC_MESSAGES, LC_CTYPE}) {
    const char* locale = std::setlocale(category, nullptr);
    std::string tag = locale ? locale : "";
    tag = tag.substr(0, tag.find_first_of(".@"));
    if (!tag.empty() && tag != "C" && tag != "POSIX") {
      return tag;
    }
  }
  return "en_US";
}

template <typename Function>
bool loadSymbol(void* library, Function& function, const char* name)
{
  function = reinterpret_cast<Function>(dlsym(library, name));
  return function != nullptr;
}
}

std::vector<SpellWord> spellWords(std::wstring_view text, size_t limit)
{
  limit = std::min(limit, text.size());
  std::vector<SpellWord> words;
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

    if (isUrl(text, start, pos)) {
      while (pos < limit && !std::iswspace(text[pos]) &&
             text[pos] != L'>' && text[pos] != L')' && text[pos] != L'`' && text[pos] != L'"') {
        ++pos;
      }
    }
    else if (pos <= limit && pos - start <= 128 &&
             (start == 0 || (!std::iswdigit(text[start - 1]) && text[start - 1] != L'_')) &&
             (pos == text.size() || (!std::iswdigit(text[pos]) && text[pos] != L'_'))) {
      words.push_back({static_cast<int>(start), static_cast<int>(pos)});
    }
  }
  return words;
}

struct SpellChecker::Enchant
{
  void* library = nullptr;
  EnchantBroker* broker = nullptr;
  std::vector<EnchantDict*> dictionaries;
  EnchantBroker* (*init)() = nullptr;
  void (*freeBroker)(EnchantBroker*) = nullptr;
  EnchantDict* (*requestDict)(EnchantBroker*, const char*) = nullptr;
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
    const char* configuredPath = std::getenv("FAR2L_ENCHANT_LIBRARY");
    if (configuredPath && *configuredPath) {
      if (*configuredPath == '/') {
        library = dlopen(configuredPath, RTLD_NOW | RTLD_LOCAL);
      }
    }
    else {
      for (const char* name : names) {
        library = dlopen(name, RTLD_NOW | RTLD_LOCAL);
        if (library) {
          break;
        }
      }
    }
    return library &&
        loadSymbol(library, init, "enchant_broker_init") &&
        loadSymbol(library, freeBroker, "enchant_broker_free") &&
        loadSymbol(library, requestDict, "enchant_broker_request_dict") &&
        loadSymbol(library, listDicts, "enchant_broker_list_dicts") &&
        loadSymbol(library, freeDict, "enchant_broker_free_dict") &&
        loadSymbol(library, checkWord, "enchant_dict_check") &&
        loadSymbol(library, suggest, "enchant_dict_suggest") &&
        loadSymbol(library, freeList, "enchant_dict_free_string_list") &&
        (broker = init());
  }
};

SpellChecker::SpellChecker() = default;
SpellChecker::~SpellChecker() = default;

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
  const bool allAvailable = status == Status::Ready && unavailable.empty();
  if (attempted && language == newLanguage && (!retry || allAvailable)) {
    return status;
  }
  language = newLanguage;
  attempted = true;
  unavailable.clear();
  if (retry) {
    // A new broker can discover dictionaries installed since the previous attempt.
    enchant.reset();
  }
  if (enchant) {
    enchant->clearDictionaries();
  }
  else {
    auto backend = std::make_unique<Enchant>();
    if (!backend->load()) {
      return status = Status::LibraryUnavailable;
    }
    enchant = std::move(backend);
  }
  std::vector<std::string> tags;
  StrExplode(tags, language == SystemLocale ? localeLanguage() : language, ",");
  for (const auto& tag : tags) {
    if (auto* dict = enchant->requestDict(enchant->broker, tag.c_str())) {
      enchant->dictionaries.push_back(dict);
    }
    else {
      unavailable.push_back(tag);
    }
  }
  return status = enchant->dictionaries.empty() ? Status::DictionaryUnavailable : Status::Ready;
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
