#pragma once

// Native allocation probe: replaces malloc/free (and with them operator new/delete) for the whole process
// and records every heap block allocated while recording is on, with the call stack and the moment it was
// allocated and freed. Marks (radio_up, radio_down, ...) split a run into windows, so a report can tell
// which blocks were allocated while the radio's buffers occupied the ESP32's internal heap and outlived
// them.
//
// ESP32-S3 placement model (X4 Pro, arduino-esp32 dio_opi sdkconfig): malloc() of at most
// CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL (4096) bytes goes to internal RAM, larger ones to PSRAM. The limit
// follows heap_caps_malloc_extmem_enable() (stubs/esp_heap_caps.h), which BookFusionNet.cpp calls around a
// radio session; each block is classified when it is allocated. Blocks allocated in an ExplicitInternal
// scope are internal whatever the limit (FreeRTOS objects and task stacks: pvPortMalloc).
// Sizes here are host (LP64) sizes; pointer-heavy structures are smaller on the ESP32 (ILP32).

#include <cstddef>
#include <cstdint>

namespace probe {

inline constexpr size_t kInternalLimit = 4096;  // CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL of the X4 Pro build

// Starts (or restarts) recording. Earlier records are dropped.
void start();
void stop();
// A named point in time. Returns its sequence number.
uint64_t mark(const char* name);
// Thread tag recorded with each allocation ("main", "worker").
void setThreadName(const char* name);

// The malloc() limit of the placement model now.
size_t internalLimit();
// The firmware before the radio-session policy: heap_caps_malloc_extmem_enable() changes nothing.
void setIgnorePolicySwitch(bool ignore);

// Blocks allocated in the scope are internal whatever the malloc() policy.
class ExplicitInternal {
 public:
  ExplicitInternal();
  ~ExplicitInternal();
  ExplicitInternal(const ExplicitInternal&) = delete;
  ExplicitInternal& operator=(const ExplicitInternal&) = delete;
};

// Blocks allocated in the scope are not recorded (the SD fake and the mock server stand in for things
// that are not heap on the device). Frees are always recorded.
class Mute {
 public:
  Mute();
  ~Mute();
  Mute(const Mute&) = delete;
  Mute& operator=(const Mute&) = delete;
};

struct Counts {
  size_t liveBlocks = 0;
  size_t liveBytes = 0;
  size_t liveInternalBlocks = 0;
  size_t liveInternalBytes = 0;
};
// Recorded blocks alive now.
Counts live();

// Writes the report of the current recording to `out` (a FILE*). `title` heads it. Windows are given by
// mark names: blocks allocated between `fromMark` and `toMark` that are still alive at `toMark`, and
// their fate at the end of the recording.
void reportSpanning(void* out, const char* title, const char* fromMark, const char* toMark);
// Blocks allocated after `fromMark` and alive now (the end of the recording).
void reportAlive(void* out, const char* title, const char* fromMark);
// Internal blocks (placement model; SyncService's allocPreferPsram() blocks are PSRAM) allocated between the
// marks that are alive at `toMark` (`aliveNow`: alive now, at the end of the recording) and whose call chain
// contains none of `allowed`. Prints them with their call sites under `title` and returns how many.
size_t reportSurvivors(void* out, const char* title, const char* fromMark, const char* toMark, bool aliveNow,
                       const char* const* allowed, size_t allowedCount);
// One line: how many blocks each thread allocated between the marks, and how many of them outlived `toMark`.
void reportWindowTraffic(void* out, const char* title, const char* fromMark, const char* toMark);

}  // namespace probe

#define PROBE_CAT2(a, b) a##b
#define PROBE_CAT(a, b) PROBE_CAT2(a, b)
#define PROBE_MUTE probe::Mute PROBE_CAT(probeMute_, __LINE__)
