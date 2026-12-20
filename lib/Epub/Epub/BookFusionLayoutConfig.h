#pragma once

// CrossInk fork: lib/Epub cannot include src/bookfusion/BookFusionConfig.h, so
// the same device test is repeated here (keep the two in step). Native tests
// that need the BookFusion layout behaviour define CROSSINK_BOOKFUSION=1.
#ifndef CROSSINK_BOOKFUSION
// Test the values: BoardConfig.h defines FREEINK_DEVICE_X4PRO as 0 on other
// devices, so defined() alone would differ between translation units.
#if (defined(FREEINK_DEVICE_X4PRO) && FREEINK_DEVICE_X4PRO) || \
    (defined(SIMULATOR_DEVICE_X4_PRO) && SIMULATOR_DEVICE_X4_PRO)
#define CROSSINK_BOOKFUSION 1
#else
#define CROSSINK_BOOKFUSION 0
#endif
#endif
