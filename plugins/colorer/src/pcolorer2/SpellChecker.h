#ifndef PCOLORER_SPELLCHECKER_H
#define PCOLORER_SPELLCHECKER_H

#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct SpellWord
{
  int start;
  int end;
};

std::vector<SpellWord> spellWords(std::wstring_view text, size_t limit = std::wstring_view::npos);

class SpellChecker
{
 public:
  enum class Status { Ready, LibraryUnavailable, DictionaryUnavailable };
  static constexpr char SystemLocale[] = "locale";

  SpellChecker();
  ~SpellChecker();
  Status prepare(std::string_view language, bool retry = false);
  std::vector<std::string> listDictionaries() const;
  const std::vector<std::string>& unavailableDictionaries() const { return unavailable; }
  int check(std::wstring_view word);
  std::vector<std::wstring> suggestions(std::wstring_view word) const;

 private:
  struct Enchant;
  std::unique_ptr<Enchant> enchant;
  std::string language;
  std::vector<std::string> unavailable;
  Status status = Status::LibraryUnavailable;
  bool attempted = false;
};

#endif
