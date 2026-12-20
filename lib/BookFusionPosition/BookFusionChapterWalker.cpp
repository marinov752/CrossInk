#include "BookFusionChapterWalker.h"

#include <Epub/htmlEntities.h>
#include <Logging.h>
#include <Utf8.h>
#include <XmlParserUtils.h>

#include <cstring>

// The CFI semantics (element/slot counting, empty-slot and end-of-node rules, surrogate checks) follow
// crosspoint-sync's bookfusion-epub.ts (MIT License, Copyright (c) 2026 Justin Mitchell); the counting
// rules follow ChapterHtmlSlimParser.cpp line by line (see the header).

namespace bookfusion {

namespace {

constexpr uint8_t kFrameCountedTable = 0x01;

const char* localName(const char* name) {
  const char* colon = strrchr(name, ':');
  return colon ? colon + 1 : name;
}

// ChapterHtmlSlimParser startElement: literal names whose text never advances sourceTextOffset.
bool isSourceExcluded(const char* name) {
  return strcmp(name, "head") == 0 || strcmp(name, "style") == 0 || strcmp(name, "script") == 0 ||
         strcmp(name, "title") == 0 || strcmp(name, "rp") == 0;
}

// SKIP_TAGS minus "rt" (which collects ruby text instead).
bool isLayoutSkipTag(const char* name) { return isSourceExcluded(name); }

const char* attribute(const XML_Char** atts, const char* name) {
  if (!atts) return nullptr;
  for (int i = 0; atts[i]; i += 2) {
    if (strcmp(atts[i], name) == 0) return atts[i + 1] ? atts[i + 1] : "";
  }
  return nullptr;
}

bool isSpace(const char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

char lower(const char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// Whitespace-separated, case-insensitive token test (ChapterHtmlSlimParser attributeContainsToken).
bool containsToken(const char* value, const char* token) {
  if (!value) return false;
  const size_t tokenLen = strlen(token);
  const char* p = value;
  while (*p) {
    while (*p && isSpace(*p)) ++p;
    const char* start = p;
    while (*p && !isSpace(*p)) ++p;
    if (static_cast<size_t>(p - start) != tokenLen) continue;
    bool same = true;
    for (size_t i = 0; i < tokenLen && same; ++i) same = lower(start[i]) == token[i];
    if (same) return true;
  }
  return false;
}

// Inline style "display: none" (the layout parser also honours stylesheets; this is the approximation).
bool inlineDisplayNone(const char* style) {
  if (!style) return false;
  const char* p = style;
  while (*p) {
    while (*p && (isSpace(*p) || *p == ';')) ++p;
    const char* nameStart = p;
    while (*p && *p != ':' && *p != ';') ++p;
    const char* nameEnd = p;
    while (nameEnd > nameStart && isSpace(nameEnd[-1])) --nameEnd;
    if (*p != ':') continue;
    ++p;
    while (*p && isSpace(*p)) ++p;
    const char* valueStart = p;
    while (*p && *p != ';') ++p;
    const char* valueEnd = p;
    while (valueEnd > valueStart && isSpace(valueEnd[-1])) --valueEnd;
    constexpr char kDisplay[] = "display";
    constexpr char kNone[] = "none";
    auto equalsIgnoreCase = [](const char* s, const char* e, const char* word, size_t len) {
      if (static_cast<size_t>(e - s) < len) return false;
      for (size_t i = 0; i < len; ++i) {
        if (lower(s[i]) != word[i]) return false;
      }
      // "none !important" still hides.
      return static_cast<size_t>(e - s) == len || isSpace(s[len]) || s[len] == '!';
    };
    if (equalsIgnoreCase(nameStart, nameEnd, kDisplay, sizeof(kDisplay) - 1) &&
        static_cast<size_t>(nameEnd - nameStart) == sizeof(kDisplay) - 1 &&
        equalsIgnoreCase(valueStart, valueEnd, kNone, sizeof(kNone) - 1)) {
      return true;
    }
  }
  return false;
}

bool isAsciiSpace(const uint32_t cp) { return cp == ' ' || cp == '\t' || cp == '\n' || cp == '\r'; }

}  // namespace

CfiOutPoint ChapterWalker::Point::out() const {
  CfiOutPoint point;
  point.steps = steps;
  point.stepCount = stepCount;
  point.hasSlot = hasSlot;
  point.slot = slot;
  point.offset = offset;
  return point;
}

ChapterWalker::~ChapterWalker() { destroyXmlParser(parser_); }

void ChapterWalker::reset() {
  destroyXmlParser(parser_);
  mode_ = Mode::Scan;
  status_ = Status::Ok;
  stopped_ = false;
  xmlError_ = false;
  memset(frames_, 0, sizeof(frames_));
  depth_ = 0;
  bodyDepth_ = 0;
  bodyStep_ = 0;
  bodyOpen_ = false;
  bodyClosed_ = false;
  pathVersion_ = 0;
  srcCp_ = layoutCp_ = utf16_ = 0;
  paragraphIndex_ = 0;
  srcExcludedDepth_ = layoutSkipDepth_ = rtDepth_ = tableDepth_ = 0;
  anchorId_[0] = '\0';
  anchorVersion_ = 0;
  totals_ = Counters{};
  utf16Total_ = 0;
  targetCount_ = 0;
  for (auto& hit : hits_) hit.found = hit.clamped = false;
  lastEligible_.found = false;
  lastEligiblePathVersion_ = UINT32_MAX;
  point_ = CfiPointRef{};
  phase_ = Phase::Descend;
  elementSteps_ = matched_ = 0;
  slotK_ = contentUtf16_ = 0;
  rawSet_ = false;
  decode_.raw = decode_.resolved = Counters{};
  decode_.resolvedFound = decode_.resolvedBackward = decode_.chapterEnd = false;
  decode_.anchorId[0] = '\0';
  lastDecodeEligible_.valid = matchStart_.valid = firstInMatch_.valid = false;
  lastDecodeAnchorVersion_ = UINT32_MAX;
}

bool ChapterWalker::beginCommon(const Mode mode) {
  reset();
  mode_ = mode;
  parser_ = XML_ParserCreate(nullptr);
  if (!parser_) {
    LOG_ERR("BFP", "Walker: no memory for the XML parser");
    status_ = Status::NoMemory;
    stopped_ = true;
    return false;
  }
  // Same handler set as ChapterHtmlSlimParser::beginParse, so entities and errors behave identically.
  XML_SetDefaultHandlerExpand(parser_, onDefault);
  XML_SetUserData(parser_, this);
  XML_SetElementHandler(parser_, onStart, onEnd);
  XML_SetCharacterDataHandler(parser_, onText);
  return true;
}

bool ChapterWalker::beginScan() { return beginCommon(Mode::Scan); }

bool ChapterWalker::beginEncode(const EncodeTarget& first, const EncodeTarget* second) {
  if (!beginCommon(Mode::Encode)) return false;
  targets_[0] = first;
  targetCount_ = 1;
  if (second) {
    targets_[1] = *second;
    targetCount_ = 2;
  }
  return true;
}

bool ChapterWalker::beginDecode(const CfiPointRef& point, const bool stopAtHit) {
  if (!beginCommon(Mode::Decode)) return false;
  point_ = point;
  stopAtHit_ = stopAtHit;
  const uint8_t count = point.stepCount();
  const bool oddTerminal = count > 0 && point.step(static_cast<uint8_t>(count - 1)).index % 2 != 0;
  elementSteps_ = static_cast<uint8_t>(oddTerminal ? count - 1 : count);
  if (static_cast<uint32_t>(elementSteps_) + 1 > kMaxDepth) {
    fail(Status::TooDeep);
    return true;  // the pass itself is fine; finish() reports TooDeep
  }
  if (oddTerminal) slotK_ = (point.step(static_cast<uint8_t>(count - 1)).index - 1) / 2;
  if (elementSteps_ == 0) {
    // "epubcfi(/6/4!)" = chapter start; "/6/4!/5:0" = a text slot of <html> itself.
    phase_ = oddTerminal ? Phase::HtmlSlot : Phase::Descend;
  }
  return true;
}

void ChapterWalker::fail(const Status status) {
  if (status_ == Status::Ok) status_ = status;
  stop();
}

void ChapterWalker::stop() {
  if (stopped_) return;
  stopped_ = true;
  if (parser_) XML_StopParser(parser_, XML_FALSE);
}

// An XML error that is not our own XML_StopParser. ChapterHtmlSlimParser::parseStep keeps everything it laid
// out before the error (malformedMarkupTruncated) and the chapter ends there; so does the walker.
void ChapterWalker::markupError() {
  if (stopped_) return;
  LOG_ERR("BFP", "Walker: XHTML error at line %lu (%s), chapter truncated there",
          static_cast<unsigned long>(XML_GetCurrentLineNumber(parser_)), XML_ErrorString(XML_GetErrorCode(parser_)));
  xmlError_ = true;
  stopped_ = true;
}

size_t ChapterWalker::write(const uint8_t value) { return write(&value, 1); }

size_t ChapterWalker::write(const uint8_t* buffer, const size_t size) {
  if (!parser_ || stopped_) return 0;
  if (size == 0) return 0;
  if (XML_Parse(parser_, reinterpret_cast<const char*>(buffer), static_cast<int>(size), XML_FALSE) ==
      XML_STATUS_ERROR) {
    markupError();
    return 0;
  }
  return stopped_ ? 0 : size;
}

Status ChapterWalker::finish() {
  if (!parser_) return status_ == Status::Ok ? Status::NoMemory : status_;
  if (!stopped_ && status_ == Status::Ok && XML_Parse(parser_, "", 0, XML_TRUE) == XML_STATUS_ERROR) markupError();
  destroyXmlParser(parser_);
  if (status_ != Status::Ok) return status_;
  if (bodyDepth_ == 0) {
    LOG_ERR("BFP", "Walker: chapter has no <body>");
    // Without a markup error a decode simply did not find its element; with one, the body may be after it.
    status_ = mode_ == Mode::Decode && !xmlError_ ? Status::NotFound : Status::ParseError;
    return status_;
  }
  if (bodyOpen_) finishBody();  // stopped inside the body: totals are partial (totalsKnown() false)
  if (mode_ == Mode::Encode) return settleEncode();
  if (mode_ == Mode::Decode) return settleDecode();
  return status_;
}

Status ChapterWalker::settleEncode() {
  for (uint8_t i = 0; i < targetCount_; ++i) {
    EncodeHit& hit = hits_[i];
    if (hit.found) continue;
    const EncodeTarget& target = targets_[i];
    if (target.clampPastEnd && lastEligible_.found && !target.endBias && !target.chapterStart) {
      hit = lastEligible_;
      hit.clamped = true;
    } else if (target.chapterStart || (target.clampPastEnd && !target.endBias)) {
      // No eligible text at all (image-only chapter): point at the body element itself.
      hit.point.stepCount = 1;
      hit.point.steps[0] = bodyStep_;
      hit.point.hasSlot = false;
      hit.sourceOffset = 0;
      hit.utf16Before = 0;
      hit.found = true;
      hit.clamped = !target.chapterStart;
    } else {
      // Past the end of the text, or past a markup error that hides the rest of the chapter.
      status_ = xmlError_ ? Status::ParseError : Status::OutOfRange;
      return status_;
    }
  }
  return status_;
}

Status ChapterWalker::settleDecode() {
  switch (phase_) {
    case Phase::Descend:
      // The element path is not in the chapter, or (truncated) not before the markup error.
      status_ = xmlError_ ? Status::ParseError : Status::NotFound;
      return status_;
    case Phase::Slot:
    case Phase::Content:
      // Truncated exactly at the point (its offset is the length of the text read up to the error): the end
      // of the chapter as CrossInk lays it out. Anything else lies after the error, or out of range.
      if (!xmlError_ || !pointAtTruncation()) {
        status_ = xmlError_ ? Status::ParseError : Status::OutOfRange;
        return status_;
      }
      setRaw(now());
      resolveBackward();
      break;
    case Phase::HtmlSlot:
      // Truncated: the html-level slot after the last element the error left is the end of the chapter as
      // CrossInk lays it out ("/N!/5:0" with an unclosed body).
      if (!xmlError_ || frames_[0].childElems != slotK_) {
        status_ = xmlError_ ? Status::ParseError : Status::OutOfRange;
        return status_;
      }
      decode_.chapterEnd = true;
      setRaw(totals_);
      resolveBackward();
      break;
    case Phase::ChapterEnd:
    case Phase::Snap:
      resolveBackward();
      break;
    case Phase::Tail:
      break;
  }
  if (!decode_.resolvedFound) {
    // No eligible text anywhere: keep the raw point.
    decode_.resolved = decode_.raw;
    memcpy(decode_.anchorId, anchorId_, kAnchorLen);
  }
  return status_;
}

bool ChapterWalker::pointAtTruncation() const {
  const uint32_t matchDepth = static_cast<uint32_t>(elementSteps_) + 1;
  const uint32_t target = point_.hasOffset ? point_.offset : 0;
  if (phase_ == Phase::Content) return depth_ >= matchDepth && contentUtf16_ == target;
  // Phase::Slot: the terminal element is the innermost open one and its current slot is the target slot.
  const Frame& frame = frames_[matchDepth - 1];
  return depth_ == matchDepth && frame.childElems == slotK_ && frame.slotUtf16 == target;
}

// No eligible codepoint follows the point: fall back to the last one before it.
void ChapterWalker::resolveBackward() {
  if (decode_.resolvedFound) return;
  resolveFromSnapshot(lastDecodeEligible_);
  decode_.resolvedBackward = decode_.resolvedFound;
}

void ChapterWalker::finishBody() {
  totals_ = now();
  utf16Total_ = utf16_;
  bodyOpen_ = false;
}

// ---------------------------------------------------------------------------------------------------------
// expat callbacks

void XMLCALL ChapterWalker::onStart(void* userData, const XML_Char* name, const XML_Char** atts) {
  auto* self = static_cast<ChapterWalker*>(userData);
  if (self->stopped_) return;
  self->handleStart(name, atts);
}

void XMLCALL ChapterWalker::onEnd(void* userData, const XML_Char* name) {
  auto* self = static_cast<ChapterWalker*>(userData);
  if (self->stopped_) return;
  self->handleEnd(name);
}

void XMLCALL ChapterWalker::onText(void* userData, const XML_Char* s, const int len) {
  auto* self = static_cast<ChapterWalker*>(userData);
  if (self->stopped_) return;
  self->handleText(s, len);
}

// ChapterHtmlSlimParser::defaultHandlerExpand: "&name;" -> lookupHtmlEntity value, unknown kept literally,
// everything else (comments, PIs, CDATA markers, DOCTYPE) ignored.
void XMLCALL ChapterWalker::onDefault(void* userData, const XML_Char* s, const int len) {
  auto* self = static_cast<ChapterWalker*>(userData);
  if (self->stopped_) return;
  if (len >= 3 && s[0] == '&' && s[len - 1] == ';') {
    const char* value = lookupHtmlEntity(s, static_cast<size_t>(len));
    if (value) {
      self->handleText(value, static_cast<int>(strlen(value)));
    } else {
      self->handleText(s, len);
    }
  }
}

// ---------------------------------------------------------------------------------------------------------
// Structure

void ChapterWalker::handleStart(const XML_Char* name, const XML_Char** atts) {
  if (mode_ == Mode::Decode) decodeBeforeChild();
  if (stopped_) return;

  // Source offset rules, in ChapterHtmlSlimParser::startElement order.
  if (strcmp(name, "body") == 0) srcCp_ = 0;
  const uint32_t parentDepth = depth_;
  const uint32_t depth = ++depth_;
  if (srcExcludedDepth_ == 0 && isSourceExcluded(name)) srcExcludedDepth_ = depth;
  ++pathVersion_;

  uint32_t ownStep = 0;
  if (frameAvailable(parentDepth)) {
    Frame& parent = frames_[parentDepth - 1];
    ++parent.childElems;
    parent.slotUtf16 = 0;
    ownStep = 2 * parent.childElems;
  }
  if (frameAvailable(depth)) frames_[depth - 1] = Frame{0, 0, ownStep, 0};

  if (depth == 2 && bodyDepth_ == 0 && strcmp(localName(name), "body") == 0) {
    bodyDepth_ = depth;
    bodyStep_ = ownStep;
    bodyOpen_ = true;
  }

  // Layout visibility (approximation of the skip rules of ChapterHtmlSlimParser::startElement).
  if (layoutSkipDepth_ == 0) {
    if (strcmp(name, "p") == 0) ++paragraphIndex_;
    if (attribute(atts, "hidden") || inlineDisplayNone(attribute(atts, "style"))) {
      layoutSkipDepth_ = depth;
    } else {
      const char* id = attribute(atts, "id");
      if (id) {
        const size_t len = strlen(id);
        if (len > 0 && len < kAnchorLen) {
          memcpy(anchorId_, id, len + 1);
          ++anchorVersion_;
        }
      }
      if (containsToken(attribute(atts, "role"), "doc-pagebreak") ||
          containsToken(attribute(atts, "epub:type"), "pagebreak")) {
        layoutSkipDepth_ = depth;
      } else if (strcmp(name, "table") == 0) {
        if (frameAvailable(depth)) {
          ++tableDepth_;
          frames_[depth - 1].flags |= kFrameCountedTable;
        }
      } else if (strcmp(name, "rt") == 0) {
        if (rtDepth_ == 0) rtDepth_ = depth;
      } else if (isLayoutSkipTag(name)) {
        layoutSkipDepth_ = depth;
      }
    }
  }

  if (mode_ == Mode::Decode) decodeAfterStart(name, atts);
}

void ChapterWalker::handleEnd(const XML_Char* /*name*/) {
  if (mode_ == Mode::Decode) decodeBeforeEnd();
  if (stopped_) return;
  const uint32_t depth = depth_;
  if (frameAvailable(depth) && (frames_[depth - 1].flags & kFrameCountedTable) && tableDepth_ > 0) --tableDepth_;
  if (layoutSkipDepth_ == depth) layoutSkipDepth_ = 0;
  if (rtDepth_ == depth) rtDepth_ = 0;
  if (srcExcludedDepth_ == depth) srcExcludedDepth_ = 0;
  const bool bodyEnds = bodyOpen_ && depth == bodyDepth_;
  if (depth_ > 0) --depth_;
  ++pathVersion_;
  if (bodyEnds) {
    finishBody();
    bodyClosed_ = true;
    // Nothing after </body> matters, except an html-level slot ("/5:0") that still needs <html>'s end.
    if (!(mode_ == Mode::Decode && phase_ == Phase::HtmlSlot)) stop();
  }
}

void ChapterWalker::handleText(const char* s, const int len) {
  const bool inBody = bodyOpen_;
  const bool sourceCounted = srcExcludedDepth_ == 0;
  const bool layoutCounted = layoutSkipDepth_ == 0 && rtDepth_ == 0 && tableDepth_ <= 1;
  const bool hasFrame = frameAvailable(depth_);
  const auto* ptr = reinterpret_cast<const unsigned char*>(s);
  const auto* const end = ptr + len;
  while (ptr < end && !stopped_) {
    const uint32_t cp = utf8NextCodepoint(&ptr);
    const uint8_t units = cp >= 0x10000 ? 2 : 1;
    const bool whitespace = isAsciiSpace(cp);
    if (mode_ == Mode::Encode) {
      encodeCodepoint(cp, units, inBody, sourceCounted, whitespace);
    } else if (mode_ == Mode::Decode) {
      decodeCodepoint(cp, units, inBody, sourceCounted, layoutCounted, whitespace);
    }
    if (stopped_) return;
    if (observer_) observer_(observerContext_, CodepointInfo{cp, now(), inBody, sourceCounted, layoutCounted});
    if (inBody) utf16_ += units;
    if (hasFrame) frames_[depth_ - 1].slotUtf16 += units;
    if (sourceCounted) ++srcCp_;
    if (layoutCounted) ++layoutCp_;
  }
}

bool ChapterWalker::snapshotPath(Point& point) const {
  // Only inside the body and within the tracked frames: at most kMaxDepth - 1 steps (body .. depth_).
  if (bodyDepth_ == 0 || depth_ < bodyDepth_ || depth_ > kMaxDepth) return false;
  const uint32_t count = depth_ - bodyDepth_ + 1;
  point.stepCount = static_cast<uint8_t>(count);
  for (uint32_t i = 0; i < count; ++i) point.steps[i] = frames_[bodyDepth_ - 1 + i].ownStep;
  point.hasSlot = true;
  point.slot = 2 * frames_[depth_ - 1].childElems + 1;
  point.offset = frames_[depth_ - 1].slotUtf16;
  return true;
}

void ChapterWalker::takeSnapshot(Snapshot& snapshot) const {
  snapshot.valid = true;
  snapshot.counters = now();
  memcpy(snapshot.anchorId, anchorId_, kAnchorLen);
}

// ---------------------------------------------------------------------------------------------------------
// Encode

void ChapterWalker::encodeCodepoint(const uint32_t /*cp*/, const uint8_t units, const bool inBody,
                                    const bool sourceCounted, const bool whitespace) {
  if (!inBody || !sourceCounted) return;
  const bool tooDeep = depth_ > kMaxDepth;
  const bool layoutCounted = layoutSkipDepth_ == 0 && rtDepth_ == 0 && tableDepth_ <= 1;
  for (uint8_t i = 0; i < targetCount_; ++i) {
    EncodeHit& hit = hits_[i];
    if (hit.found) continue;
    const EncodeTarget& target = targets_[i];
    bool isHit;
    const bool endBias = target.endBias && !target.chapterStart && target.sourceOffset > 0;
    if (target.chapterStart) {
      isHit = !whitespace && layoutCounted;
    } else if (endBias) {
      isHit = srcCp_ + 1 >= target.sourceOffset;
    } else {
      isHit = !(target.snapWhitespace && whitespace) && srcCp_ >= target.sourceOffset;
    }
    if (!isHit) continue;
    if (tooDeep || !snapshotPath(hit.point)) {
      fail(Status::TooDeep);
      return;
    }
    hit.sourceOffset = srcCp_;
    hit.utf16Before = utf16_;
    if (endBias) {
      hit.point.offset += units;
      hit.sourceOffset = srcCp_ + 1;
      hit.utf16Before = utf16_ + units;
    }
    hit.found = true;
  }
  // Remember the last non-whitespace codepoint for "past the end" clamping.
  if (whitespace || tooDeep) return;
  if (lastEligiblePathVersion_ != pathVersion_) {
    snapshotPath(lastEligible_.point);
    lastEligiblePathVersion_ = pathVersion_;
  } else {
    lastEligible_.point.offset = frames_[depth_ - 1].slotUtf16;
  }
  lastEligible_.found = true;
  lastEligible_.sourceOffset = srcCp_;
  lastEligible_.utf16Before = utf16_;
}

// ---------------------------------------------------------------------------------------------------------
// Decode

void ChapterWalker::setRaw(const Counters& raw) {
  decode_.raw = raw;
  rawSet_ = true;
}

void ChapterWalker::resolveAt(const Counters& counters, const char* anchor) {
  decode_.resolved = counters;
  decode_.resolvedFound = true;
  memcpy(decode_.anchorId, anchor, kAnchorLen);
  if (stopAtHit_) {
    phase_ = Phase::Tail;
    stop();
  } else {
    phase_ = Phase::Tail;
  }
}

void ChapterWalker::resolveFromSnapshot(const Snapshot& snapshot) {
  if (!snapshot.valid) return;
  decode_.resolved = snapshot.counters;
  decode_.resolvedFound = true;
  memcpy(decode_.anchorId, snapshot.anchorId, kAnchorLen);
}

void ChapterWalker::decodeCodepoint(const uint32_t /*cp*/, const uint8_t units, const bool inBody,
                                    const bool sourceCounted, const bool layoutCounted, const bool whitespace) {
  const bool eligible = inBody && sourceCounted && layoutCounted && !whitespace;
  const uint32_t matchDepth = static_cast<uint32_t>(elementSteps_) + 1;

  if (phase_ == Phase::Slot || phase_ == Phase::Content) {
    if (eligible && !firstInMatch_.valid && depth_ >= matchDepth) takeSnapshot(firstInMatch_);
    const uint32_t target = point_.hasOffset ? point_.offset : 0;
    bool inTarget = false;
    uint32_t before = 0;
    if (phase_ == Phase::Slot) {
      if (depth_ == matchDepth && frames_[matchDepth - 1].childElems == slotK_) {
        inTarget = true;
        before = frames_[matchDepth - 1].slotUtf16;
      }
    } else if (depth_ >= matchDepth) {
      inTarget = true;
      before = contentUtf16_;
      contentUtf16_ += units;
    }
    if (inTarget) {
      if (before == target) {
        setRaw(now());
        phase_ = Phase::Snap;
      } else if (before < target && target < before + units) {
        fail(Status::SurrogateSplit);
        return;
      }
    }
  }

  if (eligible && lastDecodeAnchorVersion_ != anchorVersion_) {
    takeSnapshot(lastDecodeEligible_);
    lastDecodeAnchorVersion_ = anchorVersion_;
  } else if (eligible) {
    lastDecodeEligible_.valid = true;
    lastDecodeEligible_.counters = now();
  }

  if (phase_ == Phase::Snap && eligible) resolveAt(now(), anchorId_);
}

void ChapterWalker::decodeBeforeChild() {
  const uint32_t matchDepth = static_cast<uint32_t>(elementSteps_) + 1;
  if (phase_ == Phase::Slot && depth_ == matchDepth && frames_[matchDepth - 1].childElems == slotK_) {
    // The target slot ends where this child starts. Offset == slot length (also: empty slot, offset 0)
    // resolves here, i.e. at the start of the next element.
    const uint32_t target = point_.hasOffset ? point_.offset : 0;
    if (frames_[matchDepth - 1].slotUtf16 == target) {
      setRaw(now());
      phase_ = Phase::Snap;
    } else {
      fail(Status::OutOfRange);
    }
    return;
  }
  if (phase_ == Phase::HtmlSlot && depth_ == 1 && frames_[0].childElems == slotK_) {
    if (bodyDepth_ == 0) {
      setRaw(now());  // a slot before <body>: chapter start
      phase_ = Phase::Snap;
    } else {
      phase_ = Phase::ChapterEnd;
      decode_.chapterEnd = true;
      setRaw(totals_);
      stop();
    }
  }
}

void ChapterWalker::decodeAfterStart(const XML_Char* /*name*/, const XML_Char** atts) {
  if (phase_ != Phase::Descend) return;
  const uint32_t depth = depth_;
  if (depth != matched_ + 2u || !frameAvailable(depth - 1)) return;
  if (elementSteps_ == 0) {
    // "epubcfi(/6/4!)": chapter start.
    if (bodyOpen_ && depth == bodyDepth_) {
      setRaw(now());
      phase_ = Phase::Snap;
    }
    return;
  }
  const CfiStep& step = point_.step(matched_);
  const uint32_t ownStep = 2 * frames_[depth - 2].childElems;
  if (ownStep != step.index) return;
  if (matched_ == 0 && !(bodyOpen_ && depth == bodyDepth_)) {
    LOG_ERR("BFP", "Walker: first CFI step /%lu is not <body>", static_cast<unsigned long>(step.index));
    fail(Status::NotFound);
    return;
  }
  if (step.assertLen > 0) {
    const char* id = attribute(atts, "id");
    const char* xmlId = attribute(atts, "xml:id");
    const bool ok =
        (id && cfiAssertionMatches(*point_.cfi, step, id)) || (xmlId && cfiAssertionMatches(*point_.cfi, step, xmlId));
    if (!ok) {
      fail(Status::AssertionMismatch);
      return;
    }
  }
  ++matched_;
  if (matched_ < elementSteps_) return;

  takeSnapshot(matchStart_);
  if (elementSteps_ < point_.stepCount()) {
    phase_ = Phase::Slot;
  } else if (point_.hasOffset) {
    phase_ = Phase::Content;
    contentUtf16_ = 0;
  } else {
    setRaw(now());
    phase_ = Phase::Snap;
  }
}

void ChapterWalker::decodeBeforeEnd() {
  const uint32_t depth = depth_;
  const uint32_t matchDepth = static_cast<uint32_t>(elementSteps_) + 1;
  const uint32_t target = point_.hasOffset ? point_.offset : 0;
  switch (phase_) {
    case Phase::Descend:
      if (depth == matched_ + 1u) {
        LOG_ERR("BFP", "Walker: CFI step %u not found", static_cast<unsigned>(matched_));
        fail(Status::NotFound);
      }
      return;
    case Phase::Slot: {
      if (depth != matchDepth) return;
      const Frame& frame = frames_[matchDepth - 1];
      if (frame.childElems != slotK_ || frame.slotUtf16 != target) {
        fail(Status::OutOfRange);
        return;
      }
      if (frame.slotUtf16 == 0) {
        // Empty last slot: the element itself (crosspoint-sync epubXPath parity).
        setRaw(matchStart_.counters);
        if (firstInMatch_.valid) {
          resolveFromSnapshot(firstInMatch_);
          phase_ = Phase::Tail;
          if (stopAtHit_) stop();
          return;
        }
      } else {
        setRaw(now());
      }
      phase_ = Phase::Snap;
      return;
    }
    case Phase::Content:
      if (depth != matchDepth) return;
      if (contentUtf16_ != target) {
        fail(Status::OutOfRange);
        return;
      }
      setRaw(now());
      phase_ = Phase::Snap;
      return;
    case Phase::HtmlSlot:
      if (depth != 1) return;
      if (frames_[0].childElems != slotK_) {
        fail(Status::OutOfRange);
        return;
      }
      if (bodyDepth_ == 0) {
        fail(Status::NotFound);
        return;
      }
      phase_ = Phase::ChapterEnd;
      decode_.chapterEnd = true;
      setRaw(totals_);
      stop();
      return;
    case Phase::Snap:
    case Phase::ChapterEnd:
    case Phase::Tail:
      return;
  }
}

}  // namespace bookfusion
