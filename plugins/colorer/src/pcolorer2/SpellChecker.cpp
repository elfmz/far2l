#include "SpellChecker.h"
#include <WideMB.h>
#include <colorer/Common.h>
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

bool isLetter(wchar_t ch)
{
  return ch <= 0xffff ? Character::isLetter(ch) : std::iswalpha(ch);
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

std::vector<SpellWord> spellWords(std::wstring_view text)
{
  std::vector<SpellWord> words;
  for (size_t pos = 0; pos < text.size();) {
    if (!isLetter(text[pos])) {
      ++pos;
      continue;
    }

    const size_t start = pos++;
    while (pos < text.size()) {
      const auto ch = text[pos];
      if (!isLetter(ch) && !isMark(ch) &&
          !((ch == L'\'' || ch == L'\u2019') && pos + 1 < text.size() && isLetter(text[pos + 1]))) {
        break;
      }
      ++pos;
    }

    if (isUrl(text, start, pos)) {
      while (pos < text.size() && !std::iswspace(text[pos]) &&
             text[pos] != L'>' && text[pos] != L')' && text[pos] != L'`' && text[pos] != L'"') {
        ++pos;
      }
    }
    else if (pos - start <= 128 &&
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
  EnchantDict* dict = nullptr;
  EnchantBroker* (*init)() = nullptr;
  void (*freeBroker)(EnchantBroker*) = nullptr;
  EnchantDict* (*requestDict)(EnchantBroker*, const char*) = nullptr;
  void (*freeDict)(EnchantBroker*, EnchantDict*) = nullptr;
  int (*checkWord)(EnchantDict*, const char*, ssize_t) = nullptr;
  char** (*suggest)(EnchantDict*, const char*, ssize_t, size_t*) = nullptr;
  void (*freeList)(EnchantDict*, char**) = nullptr;
  std::unordered_map<std::string, int> checkedWords;

  ~Enchant()
  {
    if (dict) {
      freeDict(broker, dict);
    }
    if (broker) {
      freeBroker(broker);
    }
    if (library) {
      dlclose(library);
    }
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
        loadSymbol(library, freeDict, "enchant_broker_free_dict") &&
        loadSymbol(library, checkWord, "enchant_dict_check") &&
        loadSymbol(library, suggest, "enchant_dict_suggest") &&
        loadSymbol(library, freeList, "enchant_dict_free_string_list") &&
        (broker = init());
  }
};

SpellChecker::SpellChecker() = default;
SpellChecker::~SpellChecker() = default;

void SpellChecker::setLanguage(std::string newLanguage)
{
  if (language != newLanguage) {
    language = std::move(newLanguage);
    if (enchant && enchant->dict) {
      enchant->freeDict(enchant->broker, enchant->dict);
      enchant->dict = nullptr;
      enchant->checkedWords.clear();
    }
    attempted = false;
  }
}

SpellChecker::Status SpellChecker::prepare(bool retry)
{
  if (!attempted || (retry && status != Status::Ready)) {
    attempted = true;
    if (!enchant) {
      auto backend = std::make_unique<Enchant>();
      if (!backend->load()) {
        return status = Status::LibraryUnavailable;
      }
      enchant = std::move(backend);
    }
    const std::string tag = language == "auto" ? localeLanguage() : language;
    enchant->dict = enchant->requestDict(enchant->broker, tag.c_str());
    if (!enchant->dict) {
      return status = Status::DictionaryUnavailable;
    }
    status = Status::Ready;
  }
  return status;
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

  const int result = enchant->checkWord(enchant->dict, utf8.c_str(), utf8.size());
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
  size_t count = 0;
  char** list = enchant->suggest(enchant->dict, utf8.c_str(), utf8.size(), &count);
  const auto free = [this](char** values) { enchant->freeList(enchant->dict, values); };
  const std::unique_ptr<char*, decltype(free)> ownedList(list, free);

  std::vector<std::wstring> result;
  for (size_t i = 0; list && i < count; ++i) {
    std::wstring suggestion = MB2Wide(list[i]);
    if (!suggestion.empty() && suggestion != word &&
        suggestion.find_first_of(L"\r\n\t") == std::wstring::npos) {
      result.emplace_back(std::move(suggestion));
    }
  }
  return result;
}
