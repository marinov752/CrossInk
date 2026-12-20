#pragma once
#include <cstdint>
struct ProbePowerManager {
  uint16_t getBatteryPercentage() const { return 90; }
};
inline ProbePowerManager powerManager;
