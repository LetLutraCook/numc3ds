#include "held_item_refresh.h"
#include "offhand_pose.h"
#include "../hook_manager.h"
#include "../runtime/system_tick.h"
#include "../seams.h"
#include "../../diagnostics/network_debug.h"
#include "../../diagnostics/resourcepack/service_trace.h"

/* An item in the hand (and, with 3D Dropped Items, on the ground) is a mesh made once from the pixels of its picture and
   kept for as long as the game runs. One made before a server's pack came keeps the old picture, while the hotbar, drawn
   from the atlas, has the new one. The cache is searched by the id that a record begins with. A record from before the
   change loses that id once it has been drawn, so that the game doesn't find it again and makes a new one. */

namespace {

enum { RECORDS = 256, SETTLE_TICKS = 268111856 };

struct Drawn {
    HeldItemRenderCallView *record;
    u32 id;
    u64 taken; /* when its id was, 0: not */
    int old;
};

constinit NuMC3DS_Hook render_hook{};
constinit Drawn drawn[RECORDS]{};
constinit u32 used{}, next{};
constinit int unusable{};

Drawn *find(const HeldItemRenderCallView *record) {
    for (u32 i = 0; i < used; i++) {
        if (drawn[i].record == record) {
            return &drawn[i];
        }
    }
    return nullptr;
}

void note(HeldItemRenderCallView *record) {
    Drawn *entry = find(record);
    if (!record->item_id) {
        if (entry && entry->taken && system_tick() - entry->taken > SETTLE_TICKS) {
            /* still found without its id: it isn't what the cache goes by. give it back and leave the rest alone */
            record->item_id = entry->id;
            entry->taken = 0;
            unusable = 1;
            DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO, diagnostic_held_item_refresh("cache_not_by_id", entry->id));
        }
        return;
    }
    if (!entry) {
        entry = &drawn[next];
        next = (next + 1) % RECORDS;
        if (used < RECORDS) {
            used++;
        }
        *entry = {record, record->item_id, 0, 0};
        return;
    }
    if (entry->id != record->item_id || entry->taken) {
        /* another record at the same address */
        *entry = {record, record->item_id, 0, 0};
        return;
    }
    if (entry->old && !unusable) {
        entry->old = 0;
        entry->taken = system_tick();
        record->item_id = 0;
        DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO, diagnostic_held_item_refresh("made_again", entry->id));
    }
}

u32 on_render(void *renderer, HeldItemRenderCallView *record, u32 glint, u32 extra) {
    const u32 result = reinterpret_cast<u32 (*)(void *, HeldItemRenderCallView *, u32, u32)>(render_hook.trampoline)(
        renderer, record, glint, extra);
    if (record) {
        note(record);
    }
    return result;
}

/* an ordinary function start that can be moved: saves registers, then nothing that depends on where it is */
bool movable(const u32 *code) {
    const u32 first = code[0], second = code[1];
    if ((first & 0xFFFF4000u) != 0xE92D4000u || (second & 0x0E000000u) == 0x0A000000u) {
        return false;
    }
    const bool computes = (second & 0x0C000000u) == 0;
    return !computes || (((second >> 16) & 15u) != 15u && ((second >> 12) & 15u) != 15u && (second & 15u) != 15u);
}

}  // namespace

void held_item_refresh() {
    for (u32 i = 0; i < used; i++) {
        drawn[i].old = !drawn[i].taken;
    }
    DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO,
                          diagnostic_held_item_refresh(render_hook.trampoline ? "textures_changed" : "unavailable", used));
}

int held_item_refresh_install() {
    const u32 *code = reinterpret_cast<const u32 *>(SEAM_ItemInHandRenderer_renderCachedMesh);
    /* without it held items keep a picture from before, as they always did */
    if (movable(code)) {
        (void)hook_install_pair(&render_hook, SEAM_ItemInHandRenderer_renderCachedMesh, on_render, code[0], code[1]);
    }
    return 0;
}
