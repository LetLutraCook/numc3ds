#include "pack_image_texture.h"
#include "conversion/pack_asset_reader.h"
#include "conversion/pack_texture.h"
#include "../hook_manager.h"
#include "../state.h"
#include "../util/string_util.h"

/* the native loader only opens the .3dst next to an image name. Downloaded packs are converted, but packs placed on the
   SD card may hold plain images, which left their mobs and other single textures black */
constinit static NuMC3DS_Hook load_hook{};

enum {
    NATIVE_RGBA8 = 0x1C,
    TEXTURE_USAGE = 8,
    PIXEL_LOCATION = 0x10000,
    PIXEL_USAGE = 0x101,
};

struct NativeDescription {
    u32 words[7];
};

struct NativeStorageDescription {
    u32 words[6];
    u32 width;
    u32 height;
    u32 mip_count;
    u32 reserved24[4];
};

static_assert(sizeof(NativeStorageDescription) == 0x34);
static_assert(offsetof(NativeStorageDescription, mip_count) == 0x20);

static int plain_image(const char *path) {
    const u32 length = path ? text_len(path) : 0;
    if (length <= 10 || __builtin_memcmp(path, "sdmc:/", 6)) {
        return 0;
    }
    const char *extension = path + length - 4;
    return streq(extension, ".png") || streq(extension, ".tga");
}

int pack_image_texture_upload(const PackTexture *image, void *container) {
    const u32 width = pack_texture_storage_dimension(image->width);
    const u32 height = pack_texture_storage_dimension(image->height);
    u8 *pixels = static_cast<u8 *>(reinterpret_cast<void *(*)(u32, u32, u32, u32)>(
        SEAM_RenderDevice_allocateGraphicsResource)(PIXEL_LOCATION, PIXEL_USAGE, 0, width * height * 4u));
    if (!pixels) {
        return 0;
    }
    for (u32 y = 0; y < height; y += 8) {
        pack_texture_tile_rows(image, width, height, y, pixels + y * width * 4u);
    }
    NativeDescription description;
    NativeStorageDescription storage;
    reinterpret_cast<void (*)(void *, u32, u32, u32, u32, u32)>(SEAM_TextureDescription_ctor)(
        &description, width, height, NATIVE_RGBA8, 1, 0);
    reinterpret_cast<void (*)(void *, const void *, u32)>(SEAM_TextureDescription_toStorage)(&storage, &description,
                                                                                            TEXTURE_USAGE);
    storage.width = image->width;
    storage.height = image->height;
    storage.mip_count = 1;
    /* the container owns the pixels from here on */
    reinterpret_cast<void (*)(void *, const void *, void *)>(SEAM_TextureContainer_setImage)(container, &storage,
                                                                                            pixels);
    return 1;
}

static int load_texture(void *platform, const char **path, void *container) {
    int result = reinterpret_cast<int (*)(void *, const char **, void *)>(load_hook.trampoline)(platform, path,
                                                                                               container);
    if (result || !path || !container || !plain_image(*path)) {
        return result;
    }
    u8 *bytes = nullptr;
    u32 length = 0;
    if (pack_asset_read_file(*path, &bytes, &length) != 1) {
        return 0;
    }
    PackTexture image;
    int loaded = pack_texture_decode_image(bytes, length, &image);
    s->host.heap_free(bytes);
    if (loaded) {
        loaded = pack_image_texture_upload(&image, container);
        pack_texture_release(&image);
    }
    return loaded;
}

int pack_image_texture_install() {
    return hook_install_pair(&load_hook, SEAM_Texture3DS_load3DST, load_texture, 0xE92D43F0u, 0xE24DDF67u);
}
