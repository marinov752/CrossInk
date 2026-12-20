#pragma once

// Test logging: silent unless BFPOS_LOG is set, but format strings are still checked by the compiler.

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>  // the firmware Logging.h brings string.h in via Arduino.h; ContainerParser.cpp relies on it

__attribute__((format(printf, 2, 3))) inline void bfposTestLog(const char* origin, const char* format, ...) {
  static const bool enabled = std::getenv("BFPOS_LOG") != nullptr;
  if (!enabled) return;
  va_list args;
  va_start(args, format);
  std::fprintf(stderr, "[%s] ", origin);
  std::vfprintf(stderr, format, args);
  std::fputc('\n', stderr);
  va_end(args);
}

#define LOG_ERR(origin, format, ...) bfposTestLog(origin, format __VA_OPT__(, ) __VA_ARGS__)
#define LOG_INF(origin, format, ...) bfposTestLog(origin, format __VA_OPT__(, ) __VA_ARGS__)
#define LOG_DBG(origin, format, ...) bfposTestLog(origin, format __VA_OPT__(, ) __VA_ARGS__)
