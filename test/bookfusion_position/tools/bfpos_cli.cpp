// bfpos_cli: run lib/BookFusionPosition on a real .epub and print JSON lines, for differential testing
// against crosspoint-sync's TypeScript reference (src/connectors/bookfusion-epub.ts).
//
//   bfpos_cli BOOK.epub [--samples N] [--no-stdin]
//
// Output, one JSON object per line:
//   {"type":"book", ...}                       spine map summary
//   {"type":"encode","spineIndex":i,...}       per spine item: the chapter start, then N word starts
//                                              (evenly spaced), each with chapter_index,
//                                              page_position_in_book and cfi
//   {"type":"decode","cfi":"...",...}          one per non-empty stdin line (unless --no-stdin)
//
// "sourceOffset" is CrossInk's source offset (ChapterHtmlSlimParser sourceTextOffset): codepoints of <body>
// text, head/style/script/title/rp excluded, which is also crosspoint-sync's chapter text offset.

#include <BookFusionChapterWalker.h>
#include <BookFusionEpubSource.h>
#include <BookFusionPosition.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "TestBook.h"

using namespace bookfusion;

namespace {

std::string json(const char* text) {
  std::string out = "\"";
  for (const char* p = text; *p; ++p) {
    const auto c = static_cast<unsigned char>(*p);
    switch (c) {
      case '"':
        out += "\\\"";
        break;
      case '\\':
        out += "\\\\";
        break;
      case '\n':
        out += "\\n";
        break;
      case '\r':
        out += "\\r";
        break;
      case '\t':
        out += "\\t";
        break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof(buf), "\\u%04x", c);
          out += buf;
        } else {
          out += static_cast<char>(c);
        }
    }
  }
  return out + "\"";
}

std::string number(const double value) {
  char buf[40];
  std::snprintf(buf, sizeof(buf), "%.17g", value);
  return buf;
}

// Word starts: eligible codepoints (in body, source-counted, visible, not ASCII whitespace) after a
// non-eligible one.
std::vector<uint32_t> wordStarts(EpubChapterSource& source, const int spine) {
  struct Ctx {
    std::vector<uint32_t> out;
    bool previousEligible = false;
  } ctx;
  auto walker = std::make_unique<ChapterWalker>();
  walker->beginScan();
  walker->setObserver(
      [](void* c, const ChapterWalker::CodepointInfo& info) {
        auto* x = static_cast<Ctx*>(c);
        const bool space = info.cp == ' ' || info.cp == '\t' || info.cp == '\n' || info.cp == '\r';
        const bool eligible = info.inBody && info.sourceCounted && info.layoutCounted && !space;
        if (eligible && !x->previousEligible) x->out.push_back(info.before.srcCp);
        if (info.inBody && info.sourceCounted) x->previousEligible = eligible;
      },
      &ctx);
  source.streamSpineItem(spine, *walker);
  walker->finish();
  return ctx.out;
}

void printEncode(EpubChapterSource& source, const SpineCfiMap& map, const int spine, const bool chapterStart,
                 const uint32_t offset, EncodedPosition& pos) {
  const Status status = encode(source, map, spine, chapterStart, offset, pos);
  std::string line = "{\"type\":\"encode\",\"spineIndex\":" + std::to_string(spine);
  line += chapterStart ? ",\"chapterStart\":true" : ",\"sourceOffset\":" + std::to_string(offset);
  line += ",\"status\":" + json(statusName(status));
  if (status == Status::Ok) {
    line += ",\"chapter_index\":" + std::to_string(pos.chapterIndex);
    line += ",\"page_position_in_book\":" + number(pos.pagePositionInBook);
    line += ",\"cfi\":" + json(pos.cfi);
    line += ",\"encodedSourceOffset\":" + std::to_string(pos.sourceOffset);
    line += ",\"utf16Before\":" + std::to_string(pos.utf16Before);
    line += ",\"utf16Total\":" + std::to_string(pos.utf16Total);
    line += std::string(",\"clamped\":") + (pos.clamped ? "true" : "false");
    line += std::string(",\"bodyOnly\":") + (pos.bodyOnly ? "true" : "false");
    line += std::string(",\"truncated\":") + (pos.truncated ? "true" : "false");
  }
  std::cout << line << "}\n";
}

void printDecode(EpubChapterSource& source, const SpineCfiMap& map, const std::string& cfi, DecodedPosition& pos) {
  const Status status = decode(source, map, cfi.c_str(), pos);
  std::string line = "{\"type\":\"decode\",\"cfi\":" + json(cfi.c_str());
  line += ",\"status\":" + json(statusName(status));
  if (status == Status::Ok) {
    line += ",\"spineIndex\":" + std::to_string(pos.spineIndex);
    line += ",\"chapter_index\":" + std::to_string(pos.chapterIndex);
    line += ",\"sourceOffset\":" + std::to_string(pos.sourceOffset);
    line += ",\"rawSourceOffset\":" + std::to_string(pos.rawSourceOffset);
    line += ",\"layoutOffsetApprox\":" + std::to_string(pos.layoutOffsetApprox);
    line += ",\"paragraphIndex\":" + std::to_string(pos.paragraphIndex);
    line += ",\"anchorId\":" + json(pos.anchorId);
    line += ",\"chapterFraction\":" + number(pos.chapterFraction);
    line += std::string(",\"chapterEnd\":") + (pos.chapterEnd ? "true" : "false");
    line += std::string(",\"textFound\":") + (pos.textFound ? "true" : "false");
    line += std::string(",\"resolvedBackward\":") + (pos.resolvedBackward ? "true" : "false");
    line += std::string(",\"truncated\":") + (pos.truncated ? "true" : "false");
  }
  std::cout << line << "}\n";
}

}  // namespace

int main(int argc, char** argv) {
  std::string path;
  size_t samples = 5;
  bool readStdin = true;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    if (arg == "--samples" && i + 1 < argc) {
      samples = static_cast<size_t>(std::strtoul(argv[++i], nullptr, 10));
    } else if (arg == "--no-stdin") {
      readStdin = false;
    } else if (path.empty() && arg.rfind("--", 0) != 0) {
      path = arg;
    } else {
      std::fprintf(stderr, "usage: %s BOOK.epub [--samples N] [--no-stdin]\n", argv[0]);
      return 2;
    }
  }
  if (path.empty()) {
    std::fprintf(stderr, "usage: %s BOOK.epub [--samples N] [--no-stdin]\n", argv[0]);
    return 2;
  }

  auto epub = std::make_unique<Epub>();
  std::string error;
  if (!bfpos_test::loadEpubFile(path, *epub, &error)) {
    std::cout << "{\"type\":\"book\",\"path\":" << json(path.c_str())
              << ",\"status\":\"ReadFailed\",\"error\":" << json(error.c_str()) << "}\n";
    return 1;
  }
  EpubChapterSource source(*epub);
  SpineCfiMap map;
  const Status mapStatus = buildSpineCfiMap(source, map);
  char edition[24];
  std::snprintf(edition, sizeof(edition), "%016llx", static_cast<unsigned long long>(map.editionFingerprint()));
  std::cout << "{\"type\":\"book\",\"path\":" << json(path.c_str()) << ",\"status\":" << json(statusName(mapStatus))
            << ",\"itemrefs\":" << map.itemrefCount() << ",\"spineItems\":" << source.spineItemCount()
            << ",\"packageStep\":" << map.packageStep() << ",\"edition\":\"" << edition << "\"}\n";
  if (mapStatus != Status::Ok) return 1;

  auto encoded = std::make_unique<EncodedPosition>();
  for (int spine = 0; spine < source.spineItemCount(); ++spine) {
    printEncode(source, map, spine, true, 0, *encoded);
    const std::vector<uint32_t> starts = wordStarts(source, spine);
    const size_t count = std::min(samples, starts.size());
    for (size_t i = 0; i < count; ++i) {
      printEncode(source, map, spine, false, starts[i * starts.size() / count], *encoded);
    }
  }

  if (readStdin) {
    auto decoded = std::make_unique<DecodedPosition>();
    std::string line;
    while (std::getline(std::cin, line)) {
      while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
      const size_t start = line.find_first_not_of(" \t");
      if (start == std::string::npos) continue;
      printDecode(source, map, line.substr(start), *decoded);
    }
  }
  return 0;
}
