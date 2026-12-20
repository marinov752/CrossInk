#pragma once

// ESP-IDF heap placement for the probe: BookFusionNet.cpp switches the policy of malloc() around a radio
// session. AllocProbe.cpp records it, so each block is classified where the X4 Pro would place it.

#include <cstddef>

void heap_caps_malloc_extmem_enable(size_t limit);
