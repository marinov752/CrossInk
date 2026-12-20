#pragma once

// CrossInk fork: native BookFusion sync is compiled only for the Xteink X4 Pro
// and its simulator. Every hunk inserted into upstream files is wrapped in
// `#if CROSSINK_BOOKFUSION` so other targets build exactly as upstream.
// Test the values: BoardConfig.h defines FREEINK_DEVICE_X4PRO as 0 on other
// devices, so defined() alone would differ between translation units.
#if (defined(FREEINK_DEVICE_X4PRO) && FREEINK_DEVICE_X4PRO) || \
    (defined(SIMULATOR_DEVICE_X4_PRO) && SIMULATOR_DEVICE_X4_PRO)
#define CROSSINK_BOOKFUSION 1
#else
#define CROSSINK_BOOKFUSION 0
#endif
