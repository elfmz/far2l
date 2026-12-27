#include "colorer/editor/BaseEditor.h"
#include "colorer/parsers/TextParserImpl.h"

// Editor facade over TextParser. invalidLine is the first stale line.
// Visible window wSize; colored cover is 2*wSize; LineRegion ring is
// 3*wSize and never shrinks. validate(lno, true) paints the cover;
// validate(..., false) only warms ParseCache (idleJob).
// modifyLineEvent tries a single-line reparse before invalidating.
// See .agents/skills/colorer-hrc/core-parse.md.

#define IDLE_PARSE(time) (100 + (time) * 4)

const int CHOOSE_STR = 4;
const int CHOOSE_LEN = 200 * CHOOSE_STR;

namespace {

int regionWindow(int windowSize)
{
  return windowSize < 1 ? 1 : windowSize;
}

int regionCoverLines(int windowSize)
{
  return regionWindow(windowSize) * 2;
}

int regionBufferLines(int windowSize)
{
  return regionWindow(windowSize) * 3;
}

}  // namespace

BaseEditor::BaseEditor(ParserFactory* parserFactory_, LineSource* lineSource_)
{
  if (parserFactory_ == nullptr || lineSource_ == nullptr) {
    throw Exception("Bad BaseEditor constructor parameters");
  }
  parserFactory = parserFactory_;
  lineSource = lineSource_;

  textParser = parserFactory->createTextParser();

  textParser->setRegionHandler(this);
  textParser->setLineSource(lineSource);

  lrSupport = nullptr;

  invalidLine = 0;
  backParse = -1;
  lineCount = 0;
  wStart = 0;
  wSize = 20;
  lrSize = regionBufferLines(wSize);
  internalRM = false;
  regionMapper = nullptr;
  regionCompact = false;
  currentFileType = nullptr;

  UnicodeString def_text = UnicodeString("def:Text");
  UnicodeString def_syntax = UnicodeString("def:Syntax");
  UnicodeString def_special = UnicodeString("def:Special");
  UnicodeString def_pstart = UnicodeString("def:PairStart");
  UnicodeString def_pend = UnicodeString("def:PairEnd");

  auto& hrcLibrary = parserFactory->getHrcLibrary();
  def_Text = hrcLibrary.getRegion(&def_text);
  def_Syntax = hrcLibrary.getRegion(&def_syntax);
  def_Special = hrcLibrary.getRegion(&def_special);
  def_PairStart = hrcLibrary.getRegion(&def_pstart);
  def_PairEnd = hrcLibrary.getRegion(&def_pend);

  setRegionCompact(regionCompact);

  rd_def_Text = rd_def_HorzCross = rd_def_VertCross = nullptr;
}

BaseEditor::~BaseEditor()
{
  textParser->breakParse();
  if (internalRM) {
    delete regionMapper;
  }
  delete lrSupport;
}

void BaseEditor::setRegionCompact(bool compact)
{
  if (!lrSupport || regionCompact != compact) {
    regionCompact = compact;
    remapLRS(true);
  }
}

void BaseEditor::setRegionMapper(RegionMapper* rs)
{
  if (internalRM) {
    delete regionMapper;
  }
  regionMapper = rs;
  internalRM = false;
  remapLRS(false);
}

void BaseEditor::setRegionMapper(const UnicodeString* hrdClass, const UnicodeString* hrdName)
{
  if (internalRM) {
    delete regionMapper;
  }
  regionMapper = parserFactory->createStyledMapper(hrdClass, hrdName).release();
  internalRM = true;
  remapLRS(false);
}

void BaseEditor::remapLRS(bool recreate)
{
  if (recreate || lrSupport == nullptr) {
    delete lrSupport;
    if (regionCompact) {
      lrSupport = new LineRegionsCompactSupport();
    }
    else {
      lrSupport = new LineRegionsSupport();
    }
    lrSupport->resize(lrSize);
    lrSupport->clear();
  }
  lrSupport->setRegionMapper(regionMapper);
  lrSupport->setSpecialRegion(def_Special);
  invalidLine = 0;
  rd_def_Text = rd_def_HorzCross = rd_def_VertCross = nullptr;
  if (regionMapper != nullptr) {
    rd_def_Text = regionMapper->getRegionDefine("def:Text");
    rd_def_HorzCross = regionMapper->getRegionDefine("def:HorzCross");
    rd_def_VertCross = regionMapper->getRegionDefine("def:VertCross");
  }
}

void BaseEditor::setFileType(FileType* ftype)
{
  if (ftype == nullptr) {
    throw FileTypeException("FileType is null");
  }
  COLORER_LOG_DEBUG("[BaseEditor] setFileType: %", ftype->getName());
  currentFileType = ftype;
  parserFactory->getHrcLibrary().loadFileType(ftype);
  textParser->setFileType(currentFileType);
  invalidLine = 0;
}

FileType* BaseEditor::setFileType(const UnicodeString& fileType)
{
  currentFileType = parserFactory->getHrcLibrary().getFileType(&fileType);
  setFileType(currentFileType);
  return currentFileType;
}

FileType* BaseEditor::chooseFileTypeCh(const UnicodeString* fileName, int chooseStr, int chooseLen)
{
  UnicodeString textStart;
  int totalLength = 0;
  for (int i = 0; i < chooseStr; i++) {
    const UnicodeString* iLine = lineSource->getLine(i);
    if (iLine == nullptr) {
      break;
    }
    auto len = chooseLen - totalLength;
    if (len > iLine->length()) {
      len = iLine->length();
    }
    textStart.append(*iLine, 0, len);
    textStart.append("\n");
    totalLength += len;
    if (totalLength >= chooseLen) {
      break;
    }
  }
  currentFileType = parserFactory->getHrcLibrary().chooseFileType(fileName, &textStart);

  int chooseStrNext = currentFileType->getParamValueInt("firstlines", chooseStr);
  int chooseLenNext = currentFileType->getParamValueInt("firstlinebytes", chooseLen);

  if (chooseStrNext != chooseStr || chooseLenNext != chooseLen) {
    currentFileType = chooseFileTypeCh(fileName, chooseStrNext, chooseLenNext);
  }
  return currentFileType;
}

FileType* BaseEditor::chooseFileType(const UnicodeString* fileName)
{
  if (lineSource == nullptr) {
    currentFileType = parserFactory->getHrcLibrary().chooseFileType(fileName, nullptr);
  }
  else {
    int chooseStr = CHOOSE_STR;
    int chooseLen = CHOOSE_LEN;

    UnicodeString ds_def = UnicodeString("default");
    const FileType* def = parserFactory->getHrcLibrary().getFileType(&ds_def);
    if (def) {
      chooseStr = def->getParamValueInt("firstlines", chooseStr);
      chooseLen = def->getParamValueInt("firstlinebytes", chooseLen);
    }

    currentFileType = chooseFileTypeCh(fileName, chooseStr, chooseLen);
  }
  return currentFileType;
}

FileType* BaseEditor::getFileType()
{
  return currentFileType;
}

void BaseEditor::setBackParse(int _backParse)
{
  backParse = _backParse;
}

void BaseEditor::addRegionHandler(RegionHandler* rh)
{
  regionHandlers.push_back(rh);
}

void BaseEditor::removeRegionHandler(RegionHandler* rh)
{
  for (auto ft = regionHandlers.begin(); ft != regionHandlers.end(); ++ft) {
    if (*ft == rh) {
      regionHandlers.erase(ft);
      break;
    }
  }
}

void BaseEditor::addEditorListener(EditorListener* el)
{
  editorListeners.push_back(el);
}

void BaseEditor::removeEditorListener(EditorListener* el)
{
  for (auto ft = editorListeners.begin(); ft != editorListeners.end(); ++ft) {
    if (*ft == el) {
      editorListeners.erase(ft);
      break;
    }
  }
}

PairMatch* BaseEditor::getPairMatch(int lineNo, int linePos, LineRegion** lineRegion)
{
  *lineRegion = nullptr;
  LineRegion* lrStart = getLineRegions(lineNo);
  if (lrStart == nullptr) {
    return nullptr;
  }
  LineRegion* pair = nullptr;
  for (LineRegion* l1 = lrStart; l1; l1 = l1->next) {
    if (l1->region && l1->end > l1->start && linePos >= l1->start && linePos <= l1->end &&
        (l1->region->hasParent(def_PairStart) || l1->region->hasParent(def_PairEnd)))
    {
      pair = l1;
    }
  }
  if (pair != nullptr) {
    auto* pm = new PairMatch(pair, lineNo, pair->region->hasParent(def_PairStart));
    pm->setStart(pair);
    *lineRegion = lrStart;
    return pm;
  }
  return nullptr;
}

PairMatch* BaseEditor::getEnwrappedPairMatch(int /*lineNo*/, int /*pos*/)
{
  return nullptr;
}

void BaseEditor::releasePairMatch(PairMatch* pm)
{
  delete pm;
}

PairMatch* BaseEditor::searchPair(int lineNo, int pos, int start_line, int end_line)
{
  LineRegion* slr = nullptr;
  PairMatch* pm = getPairMatch(lineNo, pos, &slr);
  if (pm == nullptr) {
    return nullptr;
  }

  int lno = pm->sline;
  LineRegion* pair = pm->getStartRef();
  while (true) {
    if (pm->pairBalance > 0) {
      do {
        pair = pair->next;
        while (pair == nullptr) {
          lno++;
          if (lno > end_line) {
            return pm;
          }
          pair = getLineRegions(lno);
          slr = pair;
        }
      } while (!pair->region);
    }
    else {
      do {
        if (pair->prev == slr->prev) {  // first region
          do {
            lno--;
            if (lno < start_line) {
              return pm;
            }
            slr = getLineRegions(lno);
            pair = slr;
          } while (pair == nullptr);
        }
        pair = pair->prev;
      } while (pair->region == nullptr);
    }
    if (pair->region->hasParent(def_PairStart)) {
      pm->pairBalance++;
    }
    if (pair->region->hasParent(def_PairEnd)) {
      pm->pairBalance--;
    }
    if (pm->pairBalance == 0) {
      // Force-close emits a zero-width PairEnd so an unclosed delimiter does
      // not steal the enclosing pair. Keep that token for balance, but do not
      // expose it as a physical closer to navigation consumers.
      if (pair->end <= pair->start) {
        return pm;
      }
      pm->eline = lno;
      pm->setEnd(pair);
      break;
    }
  }
  return pm;
}

PairMatch* BaseEditor::searchLocalPair(int lineNo, int pos)
{
  int end_line = getLastVisibleLine();
  return searchPair(lineNo, pos, wStart, end_line);
}

PairMatch* BaseEditor::searchGlobalPair(int lineNo, int pos)
{
  return searchPair(lineNo, pos, 0, lineCount);
}

LineRegion* BaseEditor::getLineRegions(int lno)
{
  /*
   * Backparse value check
   */
  if (backParse > 0 && lno - invalidLine > backParse) {
    return nullptr;
  }
  validate(lno, true);
  return lrSupport->getLineRegions(lno);
}

void BaseEditor::modifyEvent(int topLine)
{
  COLORER_LOG_DEBUG("[BaseEditor] modifyEvent: %", topLine);
  if (invalidLine > topLine) {
    invalidLine = topLine;
    for (auto& editorListener : editorListeners) {
      editorListener->modifyEvent(topLine);
    }
  }
}

// Single-line edit. tryParseLine keeps the rest of the file valid when
// the scheme stack past `line` is unchanged; otherwise same as modifyEvent.
void BaseEditor::modifyLineEvent(int line)
{
  if (invalidLine > line) {
    if (textParser->tryParseLine(line)) {
      return;
    }
    invalidLine = line;
  }
}

void BaseEditor::visibleTextEvent(int wStart_, int wSize_)
{
  COLORER_LOG_DEBUG("[BaseEditor] visibleTextEvent: %-%", wStart_, wSize_);
  wStart = wStart_;
  wSize = wSize_;
}

void BaseEditor::lineCountEvent(int newLineCount)
{
  COLORER_LOG_DEBUG("[BaseEditor] lineCountEvent: %", newLineCount);
  lineCount = newLineCount;
}

inline int BaseEditor::getLastVisibleLine() const
{
  int r1 = (wStart + wSize);
  int r2 = lineCount;
  return ((r1 > r2) ? r2 : r1) - 1;
}

// rebuildRegions: color into the LineRegion ring for the visible cover.
// !rebuildRegions: TPM_CACHE_UPDATE from invalidLine without moving the ring.
void BaseEditor::validate(int lno, bool rebuildRegions)
{
  int parseFrom;
  int parseTo;
  bool layoutChanged = false;
  TextParser::TextParseMode tpmode = TextParser::TextParseMode::TPM_CACHE_READ;

  if (lno == -1 || lno > lineCount) {
    lno = lineCount - 1;
  }

  /*
   * Cache-only parse (idleJob, profile): warm TextParser's line cache
   * without moving the visible window or the LineRegion ring.
   */
  if (!rebuildRegions) {
    parseFrom = invalidLine;
    parseTo = lno + 1;
    if (parseTo > lineCount) {
      parseTo = lineCount;
    }
    if (parseTo - parseFrom > 0) {
      COLORER_LOG_DEBUG("[BaseEditor] validate:cache:%-%, UPDATE", parseFrom, parseTo);
      int stopLine =
          textParser->parse(parseFrom, parseTo - parseFrom, TextParser::TextParseMode::TPM_CACHE_UPDATE);
      invalidLine = stopLine + 1;
      COLORER_LOG_DEBUG("[BaseEditor] validate:parsed: invalidLine=%", invalidLine);
    }
    return;
  }

  const int cover = regionCoverLines(wSize);
  size_t firstLine = lrSupport->getFirstLine();
  parseFrom = parseTo = (wStart + wSize);

  /*
   * Ring capacity is *3; parse/wrap cover is *2 — that *2 window is what
   * colorer -ht goldens encode (first getLineRegions parses 40 lines at
   * default wSize=20). Never shrink: 20→21 must fit in the ctor spare.
   */
  if (lrSize < cover) {
    lrSize = regionBufferLines(wSize);
    lrSupport->resize(lrSize);
    lrSupport->clear();
    layoutChanged = true;
    COLORER_LOG_DEBUG("[BaseEditor] grow lrSize=%", lrSize);
  }

  /* Fixes window position according to line number */
  if (lno < wStart || lno > wStart + wSize) {
    wStart = lno;
    // if enable, introduces heavy delays on pair searching
    // layoutChanged = true;
  }

  if (layoutChanged || wStart < (int) firstLine || wStart + wSize > (int) firstLine + cover) {
    int newFirstLine = (wStart / regionWindow(wSize)) * regionWindow(wSize);
    parseFrom = newFirstLine;
    parseTo = newFirstLine + cover;
    lrSupport->setFirstLine(newFirstLine);
    if (!layoutChanged && (int) firstLine - newFirstLine == regionWindow(wSize)) {
      parseTo -= regionWindow(wSize) - 1;
    }
    firstLine = newFirstLine;
    layoutChanged = true;
    COLORER_LOG_DEBUG("[BaseEditor] newFirstLine=%, parseFrom=%, parseTo=%", firstLine, parseFrom, parseTo);
  }

  /*
   * First fill used to shrink 60→40 and set layoutChanged, parsing two
   * windows. Keep that range when the spare *3 buffer is retained.
   */
  if (!layoutChanged && invalidLine == 0) {
    parseTo = (int) firstLine + cover;
  }

  if (!layoutChanged) {
    /* Text modification only event */
    if (invalidLine <= parseTo) {
      parseFrom = invalidLine;
      tpmode = TextParser::TextParseMode::TPM_CACHE_UPDATE;
    }
  }

  /* Text modification general ajustment */
  if (invalidLine <= parseFrom) {
    parseFrom = invalidLine;
    tpmode = TextParser::TextParseMode::TPM_CACHE_UPDATE;
  }

  if (parseTo > lineCount) {
    parseTo = lineCount;
  }

  /* Runs parser */
  if (parseTo - parseFrom > 0) {
    COLORER_LOG_DEBUG("[BaseEditor] validate:parse:%-%, %", parseFrom, parseTo,
                      tpmode == TextParser::TextParseMode::TPM_CACHE_READ ? "READ" : "UPDATE");
    int stopLine = textParser->parse(parseFrom, parseTo - parseFrom, tpmode);

    if (tpmode == TextParser::TextParseMode::TPM_CACHE_UPDATE) {
      invalidLine = stopLine + 1;
    }
    COLORER_LOG_DEBUG("[BaseEditor] validate:parsed: invalidLine=%", invalidLine);
  }
}

void BaseEditor::idleJob(int time)
{
  if (invalidLine < lineCount) {
    if (time < 0) {
      time = 0;
    }
    if (time > 100) {
      time = 100;
    }
    validate(invalidLine + IDLE_PARSE(time), false);
  }
}

void BaseEditor::startParsing(size_t lno)
{
  lrSupport->startParsing(lno);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->startParsing(lno);
  }
}

void BaseEditor::endParsing(size_t lno)
{
  lrSupport->endParsing(lno);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->endParsing(lno);
  }
}

void BaseEditor::clearLine(size_t lno, UnicodeString* line)
{
  lrSupport->clearLine(lno, line);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->clearLine(lno, line);
  }
}

void BaseEditor::addRegion(size_t lno, UnicodeString* line, int sx, int ex, const Region* region)
{
  lrSupport->addRegion(lno, line, sx, ex, region);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->addRegion(lno, line, sx, ex, region);
  }
}

void BaseEditor::enterScheme(size_t lno, UnicodeString* line, int sx, int ex, const Region* region,
                             const Scheme* scheme)
{
  lrSupport->enterScheme(lno, line, sx, ex, region, scheme);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->enterScheme(lno, line, sx, ex, region, scheme);
  }
}

void BaseEditor::leaveScheme(size_t lno, UnicodeString* line, int sx, int ex, const Region* region,
                             const Scheme* scheme)
{
  lrSupport->leaveScheme(lno, line, sx, ex, region, scheme);
  for (auto& regionHandler : regionHandlers) {
    regionHandler->leaveScheme(lno, line, sx, ex, region, scheme);
  }
}

bool BaseEditor::haveInvalidLine() const
{
  return invalidLine < lineCount;
}

int BaseEditor::getInvalidLine() const
{
  return invalidLine;
}

void BaseEditor::setMaxBlockSize(int max_block_size)
{
  textParser->setMaxBlockSize(max_block_size);
}

void BaseEditor::setChunkLongLines(bool chunk)
{
  textParser->setChunkLongLines(chunk);
}

bool BaseEditor::getChunkLongLines() const
{
  return textParser->getChunkLongLines();
}