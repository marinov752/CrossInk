#pragma once

// Crafted fixtures for the highlight tests (no user data): an in-memory ChapterSource and helpers.

#include <BookFusionSource.h>

#include <string>
#include <vector>

#include "BfhlList.h"
#include "BfhlReconcile.h"
#include "BfhlText.h"

namespace bfhltest {

// One XHTML document per CrossInk spine index. `headExtra` goes into <head>.
inline std::string xhtml(const std::string& body, const std::string& headExtra = "<style>p{color:red}</style>") {
  return "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<html "
         "xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>T</title>" +
         headExtra + "</head><body>" + body + "</body></html>";
}

class StringSource final : public bookfusion::ChapterSource {
 public:
  explicit StringSource(std::vector<std::string> chapters) : chapters_(std::move(chapters)) {}
  int spineItemCount() const override { return static_cast<int>(chapters_.size()); }
  bool streamPackage(Print&) override { return false; }
  bool streamSpineItem(int spineIndex, Print& sink) override {
    if (spineIndex < 0 || spineIndex >= spineItemCount()) return false;
    ++streams;
    const std::string& data = chapters_[static_cast<size_t>(spineIndex)];
    for (size_t pos = 0; pos < data.size(); pos += 7) {  // odd chunks: split codepoints and tags
      const size_t n = data.size() - pos < 7 ? data.size() - pos : 7;
      if (sink.write(reinterpret_cast<const uint8_t*>(data.data() + pos), n) != n) return true;
    }
    return true;
  }
  bool isSplitBook() const override { return false; }
  int streams = 0;

 private:
  std::vector<std::string> chapters_;
};

// chapter_index == CrossInk spine index (no dropped itemrefs), except where `missing` says so.
class IdentityChapters final : public bookfusion::hl::ChapterMap {
 public:
  explicit IdentityChapters(int count) : count_(count) {}
  int spineForChapter(uint16_t chapter) const override { return chapter < count_ ? chapter : -1; }
  int chapterForSpine(int spine) const override { return spine < count_ ? spine : -1; }

 private:
  int count_;
};

}  // namespace bfhltest
