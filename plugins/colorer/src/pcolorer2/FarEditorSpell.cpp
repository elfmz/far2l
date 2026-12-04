#include "FarEditor.h"

#include <algorithm>

namespace
{
const UnicodeString textType("text");
const UnicodeString defaultType("default");
const UnicodeString markdownType("markdown");

bool markdownProse(const LineRegion& span)
{
  if (span.scheme && span.scheme->getFileType() &&
      span.scheme->getFileType()->getName() != markdownType) {
    return false;
  }
  if (!span.region) {
    return true;
  }

  static const UnicodeString prose[] = {
      UnicodeString("def:Text"), UnicodeString("markdown:Text"),
      UnicodeString("markdown:HeadText"), UnicodeString("markdown:ListText"),
      UnicodeString("markdown:QuoteText"), UnicodeString("markdown:EmText"),
      UnicodeString("markdown:StrongText"), UnicodeString("markdown:LinkText"),
      UnicodeString("markdown:LinkTitle")};
  return std::find(std::begin(prose), std::end(prose), span.region->getName()) != std::end(prose);
}
}

std::vector<SpellWord> FarEditor::misspellings(std::wstring_view line, const LineRegion* regions,
                                               int cursor)
{
  if (line.empty()) {
    return {};
  }
  const auto* type = getFileType();
  const bool plain = !type || type->getName() == textType || type->getName() == defaultType;
  const bool markdown = type && type->getName() == markdownType;
  const int lineLength = static_cast<int>(line.size());
  const int length = maxLineLength > 0 ? std::min(maxLineLength, lineLength) : lineLength;
  std::vector<unsigned char> prose;
  if (!plain) {
    if (markdown) {
      prose.resize(length, true);
    }
    for (auto span = regions; span; span = span->next) {
      if (span->special) {
        continue;
      }
      const int start = std::clamp(span->start, 0, length);
      const int end = span->end == -1 ? length : std::clamp(span->end, start, length);
      if (start == end) {
        continue;
      }
      const bool check = markdown ? markdownProse(*span) :
          span->region && commentRegion && span->region->hasParent(commentRegion);
      if (prose.empty()) {
        if (!check) {
          continue;
        }
        prose.resize(length);
      }
      std::fill(prose.begin() + start, prose.begin() + end, check);
    }
    if (prose.empty()) {
      return {};
    }
  }

  auto words = spellWords(line, length);
  words.erase(std::remove_if(words.begin(), words.end(), [&](const SpellWord& word) {
    if (word.start <= cursor && cursor <= word.end) {
      return true;
    }
    if (!plain && std::find(prose.begin() + word.start, prose.begin() + word.end, 0) !=
                      prose.begin() + word.end) {
      return true;
    }
    return spellChecker.check(line.substr(word.start, word.end - word.start)) <= 0;
  }), words.end());
  return words;
}

void FarEditor::showSpellMessage(int message, const wchar_t* detail) const
{
  const wchar_t* items[] = {GetMsg(mSpellTitle), GetMsg(message), detail};
  info->Message(info->ModuleNumber, FMSG_MB_OK, L"spellcheck", items, detail ? 3 : 2, 0);
}

SpellChecker::Status FarEditor::spellingStatus(bool retry) const
{
  const auto& language = spellLanguageOverride.empty() ? defaultSpellLanguage : spellLanguageOverride;
  return spellChecker.prepare(language, retry);
}

bool FarEditor::prepareSpelling() const
{
  switch (spellingStatus(true)) {
    case SpellChecker::Status::Ready:
      return true;
    case SpellChecker::Status::LibraryUnavailable:
      showSpellMessage(mSpellLibraryUnavailable);
      break;
    case SpellChecker::Status::DictionaryUnavailable:
      showSpellMessage(mSpellDictionaryUnavailable);
      break;
  }
  return false;
}

void FarEditor::correctSpelling()
{
  if (!prepareSpelling()) {
    return;
  }

  const auto editor = getEditorInfo();
  if (editor.CurState & ECSTATE_LOCKED) {
    showSpellMessage(mSpellLocked);
    return;
  }

  EditorGetString source {editor.CurLine};
  if (!info->EditorControl(ECTL_GETSTRING, &source) || !source.StringLength) {
    showSpellMessage(mSpellNoWord);
    return;
  }

  std::wstring line(source.StringText, source.StringLength);
  const auto words = spellWords(line);
  const auto word = std::find_if(words.begin(), words.end(), [&](const SpellWord& span) {
    return span.start <= editor.CurPos && editor.CurPos <= span.end;
  });
  if (word == words.end()) {
    showSpellMessage(mSpellNoWord);
    return;
  }
  const auto token = line.substr(word->start, word->end - word->start);
  const int result = spellChecker.check(token);
  if (result <= 0) {
    showSpellMessage(result == 0 ? mSpellCorrectWord : mSpellCheckFailed, token.c_str());
    return;
  }
  const auto suggestions = spellChecker.suggestions(token);
  if (suggestions.empty()) {
    showSpellMessage(mSpellNoSuggestions, token.c_str());
    return;
  }

  std::vector<FarMenuItem> items;
  for (const auto& suggestion : suggestions) {
    items.push_back({suggestion.c_str(), items.empty(), 0, 0});
  }
  const int selected = info->Menu(info->ModuleNumber, -1, -1, 0,
                                  FMENU_SHOWAMPERSAND | FMENU_WRAPMODE, GetMsg(mSpellTitle),
                                  token.c_str(), L"spellcheck", nullptr, nullptr, items.data(),
                                  static_cast<int>(items.size()));
  if (selected < 0 || static_cast<size_t>(selected) >= suggestions.size()) {
    return;
  }

  const auto current = getEditorInfo();
  if (current.EditorID != editor.EditorID || current.CurState & ECSTATE_LOCKED ||
      !info->EditorControl(ECTL_GETSTRING, &source) ||
      std::wstring_view(source.StringText, source.StringLength) != line) {
    showSpellMessage(mSpellEditFailed);
    return;
  }

  const auto& replacement = suggestions[selected];
  line.replace(word->start, word->end - word->start, replacement);
  const std::wstring eol = source.StringEOL ? source.StringEOL : L"";
  EditorSetString changed {editor.CurLine, line.c_str(), eol.c_str(), static_cast<int>(line.size())};
  EditorUndoRedo undo {};
  undo.Command = EUR_BEGIN;
  if (!info->EditorControl(ECTL_UNDOREDO, &undo)) {
    showSpellMessage(mSpellEditFailed);
    return;
  }

  const bool applied = info->EditorControl(ECTL_SETSTRING, &changed) != 0;
  undo.Command = EUR_END;
  info->EditorControl(ECTL_UNDOREDO, &undo);
  if (!applied) {
    showSpellMessage(mSpellEditFailed);
    return;
  }

  EditorSetPosition position {editor.CurLine, word->start + static_cast<int>(replacement.size()),
                              -1, -1, -1, -1};
  info->EditorControl(ECTL_SETPOSITION, &position);
  info->EditorControl(ECTL_REDRAW, nullptr);
}
