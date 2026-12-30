#include "../seams.h"
#include "fog_control.h"
#include "../hook_manager.h"
#include "../rt.h"
#include <initializer_list>

enum {
    CAMERA_FOG_END = 0x1D0,
    CAMERA_VIEW_BLOCKS = 0x200,
    CAMERA_VIEW_DISTANCE = 0x208,
    CAMERA_IN_WATER = 0x364,
    CAMERA_IN_LAVA = 0x366
};

using UploadFogTableFn = u32 (*)(u32, const float *, const float *, u32);
constinit static NuMC3DS_Hook fog_table_hook{};
static int enabled = 1;

int fog_control_enabled() {
    return enabled;
}

void fog_control_set_enabled(int value) {
    enabled = value != 0;
}

static u32 upload_fog_table(u32 start, const float *values, const float *deltas, u32 count) {
    float clear_values[128], clear_deltas[128];
    /* LevelRendererPlayer uploads visibility factors: one preserves the scene color, zero selects the fog color
       keep its normal atmospheric updates */
    if (!enabled && count <= 128) {
        for (u32 i = 0; i < count; i++) {
            clear_values[i] = 1.0f;
            clear_deltas[i] = 0.0f;
        }
        values = clear_values;
        deltas = clear_deltas;
    }
    return (reinterpret_cast<UploadFogTableFn>(fog_table_hook.trampoline))(start, values, deltas, count);
}

static bool submerged(const void *camera) {
    const u8 *bytes = static_cast<const u8 *>(camera);
    return bytes[CAMERA_IN_WATER] || bytes[CAMERA_IN_LAVA];
}

/* inside water the land fades into the fog color, but the game still paints the bright sky behind it, which shows as
   holes wherever no land is drawn. the cleared screen already has the fog color */
static void render_sky(void *camera, float yaw, float partial_tick) {
    if (enabled && submerged(camera)) {
        return;
    }
    reinterpret_cast<void (*)(void *, float, float)>(SEAM_LevelRendererCamera_renderSky)(camera, yaw, partial_tick);
}

/* chunks stop at the end of the water fog. without fog that edge is visible, so keep the usual distance */
void fog_control_extend_view(void *camera) {
    if (enabled || !submerged(camera)) {
        return;
    }
    u8 *bytes = static_cast<u8 *>(camera);
    const int blocks = *reinterpret_cast<const int *>(bytes + CAMERA_VIEW_BLOCKS);
    const float radius = static_cast<float>(blocks);
    const float distance = radius - (blocks <= 64 ? radius / 16.0f : blocks <= 80 ? 8.0f : 16.0f);
    for (const int field : {CAMERA_FOG_END, CAMERA_VIEW_DISTANCE}) {
        float *value = reinterpret_cast<float *>(bytes + field);
        if (*value < distance) {
            *value = distance;
        }
    }
}

int fog_control_install_hook() {
    const int result = hook_manager_patch_call(SEAM_LevelRendererCamera_renderSkyCall, 0xEB0010FEu,
                                               reinterpret_cast<u32>(render_sky));
    if (result) {
        return result;
    }
    return hook_install_pair(&fog_table_hook, SEAM_nn_gd_FogStage_UploadFogLookUpTableFloat, upload_fog_table,
                             0xE92D4070u, 0xE1A04000u);
}
