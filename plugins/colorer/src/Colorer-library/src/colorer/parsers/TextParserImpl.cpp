#include "colorer/parsers/TextParserImpl.h"

#include <limits>

// Coloring loop: parse() → colorize() → searchMatch() per column gx.
// One scheme is active. Parent end-RE (root_end_re) bounds the window;
// content is keywords / regexp / block / inherit from searchNodes
// (ASCII first-char slice in searchDispatch when present).
// str_chars is the line's ASCII occupancy; CRegExp::mayMatch uses it
// to reject patterns before the NFA. A <block close-nested="yes"> on
// activeBarriers is a hard end: it closes every block still open inside
// it, including blocks resumed from ParseCache.
// See .agents/skills/colorer-hrc/core-parse.md and hrc-ref.md.

namespace {

bool regionHasAncestor(const Region* region, const UnicodeString& name)
{
  for (const Region* elem = region; elem != nullptr; elem = elem->getParent()) {
    if (elem->getName().compare(name) == 0) {
      return true;
    }
  }
  return false;
}

bool isPairStartRegion(const Region* region)
{
  static const UnicodeString name(u"def:PairStart");
  return regionHasAncestor(region, name);
}

bool isPairEndRegion(const Region* region)
{
  static const UnicodeString name(u"def:PairEnd");
  return regionHasAncestor(region, name);
}

}  // namespace

TextParser::Impl::Impl()
{
  COLORER_LOG_DEEPTRACE("[TextParserImpl] constructor");
  initCache();
}

TextParser::Impl::~Impl()
{
  delete cache;
}

void TextParser::Impl::setFileType(FileType* type)
{
  baseScheme = nullptr;
  if (type != nullptr) {
    baseScheme = (SchemeImpl*) (type->getBaseScheme());
  }
  initCache();
}

FileType* TextParser::Impl::currentFileType() const
{
  return baseScheme != nullptr ? baseScheme->fileType : nullptr;
}

void TextParser::Impl::setLineSource(LineSource* lh)
{
  lineSource = lh;
}

void TextParser::Impl::setRegionHandler(RegionHandler* rh)
{
  regionHandler = rh;
}

// Locate the ParseCache node covering `from`, then colorize from there
// toward the root. CACHE_UPDATE drops children from `from` and rebuilds
// them; CACHE_READ only colors. Returns the last colored line.
int TextParser::Impl::parse(int from, int num, TextParseMode mode)
{
  gx = 0;
  current_parse_line = from;
  end_line4parse = from + num;
  clearLine = -1;
  str_lowercase_ready = false;

  invisibleSchemesFilled = false;
  schemeStart = -1;
  breakParsing = false;
  updateCache = (mode == TextParseMode::TPM_CACHE_UPDATE);

  COLORER_LOG_DEEPTRACE("[TextParserImpl] parse from=%, num=%", from, num);
  /* Check for initial bad conditions */
  if (!regionHandler || !lineSource || !baseScheme) {
    return from;
  }

  vtlist.clear();

  /* Init cache */
  parent = cache;
  forward = nullptr;
  cache->scheme = baseScheme;

  if (mode == TextParseMode::TPM_CACHE_READ || mode == TextParseMode::TPM_CACHE_UPDATE) {
    parent = cache->searchLine(from, &forward);
    if (!parent) {
      // searchLine found no covering node. Leave before startJob/startParsing
      // so a failed lookup cannot skip the matching endJob/endParsing.
      activeBarriers.clear();
      forcedCloseTargetIdx = kNoForcedClose;
      return from;
    }
    COLORER_LOG_DEEPTRACE("[TPCache] searchLine() parent:%,%-%", *parent->scheme->getName(),
                         parent->sline, parent->eline);
  }

  lineSource->startJob(from);
  regionHandler->startParsing(from);

  activeBarriers.clear();
  forcedCloseTargetIdx = kNoForcedClose;
  loadOpenBarriers(parent);
  COLORER_LOG_DEEPTRACE("[TextParserImpl] parse: cache filled");

  do {
    if (!forward) {
      if (updateCache) {
        parent->dropChildren();
      }
    }
    else {
      if (updateCache) {
        forward->dropNext();
      }
    }
    baseScheme = parent->scheme;

    stackLevel = 0;
    COLORER_LOG_DEEPTRACE("[TextParserImpl] parse: goes into colorize()");
    // An ancestor close-nested end already matched: close this cached level
    // without coloring it again.
    if (forcedCloseTargetIdx == kNoForcedClose) {
      if (parent != cache) {
        vtlist.restore(parent->vcache);
        parent->clender->end->setBackTrace(parent->backLine, &parent->matchstart);
        colorize(parent->clender->end.get(), parent->clender->lowContentPriority, tracingTry,
                 parent->clender->closeNested);
        vtlist.clear();
      }
      else {
        colorize(nullptr, false);
      }
    }

    if (updateCache) {
      if (parent != cache) {
        parent->eline = current_parse_line;
      }
    }
    if (parent != cache && current_parse_line < end_line4parse) {
      const bool closingForced = forcedCloseTargetIdx != kNoForcedClose;
      const bool isTarget = closingForced && parent->clender->closeNested &&
                            forcedCloseTargetIdx < activeBarriers.size() &&
                            activeBarriers[forcedCloseTargetIdx].cacheNode == parent;
      if (isTarget) {
        matchend = forcedCloseMatch;
        forcedCloseTargetIdx = kNoForcedClose;
        leaveScheme(current_parse_line, &matchend, parent->clender);
        gx = matchend.e[0];
        popTryLevel();
      }
      else if (closingForced) {
        const int pos = forcedCloseMatch.s[0];
        forceLeave(parent->clender, parent->matchstart, pos);
        gx = pos;
        popTryLevel();
      }
      else {
        leaveScheme(current_parse_line, &matchend, parent->clender);
        gx = matchend.e[0];
      }
    }
    else {
      gx = matchend.e[0];
    }

    if (parent != cache && parent->clender->closeNested && !activeBarriers.empty() &&
        activeBarriers.back().cacheNode == parent)
    {
      activeBarriers.pop_back();
    }

    forward = parent;
    parent = parent->parent;
  } while (parent);
  activeBarriers.clear();
  forcedCloseTargetIdx = kNoForcedClose;
  regionHandler->endParsing(endLine);
  lineSource->endJob(endLine);
  vtlist.clear();
  return endLine;
}

void TextParser::Impl::initCache()
{
  delete cache;
  cache = new ParseCache();
  // 0x7FFFFFF (2^27-1) made searchLine treat every later line as past the root.
  cache->eline = std::numeric_limits<int>::max();
}

void TextParser::Impl::breakParse()
{
  breakParsing = true;
}

void TextParser::Impl::addRegion(int lno, int sx, int ex, const Region* region)
{
  if (sx == -1 || region == nullptr) {
    return;
  }
  regionHandler->addRegion(lno, str, sx, ex, region);
}

void TextParser::Impl::enterScheme(int lno, int sx, int ex, const Region* region)
{
  regionHandler->enterScheme(lno, str, sx, ex, region, baseScheme);
}

void TextParser::Impl::leaveScheme(int lno, int sx, int ex, const Region* region)
{
  regionHandler->leaveScheme(lno, str, sx, ex, region, baseScheme);
}

void TextParser::Impl::enterScheme(int lno, const SMatches* match,
                                   const SchemeNodeBlock* schemeNode)
{
  if (!schemeNode->innerRegion) {
    enterScheme(lno, match->s[0], match->e[0], schemeNode->region);
  }

  for (int i = 0; i < match->cMatch; i++) {
    addRegion(lno, match->s[i], match->e[i], schemeNode->regions[i]);
  }
  for (int i = 0; i < match->cnMatch; i++) {
    addRegion(lno, match->ns[i], match->ne[i], schemeNode->regionsn[i]);
  }

  if (schemeNode->innerRegion) {
    enterScheme(lno, match->e[0], match->e[0], schemeNode->region);
  }
}

void TextParser::Impl::leaveScheme(int /*lno*/, const SMatches* match,
                                   const SchemeNodeBlock* schemeNode)
{
  if (schemeNode->innerRegion) {
    leaveScheme(current_parse_line, match->s[0], match->s[0], schemeNode->region);
  }

  for (int i = 0; i < match->cMatch; i++) {
    addRegion(current_parse_line, match->s[i], match->e[i], schemeNode->regione[i]);
  }
  for (int i = 0; i < match->cnMatch; i++) {
    addRegion(current_parse_line, match->ns[i], match->ne[i], schemeNode->regionen[i]);
  }

  if (!schemeNode->innerRegion) {
    leaveScheme(current_parse_line, match->s[0], match->e[0], schemeNode->region);
  }
}

void TextParser::Impl::forceLeave(const SchemeNodeBlock* node, const SMatches& startMatch, int pos)
{
  if (node->innerRegion) {
    leaveScheme(current_parse_line, pos, pos, node->region);
  }

  // A PairStart and its PairEnd are usually the same group number. Some blocks
  // put them on different groups (a template backtick is group 2, its end is group 1).
  struct PairSlot
  {
    bool opened = false;
    const Region* end = nullptr;
  };
  PairSlot slots[REGIONS_NUM + NAMED_REGIONS_NUM];
  int count = 0;
  for (int i = 0; i < REGIONS_NUM; i++) {
    slots[count].opened = i < startMatch.cMatch && startMatch.s[i] >= 0 && isPairStartRegion(node->regions[i]);
    slots[count].end = isPairEndRegion(node->regione[i]) ? node->regione[i] : nullptr;
    count++;
  }
  for (int i = 0; i < NAMED_REGIONS_NUM; i++) {
    slots[count].opened =
        i < startMatch.cnMatch && startMatch.ns[i] >= 0 && isPairStartRegion(node->regionsn[i]);
    slots[count].end = isPairEndRegion(node->regionen[i]) ? node->regionen[i] : nullptr;
    count++;
  }

  const Region* lastEnd = nullptr;
  auto emitEnd = [&](const Region* end) {
    addRegion(current_parse_line, pos, pos, end);
    lastEnd = end;
  };
  for (int i = 0; i < count; i++) {
    if (slots[i].opened && slots[i].end != nullptr) {
      emitEnd(slots[i].end);
      slots[i].opened = false;
      slots[i].end = nullptr;
    }
  }
  int endCursor = 0;
  for (int i = 0; i < count; i++) {
    if (!slots[i].opened) {
      continue;
    }
    while (endCursor < count && slots[endCursor].end == nullptr) {
      endCursor++;
    }
    if (endCursor >= count) {
      break;
    }
    emitEnd(slots[endCursor].end);
    slots[endCursor].end = nullptr;
    slots[i].opened = false;
    endCursor++;
  }
  if (lastEnd != nullptr) {
    for (int i = 0; i < count; i++) {
      if (slots[i].opened) {
        emitEnd(lastEnd);
      }
    }
  }

  if (!node->innerRegion) {
    leaveScheme(current_parse_line, pos, pos, node->region);
  }
}

void TextParser::Impl::fillInvisibleSchemes(ParseCache* ch)
{
  if (!ch->parent || ch == cache) {
    return;
  }
  /* Fills output stream with valid "pseudo" enterScheme */
  fillInvisibleSchemes(ch->parent);
  enterScheme(current_parse_line, 0, 0, ch->clender->region);
}

void TextParser::Impl::ensureLineLowercase()
{
  if (str_lowercase_ready) {
    return;
  }
  str_lowercase = *str;
  str_lowercase.toLower();
  str_lowercase_ready = true;
}

// Binary search in the keyword table for this gx. ASCII first-char bitset
// plus asciiBegin/End slice; lowercase line built only for ignore-case lists.
int TextParser::Impl::searchKW(const SchemeNodeKeywords* node, int /*no*/, int lowlen,
                               int /*hilen*/)
{
  if (node->kwList->count == 0 || node->kwList->minKeywordLength + gx > lowlen) {
    return MATCH_NOTHING;
  }

  UnicodeString* use_str = str;
  if (!node->kwList->matchCase) {
    ensureLineLowercase();
    use_str = &str_lowercase;
  }
  bool leftbound_bad = false;
  if (node->kwList->hasNonSymbols) {
    if (gx > 0) {
      if (!node->worddiv) { // default word bound
        leftbound_bad = Character::isLetterOrDigitOrUnderscore((*use_str)[gx - 1]);
      } else { // custom check for word bound
        leftbound_bad = !node->worddiv->contains((*use_str)[gx - 1]);
      }
    }
    if (leftbound_bad && !node->kwList->hasSymbols) {
      return MATCH_NOTHING; // otherwise its just a waist of time
    }
  }

  int left = 0;
  int right = node->kwList->count;
  if (gx < lowlen) {
    const auto ch = static_cast<uint32_t>((*use_str)[gx]);
    if (ch < 128) {
      if ((node->kwList->firstCharAscii[ch >> 6] & (uint64_t(1) << (ch & 63))) == 0) {
        return MATCH_NOTHING;
      }
      left = node->kwList->asciiBegin[ch];
      right = node->kwList->asciiEnd[ch];
    } else if (!node->kwList->firstChar->contains(static_cast<wchar>(ch))) {
      return MATCH_NOTHING;
    }
  }
  if (left >= right) {
    return MATCH_NOTHING;
  }
  while (true) {
    int pos = left + (right - left) / 2;
    int kwlen = node->kwList->kwList[pos].keyword->length();
    if (lowlen < gx + kwlen) {
      kwlen = lowlen - gx;
    }

    int8_t compare_result = -use_str->compare(gx, kwlen, *node->kwList->kwList[pos].keyword);

    if (compare_result == 0 && right - left == 1) {
      if (!node->kwList->kwList[pos].isSymbol) {
        if (leftbound_bad) {
          compare_result = -1;
        }
        // do similar check for right boundary each iteration cuz kwlen varies
        else if (!node->worddiv) {
          if (gx + kwlen < lowlen && Character::isLetterOrDigitOrUnderscore((*use_str)[gx + kwlen])) {
            compare_result = -1;
          }
        } else if (gx + kwlen < lowlen && !node->worddiv->contains((*use_str)[gx + kwlen])) {
          compare_result = -1;
        }
      }
      if (compare_result == 0) {
        COLORER_LOG_DEEPTRACE("[TextParserImpl] KW matched. gx=%, region=%", gx,
                             node->kwList->kwList[pos].region->getName());
        addRegion(current_parse_line, gx, gx + kwlen, node->kwList->kwList[pos].region);
        gx += kwlen;
        return MATCH_RE;
      }
    }
    if (right - left == 1) {
      left = node->kwList->kwList[pos].indexOfShorter;
      if (left == -1) {
        return MATCH_NOTHING;
      }
      right = left + 1;
    } else if (compare_result == 1) {
      right = pos;
    } else {  // if (compare_result == 0 || compare_result == -1)
      left = pos;
    }
  }

  return MATCH_NOTHING;
}

int TextParser::Impl::searchIN(SchemeNodeInherit* node, int no, int lowLen, int hiLen)
{
  // Если для inherit схемы не задана реализация, то ничего не делаем.
  // Не задана т.к. HrcLibrary::Imp::updateLinks не нашла
  if (!node->scheme) {
    return MATCH_NOTHING;
  }

  int re_result = MATCH_NOTHING;
  // ищем для текущей схемы возможную замену через virtual предыдущих inherit
  SchemeImpl* ssubst = node->scheme->virtualTarget ? vtlist.pushvirt(node->scheme) : nullptr;
  if (!ssubst) {
    // не нашли замену
    // помещаем текущий inherit в список для будущих замен. True - если поместили, не было
    // ограничений
    bool b = vtlist.push(node);
    // парсим текст по имплементации текущего inherit
    re_result = searchMatch(node->scheme, no, lowLen, hiLen);
    if (b) {
      // достаем inherit из списка, больше он не нужен
      vtlist.pop();
    }
  }
  else {
    // нашли замену, по ней далее парсим текст
    re_result = searchMatch(ssubst, no, lowLen, hiLen);
    vtlist.popvirt();
  }
  return re_result;
}

int TextParser::Impl::searchRE(SchemeNodeRegexp* node, int /*no*/, int lowLen, int hiLen)
{
  SMatches match;
  const int eol = node->lowPriority ? lowLen : hiLen;
  if (!node->start->mayMatch(gx, eol, schemeStart, str_chars) ||
      !node->start->parse(str, gx, eol, &match, schemeStart, -1, &str_chars))
  {
    return MATCH_NOTHING;
  }
  COLORER_LOG_DEEPTRACE("[TextParserImpl] RE matched. gx=%", gx);
  for (int i = 0; i < match.cMatch; i++) {
    addRegion(current_parse_line, match.s[i], match.e[i], node->regions[i]);
  }
  for (int i = 0; i < match.cnMatch; i++) {
    addRegion(current_parse_line, match.ns[i], match.ne[i], node->regionsn[i]);
  }

  /* skips regexp if it has zero length */
  // это случай использования \m \M, например, для пометки текста как outline
  if (match.e[0] == match.s[0]) {
    return MATCH_NOTHING;
  }
  // сдвигаем границу распознанного текста на конец найденного блока
  gx = match.e[0];
  return MATCH_RE;
}

int TextParser::Impl::searchBL(SchemeNodeBlock* node, int no, int lowLen, int hiLen)
{
  // Если для схемы блока не задана реализация, то ничего не делаем.
  // Не задана т.к. HrcLibrary::Imp::updateLinks не нашла
  if (!node->scheme) {
    return MATCH_NOTHING;
  }

  // проверяем совпадение по регулярному выражению start
  SMatches match;
  const int eol = node->lowPriority ? lowLen : hiLen;
  if (!node->start->mayMatch(gx, eol, schemeStart, str_chars) ||
      !node->start->parse(str, gx, eol, &match, schemeStart, -1, &str_chars))
  {
    return MATCH_NOTHING;
  }

  // есть совпадение
  COLORER_LOG_DEEPTRACE("[TextParserImpl] Scheme matched. gx=%", gx);
  gx = match.e[0];
  // проверяем наличие замены через virtual для данной схемы
  SchemeImpl* ssubst = node->scheme->virtualTarget ? vtlist.pushvirt(node->scheme) : nullptr;
  if (!ssubst) {
    // замены нет, работаем с текущей
    ssubst = node->scheme;
  }

  ParseCache* OldCacheF = nullptr;
  ParseCache* OldCacheP = nullptr;
  ParseCache* ResF = nullptr;
  ParseCache* ResP = nullptr;

  auto scheme_end = node->end.get();
  UnicodeString* backLine = nullptr;
  if (scheme_end->hasBackTrace()) {
    backLine = new UnicodeString(*str);
  }
  if (updateCache) {
    ResF = forward;
    ResP = parent;
    if (forward) {
      forward->next = new ParseCache;
      forward->next->prev = forward;
      OldCacheF = forward->next;
      OldCacheP = parent ? parent : forward->parent;
      parent = forward->next;
      forward = nullptr;
    }
    else {
      forward = new ParseCache;
      parent->children = forward;
      OldCacheF = forward;
      OldCacheP = parent;
      parent = forward;
      forward = nullptr;
    }
    OldCacheF->parent = OldCacheP;
    OldCacheF->sline = current_parse_line + 1;
    OldCacheF->eline = std::numeric_limits<int>::max();
    OldCacheF->scheme = ssubst;
    OldCacheF->matchstart = match;
    OldCacheF->clender = node;
    OldCacheF->backLine = backLine;
  }

  // сохраняем текущие значения ...
  // .. переменных текущего экземпляра класса
  auto old_gy = current_parse_line;
  auto old_scheme = baseScheme;
  auto old_schemeStart = schemeStart;
  auto old_matchend = matchend;

  // ... переменных регулярного выражения end блока
  SMatches* old_reg_match;
  UnicodeString* old_reg_str;
  scheme_end->getBackTrace((const UnicodeString**) &old_reg_str, &old_reg_match);

  // задаем новые значения
  baseScheme = ssubst;
  schemeStart = gx;
  scheme_end->setBackTrace(backLine, &match);

  enterScheme(no, &match, node);
  if (tracingTry) {
    tryStack.push_back({ssubst, node, match, matchSpan(str, match)});
  }
  size_t myBarrierIdx = kNoForcedClose;
  if (node->closeNested) {
    activeBarriers.push_back(ActiveBarrier{node, backLine, &match, current_parse_line, schemeStart, nullptr});
    myBarrierIdx = activeBarriers.size() - 1;
  }
  colorize(scheme_end, node->lowContentPriority, false, node->closeNested);

  const bool targetHit = myBarrierIdx != kNoForcedClose && forcedCloseTargetIdx == myBarrierIdx;
  const bool forcedIntermediate = forcedCloseTargetIdx != kNoForcedClose && !targetHit;
  if (targetHit) {
    matchend = forcedCloseMatch;
    forcedCloseTargetIdx = kNoForcedClose;
  }
  if (node->closeNested && !activeBarriers.empty() && activeBarriers.back().matchstart == &match) {
    activeBarriers.pop_back();
  }
  if (tracingTry && old_gy == current_parse_line && !tryStack.empty()) {
    tryStack.pop_back();
  }

  if (forcedIntermediate) {
    // The inner end did not match. Drop its visible end regions; the enclosing
    // close-nested block owns the closing token. Pair ends are still closed.
    const int pos = forcedCloseMatch.s[0];
    if (current_parse_line < end_line4parse) {
      forceLeave(node, match, pos);
    }
    gx = pos;
  }
  else {
    if (current_parse_line < end_line4parse) {
      leaveScheme(current_parse_line, &matchend, node);
    }
    gx = matchend.e[0];
  }
  /* (empty-block.test) Check if the consumed scheme is zero-length.
     A forced close must still stop the caller, even when the span is empty. */
  bool zeroLength = !forcedIntermediate && match.s[0] == matchend.e[0] && old_gy == current_parse_line;

  // восстанавливаем старые значения
  scheme_end->setBackTrace(old_reg_str, old_reg_match);
  matchend = old_matchend;
  schemeStart = old_schemeStart;
  baseScheme = old_scheme;

  if (updateCache) {
    if (old_gy == current_parse_line) {
      if (ResF) {
        ResF->dropNext();
      }
      else if (ResP) {
        ResP->dropChildren();
      }
      else {
        delete OldCacheF;
      }
      forward = ResF;
      parent = ResP;
    }
    else if (OldCacheF != nullptr) {
      OldCacheF->eline = current_parse_line;
      OldCacheF->vcache = vtlist.store();
      forward = OldCacheF;
      parent = OldCacheP;
    }
  }
  else {
    delete backLine;
  }
  if (ssubst != node->scheme) {
    vtlist.popvirt();
  }

  /* (empty-block.test) skips block if it has zero length and spread over single line */
  if (zeroLength) {
    return MATCH_NOTHING;
  }

  return MATCH_SCHEME;
}

// First matching node at gx wins. ASCII characters use searchDispatch
// (nodes that canStartWith(ch)); otherwise the full searchNodes list.
int TextParser::Impl::searchMatch(const SchemeImpl* cscheme, int no, int lowLen, int hiLen)
{
  COLORER_LOG_DEEPTRACE("[TextParserImpl] searchMatch: entered scheme \"%\"", *cscheme->getName());

  if (!cscheme) {
    return MATCH_NOTHING;
  }
#ifdef COLORER_USE_DEEPTRACE
  int idx = 0;
#endif
  size_t searchBegin = 0;
  size_t searchEnd = cscheme->searchNodes.size();
  const auto* dispatch = cscheme->searchDispatch.get();
  if (dispatch != nullptr && gx < str->length()) {
    const auto ch = static_cast<uint32_t>((*str)[gx]);
    if (ch < 128) {
      searchBegin = dispatch->offsets[ch];
      searchEnd = dispatch->offsets[ch + 1];
    } else {
      dispatch = nullptr;
    }
  } else {
    dispatch = nullptr;
  }
  for (size_t i = searchBegin; i < searchEnd; i++) {
    auto* schemeNode = cscheme->searchNodes[dispatch ? dispatch->nodeIndexes[i] : i];
    COLORER_LOG_DEEPTRACE("[TextParserImpl] searchMatch: processing node:%/%, type:%", idx + 1,
                         searchEnd - searchBegin,
                         SchemeNode::schemeNodeTypeNames[static_cast<int>(schemeNode->type)]);
    switch (schemeNode->type) {
      case SchemeNode::SchemeNodeType::SNT_INHERIT: {
        auto schemeNodeInherit = static_cast<SchemeNodeInherit*>(schemeNode);
        int re_result = searchIN(schemeNodeInherit, no, lowLen, hiLen);
        if (re_result != MATCH_NOTHING) {
          return re_result;
        }
        break;
      }
      case SchemeNode::SchemeNodeType::SNT_KEYWORDS: {
        auto schemeNodeKe = static_cast<SchemeNodeKeywords*>(schemeNode);
        if (searchKW(schemeNodeKe, no, lowLen, hiLen) == MATCH_RE) {
          return MATCH_RE;
        }
        break;
      }
      case SchemeNode::SchemeNodeType::SNT_RE: {
        auto schemeNodeRe = static_cast<SchemeNodeRegexp*>(schemeNode);
        if (searchRE(schemeNodeRe, no, lowLen, hiLen) == MATCH_RE) {
          return MATCH_RE;
        }
        break;
      }
      case SchemeNode::SchemeNodeType::SNT_BLOCK: {
        auto schemeNodeBlock = static_cast<SchemeNodeBlock*>(schemeNode);
        if (searchBL(schemeNodeBlock, no, lowLen, hiLen) != MATCH_NOTHING) {
          return MATCH_SCHEME;
        }
        break;
      }
    }
#ifdef COLORER_USE_DEEPTRACE
    idx++;
#endif
  }
  return MATCH_NOTHING;
}

void TextParser::Impl::popTryLevel()
{
  if (!tracingTry) {
    return;
  }
  if (tryStack.empty()) {
    tryMismatch = true;
    return;
  }
  tryStack.pop_back();
}

void TextParser::Impl::loadOpenBarriers(ParseCache* node)
{
  activeBarriers.clear();
  std::vector<ParseCache*> chain;
  for (ParseCache* level = node; level != nullptr && level != cache; level = level->parent) {
    chain.push_back(level);
  }
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    ParseCache* level = *it;
    if (level->clender == nullptr || !level->clender->closeNested) {
      continue;
    }
    // Cached blocks are resumed after their opening line, so ~ does not apply.
    activeBarriers.push_back(
        ActiveBarrier{level->clender, level->backLine, &level->matchstart, -1, -1, level});
  }
}

bool TextParser::Impl::findActiveBarrier(size_t ancestorCount, int searchLen, size_t& hitIdx,
                                         SMatches& hitMatch)
{
  bool found = false;
  int bestPos = 0;
  for (size_t i = 0; i < ancestorCount; i++) {
    const ActiveBarrier& barrier = activeBarriers[i];
    CRegExp* endRe = barrier.node != nullptr ? barrier.node->end.get() : nullptr;
    if (endRe == nullptr) {
      continue;
    }
    const int barrierSchemeStart = current_parse_line == barrier.startLine ? barrier.schemeStart : -1;
    if (!endRe->mayMatch(gx, searchLen, barrierSchemeStart, str_chars)) {
      continue;
    }

    const UnicodeString* oldStr = nullptr;
    SMatches* oldMatch = nullptr;
    if (endRe->hasBackTrace()) {
      endRe->getBackTrace(&oldStr, &oldMatch);
      endRe->setBackTrace(barrier.backLine, barrier.matchstart);
    }
    SMatches match;
    const bool ok = endRe->parse(str, gx, searchLen, &match, barrierSchemeStart, -1, &str_chars);
    if (endRe->hasBackTrace()) {
      endRe->setBackTrace(oldStr, oldMatch);
    }
    if (!ok) {
      continue;
    }
    // Strict < keeps the outermost barrier when two ends start at the same column.
    if (!found || match.s[0] < bestPos) {
      found = true;
      bestPos = match.s[0];
      hitIdx = i;
      hitMatch = match;
    }
  }
  return found;
}

// One scheme, successive lines. Each line: fetch once, fill str_chars,
// try ancestor close-nested ends, then the parent end-RE, then searchMatch
// until gx reaches that bound. End-RE hit → leave the block. A close-nested
// end also clips direct content (gx < end) and force-closes nested blocks.
// Else next line, or the next maxBlockSize window when chunkLongLines is set.
bool TextParser::Impl::colorize(CRegExp* root_end_re, bool lowContentPriority, bool tryPopOnEnd,
                                bool ownCloseNested)
{
  len = -1;

  /* Direct check for recursion level */
  if (stackLevel > MAX_RECURSION_LEVEL) {
    return true;
  }
  stackLevel++;

  for (; current_parse_line < end_line4parse;) {
    COLORER_LOG_DEEPTRACE("[TextParserImpl] colorize: line no %", current_parse_line);
    // clears line at start,
    // prevents multiple requests on each line
    if (clearLine != current_parse_line) {
      clearLine = current_parse_line;
      str = lineSource->getLine(current_parse_line);
      if (str == nullptr) {
        // LineSource can return null if the line is not available (e.g. editor shutdown).
        // Stop parsing gracefully instead of throwing across threads.
        clearLine = -1;
        endLine = current_parse_line;
        stackLevel--;
        return true;
      }
      str_lowercase_ready = false;
      CRegExp::collectAsciiChars(*str, str_chars);
      regionHandler->clearLine(current_parse_line, str);
    }
    // hack to include invisible regions in start of block
    // when parsing with cache information
    if (!invisibleSchemesFilled) {
      invisibleSchemesFilled = true;
      fillInvisibleSchemes(parent);
    }
    // updates length
    if (len < 0) {
      len = str->length();
    }
    endLine = current_parse_line;

    // Ancestor close-nested ends are checked on the full line. The innermost
    // activeBarriers entry is this block's own end when ownCloseNested is set;
    // that end is root_end_re below, not an ancestor.
    const size_t ancestorCount =
        ownCloseNested && !activeBarriers.empty() ? activeBarriers.size() - 1 : activeBarriers.size();
    int barrierPos = -1;
    size_t barrierIdx = kNoForcedClose;
    SMatches barrierMatch;
    if (ancestorCount > 0 && findActiveBarrier(ancestorCount, len, barrierIdx, barrierMatch)) {
      barrierPos = barrierMatch.s[0];
    }

    int res = 0;
    if (root_end_re && root_end_re->mayMatch(gx, len, schemeStart, str_chars)) {
      res = root_end_re->parse(str, gx, len, &matchend, schemeStart, -1, &str_chars);
    }
    // Equal start columns or an inner end extending past the barrier: the ancestor barrier wins.
    const bool barrierWins =
        barrierPos >= 0 && (!res || matchend.s[0] >= barrierPos || matchend.e[0] > barrierPos);
    const bool ownHard = res && ownCloseNested && !barrierWins;
    const bool hardEnd = barrierWins || ownHard;

    if (!res) {
      matchend.s[0] = matchend.e[0] = gx + maxBlockSize > len ? len : gx + maxBlockSize;
    }
    if (barrierWins) {
      matchend.s[0] = barrierPos;
    }

    int parent_len = len;
    /*
    BUG: <regexp match="/.{3}\M$/" region="def:Error" priority="low"/>
    $ at the end of current schema
    */
    if (lowContentPriority) {
      len = matchend.s[0];
    }
    // Keep content, including a normal-priority token, from running past a barrier
    // or past this block's own close-nested end.
    if (barrierPos >= 0 && barrierPos < len) {
      len = barrierPos;
    }
    if (ownHard && matchend.s[0] < len) {
      len = matchend.s[0];
    }
    if (ownHard || barrierPos >= 0) {
      parent_len = len;
    }

    int ret = LINE_NEXT;
    // close-nested uses '<' so a token at the closing column cannot consume it.
    for (; hardEnd ? gx < matchend.s[0] : gx <= matchend.s[0];) {
      if (breakParsing) {
        current_parse_line = end_line4parse;
        break;
      }
      int old_current_parse_line = current_parse_line;
      int re_result =
          searchMatch(baseScheme, current_parse_line, matchend.s[0],
                      matchend.s[0] + maxBlockSize > len ? len : matchend.s[0] + maxBlockSize);
      if (forcedCloseTargetIdx != kNoForcedClose) {
        schemeStart = -1;
        stackLevel--;
        return true;
      }
      if ((re_result == MATCH_SCHEME &&
           (old_current_parse_line != current_parse_line || matchend.s[0] < gx)) ||
          (re_result == MATCH_RE && matchend.s[0] < gx))
      {
        len = -1;
        ret = LINE_REPARSE;
        break;
      }
      if (old_current_parse_line == current_parse_line) {
        len = parent_len;
      }
      if (re_result == MATCH_NOTHING) {
        gx++;
      }
    }
    if (ret == LINE_REPARSE) {
      continue;
    }

    if (forcedCloseTargetIdx != kNoForcedClose) {
      schemeStart = -1;
      stackLevel--;
      return true;
    }
    if (barrierWins && !breakParsing && current_parse_line < end_line4parse) {
      COLORER_LOG_DEEPTRACE("[TextParserImpl] close-nested end at line % col %", current_parse_line,
                           barrierPos);
      forcedCloseTargetIdx = barrierIdx;
      forcedCloseMatch = barrierMatch;
      schemeStart = -1;
      stackLevel--;
      return true;
    }

    if (res) {
      schemeStart = -1;
      if (tryPopOnEnd) {
        popTryLevel();
      }
      stackLevel--;
      return true;
    }
    if (chunkLongLines && gx < len) {
      // Parent end not found: next maxBlockSize window on this line.
      continue;
    }
    schemeStart = -1;
    len = -1;
    current_parse_line++;
    gx = 0;
  }
  stackLevel--;
  return true;
}

void TextParser::Impl::setMaxBlockSize(int max_block_size)
{
  maxBlockSize = max_block_size;
}

void TextParser::Impl::setChunkLongLines(bool chunk)
{
  chunkLongLines = chunk;
}

bool TextParser::Impl::getChunkLongLines() const
{
  return chunkLongLines;
}

void TextParser::Impl::collectOpenLevels(ParseCache* node, std::vector<TryLevel>& out) const
{
  out.clear();
  std::vector<TryLevel> rev;
  for (ParseCache* p = node; p != nullptr && p != cache && p->clender != nullptr; p = p->parent) {
    rev.push_back({p->scheme, p->clender, p->matchstart, matchSpan(p->backLine, p->matchstart)});
  }
  out.assign(rev.rbegin(), rev.rend());
}

UnicodeString TextParser::Impl::matchSpan(const UnicodeString* line, const SMatches& match)
{
  if (line == nullptr || match.s[0] < 0 || match.e[0] <= match.s[0] || match.e[0] > line->length()) {
    return {};
  }
  return UnicodeString(*line, match.s[0], match.e[0] - match.s[0]);
}

bool TextParser::Impl::sameTryLevel(const TryLevel& a, const TryLevel& b)
{
  if (a.scheme != b.scheme || a.clender != b.clender) {
    return false;
  }
  if (a.clender != nullptr && a.clender->end && a.clender->end->hasBackTrace() &&
      a.startText != b.startText)
  {
    return false;
  }
  if (a.matchstart.cMatch != b.matchstart.cMatch || a.matchstart.cnMatch != b.matchstart.cnMatch) {
    return false;
  }
  for (int i = 0; i < a.matchstart.cMatch; i++) {
    if (a.matchstart.s[i] != b.matchstart.s[i] || a.matchstart.e[i] != b.matchstart.e[i]) {
      return false;
    }
  }
  for (int i = 0; i < a.matchstart.cnMatch; i++) {
    if (a.matchstart.ns[i] != b.matchstart.ns[i] || a.matchstart.ne[i] != b.matchstart.ne[i]) {
      return false;
    }
  }
  return true;
}

// Reparse `line` without dropping the cache tree. True iff the open-block
// stack continuing past this line still matches what the cache predicted
// for line+1 (same schemes, start-RE captures, backtrace start text).
bool TextParser::Impl::tryParseLine(int line)
{
  if (!regionHandler || !lineSource || !baseScheme || line < 0) {
    return false;
  }

  ParseCache* forward_at = nullptr;
  ParseCache* expected_node = cache->searchLine(line + 1, &forward_at);
  std::vector<TryLevel> expected;
  collectOpenLevels(expected_node, expected);

  ParseCache* current_node = cache->searchLine(line, &forward_at);
  tracingTry = true;
  tryMismatch = false;
  collectOpenLevels(current_node, tryStack);

  parse(line, 1, TextParseMode::TPM_CACHE_READ);

  bool ok = !tryMismatch && tryStack.size() == expected.size();
  if (ok) {
    for (size_t i = 0; i < tryStack.size(); i++) {
      if (!sameTryLevel(tryStack[i], expected[i])) {
        ok = false;
        break;
      }
    }
  }
  tracingTry = false;
  tryMismatch = false;
  tryStack.clear();
  return ok;
}
