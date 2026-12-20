#pragma once

#include <ZipFile.h>

#include <cstddef>
#include <cstdint>
#include <vector>

// Test control for the stubbed EPUB item and parser in SectionPersistenceLinkStubs.cpp.
struct SectionTestItem {
  bool enabled = false;
  std::vector<uint8_t> bytes;  // the chapter as the zip holds it
  bool malformed = false;      // the book's own markup breaks off
  int corruptWrites = 0;       // next extractions that land damaged on the card
  int extractions = 0;
  int parses = 0;
  int warningPages = 0;
};

extern SectionTestItem testItem;
