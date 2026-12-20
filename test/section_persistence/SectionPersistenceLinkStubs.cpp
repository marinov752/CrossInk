#include <Epub.h>
#include <GfxRenderer.h>
#include <PrintSerialization.h>
#include <Serialization.h>

#include "Epub/Page.h"
#include "Epub/hyphenation/Hyphenator.h"
#include "Epub/parsers/ChapterHtmlSlimParser.h"
#include "sync/ProgressBookIterator.h"
#include "SectionTestItem.h"

Epub::Epub(std::string path, const std::string& cacheDir) : filepath(std::move(path)), cachePath(cacheDir) {}

const std::string& Epub::getCachePath() const { return cachePath; }
const std::string& Epub::getPath() const { return filepath; }
void ProgressBookIterator::rememberPath(const std::string&, const std::string&) {}
const std::string& Epub::getLanguage() const {
  static const std::string language = "en";
  return language;
}
BookMetadataCache::SpineEntry Epub::getSpineItem(int) const { return {}; }
std::vector<BookMetadataCache::TocEntry> testTocEntries;
BookMetadataCache::TocEntry Epub::getTocItem(int i) const { return testTocEntries.at(i); }
int Epub::getTocItemsCount() const { return testTocEntries.size(); }
int Epub::getTocIndexForSpineIndex(int spine) const {
  for (size_t i = 0; i < testTocEntries.size(); ++i)
    if (testTocEntries[i].spineIndex == spine) return i;
  return -1;
}
// Chapter source served by the stubbed EPUB (SectionHtmlCacheTest). Disabled: every read fails.
SectionTestItem testItem;
bool Epub::readItemContentsToStream(const std::string&, Print& out, size_t, bool) const {
  if (!testItem.enabled) return false;
  ++testItem.extractions;
  if (testItem.failExtractions > 0) {
    --testItem.failExtractions;
    return false;
  }
  std::vector<uint8_t> bytes = testItem.bytes;
  // A write the card loses: one 512-byte block reads back as other data.
  if (testItem.corruptWrites > 0 && bytes.size() >= 1024) {
    --testItem.corruptWrites;
    std::fill(bytes.begin() + 512, bytes.begin() + 1024, static_cast<uint8_t>(0xA5));
  }
  return out.write(bytes.data(), bytes.size()) == bytes.size();
}
bool Epub::getItemZipEntryInfo(const std::string&, uint32_t* crc32, size_t* size) const {
  if (!testItem.enabled) return false;
  *crc32 = ZipFile::crc32Update(0, testItem.bytes.data(), testItem.bytes.size());
  *size = testItem.bytes.size();
  return true;
}

uint32_t testHyphenationIdentity = 1;
uint32_t Hyphenator::patternIdentity(const std::string&) { return testHyphenationIdentity; }

void Hyphenator::setPreferredLanguage(const std::string&) {}

ChapterHtmlSlimParser::~ChapterHtmlSlimParser() = default;
bool ChapterHtmlSlimParser::prewarmSectionAdvanceStep() { return false; }
// With testItem enabled the parser reads its input: testItem.pages pages, one per step, and the
// markup "breaks off" at the end when the input differs from the EPUB's bytes or the EPUB itself
// is marked malformed.
bool ChapterHtmlSlimParser::beginParse() {
  if (!testItem.enabled) return false;
  ++testItem.parses;
  testItem.stepsInParse = 0;
  malformedMarkupTruncated = false;
  return Storage.exists(filepath.c_str());
}
ChapterHtmlSlimParser::ParseStatus ChapterHtmlSlimParser::parseStep() {
  if (!testItem.enabled) return ParseStatus::Error;
  completePageFn(std::make_unique<Page>(), 0, 0, 0, 0);
  if (++testItem.stepsInParse < testItem.pages) return ParseStatus::More;
  malformedMarkupTruncated = testItem.malformed || Storage.bytes(filepath) != testItem.bytes;
  return ParseStatus::Done;
}
bool ChapterHtmlSlimParser::finishParse() {
  if (testItem.enabled && malformedMarkupTruncated) {
    ++testItem.warningPages;
    completePageFn(std::make_unique<Page>(), 0, 0, 0, 0);
  }
  return true;
}
void ChapterHtmlSlimParser::abortParse() {}
void ChapterHtmlSlimParser::releaseInputFile() {}

bool Page::serialize(Print& file) const {
  constexpr uint32_t marker = 0x50414745;
  return serialization::tryWritePod(file, marker);
}

std::unique_ptr<Page> Page::deserialize(FsFile& file) {
  uint32_t marker = 0;
  if (!serialization::tryReadPod(file, marker) || marker != 0x50414745) return nullptr;
  return std::make_unique<Page>();
}

uint16_t Page::imageEstimateUnits(uint16_t, uint16_t) const { return 0; }
