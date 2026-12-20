#pragma once

#include <cstdio>
#include <string>

// Captures every log line so tests can assert that secrets never reach the log.
inline std::string& testLogBuffer() {
  static std::string buffer;
  return buffer;
}

#define BF_TEST_LOG(level, tag, ...)                            \
  do {                                                          \
    char bfTestLine[512];                                       \
    std::snprintf(bfTestLine, sizeof(bfTestLine), __VA_ARGS__); \
    testLogBuffer() += level;                                   \
    testLogBuffer() += tag;                                     \
    testLogBuffer() += ' ';                                     \
    testLogBuffer() += bfTestLine;                              \
    testLogBuffer() += '\n';                                    \
  } while (0)

#define LOG_ERR(tag, ...) BF_TEST_LOG("[E] ", tag, __VA_ARGS__)
#define LOG_INF(tag, ...) BF_TEST_LOG("[I] ", tag, __VA_ARGS__)
#define LOG_DBG(tag, ...) BF_TEST_LOG("[D] ", tag, __VA_ARGS__)
