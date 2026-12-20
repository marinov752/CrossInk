#pragma once

#include <cstdint>

namespace bookfusion {

// Result of every BookFusion position operation. Never log-and-continue on anything but Ok: callers must not
// post or apply a position unless the status is Ok.
enum class Status : uint8_t {
  Ok,
  ReadFailed,         // the chapter/package bytes could not be read
  ParseError,         // expat error (incl. <!DOCTYPE html> + &nbsp;), malformed OPF, or no <body>/<spine>
  TooDeep,            // the target lies deeper than ChapterWalker::kMaxDepth elements
  NotFound,           // an element step does not exist, the first step is not <body>, or no such spine item
  OutOfRange,         // a text offset/slot beyond the text, or a source offset past the end (when not clamped)
  SurrogateSplit,     // a UTF-16 offset inside a surrogate pair
  AssertionMismatch,  // an [id] / [idref] assertion does not match this book
  BadCfi,             // CFI syntax (see CfiError for the exact reason)
  EditionMismatch,    // package/itemref step not in this book, itemref dropped by CrossInk, or stale map
  Unsupported,        // web-optimizer split book: positions are not converted (never post a guess)
  NoMemory,           // allocation failed
};

const char* statusName(Status status);

}  // namespace bookfusion
