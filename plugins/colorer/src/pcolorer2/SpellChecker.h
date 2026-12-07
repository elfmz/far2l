#ifndef PCOLORER_SPELLCHECKER_H
#define PCOLORER_SPELLCHECKER_H

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

struct SpellWord
{
  int start;
  int end;
};

void appendSpellWords(std::vector<SpellWord>& words, std::wstring_view text, size_t limit,
                      size_t offset = 0);

class SpellChecker
{
 public:
  enum class Status { Ready, LibraryUnavailable, DictionaryUnavailable };
  static constexpr char SystemLocale[] = "locale";
  static std::vector<std::string> dictionaryTags(const std::string& language);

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
  std::optional<std::string> language;
  std::vector<std::string> unavailable;
};

#endif
