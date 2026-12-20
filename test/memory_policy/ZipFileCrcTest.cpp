// ZipFile::readFileToStream checks the CRC-32 of what it produced against the
// central directory, for stored and deflated entries. Synthetic archives only.
#include <BuildScratch.h>
#include <HalStorage.h>
#include <ZipFile.h>
#include <gtest/gtest.h>
#include <zlib.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

void putLe16(std::vector<uint8_t>& out, const uint16_t value) {
  out.push_back(static_cast<uint8_t>(value));
  out.push_back(static_cast<uint8_t>(value >> 8));
}

void putLe32(std::vector<uint8_t>& out, const uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<uint8_t>(value >> shift));
}

std::vector<uint8_t> rawDeflate(const std::string& input) {
  z_stream stream{};
  EXPECT_EQ(deflateInit2(&stream, 8, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY), Z_OK);
  std::vector<uint8_t> out(deflateBound(&stream, input.size()));
  stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data()));
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = out.data();
  stream.avail_out = static_cast<uInt>(out.size());
  EXPECT_EQ(deflate(&stream, Z_FINISH), Z_STREAM_END);
  out.resize(stream.total_out);
  deflateEnd(&stream);
  return out;
}

struct Entry {
  std::string name;
  std::string data;
  bool deflated;
  uint32_t crcDelta;  // added to the true CRC to simulate a damaged archive or a bad read
};

std::vector<uint8_t> buildZip(const std::vector<Entry>& entries) {
  std::vector<uint8_t> out;
  std::vector<uint32_t> offsets;
  std::vector<std::vector<uint8_t>> payloads;
  std::vector<uint32_t> crcs;
  for (const auto& entry : entries) {
    payloads.push_back(entry.deflated ? rawDeflate(entry.data)
                                      : std::vector<uint8_t>(entry.data.begin(), entry.data.end()));
    crcs.push_back(static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(entry.data.data()),
                                               static_cast<uInt>(entry.data.size()))) +
                   entry.crcDelta);
  }
  for (size_t i = 0; i < entries.size(); ++i) {
    offsets.push_back(static_cast<uint32_t>(out.size()));
    putLe32(out, 0x04034b50);
    putLe16(out, 20);
    putLe16(out, 0);
    putLe16(out, entries[i].deflated ? 8 : 0);
    putLe16(out, 0);
    putLe16(out, 0);
    putLe32(out, crcs[i]);
    putLe32(out, static_cast<uint32_t>(payloads[i].size()));
    putLe32(out, static_cast<uint32_t>(entries[i].data.size()));
    putLe16(out, static_cast<uint16_t>(entries[i].name.size()));
    putLe16(out, 0);
    out.insert(out.end(), entries[i].name.begin(), entries[i].name.end());
    out.insert(out.end(), payloads[i].begin(), payloads[i].end());
  }
  const auto centralOffset = static_cast<uint32_t>(out.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    putLe32(out, 0x02014b50);
    putLe16(out, 20);
    putLe16(out, 20);
    putLe16(out, 0);
    putLe16(out, entries[i].deflated ? 8 : 0);
    putLe16(out, 0);
    putLe16(out, 0);
    putLe32(out, crcs[i]);
    putLe32(out, static_cast<uint32_t>(payloads[i].size()));
    putLe32(out, static_cast<uint32_t>(entries[i].data.size()));
    putLe16(out, static_cast<uint16_t>(entries[i].name.size()));
    putLe16(out, 0);
    putLe16(out, 0);
    putLe16(out, 0);
    putLe16(out, 0);
    putLe32(out, 0);
    putLe32(out, offsets[i]);
    out.insert(out.end(), entries[i].name.begin(), entries[i].name.end());
  }
  const auto centralSize = static_cast<uint32_t>(out.size()) - centralOffset;
  putLe32(out, 0x06054b50);
  putLe16(out, 0);
  putLe16(out, 0);
  putLe16(out, static_cast<uint16_t>(entries.size()));
  putLe16(out, static_cast<uint16_t>(entries.size()));
  putLe32(out, centralSize);
  putLe32(out, centralOffset);
  putLe16(out, 0);
  return out;
}

std::string chapterText() {
  std::string text = "<?xml version=\"1.0\"?><html><body>";
  for (int i = 0; i < 400; ++i) text += "<p>Synthetic paragraph " + std::to_string(i) + " lorem ipsum.</p>";
  return text + "</body></html>";
}

struct Capture : Print {
  std::string bytes;
  size_t limit = SIZE_MAX;
  size_t write(uint8_t value) override { return write(&value, 1); }
  size_t write(const uint8_t* data, size_t size) override {
    if (bytes.size() + size > limit) return 0;
    bytes.append(reinterpret_cast<const char*>(data), size);
    return size;
  }
};

class ZipFileCrc : public testing::Test {
 protected:
  void SetUp() override {
    fakeheap::reset();
    Storage.reset();
    Storage.put(path, buildZip({{"OEBPS/stored.xhtml", text, false, 0},
                                {"OEBPS/deflated.xhtml", text, true, 0},
                                {"OEBPS/stored-bad.xhtml", text, false, 1},
                                {"OEBPS/deflated-bad.xhtml", text, true, 0x100}}));
  }
  void TearDown() override {
    buildscratch::reclaim();
    EXPECT_TRUE(fakeheap::live.empty());
  }
  const std::string path = "book.epub";
  const std::string text = chapterText();
};

}  // namespace

TEST_F(ZipFileCrc, MatchingCrcStreamsStoredAndDeflatedEntries) {
  for (const char* name : {"OEBPS/stored.xhtml", "OEBPS/deflated.xhtml"}) {
    Capture out;
    EXPECT_TRUE(ZipFile(path).readFileToStream(name, out, 1024)) << name;
    EXPECT_EQ(out.bytes, text) << name;
  }
}

TEST_F(ZipFileCrc, CrcMismatchFailsStoredAndDeflatedEntries) {
  for (const char* name : {"OEBPS/stored-bad.xhtml", "OEBPS/deflated-bad.xhtml"}) {
    Capture out;
    EXPECT_FALSE(ZipFile(path).readFileToStream(name, out, 1024)) << name;
    // Every byte was still produced: only the final check rejects it.
    EXPECT_EQ(out.bytes.size(), text.size()) << name;
  }
}

TEST_F(ZipFileCrc, EarlyStopSkipsTheCheckOnPartialOutput) {
  for (const char* name : {"OEBPS/stored-bad.xhtml", "OEBPS/deflated-bad.xhtml"}) {
    Capture out;
    out.limit = 2048;
    EXPECT_TRUE(ZipFile(path).readFileToStream(name, out, 1024, /*allowEarlyStop=*/true)) << name;
    EXPECT_LE(out.bytes.size(), out.limit) << name;
  }
}

TEST_F(ZipFileCrc, ReportsEntryCrcAndSizeAndChecksOpenFiles) {
  uint32_t crc = 0;
  size_t size = 0;
  ASSERT_TRUE(ZipFile(path).getEntryCrcAndSize("OEBPS/deflated.xhtml", &crc, &size));
  EXPECT_EQ(size, text.size());
  EXPECT_EQ(crc, static_cast<uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(text.data()),
                                             static_cast<uInt>(text.size()))));
  EXPECT_FALSE(ZipFile(path).getEntryCrcAndSize("OEBPS/missing.xhtml", &crc, &size));

  Storage.put("copy.html", std::vector<uint8_t>(text.begin(), text.end()));
  HalFile file;
  ASSERT_TRUE(Storage.openFileForRead("TEST", "copy.html", file));
  uint8_t buffer[300];
  uint32_t fileCrc = 0;
  size_t fileSize = 0;
  ASSERT_TRUE(ZipFile::crc32OfOpenFile(file, buffer, sizeof(buffer), &fileCrc, &fileSize));
  file.close();
  EXPECT_EQ(fileCrc, crc);
  EXPECT_EQ(fileSize, text.size());
}
