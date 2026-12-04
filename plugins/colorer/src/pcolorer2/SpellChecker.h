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

std::vector<SpellWord> spellWords(std::wstring_view text);

class SpellChecker
{
 public:
  enum class Status { Ready, LibraryUnavailable, DictionaryUnavailable };

  SpellChecker();
  ~SpellChecker();
  void setLanguage(std::string language);
  Status prepare(bool retry = false);
  int check(std::wstring_view word);
  std::vector<std::wstring> suggestions(std::wstring_view word) const;

 private:
  struct Enchant;
  std::unique_ptr<Enchant> enchant;
  std::string language;
  Status status = Status::LibraryUnavailable;
  bool attempted = false;
};

#endif
