#ifndef _FAREDITOR_H_
#define _FAREDITOR_H_

#include <colorer/editor/BaseEditor.h>
#include <colorer/editor/Outliner.h>
#include <colorer/handlers/StyledRegion.h>
#include "pcolorer.h"
#include "SpellChecker.h"
#include <chrono>
#include <optional>
#include <string>
#include <vector>

struct color
{
  union {
    struct
    {
      unsigned int cfg : 4;
      unsigned int cbk : 4;
    };
    int concolor : 32;
    struct
    {
      unsigned int fg : 24;
      unsigned int bk : 24;
      int style;
    };
  };
  // color(): concolor(0), fg(0), bk(0), style(0) {}
  color()
  {
    concolor = 0;
    fg = 0;
    bk = 0;
    style = 0;
  }
};

extern const UnicodeString DShowCross;
extern const UnicodeString DNone;
extern const UnicodeString DVertical;
extern const UnicodeString DHorizontal;
extern const UnicodeString DBoth;
extern const UnicodeString DCrossZorder;
extern const UnicodeString DBottom;
extern const UnicodeString DTop;
extern const UnicodeString DYes;
extern const UnicodeString DNo;
extern const UnicodeString DTrue;
extern const UnicodeString DFalse;
extern const UnicodeString DBackparse;
extern const UnicodeString DMaxLen;
extern const UnicodeString DDefFore;
extern const UnicodeString DDefBack;
extern const UnicodeString DFullback;
extern const UnicodeString DHotkey;
extern const UnicodeString DFavorite;
extern const UnicodeString DFirstLines;
extern const UnicodeString DFirstLineBytes;

/** FAR Editor internal plugin structures.
    Implements text parsing and different
    editor extended functions.
    @ingroup far_plugin
*/
class FarEditor : public LineSource
{
 public:
  /** Creates FAR editor instance.
   */
  FarEditor(PluginStartupInfo* inf, ParserFactory* pf, SpellChecker& checker,
            const bool& checkStringLiterals,
            const std::string& defaultSpellLanguage);
  /** Drops this editor */
  ~FarEditor() override = default;

  void endJob(size_t lno) override;
  /**
  Returns line number "lno" from FAR interface. Line is only valid until next call of this function,
  it also should not be disposed, this function takes care of this.
  */
  UnicodeString* getLine(size_t lno) override;

  /** Changes current assigned file type.
   */
  void setFileType(FileType* ftype);
  /** Returns currently selected file type.
   */
  [[nodiscard]] FileType* getFileType() const;

  /** Selects file type with it's extension and first lines
   */
  void chooseFileType(const UnicodeString* fname);

  /** Installs specified RegionMapper implementation.
  This class serves to request mapping of regions into
  real colors.
  */
  void setRegionMapper(RegionMapper* rs);

  /**
   * Change editor properties. These overwrites default HRC settings
   */
  void setDrawCross(int _drawCross);
  void setDrawPairs(bool drawPairs);
  void setDrawSyntax(bool drawSyntax);
  void setOutlineStyle(bool oldStyle);
  void setTrueMod(bool TrueMod_);

  /** Editor action: pair matching.
   */
  void matchPair() const;
  /** Editor action: pair selection.
   */
  void selectPair() const;
  /** Editor action: pair selection with current block.
   */
  void selectBlock() const;
  /** Editor action: Selection of current region under cursor.
   */
  void selectRegion() const;
  /** Editor action: Lists functional region.
   */
  void listFunctions();
  /** Editor action: Lists syntax errors in text.
   */
  void listErrors();
  /**
   * Locates a function under cursor and tries to jump to it using outliner information
   */
  void locateFunction();
  bool prepareSpelling() const;
  void showSpellMessage(int message, const wchar_t* detail = nullptr) const;
  SpellChecker::Status spellingStatus(bool retry = false) const;
  const std::string& getSpellLanguageOverride() const { return spellLanguageOverride; }
  void setSpellLanguageOverride(std::string language) { spellLanguageOverride = std::move(language); }
  bool getSpellAsPlainText() const { return spellAsPlainText; }
  void setSpellAsPlainText(bool enabled) { spellAsPlainText = enabled; }
  bool hasSpellFileOptions(const std::wstring& path, size_t version) const
  {
    return spellFilePath == path && (path.empty() || spellFileOptionsVersion == version);
  }
  void setSpellFileOptions(const std::wstring& path, size_t version, std::string language = {}, bool plainText = false);
  void correctSpelling();

  /** Invalidates current syntax highlighting
   */
  void updateHighlighting();

  /** Handle passed FAR editor event */
  int editorEvent(int event, void* param, bool underlineSpelling);
  /** Dispatch editor input event */
  int editorInput(const INPUT_RECORD* ir);
  bool backgroundParseTick();

  void cleanEditor();

 private:

  PluginStartupInfo* info;

  ParserFactory* parserFactory;
  std::unique_ptr<BaseEditor> baseEditor;
  SpellChecker& spellChecker;
  const bool& checkStringLiterals;
  const std::string& defaultSpellLanguage;
  std::wstring spellFilePath;
  size_t spellFileOptionsVersion = 0;
  std::string spellLanguageOverride;
  bool spellAsPlainText = false;
  const Region* stringRegion = nullptr;
  const Region* commentRegion = nullptr;
  const Region* textRegion = nullptr;
  struct SpellCursor {
    int line = -1;
    int pos = -1;
    int totalLines = 0;
    int wordStart = -1;
    std::wstring word;
    bool editing = false;
  };
  SpellCursor previousSpellCursor;
  struct SyntaxPreview : LineSource
  {
    SyntaxPreview(ParserFactory* pf, int first) : first(first), editor(pf, this) {}
    UnicodeString* getLine(size_t n) override
    {
      if (n >= lines.size()) return nullptr;
      line = UnicodeString(lines[n].data(), static_cast<int>(lines[n].size()));
      return &line;
    }

    int first;
    std::vector<std::wstring> lines;
    UnicodeString line;
    BaseEditor editor;
  };
  std::unique_ptr<SyntaxPreview> preview;
  RegionMapper* regionMapper = nullptr;

  int backparse = 0;
  int maxLineLength = 0;
  bool fullBackground = true;

  int drawCross = 2;  // 0 - off,  1 - always, 2 - if included in the scheme
  bool showVerticalCross = false;
  bool showHorizontalCross = false;
  int crossZOrder = 0;
  color horzCrossColor {};
  color vertCrossColor {};

  bool drawPairs = true;
  bool drawSyntax = true;
  bool oldOutline = false;
  bool TrueMod = true;

  bool inRedraw = false;

  int prevLinePosition = 0;
  int blockTopPosition = -1;

  std::unique_ptr<UnicodeString> ret_str;

  int newfore = -1;
  int newback = -1;
  const StyledRegion* rdBackground = nullptr;
  std::unique_ptr<LineRegion> cursorRegion;

  int visibleLevel = 100;
  std::chrono::time_point<std::chrono::steady_clock> parseStartTime{};
  std::chrono::time_point<std::chrono::steady_clock> lastAllDoneTime{};
  bool backgroundMode{false};
  std::unique_ptr<Outliner> structOutliner;
  std::unique_ptr<Outliner> errorOutliner;

  bool progressParse(int msBudget);
  bool readEditorLine(EditorGetString& line) const;
  void prepareSyntaxPreview(int top, int end, bool changed);
  [[nodiscard]] bool isBeyondBackparse(int line) const;
  LineRegion* getDisplayLineRegions(int lno);
  void reloadTypeSettings();
  EditorInfo getEditorInfo() const;
  color convert(const StyledRegion* rd) const;
  bool foreDefault(const color& col) const;
  bool backDefault(const color& col) const;
  void showOutliner(Outliner* outliner);
  void addFARColor(int lno, int s, int e, const color& col, bool add_style = true,
                   bool spellUnderline = false) const;
  enum class SpellSpan : unsigned char { Skip, Prose, Boundary };
  bool schemeSpellcheckText(const Scheme* scheme) const;
  SpellSpan classifySpellSpan(const LineRegion& span) const;
  std::vector<SpellWord> eligibleSpellWords(std::wstring_view line, const LineRegion* regions,
                                            bool fullLine = false);
  std::vector<SpellWord> misspellings(std::wstring_view line, const LineRegion* regions,
                                      SpellCursor* cursor, bool textChanged);
  const wchar_t* GetMsg(int msg) const;
};
#endif

/* ***** BEGIN LICENSE BLOCK *****
 * Copyright (C) 1999-2009 Cail Lomecb <irusskih at gmail dot com>.
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * You should have received a copy of the GNU General Public License
 * along with this program; If not, see <http://www.gnu.org/licenses/>.
 * ***** END LICENSE BLOCK ***** */
