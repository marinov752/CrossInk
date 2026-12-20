#pragma once

#include <Print.h>
#include <expat.h>

#include <cstddef>
#include <cstdint>

#include "BookFusionCfi.h"
#include "BookFusionStatus.h"

namespace bookfusion {

// One streaming expat pass over one chapter's XHTML that converts between CrossInk text coordinates and CFI
// points. Fixed-size state (no per-element heap), chunked input of any size, early stop.
//
// Coordinates it keeps, per codepoint of character data:
// - srcCp: CrossInk's source offset, bit-for-bit the rule of ChapterHtmlSlimParser's sourceTextOffset
//   (ChapterHtmlSlimParser.cpp startElement/characterData): reset to 0 at every start tag literally named
//   "body"; codepoints inside an element literally named head/style/script/title/rp are not counted; element
//   names are compared literally (no namespace stripping); undeclared entities go through the same
//   XML_SetDefaultHandlerExpand + lookupHtmlEntity path (unknown "&x;" counted literally).
//   Not mirrored (cannot be known from the bytes): "[Image: alt]" text the layout parser injects when an
//   image fails to decode, and table-cell image alt text in rich/compact table mode.
// - layoutCp: an APPROXIMATION of the layout visibleTextOffset (not reset at body; skips head/style/script/
//   title/rp, hidden attributes, inline style display:none, publisher page-break markers, rt, nested tables).
//   Stylesheet display:none is not resolved. Use it only to pick a candidate page.
// - utf16: UTF-16 code units of ALL character data inside the CFI body (style/script included): BookFusion's
//   in-chapter coordinate (page_position_in_book fraction, highlight offsets).
// - paragraphIndex: <p> start tags outside skipped subtrees (ChapterHtmlSlimParser xpathParagraphIndex).
//
// CFI structure: element steps count every element (2k); text slots are odd (2k+1); comments and PIs do not
// split a slot; CDATA is text. The CFI body is the first child element of the root whose local name is
// "body" (crosspoint-sync's child(html, 'body')).
//
// Malformed markup: ChapterHtmlSlimParser lays out a chapter up to its first XML error and appends a warning
// page (malformedMarkupTruncated). The walker does the same: an XML error before </body> ends the chapter at
// the error (truncated() is true, totals are the counts at the error, totalsKnown() is false). Whatever
// resolved before the error is Ok; a decode point or a range end that lies after it is ParseError, and a
// point encode past it clamps to the last text before it.
//
// Algorithms ported in spirit from crosspoint-sync (bookfusion-epub.ts locateXPath/epubXPath/textPoint,
// MIT License, Copyright (c) 2026 Justin Mitchell), re-expressed as a single streaming pass.
//
// About 2.4 KB: keep it in heap or static storage, never on a task stack.
class ChapterWalker final : public Print {
 public:
  static constexpr uint8_t kMaxDepth = 48;  // element nesting tracked, root = depth 1
  static constexpr size_t kAnchorLen = 64;

  struct Counters {
    uint32_t srcCp = 0;
    uint32_t layoutCp = 0;
    uint32_t utf16 = 0;  // UTF-16 units before this point inside the CFI body
    uint16_t paragraphIndex = 0;
  };

  // A point in CFI terms: steps from the body down to the element whose text slot holds the point.
  struct Point {
    uint32_t steps[kMaxDepth] = {};
    uint8_t stepCount = 0;
    bool hasSlot = false;
    uint32_t slot = 0;
    uint32_t offset = 0;
    CfiOutPoint out() const;
  };

  struct EncodeTarget {
    bool chapterStart = false;   // the first eligible codepoint of the body; sourceOffset ignored
    uint32_t sourceOffset = 0;   // srcCp of the codepoint to point at
    bool endBias = false;        // point just AFTER codepoint sourceOffset-1, in its text node (range end)
    bool snapWhitespace = true;  // skip ASCII space/tab/CR/LF forward to the next eligible codepoint
    bool clampPastEnd = true;    // past the last eligible codepoint: use it (else OutOfRange)
  };

  struct EncodeHit {
    bool found = false;
    bool clamped = false;  // target was past the end; the last eligible codepoint is used
    Point point;
    uint32_t sourceOffset = 0;  // srcCp the point refers to (the codepoint at it, or endBias: the end)
    uint32_t utf16Before = 0;   // utf16 in the body before the point
  };

  struct DecodeResult {
    Counters raw;       // the exact CFI point: counts of everything before it
    Counters resolved;  // snapped forward to the next codepoint that is not ASCII whitespace, is source-counted
                        // and (approximately) layout-visible; when there is none after the point (chapter
                        // end, trailing hidden text, truncated chapter): the last such codepoint BEFORE it
    bool resolvedFound = false;      // false: the chapter has no eligible text (resolved == raw)
    bool resolvedBackward = false;   // resolved is the last eligible codepoint before the point
    bool chapterEnd = false;         // "/N!/5:0"-style point after <body>
    char anchorId[kAnchorLen] = {};  // last id attribute before the resolved point
  };

  // Per-codepoint observer for tests and tools (Scan mode or any other). Called after hit tests, before
  // the codepoint is counted, i.e. `before` holds the counts preceding it.
  struct CodepointInfo {
    uint32_t cp;
    Counters before;
    bool inBody;
    bool sourceCounted;
    bool layoutCounted;
  };
  using CodepointObserver = void (*)(void* context, const CodepointInfo& info);

  ChapterWalker() = default;
  ~ChapterWalker() override;
  ChapterWalker(const ChapterWalker&) = delete;
  ChapterWalker& operator=(const ChapterWalker&) = delete;

  // Start a pass. All return false (NoMemory) when the XML parser cannot be created.
  bool beginScan();
  // `second` is an optional second target in the same pass (range end).
  bool beginEncode(const EncodeTarget& first, const EncodeTarget* second = nullptr);
  // `stopAtHit`: stop as soon as the point resolves (no utf16Total). `point` must outlive the pass.
  bool beginDecode(const CfiPointRef& point, bool stopAtHit);
  void setObserver(CodepointObserver observer, void* context) {
    observer_ = observer;
    observerContext_ = context;
  }

  // Feed bytes. Returns `size`, or 0 once the walker is done (early stop) or has failed: a source that
  // honours short writes (readItemContentsToStream(..., allowEarlyStop=true)) then stops reading.
  using Print::write;
  size_t write(uint8_t value) override;
  size_t write(const uint8_t* buffer, size_t size) override;
  size_t feed(const char* data, size_t size) { return write(reinterpret_cast<const uint8_t*>(data), size); }

  // Ends the pass (final parse unless stopped early) and settles the results.
  Status finish();

  bool done() const { return stopped_; }
  // Ends the pass early from an observer callback (Scan mode): the next write() returns 0, so the source
  // stops inflating; finish() then reports partial totals (totalsKnown() false).
  void requestStop() { stop(); }
  Status status() const { return status_; }

  // Results (valid after finish() returned Ok).
  const EncodeHit& encodeHit(uint8_t which = 0) const { return hits_[which]; }
  const DecodeResult& decodeResult() const { return decode_; }
  bool hasBody() const { return bodyDepth_ != 0; }
  uint32_t bodyStep() const { return bodyStep_; }
  bool totalsKnown() const { return bodyClosed_; }              // false when stopped before </body>
  bool truncated() const { return xmlError_ && !bodyClosed_; }  // an XML error ended the chapter before </body>
  uint32_t utf16Total() const { return utf16Total_; }
  const Counters& totals() const { return totals_; }  // counts at </body> (srcCp, layoutCp, utf16, paragraphs)

 private:
  enum class Mode : uint8_t { Scan, Encode, Decode };
  enum class Phase : uint8_t { Descend, Slot, Content, Snap, HtmlSlot, ChapterEnd, Tail };

  struct Frame {
    uint32_t childElems;  // element children seen so far
    uint32_t slotUtf16;   // UTF-16 units in the current text slot (2 * childElems + 1)
    uint32_t ownStep;     // this element's step under its parent
    uint8_t flags;
  };

  struct Snapshot {
    bool valid = false;
    Counters counters;
    char anchorId[kAnchorLen] = {};
  };

  bool beginCommon(Mode mode);
  void reset();
  void fail(Status status);
  void stop();
  void markupError();
  Status settleEncode();
  Status settleDecode();
  bool pointAtTruncation() const;
  void resolveBackward();

  static void XMLCALL onStart(void* userData, const XML_Char* name, const XML_Char** atts);
  static void XMLCALL onEnd(void* userData, const XML_Char* name);
  static void XMLCALL onText(void* userData, const XML_Char* s, int len);
  static void XMLCALL onDefault(void* userData, const XML_Char* s, int len);

  void handleStart(const XML_Char* name, const XML_Char** atts);
  void handleEnd(const XML_Char* name);
  void handleText(const char* s, int len);

  Counters now() const { return {srcCp_, layoutCp_, utf16_, paragraphIndex_}; }
  static bool frameAvailable(const uint32_t depth) { return depth >= 1 && depth <= kMaxDepth; }
  // The current element path below the body; false (point untouched) when it is not representable.
  bool snapshotPath(Point& point) const;
  void takeSnapshot(Snapshot& snapshot) const;
  void encodeCodepoint(uint32_t cp, uint8_t units, bool inBody, bool sourceCounted, bool whitespace);
  void decodeCodepoint(uint32_t cp, uint8_t units, bool inBody, bool sourceCounted, bool layoutCounted,
                       bool whitespace);
  void decodeBeforeChild();
  void decodeAfterStart(const XML_Char* name, const XML_Char** atts);
  void decodeBeforeEnd();
  void setRaw(const Counters& raw);
  void resolveAt(const Counters& counters, const char* anchor);
  void resolveFromSnapshot(const Snapshot& snapshot);
  void finishBody();

  XML_Parser parser_ = nullptr;
  Mode mode_ = Mode::Scan;
  Status status_ = Status::Ok;
  bool stopped_ = false;
  bool xmlError_ = false;  // an XML error (not our own stop) ended the pass
  CodepointObserver observer_ = nullptr;
  void* observerContext_ = nullptr;

  // Structure. Depths are 32-bit: a 16-bit depth wraps at 65536 nested elements (crafted input) and would
  // alias the frames of the root and the body.
  Frame frames_[kMaxDepth] = {};
  uint32_t depth_ = 0;  // open elements (root = 1); may exceed kMaxDepth (no frames there)
  uint32_t bodyDepth_ = 0;
  uint32_t bodyStep_ = 0;
  bool bodyOpen_ = false;
  bool bodyClosed_ = false;
  uint32_t pathVersion_ = 0;

  // Counters (see class comment).
  uint32_t srcCp_ = 0;
  uint32_t layoutCp_ = 0;
  uint32_t utf16_ = 0;
  uint16_t paragraphIndex_ = 0;    // uint16_t like ChapterHtmlSlimParser xpathParagraphIndex
  uint32_t srcExcludedDepth_ = 0;  // ChapterHtmlSlimParser sourceExcludedUntilDepth (+1; 0 = none)
  uint32_t layoutSkipDepth_ = 0;   // depth of the element that started a layout skip (0 = none)
  uint32_t rtDepth_ = 0;           // depth of the <rt> collecting ruby text (0 = none)
  uint32_t tableDepth_ = 0;        // counted <table> nesting
  char anchorId_[kAnchorLen] = {};
  uint32_t anchorVersion_ = 0;
  Counters totals_;
  uint32_t utf16Total_ = 0;

  // Encode.
  EncodeTarget targets_[2];
  EncodeHit hits_[2];
  uint8_t targetCount_ = 0;
  EncodeHit lastEligible_;  // last eligible codepoint (clamp past end)
  uint32_t lastEligiblePathVersion_ = UINT32_MAX;

  // Decode.
  CfiPointRef point_;
  bool stopAtHit_ = true;
  Phase phase_ = Phase::Descend;
  uint8_t elementSteps_ = 0;  // element steps to match (the point's steps minus a final odd step)
  uint8_t matched_ = 0;       // element steps matched so far; the deepest match is at depth matched_ + 1
  uint32_t slotK_ = 0;        // terminal odd step 2k+1
  uint32_t contentUtf16_ = 0;
  bool rawSet_ = false;
  DecodeResult decode_;
  Snapshot lastDecodeEligible_;
  uint32_t lastDecodeAnchorVersion_ = UINT32_MAX;
  Snapshot matchStart_;    // counts at the start of the terminal element
  Snapshot firstInMatch_;  // first eligible codepoint inside the terminal element
};

}  // namespace bookfusion
