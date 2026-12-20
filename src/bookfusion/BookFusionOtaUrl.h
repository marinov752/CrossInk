#pragma once

#include "BookFusionConfig.h"

// CrossInk BookFusion fork: every BookFusion build (the release workflow, a
// plain local `pio run -e x4-pro`, the debug build) takes its updates from
// this fork. Upstream CrossInk releases carry no BookFusion sync, so a device
// following them would lose it with the next update. A build flag
// -DCROSSINK_OTA_RELEASE_URL=... still wins.
#if CROSSINK_BOOKFUSION && !defined(CROSSINK_OTA_RELEASE_URL)
#define CROSSINK_OTA_RELEASE_URL "https://api.github.com/repos/marinov752/CrossInk/releases/latest"
#endif
