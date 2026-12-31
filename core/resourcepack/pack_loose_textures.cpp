#include <atomic>
#include "pack_loose_textures.h"
#include "../../diagnostics/network_debug.h"
#include "../../diagnostics/timing.h"
#include "../../diagnostics/resourcepack/service_trace.h"
#include "conversion/pack_asset_reader.h"
#include "conversion/pack_texture.h"
#include "pack_image_texture.h"
#include "../resource_lifecycle.h"
#include "game_views.h"
#include "native_string.h"
#include "resource_pack_discovery.h"
#include "resource_pack_manager_view.h"
#include "server_pack_resources.h"
#include "world_pack_selection.h"
#include "../state.h"
#include "../util/string_util.h"
#include "../ui/framework/ui_resource_views.h"
#include "../world_transfer/world_transfer_fs.h"

/* A pack's atlases get a location of their own, so the game sees that they changed and loads them. A texture opened by
   itself keeps its name (textures/entity/cow/cow) whatever pack it is from: an image that is already loaded stays, and
   a downloaded pack's files have no SD path of their own for the native loader. Both are taken care of here. */

static const char copies[] = "sdmc:/Minecraft 3DS/cache/resourcepacks/loose";
static const char packed[] = "numpack:/";

enum { SEEN_LIMIT = 1024, LOCATION_WORDS = 5, LOCATION_TYPES = 7, ANY_TYPE = 0xFF, AUDIT_A_FRAME = 2, AUDIT_ATTEMPTS = 3 };

/* every texture opened by itself so far, from a pack or not, and those the server's packs have: most mobs and armor are loaded with
   the game, long before a server offers its pack. Names are kept, entries are only added */
struct Seen {
    char *name;
    u32 from_pack; /* the image that is loaded now is a pack's: which file, 0 for none */
    u8 type;
    u8 provided;  /* a pack in use has it */
    u8 attempts;  /* by the audit */
    u8 fresh;     /* loaded where we saw it, since the game last reloaded its textures */
};
constinit static Seen seen[SEEN_LIMIT]{};
constinit static u32 seen_count{};
constinit static std::atomic_flag seen_busy = ATOMIC_FLAG_INIT;
constinit static int copies_ready{};

static int is_loose(const char *name) {
    /* the interface and the colour maps have loaders of their own */
    return text_starts_with(name, "textures/") && !text_starts_with(name, "textures/gui/") &&
           !text_starts_with(name, "textures/ui/") && !text_starts_with(name, "textures/colormap/") &&
           wt_fs_validate_relative(name);
}

static int has_extension(const char *name, u32 length) {
    return length > 4 && (streq(name + length - 4, ".png") || streq(name + length - 4, ".tga"));
}

static void make_location(u32 location[LOCATION_WORDS], const char *name, int type) {
    zero(location, LOCATION_WORDS * sizeof(u32));
    reinterpret_cast<void (*)(void *, const char *, int)>(SEAM_ResourceLocation_ctor)(location, name, type);
}

/* the type is part of what the texture group finds an entry by */
static u8 location_type(const u32 *location, const char *name) {
    for (int type = 0; type < LOCATION_TYPES; type++) {
        u32 same[LOCATION_WORDS];
        make_location(same, name, type);
        if (!__builtin_memcmp(same + 1, location + 1, sizeof(same) - sizeof(u32))) {
            return static_cast<u8>(type);
        }
    }
    return ANY_TYPE;
}

static Seen *note(const char *name) {
    u32 i = 0;
    while (i < seen_count && !streq(seen[i].name, name)) {
        i++;
    }
    if (i == seen_count) {
        const u32 bytes = text_len(name) + 1;
        char *copy = i < SEEN_LIMIT ? static_cast<char *>(s->host.heap_alloc(bytes)) : nullptr;
        if (!copy) {
            return nullptr;
        }
        cp(copy, name, bytes);
        seen[i] = {copy, 0, ANY_TYPE, 0, 0, 0};
        seen_count = i + 1;
    }
    return &seen[i];
}

void pack_loose_texture_seen(const void *location, u32 from_pack) {
    const char *name = location ? *static_cast<const char *const *>(location) : nullptr;
    if (!name || !s || !is_loose(name) || seen_busy.test_and_set(std::memory_order_acquire)) {
        return;
    }
    if (Seen *entry = note(name)) {
        if (entry->type == ANY_TYPE) {
            entry->type = location_type(static_cast<const u32 *>(location), name);
        }
        entry->from_pack = from_pack;
        entry->fresh = 1;
    }
    seen_busy.clear(std::memory_order_release);
}

/* a file inside a downloaded pack, written out for the native loader (once per pack version and launch) */
static int write_copy(const char *source, char *path, u32 capacity) {
    char name[32];
    static const char digits[] = "0123456789abcdef";
    u32 hash = 2166136261u;
    for (const char *at = source; *at; at++) {
        hash = (hash ^ static_cast<u8>(*at)) * 16777619u;
    }
    /* the pack's key, then the file within it */
    cp(name, source + sizeof(packed) - 1, 16);
    name[16] = '_';
    for (u32 i = 0; i < 8; i++) {
        name[17 + i] = digits[(hash >> (28 - i * 4)) & 15];
    }
    cp(name + 25, ".3dst", 6);
    if (!copies_ready) {
        wt_fs_delete_tree(copies);
        if (!wt_fs_mkdirs(copies)) {
            return 0;
        }
        copies_ready = 1;
    }
    if (!wt_fs_join(path, capacity, copies, name)) {
        return 0;
    }
    u8 *bytes = nullptr;
    u32 length = 0;
    if (pack_asset_read_file(source, &bytes, &length) != 1) {
        return 0;
    }
    long long present = 0;
    int ok = wt_fs_file_exists(path) && wt_fs_file_size(path, &present) && present == static_cast<long long>(length);
    if (!ok) {
        WtFsFile file;
        u32 written = 0;
        wt_fs_delete_file(path);
        if (wt_fs_create_file(path, length) && wt_fs_open_file(path, 1, &file)) {
            ok = wt_fs_write(&file, 0, bytes, length, &written) && written == length;
            wt_fs_close_file(&file);
        }
        if (!ok) {
            wt_fs_delete_file(path);
        }
    }
    s->host.heap_free(bytes);
    return ok;
}

static int native_has(void *pack, const char *name) {
    NativeGstdString text;
    native_string_construct(&text, name);
    const int found = reinterpret_cast<int (*)(void *, void *)>(SEAM_ResourcePack_hasResource)(pack, &text);
    native_string_release(&text);
    return found;
}

static void *resource_manager(void *game) {
    return game ? reinterpret_cast<void *(*)(void *)>(SEAM_MinecraftGame_getResourcePackManager)(game) : nullptr;
}

static int loose_file(const char *source) {
    const u32 end = text_len(source);
    return end >= 6 && streq(source + end - 5, ".3dst");
}

/* whether one of the game's own packs above that place in the stacks has the file */
static int native_above(const ResourcePackManagerView *view, u32 category, u32 position, const char *name) {
    for (u32 at = 0; at <= category; at++) {
        const WorldPackStackEntry *entries;
        const u32 count = world_pack_stack_entries(view->stacks[at], &entries);
        for (u32 i = 0; i < count && (at < category || i < position); i++) {
            if (!server_pack_resources_contains(entries[i].pack) && native_has(entries[i].pack, name)) {
                return 1;
            }
        }
    }
    return 0;
}

/* the file a downloaded or added pack has for a texture. The server's packs come first, whatever else is installed; an added
   one yields to a pack of the game's own above it */
static int find_in_packs(const char *resource, char *source, u32 capacity) {
    char name[WT_FS_MAX_PATH];
    if (!resource || !is_loose(resource) || !s || !s->host.minecraft_game) {
        return 0;
    }
    u32 length = text_len(resource);
    if (length + 5 > sizeof(name)) {
        return 0;
    }
    cp(name, resource, length + 1);
    if (!has_extension(name, length)) {
        cp(name + length, ".png", 5);
    }
    u32 position = 0;
    while (void *pack = server_pack_resources_in_use(&position)) {
        if (server_pack_resources_path(pack, name, source, capacity) && loose_file(source)) {
            return 1;
        }
    }
    void *manager = resource_manager(s->host.minecraft_game);
    if (!manager) {
        return 0;
    }
    /* asking a native pack opens files, and a change of packs asks for every texture there is while the game stands still:
       first whether an added pack has it at all, which is known, and only then the packs above that one */
    const ResourcePackManagerView *view = resource_pack_manager_view(manager);
    for (u32 category = 0; category < RESOURCE_PACK_STACK_VANILLA; category++) {
        const WorldPackStackEntry *entries;
        const u32 count = world_pack_stack_entries(view->stacks[category], &entries);
        for (u32 i = 0; i < count; i++) {
            if (server_pack_resources_contains(entries[i].pack) &&
                server_pack_resources_path(entries[i].pack, name, source, capacity)) {
                return loose_file(source) && !native_above(view, category, i, name);
            }
        }
    }
    return 0;
}

static int copy_for_native(const char *source, char *path, u32 capacity) {
    const u32 end = source && path ? text_len(source) : 0;
    if (end < 6 || !streq(source + end - 5, ".3dst")) {
        return 0;
    }
    const int inside = end > sizeof(packed) + 64 && text_starts_with(source, packed);
    if (inside ? !write_copy(source, path, capacity) : !wt_fs_copy_text(path, capacity, source)) {
        return 0;
    }
    /* the native loader puts .3dst in place of the extension itself */
    cp(path + text_len(path) - 5, ".png", 5);
    return 1;
}

/* what texture::prepare goes by before it uploads: at least one image with pixels */
static int holds_image(const void *container) {
    const u8 *view = static_cast<const u8 *>(container);
    const u8 *begin = *reinterpret_cast<const u8 *const *>(view);
    const u8 *end = *reinterpret_cast<const u8 *const *>(view + 4);
    return begin && begin != end && static_cast<const UiImageContainerView *>(container)->loaded &&
           *reinterpret_cast<const u32 *>(begin + 8);
}

static int load_natively(const char *source, void *container) {
    char path[WT_FS_MAX_PATH];
    void *platform = reinterpret_cast<void *(*)()>(SEAM_AppPlatform_singleton)();
    if (!platform || !copy_for_native(source, path, sizeof(path))) {
        return 0;
    }
    u32 text = 0, scratch = 0;
    reinterpret_cast<void (*)(void *, const char *, void *)>(SEAM_StrCtor)(&text, path, &scratch);
    const int result =
        reinterpret_cast<int (*)(void *, void *, void *)>(SEAM_Texture3DS_load3DST)(platform, &text, container);
    reinterpret_cast<void (*)(void *)>(SEAM_StrDtor)(&text);
    return result && holds_image(container);
}

static int load_ourselves(const char *source, void *container) {
    u8 *bytes = nullptr;
    u32 length = 0;
    if (pack_asset_read_file(source, &bytes, &length) != 1) {
        return 0;
    }
    PackTexture image{};
    int loaded = pack_texture_decode_3dst(bytes, length, &image);
    s->host.heap_free(bytes);
    if (loaded) {
        loaded = pack_image_texture_upload(&image, container);
        pack_texture_release(&image);
    }
    return loaded && holds_image(container);
}

int pack_loose_texture_load(const void *location, void *container) {
    char source[WT_FS_MAX_PATH];
    const char *resource = location ? *static_cast<const char *const *>(location) : nullptr;
    if (!container || !resource || !find_in_packs(resource, source, sizeof(source))) {
        return 0;
    }
    int way = 0;
    /* our own first: it only reads the pack. The game's loader needs a copy on the SD card */
    if (load_ourselves(source, container)) {
        way = 2;
    } else if (load_natively(source, container)) {
        way = 1;
    }
    if (way) {
        pack_loose_texture_seen(location, resource_pack_joaat_hash(source) | 1u);
    }
    DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO, diagnostic_pack_loose_texture_loaded(resource, source, way));
    return way;
}

static void *entry_of(void *group, const char *name, int type) {
    u32 location[LOCATION_WORDS];
    make_location(location, name, type);
    void *entry = reinterpret_cast<void *(*)(void *, const u32 *)>(SEAM_TextureGroup_getTexture)(group, location);
    /* the group itself, or nothing that is an address: not loaded */
    return entry == group || reinterpret_cast<u32>(entry) < SEAM_Process_imageBase ? nullptr : entry;
}

/* the loaded texture of that name, whichever kind of location it goes by */
static void *loaded_entry(void *group, Seen *texture) {
    if (texture->type != ANY_TYPE) {
        return entry_of(group, texture->name, texture->type);
    }
    for (int type = 0; type < LOCATION_TYPES; type++) {
        if (void *entry = entry_of(group, texture->name, type)) {
            texture->type = static_cast<u8>(type);
            return entry;
        }
    }
    return nullptr;
}

static int created(const void *entry) {
    return reinterpret_cast<int (*)(const void *)>(SEAM_TextureBase_isCreated)(entry);
}

/* forgets the image, in video memory too, so that the next use loads it anew */
static void drop_image(void *entry, const char *name) {
    const int before = created(entry);
    reinterpret_cast<void (*)(void *)>(SEAM_ManagedTexture3DS_softUnload)(entry);
    const int kept = created(entry);
    if (kept) {
        reinterpret_cast<void (*)(void *)>(SEAM_Texture3DS_releaseGpuResources)(entry);
    }
    DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO,
                          diagnostic_pack_loose_texture_dropped(name, before != 0, kept != 0, created(entry) != 0));
}

static void note_pack_files(void *pack) {
    const char *file;
    for (u32 at = 0; (file = server_pack_resources_file(pack, at)); at++) {
        char name[WT_FS_MAX_PATH];
        const u32 length = text_len(file);
        if (length < 6 || length >= sizeof(name) || !streq(file + length - 5, ".3dst")) {
            continue;
        }
        cp(name, file, length - 5);
        name[length - 5] = 0;
        if (is_loose(name)) {
            note(name);
        }
    }
}

void pack_loose_textures_reloading() {
    for (u32 i = 0; i < seen_count; i++) {
        seen[i].fresh = 0;
    }
}

void pack_loose_textures_changed(void *game) {
    const u32 started = diagnostic_clock_milliseconds();
    void *group = game ? static_cast<MinecraftGameView *>(game)->textures : nullptr;
    if (!group) {
        return;
    }
    if (!seen_busy.test_and_set(std::memory_order_acquire)) {
        u32 position = 0;
        while (void *pack = server_pack_resources_in_use(&position)) {
            note_pack_files(pack);
        }
        seen_busy.clear(std::memory_order_release);
    }
    u32 dropped = 0, position = 0;
    const bool serving = server_pack_resources_in_use(&position) != nullptr;
    for (u32 i = 0; i < seen_count; i++) {
        char source[WT_FS_MAX_PATH];
        Seen *texture = &seen[i];
        texture->provided = find_in_packs(texture->name, source, sizeof(source)) != 0;
        texture->attempts = 0;
        if (!texture->provided && !texture->from_pack) {
            continue;
        }
        /* a server's pack is kept by its contents: that same file is loaded already */
        if (serving && texture->fresh && texture->provided && texture->from_pack == (resource_pack_joaat_hash(source) | 1u)) {
            continue;
        }
        texture->from_pack = 0;
        if (void *entry = loaded_entry(group, texture)) {
            drop_image(entry, texture->name);
            dropped++;
        }
    }
    DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO, diagnostic_pack_loose_textures_changed(seen_count, dropped, diagnostic_clock_milliseconds() - started));
}

void pack_loose_textures_audit(void *game) {
    constinit static u32 cursor{};
    u32 position = 0;
    void *group = game ? static_cast<MinecraftGameView *>(game)->textures : nullptr;
    if (!group || !seen_count || !resource_lifecycle_ready() || !server_pack_resources_in_use(&position)) {
        return;
    }
    for (u32 looked = 0, checked = 0; looked < seen_count && checked < AUDIT_A_FRAME; looked++) {
        Seen *texture = &seen[cursor++ % seen_count];
        if (!texture->provided || texture->from_pack || texture->attempts >= AUDIT_ATTEMPTS) {
            continue;
        }
        checked++;
        void *entry = loaded_entry(group, texture);
        if (!entry || !created(entry)) {
            continue; /* its first use will load the pack's */
        }
        /* on screen, or about to be, and not the pack's */
        reinterpret_cast<void (*)()>(SEAM_nngxWaitCmdlistDone)();
        drop_image(entry, texture->name);
        if (++texture->attempts > 1) {
            /* dropping it brought the old one back: put ours in its place */
            void *container = reinterpret_cast<void *(*)(void *)>(SEAM_Texture_getImageContainer)(entry);
            u32 location[LOCATION_WORDS];
            make_location(location, texture->name, texture->type);
            if (container && reinterpret_cast<u32>(container) >= SEAM_Process_imageBase &&
                pack_loose_texture_load(location, container)) {
                reinterpret_cast<void (*)(void *)>(SEAM_Texture_flush)(entry);
            }
        }
        DIAGNOSTIC_IF_ENABLED(NET_LOG_INFO, diagnostic_pack_loose_texture_audit(texture->name, texture->attempts,
                                                                              texture->from_pack, created(entry) != 0));
        return;
    }
}
