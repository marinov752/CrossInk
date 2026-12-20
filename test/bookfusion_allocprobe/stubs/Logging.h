#pragma once

#include <AllocProbe.h>

#include <cstdarg>
#include <cstdio>

// Errors go to stderr (outside the recording: the device logs to a static buffer and UART).
__attribute__((format(printf, 3, 4))) inline void probeLog(const char* level, const char* origin, const char* format,
                                                           ...) {
  if (level[0] != 'E') return;
  PROBE_MUTE;
  va_list args;
  va_start(args, format);
  std::fprintf(stderr, "[%s] %s: ", level, origin);
  std::vfprintf(stderr, format, args);
  std::fprintf(stderr, "\n");
  va_end(args);
}

#define LOG_ERR(origin, format, ...) probeLog("ERR", origin, format, ##__VA_ARGS__)
#define LOG_WRN(origin, format, ...) probeLog("WRN", origin, format, ##__VA_ARGS__)
#define LOG_INF(origin, format, ...) probeLog("INF", origin, format, ##__VA_ARGS__)
#define LOG_DBG(origin, format, ...) probeLog("DBG", origin, format, ##__VA_ARGS__)
