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
                      size_t offset = 0, std::optional<wchar_t> leftContext = std::nullopt,
                      std::optional<wchar_t> rightContext = std::nullopt);
/** Splits a word into camelCase parts worth checking; short all-caps and one-letter parts are dropped. */
void splitSpellWord(std::vector<SpellWord>& parts, std::wstring_view line, SpellWord word);
/** Part under the caret. Inside the token only a part that contains the caret counts.
    The part that ends at the caret counts only when the caret is at the token end. */
const SpellWord* partAtCaret(const std::vector<SpellWord>& parts, int caret, int tokenEnd);

class SpellChecker
{
 public:
  enum class Status { Ready, LibraryUnavailable, DictionaryUnavailable };
  static constexpr char SystemLocale[] = "locale";
  static std::vector<std::string> dictionaryTags(const std::string& language);

  SpellChecker(const char* bundledWordsPath, const std::string& userWordsPath);
  ~SpellChecker();
  Status prepare(std::string_view language, bool retry = false);
  std::vector<std::string> listDictionaries() const;
  const std::vector<std::string>& unavailableDictionaries() const { return unavailable; }
  int check(std::wstring_view word);
  std::vector<std::wstring> suggestions(std::wstring_view word) const;

 private:
  struct Enchant;
  std::unique_ptr<Enchant> enchant;
  std::vector<std::string> sessionWords;
  std::optional<std::string> language;
  std::vector<std::string> unavailable;
};

#endif
