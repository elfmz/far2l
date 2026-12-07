#include "FarEditor.h"

#include <algorithm>

namespace
{
const UnicodeString textType("text");
const UnicodeString defaultType("default");
const UnicodeString markdownType("markdown");
const UnicodeString htmlType("html");
const UnicodeString phpType("php");
const UnicodeString texType("TeX");
const UnicodeString backgroundTextRegion("def:Text");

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

bool documentProse(const LineRegion& span, const UnicodeString& type)
{
  const bool markdown = type == markdownType;
  if (markdown && span.scheme && span.scheme->getFileType() &&
      span.scheme->getFileType()->getName() != markdownType) {
    return false;
  }
  if (!span.region) {
    return true;
  }

  const auto& region = span.region->getName();
  if (type == texType) {
    // Verbatim also uses Bracket, with a different scheme.
    static const UnicodeString bracketRegion("TeX:Bracket");
    static const UnicodeString texScheme("TeX:TeX");
    const auto* scheme = span.scheme ? span.scheme->getName() : nullptr;
    return region == bracketRegion && scheme && *scheme == texScheme;
  }
  if (!markdown) {
    return region == backgroundTextRegion;
  }

  static const UnicodeString prose[] = {
      backgroundTextRegion, UnicodeString("markdown:Text"),
      UnicodeString("markdown:HeadText"), UnicodeString("markdown:ListText"),
      UnicodeString("markdown:QuoteText"), UnicodeString("markdown:EmText"),
      UnicodeString("markdown:StrongText"), UnicodeString("markdown:LinkText"),
      UnicodeString("markdown:LinkTitle")};
  return std::find(std::begin(prose), std::end(prose), region) != std::end(prose);
}
}

std::vector<SpellWord> FarEditor::eligibleSpellWords(std::wstring_view line, const LineRegion* regions,
                                                     bool fullPlainLine)
{
  if (line.empty()) {
    return {};
  }
  const auto* type = getFileType();
  const auto& typeName = type ? type->getName() : defaultType;
  const int lineLength = static_cast<int>(line.size());
  const int length = maxLineLength > 0 ? std::min(maxLineLength, lineLength) : lineLength;
  std::vector<SpellWord> words;
  if (spellAsPlainText || typeName == textType || typeName == defaultType) {
    appendSpellWords(words, line, fullPlainLine ? line.size() : length);
    return words;
  }

  const bool markdown = typeName == markdownType;
  const bool checkProse = markdown || typeName == htmlType || typeName == phpType || typeName == texType;
  std::vector<unsigned char> prose;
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
    bool check = (checkProse && documentProse(*span, typeName)) ||
                 (!markdown && span->region && commentRegion && span->region->hasParent(commentRegion));
    if (checkStringLiterals && !markdown && span->region && stringRegion &&
        span->region->hasParent(stringRegion)) {
      const auto& name = span->region->getName();
      const UnicodeString stringContentName("def:StringContent");
      const UnicodeString stringEdgeName("def:StringEdge");
      const UnicodeString regexSchemeSuffix(":RE");
      const bool stringContent = stringContentRegion && span->region->hasParent(stringContentRegion);
      const bool stringEdge = stringEdgeRegion && span->region->hasParent(stringEdgeRegion);
      const bool regex = span->scheme && span->scheme->getName() &&
                         span->scheme->getName()->endsWith(regexSchemeSuffix);
      check = !(stringContent || stringEdge || name == stringContentName ||
                name == stringEdgeName || regex);
    }
    if (!check && prose.empty()) {
      continue;
    }
    if (prose.empty()) {
      prose.resize(length);
    }
    std::fill(prose.begin() + start, prose.begin() + end, check);
  }

  for (size_t start = 0; start < prose.size();) {
    start = std::find(prose.begin() + start, prose.end(), 1) - prose.begin();
    if (start == prose.size()) {
      break;
    }
    const size_t end = std::find(prose.begin() + start, prose.end(), 0) - prose.begin();
    // Syntax gaps end a run. At the scan limit, keep lookahead to skip partial words.
    const auto run = end == prose.size() ? line.substr(start) : line.substr(start, end - start);
    appendSpellWords(words, run, end - start, start);
    start = end;
  }
  return words;
}

std::vector<SpellWord> FarEditor::misspellings(std::wstring_view line, const LineRegion* regions,
                                               SpellCursor* cursor, bool textChanged)
{
  auto words = eligibleSpellWords(line, regions);
  words.erase(std::remove_if(words.begin(), words.end(), [&](const SpellWord& word) {
    const auto token = line.substr(word.start, word.end - word.start);
    if (cursor && word.start <= cursor->pos && cursor->pos <= word.end) {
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
        return true;
      }
    }
    return spellChecker.check(token) <= 0;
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
  const auto context = cursorContext(line, editor.CurPos);
  const auto* regions = spellAsPlainText ? nullptr : baseEditor->getLineRegions(editor.CurLine);
  const auto words = eligibleSpellWords(line, regions, /*fullPlainLine=*/true);
  const auto word = std::find_if(words.begin(), words.end(), [&](const SpellWord& span) {
    return span.start <= editor.CurPos && editor.CurPos <= span.end;
  });
  if (word == words.end()) {
    showSpellMessage(mSpellNoWord, context.c_str());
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
