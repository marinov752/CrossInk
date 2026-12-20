#pragma once

// CrossInk fork: CROSSINK_BOOKFUSION for lib/Epub, which cannot include
// src/bookfusion/BookFusionConfig.h. The one definition is
// include/BookFusionGate.h. Native tests that need the BookFusion layout
// behaviour define CROSSINK_BOOKFUSION=1.
#include "../../../include/BookFusionGate.h"
