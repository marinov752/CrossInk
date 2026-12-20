#pragma once

// Notes of BookFusion-synced clippings in the reader's clipping list (DESIGN-highlights 7.2). A note lives in
// the book's highlight map (b<bookId>.map), not in the clipping record: the detail view shows it and the
// clipping menu's "Note" item edits it; the next sync sends it (PATCH, or with the create). Main task only.

#include "BookFusionConfig.h"

#if CROSSINK_BOOKFUSION

#include <cstddef>
#include <cstdint>
#include <string>

class ClippingStore;

namespace bookfusion {

// FileBrowserActionResult::action of the clipping menu's "Note" item (outside FileBrowserAction's values, so
// the upstream enum and its switches stay untouched).
inline constexpr int kClippingNoteAction = 0x4246;
inline constexpr size_t kMaxClippingNoteBytes = 4096;  // hl::kMaxTextBytes
// R5: the longest note the device edits. The keyboard shows its text without scrolling (about ten lines in
// portrait); a longer note is shown in the clipping's detail view and edited on BookFusion.
inline constexpr size_t kMaxEditableNoteBytes = 280;

struct ClippingNote {
  uint64_t bookId = 0;
  uint64_t fp = 0;        // the clipping's local fingerprint (the key of its map entry)
  bool shown = false;     // the book syncs highlights: the detail view shows the note
  bool editable = false;  // the clipping menu offers "Note"
  bool create = false;    // no map entry yet: saving adds one (a clipping made on this device)
  // BookFusion does not have this clipping (not placed in this file, or refused): the note stays here (R3).
  bool deviceOnly = false;
  std::string note;
};

// The note of clipping `index` of the open book. False (nothing to show) when the book does not sync
// highlights. A note BookFusion cut short, a multi-line note (the keyboard has no line breaks), a note longer
// than kMaxEditableNoteBytes, a book of another copy (R6) and imports of another account are shown but not
// editable.
bool readClippingNote(const ClippingStore& store, size_t index, ClippingNote& out);
// Saves `note` as the local note of `target` (from readClippingNote, editable). False when not saved.
bool saveClippingNote(const ClippingNote& target, const std::string& note);

}  // namespace bookfusion

#endif  // CROSSINK_BOOKFUSION
