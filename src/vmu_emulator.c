#include <furi.h>
#include "vmu_core.h"
#include <vmu_emulator_icons.h>

int32_t vmu_emulator_app(void* p) {
    UNUSED(p);
    VmuCore* core = vmu_core_create();
    FURI_LOG_I("VMU", "core=%p pixel=%d", core, core ? vmu_core_pixel(core, 0, 0) : -1);
    vmu_core_destroy(core);
    return 0;
}
