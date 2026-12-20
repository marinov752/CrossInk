#pragma once

#include <WString.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <thread>

inline unsigned long millis() {
  using namespace std::chrono;
  static const auto start = steady_clock::now();
  return static_cast<unsigned long>(duration_cast<milliseconds>(steady_clock::now() - start).count());
}
inline void delay(const unsigned long ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Heap figures for BookFusionNet (sampleHeap, heapAllowsTls): enough for TLS, unless this thread set its own
// (ProbeMain.cpp's TLS gate check).
struct ProbeHeapFigures {
  uint32_t freeHeap;
  uint32_t maxAllocHeap;
  uint32_t freePsram;
  uint32_t maxAllocPsram;
};
inline constexpr ProbeHeapFigures kProbePlentyHeap{120000, 60000, 6000000, 4000000};
inline thread_local const ProbeHeapFigures* probeHeapFigures = nullptr;

struct EspClass {
  const ProbeHeapFigures& figures() const { return probeHeapFigures ? *probeHeapFigures : kProbePlentyHeap; }
  uint32_t getFreeHeap() const { return figures().freeHeap; }
  uint32_t getMaxAllocHeap() const { return figures().maxAllocHeap; }
  uint32_t getFreePsram() const { return figures().freePsram; }
  uint32_t getMaxAllocPsram() const { return figures().maxAllocPsram; }
};
inline EspClass ESP;
