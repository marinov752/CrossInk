#pragma once

#include <cstdarg>
#include <cstddef>

// Logging stub: format strings are checked against their arguments
// (printf attribute) and error lines are counted so tests can assert that a
// failure path logged.
namespace testlog {
inline size_t errorCount = 0;
inline void reset() { errorCount = 0; }
}  // namespace testlog

__attribute__((format(printf, 3, 4))) inline void testLogPrintf(const char* level, const char*, const char*, ...) {
  if (level[0] == 'E') ++testlog::errorCount;
}

#define LOG_ERR(origin, format, ...) testLogPrintf("ERR", origin, format, ##__VA_ARGS__)
#define LOG_INF(origin, format, ...) testLogPrintf("INF", origin, format, ##__VA_ARGS__)
#define LOG_DBG(origin, format, ...) testLogPrintf("DBG", origin, format, ##__VA_ARGS__)
