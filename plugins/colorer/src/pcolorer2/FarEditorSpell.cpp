#include "FarEditor.h"

#include <algorithm>
#include <memory>

namespace
{
const UnicodeString plainTextType("text");

// The editor truncates parser input to maxLineLength, so cached regions stop there.
// Manual correction of a long text line reparses that line in full.
struct FullLineParse : LineSource
{
  FullLineParse(ParserFactory* factory, FileType* type, std::wstring_view text)
      : line(text.data(), static_cast<int>(text.size())), editor(factory, this)
  {
    editor.setFileType(type);
    // Default coloring stops after one maxBlockSize window; cover the whole line.
    editor.setMaxBlockSize(std::max(1, static_cast<int>(text.size())));
    editor.lineCountEvent(1);
    editor.visibleTextEvent(0, 1);
  }

  UnicodeString* getLine(size_t lno) override
  {
    return lno == 0 ? &line : nullptr;
  }

  UnicodeString line;
  BaseEditor editor;
};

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

void FarEditor::setSpellFileOptions(std::optional<std::wstring> path, std::string language, bool plainText)
{
  if (spellFilePath != path) {
    previousSpellCursor = {};
  }
  spellFilePath = std::move(path);
  setSpellLanguageOverride(std::move(language));
  setSpellAsPlainText(plainText);
}

bool FarEditor::schemeSpellcheckText(const Scheme* scheme) const
{
  // Top-level spans carry no scheme, so they belong to the editor's file type.
  // spellcheck-text is a type attribute, not an HRC parameter.
  const auto* type = scheme != nullptr ? scheme->getFileType() : getFileType();
  return type != nullptr && type->getSpellcheckText();
}

FarEditor::SpellSpan FarEditor::classifySpellSpan(const LineRegion& span) const
{
  const auto* region = span.region;
  if (region != nullptr) {
    const auto decision = region->getSpellcheckDecision();
    if (decision == Region::Spellcheck::Yes) {
      return SpellSpan::Prose;
    }
    if (decision == Region::Spellcheck::No) {
      // The option lifts only the "no" of def:String itself, not of its more specific parts.
      if (checkStringLiterals) {
        const Region* decider = region;
        while (decider != nullptr && decider->getSpellcheck() == Region::Spellcheck::Inherit) {
          decider = decider->getParent();
        }
        if (decider == stringRegion) {
          return SpellSpan::Prose;
        }
      }
      return SpellSpan::Boundary;
    }
  }

  const bool gap = region == nullptr || (textRegion != nullptr && region->hasParent(textRegion));
  return gap && schemeSpellcheckText(span.scheme) ? SpellSpan::Prose : SpellSpan::Skip;
}

std::vector<SpellWord> FarEditor::eligibleSpellWords(std::wstring_view line, const LineRegion* regions,
                                                     bool fullLine)
{
  if (line.empty() || (!spellAsPlainText && regions == nullptr)) {
    return {};
  }
  const int lineLength = static_cast<int>(line.size());
  const int length = !fullLine && maxLineLength > 0 ? std::min(maxLineLength, lineLength) : lineLength;
  std::vector<SpellWord> words;
  if (spellAsPlainText) {
    appendSpellWords(words, line, length);
    return words;
  }

  // An explicit spellcheck="no" (a recognized escape, a string edge) is a hard word boundary.
  // Anything else keeps the original glue checks for the real neighboring character.
  std::vector<SpellSpan> spans(length, SpellSpan::Skip);
  std::vector<int> hashOpeners;
  for (auto span = regions; span; span = span->next) {
    if (span->special) {
      continue;
    }
    const int start = std::clamp(span->start, 0, length);
    const int end = span->end == -1 ? length : std::clamp(span->end, start, length);
    if (start == end) {
      continue;
    }
    const auto kind = classifySpellSpan(*span);
    // A new comment span can include its opening '#'. The first span may be a continuation.
    if (span != regions && kind == SpellSpan::Prose && line[start] == L'#' && spans[start] != SpellSpan::Prose &&
        span->region != nullptr && commentRegion != nullptr && span->region->hasParent(commentRegion)) {
      hashOpeners.push_back(start);
    }
    std::fill(spans.begin() + start, spans.begin() + end, kind);
  }
  for (const int start : hashOpeners) {
    spans[start] = SpellSpan::Boundary;
  }

  const auto boundary = [&](size_t index) -> std::optional<wchar_t> {
    if (index >= spans.size() || spans[index] == SpellSpan::Boundary) {
      return std::nullopt;
    }
    return line[index];
  };

  auto first = std::find(spans.begin(), spans.end(), SpellSpan::Prose);
  while (first != spans.end()) {
    const auto last = std::find_if(first, spans.end(), [](SpellSpan kind) { return kind != SpellSpan::Prose; });
    const size_t start = first - spans.begin();
    const size_t end = last - spans.begin();
    // At the scan limit the run keeps its tail, so the lookahead still sees the real text.
    const bool toLineEnd = last == spans.end();
    const auto run = toLineEnd ? line.substr(start) : line.substr(start, end - start);
    appendSpellWords(words, run, end - start, start, start > 0 ? boundary(start - 1) : std::nullopt,
                     toLineEnd ? std::nullopt : boundary(end));
    first = std::find(last, spans.end(), SpellSpan::Prose);
  }
  return words;
}

std::vector<SpellWord> FarEditor::misspellings(std::wstring_view line, const LineRegion* regions,
                                               SpellCursor* cursor, bool textChanged)
{
  const auto words = eligibleSpellWords(line, regions);
  const auto* cursorWord = cursor ? wordAtCaret(words, cursor->pos) : nullptr;
  std::vector<SpellWord> typos;
  std::vector<SpellWord> parts;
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
    parts.clear();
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
  const LineRegion* regions = nullptr;
  if (!spellAsPlainText) {
    baseEditor->lineCountEvent(editor.TotalLines);
    const int endLine = std::min(editor.TotalLines, editor.TopScreenLine + editor.WindowSizeY);
    if (syntaxPreviewNeeded(editor.TopScreenLine, endLine)) {
      prepareSyntaxPreview(editor.TopScreenLine, endLine, false);
    }
    regions = getDisplayLineRegions(editor.CurLine);
  }
  auto words = eligibleSpellWords(line, regions, /*fullLine=*/spellAsPlainText);
  const auto* word = wordAtCaret(words, editor.CurPos);
  std::unique_ptr<FullLineParse> fullLineParse;
  if (word == nullptr && maxLineLength > 0 && source.StringLength > maxLineLength) {
    auto* type = getFileType();
    if (type != nullptr && type->getName().equals(&plainTextType)) {
      fullLineParse = std::make_unique<FullLineParse>(parserFactory, type, line);
      regions = fullLineParse->editor.getLineRegions(0);
      words = eligibleSpellWords(line, regions, /*fullLine=*/true);
      word = wordAtCaret(words, editor.CurPos);
      if (word != nullptr && word->end <= maxLineLength) {
        word = nullptr;
      }
    }
  }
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
  if (!applied || !info->EditorControl(ECTL_GETSTRING, &source) || !source.StringText ||
      std::wstring_view(source.StringText, source.StringLength) != line) {
    showSpellMessage(mSpellEditFailed);
    return;
  }

  EditorSetPosition position {editor.CurLine, target.start + static_cast<int>(replacement.size()),
                              -1, -1, -1, -1};
  info->EditorControl(ECTL_SETPOSITION, &position);
  info->EditorControl(ECTL_REDRAW, nullptr);
}
