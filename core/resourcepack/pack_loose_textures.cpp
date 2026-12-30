#include "pack_loose_textures.h"
#include "conversion/pack_asset_reader.h"
#include "game_views.h"
#include "native_string.h"
#include "resource_pack_manager_view.h"
#include "server_pack_resources.h"
#include "world_pack_selection.h"
#include "../state.h"
#include "../util/string_util.h"
#include "../world_transfer/world_transfer_fs.h"

/* A pack's atlases get a location of their own, so the game sees that they changed and loads them. A texture opened by
   itself keeps its name (textures/entity/cow/cow) whatever pack it is from: an image that is already loaded stays, and
   a downloaded pack's files have no SD path of their own for the native loader. Both are taken care of here. */

static const char copies[] = "sdmc:/Minecraft 3DS/cache/resourcepacks/loose";
static const char packed[] = "numpack:/";

enum { LOADED_LIMIT = 512, LOCATION_WORDS = 5 };
/* names of the images that came from a pack, to be dropped when the packs change */
struct Loaded {
    u32 count;
    char *names[LOADED_LIMIT];
};
constinit static Loaded loaded{};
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

static void remember(const char *name) {
    for (u32 i = 0; i < loaded.count; i++) {
        if (streq(loaded.names[i], name)) {
            return;
        }
    }
    const u32 bytes = text_len(name) + 1;
    char *copy = loaded.count < LOADED_LIMIT ? static_cast<char *>(s->host.heap_alloc(bytes)) : nullptr;
    if (copy) {
        cp(copy, name, bytes);
        loaded.names[loaded.count++] = copy;
    }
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

int pack_loose_texture_path(const char *resource, char *path, u32 capacity) {
    char name[WT_FS_MAX_PATH], source[WT_FS_MAX_PATH];
    if (!resource || !path || !is_loose(resource) || !s || !s->host.minecraft_game) {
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
    void *manager = resource_manager(s->host.minecraft_game);
    if (!manager) {
        return 0;
    }
    for (u32 category = 0; category < RESOURCE_PACK_STACK_VANILLA; category++) {
        const WorldPackStackEntry *entries;
        const u32 count = world_pack_stack_entries(resource_pack_manager_view(manager)->stacks[category], &entries);
        for (u32 i = 0; i < count; i++) {
            void *pack = entries[i].pack;
            if (!server_pack_resources_contains(pack)) {
                /* one of the game's own packs is above: its texture, the native way */
                if (native_has(pack, name)) {
                    return 0;
                }
                continue;
            }
            if (!server_pack_resources_path(pack, name, source, sizeof(source))) {
                continue;
            }
            const u32 end = text_len(source);
            if (end < 6 || !streq(source + end - 5, ".3dst")) {
                return 0;
            }
            const int inside = end > sizeof(packed) + 64 && text_starts_with(source, packed);
            if (inside ? !write_copy(source, path, capacity) : !wt_fs_copy_text(path, capacity, source)) {
                return 0;
            }
            cp(path + text_len(path) - 5, ".png", 5);
            remember(resource);
            return 1;
        }
    }
    return 0;
}

static void drop_image(void *group, const char *name) {
    u32 location[LOCATION_WORDS]{};
    reinterpret_cast<void (*)(void *, const char *, int)>(SEAM_ResourceLocation_ctor)(location, name, 0);
    void *entry = reinterpret_cast<void *(*)(void *, const u32 *)>(SEAM_TextureGroup_getTexture)(group, location);
    if (entry) {
        reinterpret_cast<void (*)(void *)>(SEAM_ManagedTexture3DS_softUnload)(entry);
    }
}

void pack_loose_textures_changed(void *game) {
    void *group = game ? static_cast<MinecraftGameView *>(game)->textures : nullptr;
    if (!group) {
        return;
    }
    for (u32 i = 0; i < loaded.count; i++) {
        drop_image(group, loaded.names[i]);
        s->host.heap_free(loaded.names[i]);
    }
    loaded.count = 0;
    void *manager = resource_manager(game);
    if (!manager) {
        return;
    }
    for (u32 category = 0; category < RESOURCE_PACK_STACK_VANILLA; category++) {
        const WorldPackStackEntry *entries;
        const u32 count = world_pack_stack_entries(resource_pack_manager_view(manager)->stacks[category], &entries);
        for (u32 i = 0; i < count; i++) {
            const char *file;
            for (u32 at = 0; (file = server_pack_resources_file(entries[i].pack, at)); at++) {
                char name[WT_FS_MAX_PATH];
                const u32 length = text_len(file);
                if (length < 6 || length >= sizeof(name) || !streq(file + length - 5, ".3dst")) {
                    continue;
                }
                cp(name, file, length - 5);
                name[length - 5] = 0;
                if (is_loose(name)) {
                    drop_image(group, name);
                }
            }
        }
    }
}
