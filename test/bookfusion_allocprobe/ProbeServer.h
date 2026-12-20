#pragma once

// The mock BookFusion highlight store of the probe (ProbeServer.cpp). Accessed muted.

#include <cstdint>
#include <string>
#include <vector>

namespace probeserver {

struct Highlight {
  uint32_t id = 0;
  uint64_t bookId = 0;
  int chapter = 0;
  uint32_t start = 0;
  uint32_t end = 0;
  std::string chapterTitle;
  std::string quote;
  std::string prefix;
  std::string suffix;
  std::string note;
  std::string color = "#ffff33";
  std::string addedAt;
  std::string updatedAt;
};

struct State {
  std::vector<Highlight> highlights;
  uint32_t nextId = 50000;
  std::vector<std::string> requests;  // "METHOD /path", in order
};

State& state();

}  // namespace probeserver
