#pragma once

// CrossInk fork: native BookFusion sync is compiled only for the Xteink X4 Pro
// and its simulator. Every hunk inserted into upstream files is wrapped in
// `#if CROSSINK_BOOKFUSION` so other targets build exactly as upstream.
//
// This is the one definition of the gate. src/bookfusion/BookFusionConfig.h,
// lib/Epub/Epub/BookFusionLayoutConfig.h and lib/TrustedTime/BookFusionTimeConfig.h
// include it by relative path (the native tests of lib/ do not have include/
// on their include path). Native tests that need the BookFusion behaviour
// define CROSSINK_BOOKFUSION=1 themselves.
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
