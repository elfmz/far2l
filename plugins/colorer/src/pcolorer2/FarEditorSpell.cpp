#include "FarEditor.h"

#include <algorithm>

namespace
{
const UnicodeString spellcheckTextParam("spellcheck-text");
const UnicodeString spellcheckTextYes("yes");

// Adjacent camelCase parts share a boundary: prefer the part holding the character under
// the caret, then the word that ends at the caret.
const SpellWord* wordAtCaret(const std::vector<SpellWord>& words, int caret)
{
  const SpellWord* ending = nullptr;
  for (const auto& word : words) {
    if (word.start <= caret && caret < word.end) {
      return &word;
    }
    if (word.end == caret) {
      ending = &word;
    }
  }
  return ending;
}

std::wstring cursorContext(std::wstring_view line, size_t cursor)
{
  constexpr size_t contextLength = 24;
  cursor = std::min(cursor, line.size());
  const size_t start = cursor > contextLength ? cursor - contextLength : 0;
  const size_t end = std::min(line.size(), cursor + contextLength);
  std::wstring context;
  if (start > 0) {
    context += L"\u2026";
  }
  context += L'\"';
  const auto appendCharacter = [&](wchar_t ch) {
    switch (ch) {
      case L'\\':
        context += L"\\\\";
        break;
      case L'\"':
        context += L"\\\"";
        break;
      case L'\t':
        context += L"\\t";
        break;
      case L'\r':
        context += L"\\r";
        break;
      default:
        context += ch < 0x20 || ch == 0x7f ? L'?' : ch;
        break;
    }
  };
  for (size_t i = start; i < cursor; ++i) {
    appendCharacter(line[i]);
  }
  context += L'|';
  for (size_t i = cursor; i < end; ++i) {
    appendCharacter(line[i]);
  }
  context += L'\"';
  if (end < line.size()) {
    context += L"\u2026";
  }
  return context;
}

}

bool FarEditor::spellFilePathChanged(const std::wstring& path)
{
  if (spellFilePath == path) {
    return false;
  }
  spellFilePath = path;
  previousSpellCursor = {};
  return true;
}

bool FarEditor::schemeSpellcheckText(const Scheme* scheme) const
{
  // Top-level spans carry no scheme, so they belong to the editor's file type.
  const auto* type = scheme != nullptr ? scheme->getFileType() : getFileType();
  const auto* value = type != nullptr ? type->getParamValue(spellcheckTextParam) : nullptr;
  if (value == nullptr) {
    return spellcheckTextByDefault;
  }
  return value->compare(spellcheckTextYes) == 0;
}

bool FarEditor::spanSpellable(const LineRegion& span) const
{
  const auto* region = span.region;
  const Region* decider = region;
  while (decider != nullptr && decider->getSpellcheck() == Region::Spellcheck::Inherit) {
    decider = decider->getParent();
  }
  if (decider != nullptr) {
    if (decider->getSpellcheck() == Region::Spellcheck::Yes) {
      return true;
    }
    // The option lifts only the "no" of def:String itself, not of its more specific parts.
    return checkStringLiterals && decider == stringRegion;
  }

  const bool gap = region == nullptr || (textRegion != nullptr && region->hasParent(textRegion));
  return gap && schemeSpellcheckText(span.scheme);
}

std::vector<SpellWord> FarEditor::eligibleSpellWords(std::wstring_view line, const LineRegion* regions,
                                                     bool fullPlainLine)
{
  if (line.empty()) {
    return {};
  }
  const int lineLength = static_cast<int>(line.size());
  const int length = maxLineLength > 0 ? std::min(maxLineLength, lineLength) : lineLength;
  std::vector<SpellWord> words;
  if (spellAsPlainText) {
    appendSpellWords(words, line, fullPlainLine ? line.size() : length);
    return words;
  }

  std::vector<unsigned char> prose(length);
  // An explicit spellcheck="no" (a recognized escape, a string edge) is a hard word boundary.
  // Anything else keeps the original glue checks for the real neighboring character.
  std::vector<unsigned char> hard(length);
  for (auto span = regions; span; span = span->next) {
    if (span->special) {
      continue;
    }
    const int start = std::clamp(span->start, 0, length);
    const int end = span->end == -1 ? length : std::clamp(span->end, start, length);
    if (start == end) {
      continue;
    }
    const bool check = spanSpellable(*span);
    // A new comment span can include its opening '#'. The first span may be a continuation.
    const bool hashOpener = span != regions && check && line[start] == L'#' && !prose[start] &&
        span->region != nullptr && commentRegion != nullptr && span->region->hasParent(commentRegion);
    std::fill(prose.begin() + start, prose.begin() + end, static_cast<unsigned char>(check));
    const bool explicitNo = span->region != nullptr && span->region->spellcheckDecision() == Region::Spellcheck::No;
    std::fill(hard.begin() + start, hard.begin() + end, static_cast<unsigned char>(!check && explicitNo));
    if (hashOpener) {
      prose[start] = 0;
      hard[start] = 1;
    }
  }

  const auto boundary = [&](size_t index) -> std::optional<wchar_t> {
    if (index >= line.size() || hard[index]) {
      return std::nullopt;
    }
    return line[index];
  };

  for (size_t start = 0; start < prose.size();) {
    start = std::find(prose.begin() + start, prose.end(), 1) - prose.begin();
    if (start == prose.size()) {
      break;
    }
    const size_t end = std::find(prose.begin() + start, prose.end(), 0) - prose.begin();
    // At the scan limit the run keeps its tail, so the lookahead still sees the real text.
    const bool toLineEnd = end == prose.size();
    const auto run = toLineEnd ? line.substr(start) : line.substr(start, end - start);
    appendSpellWords(words, run, end - start, start, start > 0 ? boundary(start - 1) : std::nullopt,
                     toLineEnd ? std::nullopt : boundary(end));
    start = end;
  }
  return words;
}

std::vector<SpellWord> FarEditor::misspellings(std::wstring_view line, const LineRegion* regions,
                                               SpellCursor* cursor, bool textChanged)
{
  const auto words = eligibleSpellWords(line, regions);
  const auto* cursorWord = cursor ? wordAtCaret(words, cursor->pos) : nullptr;
  std::vector<SpellWord> typos;
  for (const auto& word : words) {
    const auto token = line.substr(word.start, word.end - word.start);
    if (cursor != nullptr && &word == cursorWord) {
      cursor->wordStart = word.start;
      cursor->word = token;
      const auto& previous = previousSpellCursor;
      if (cursor->line == previous.line) {
        if (word.start == previous.wordStart && token == previous.word) {
          cursor->editing = previous.editing;
        }
        else if (textChanged) {
          // Typing or joining words can put the old caret inside the new token.
          // After a separator the caret is at the start of the following token.
          cursor->editing = word.start == previous.wordStart ||
                            (word.start < cursor->pos && word.start <= previous.pos && previous.pos <= word.end);
        }
      }
      else if (textChanged && previous.pos == 0 && cursor->line + 1 == previous.line &&
               cursor->totalLines + 1 == previous.totalLines) {
        // Backspace at the start of a line leaves the caret at the join.
        cursor->editing = word.start < cursor->pos && cursor->pos < word.end;
      }
      if (cursor->editing) {
        continue;
      }
    }
    std::vector<SpellWord> parts;
    splitSpellWord(parts, line, word);
    // A word the dictionary knows as a whole (PostgreSQL) is not split into camelCase parts.
    if (parts.empty() || spellChecker.check(token) <= 0) {
      continue;
    }
    for (const auto& part : parts) {
      if (spellChecker.check(line.substr(part.start, part.end - part.start)) > 0) {
        typos.push_back(part);
      }
    }
  }
  return typos;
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
  if (!info->EditorControl(ECTL_GETSTRING, &source)) {
    showSpellMessage(mSpellNoWord);
    return;
  }
  if (!source.StringLength) {
    const auto context = cursorContext({}, 0);
    showSpellMessage(mSpellNoWord, context.c_str());
    return;
  }

  std::wstring line(source.StringText, source.StringLength);
  const auto* regions = spellAsPlainText ? nullptr : baseEditor->getLineRegions(editor.CurLine);
  const auto words = eligibleSpellWords(line, regions, /*fullPlainLine=*/true);
  const auto* word = wordAtCaret(words, editor.CurPos);
  if (word == nullptr) {
    const auto context = cursorContext(line, editor.CurPos);
    showSpellMessage(mSpellNoWord, context.c_str());
    return;
  }
  SpellWord target = *word;
  int result = spellChecker.check(line.substr(word->start, word->end - word->start));
  if (result > 0) {
    std::vector<SpellWord> parts;
    splitSpellWord(parts, line, *word);
    // Inside the token the caret must sit on a part that is actually checked.
    const auto* part = partAtCaret(parts, editor.CurPos, word->end);
    if (part == nullptr) {
      const auto context = cursorContext(line, editor.CurPos);
      showSpellMessage(mSpellNoWord, context.c_str());
      return;
    }
    target = *part;
    result = spellChecker.check(line.substr(target.start, target.end - target.start));
  }
  const auto token = line.substr(target.start, target.end - target.start);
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
  line.replace(target.start, target.end - target.start, replacement);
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

  EditorSetPosition position {editor.CurLine, target.start + static_cast<int>(replacement.size()),
                              -1, -1, -1, -1};
  info->EditorControl(ECTL_SETPOSITION, &position);
  info->EditorControl(ECTL_REDRAW, nullptr);
}
