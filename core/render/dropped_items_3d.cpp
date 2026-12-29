#include "../seams.h"
#include "../hook_manager.h"
#include "../rt.h"
#include "../settings/video_settings.h"
#include "dropped_items_3d.h"

/* Dropped blocks already bob and spin. Flat items are sent down the same path, where they draw the one pixel thick
   mesh the game builds for the hand instead of a picture that faces the camera */

enum { ITEM_ENTITY_ITEM = 0xE80, ITEM_ENTITY_IN_FRAME = 0xEBC };
enum { SHAPE_CROSS = 1, SHAPE_TORCH = 2, SHAPE_CHEST = 0x16, SHAPE_CUSTOM = 0x53 };

using RenderItem = void (*)(void *, void *, const void *, int, int, int, float);

static bool flat;
static float pixel;

extern "C" __attribute__((used)) int dropped_item_spins(int shape, const u8 *entity) {
    flat = false;
    const int block = reinterpret_cast<int (*)(int)>(SEAM_BlockShape_rendersInGui3D)(shape);
    if (block || !video_settings_get(VIDEO_3D_DROPPED_ITEMS) || entity[ITEM_ENTITY_IN_FRAME] ||
        !*reinterpret_cast<void *const *>(entity + ITEM_ENTITY_ITEM) || shape == SHAPE_CHEST ||
        shape == SHAPE_CUSTOM) {
        return block;
    }
    flat = true;
    /* The game scales these two shapes by a half and the others by a quarter, the item ends up half a block wide */
    pixel = shape == SHAPE_CROSS || shape == SHAPE_TORCH ? 0.0625f : 0.125f;
    return 1;
}

/* r7 holds the item entity at this call */
__attribute__((naked)) static void shape_call() {
    __asm__("mov r1, r7\n"
            "b dropped_item_spins\n");
}

/* The mesh lies on its back, 16 pixels wide and one thick. Stand it up and centre it on the spin axis */
static void stand_up(float *m) {
    for (unsigned i = 0; i < 4; i++) {
        const float x = m[i] * pixel, y = m[4 + i] * pixel, z = m[8 + i] * pixel;
        m[12 + i] += y * 12.0f - x * 8.0f - z * 0.5f;
        m[i] = x;
        m[4 + i] = z;
        m[8 + i] = -y;
    }
}

static void render_item(void *renderer, void *entity, const void *item, int layer, int hand, int pose, float tick) {
    const auto draw = reinterpret_cast<RenderItem>(SEAM_ItemInHandRenderer_renderItem);
    if (!flat) {
        draw(renderer, entity, item, layer, hand, pose, tick);
        return;
    }
    if (layer) {
        return;
    }
    u32 stack[2];
    reinterpret_cast<void (*)(void *, void *)>(SEAM_MatrixStack_push)(
        stack, *reinterpret_cast<void **>(SEAM_MatrixStack_world));
    stand_up(reinterpret_cast<float *(*)(void *)>(SEAM_MatrixStack_top)(stack));
    /* Layer 1 draws the same mesh but skips the fishing line */
    draw(renderer, entity, item, 1, hand, pose, tick);
    reinterpret_cast<void (*)(void *)>(SEAM_MatrixStack_pop)(stack);
}

int dropped_items_3d_install() {
    /* The draw calls go first, they change nothing until a shape call marks an item as flat */
    int result = hook_manager_patch_call(SEAM_ItemRenderer_renderItemEntity_firstLayerCall, 0xEB071119u,
                                         reinterpret_cast<u32>(render_item));
    if (!result) {
        result = hook_manager_patch_call(SEAM_ItemRenderer_renderItemEntity_secondLayerCall, 0xEB07110Fu,
                                         reinterpret_cast<u32>(render_item));
    }
    if (!result) {
        result = hook_manager_patch_call(SEAM_ItemRenderer_renderItemEntity_shapeCall, 0xEB04DB61u,
                                         reinterpret_cast<u32>(shape_call));
    }
    return result;
}
