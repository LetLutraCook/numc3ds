#include "leave_reload_fast.h"
#include "../../hook_manager.h"
#include "../../resourcepack/resource_pack_manager_view.h"
#include "../../resourcepack/server_pack_resources.h"
#include "../../seams.h"
#include "../../settings/video_settings.h"

/* Leaving a world drops its packs and then reloads every texture, even when the world had no packs of its own.
   The merged stack only changes when one of its packs did, so otherwise everything loaded is still right.
   Compiled packs are swapped without changing the stack: closing a server's packs reloads before the global ones are
   back, and only this reload picks those up. */
static void drop_world_packs(void *manager, ResourcePackGroup group, int reload) {
    if (!video_settings_get(VIDEO_FAST_WORLD_EXIT) || server_pack_resources_active()) {
        resource_pack_manager_reset_group(manager, group, reload);
        return;
    }
    resource_pack_manager_reset_group(manager, group, 0);
    if (!reinterpret_cast<int (*)(void *)>(SEAM_ResourcePackManager_stacksChanged)(manager)) {
        /* the manager clears this again after leaving out the one reload */
        resource_pack_manager_view(manager)->reload_requested = 1;
    }
    resource_pack_manager_reset_group(manager, group, reload);
}

int leave_reload_fast_install() {
    return hook_manager_patch_call(SEAM_MinecraftGame_leaveGame_dropPacksCall, 0xEB06A07Bu,
                                   reinterpret_cast<u32>(drop_world_packs));
}
