#include "skin_png_import.h"
#include "skin_png_pixels.h"
#include "skin_wire.h"
#include "../resourcepack/conversion/pack_image.h"
#include "../util/string_util.h"
#include "../util/texture_3dst_format.h"
#include "../world_transfer/world_transfer_fs.h"
#include "../../state.h"

enum : u32 {
    PNG_MAX_BYTES = 256u * 1024u,
    PNG_HEADER_BYTES = 24u,
    TEXTURE_MAX_BYTES = sizeof(Texture3dstHeader) + SKIN_PNG_RGBA_LENGTH,
};

static u8 *read_file(const char *path, u32 max_bytes, u32 *length) {
    WtFsFile file;
    long long size = 0;
    if (!wt_fs_open_file(path, 0, &file)) {
        return nullptr;
    }
    u8 *bytes = nullptr;
    if (wt_fs_get_file_size(&file, &size) && size > 0 && size <= max_bytes) {
        bytes = static_cast<u8 *>(s->host.heap_alloc(static_cast<u32>(size)));
    }
    u32 read = 0;
    if (bytes && (!wt_fs_read(&file, 0, bytes, static_cast<u32>(size), &read) || read != static_cast<u32>(size))) {
        s->host.heap_free(bytes);
        bytes = nullptr;
    }
    wt_fs_close_file(&file);
    *length = read;
    return bytes;
}

static int file_matches(const char *path, const u8 *wanted, u32 length) {
    u32 stored_length = 0;
    u8 *stored = read_file(path, length, &stored_length);
    int same = stored && stored_length == length && __builtin_memcmp(stored, wanted, length) == 0;
    if (stored) {
        s->host.heap_free(stored);
    }
    return same;
}

static int write_file(const char *path, const u8 *bytes, u32 length) {
    WtFsFile file;
    u32 written = 0;
    wt_fs_delete_file(path);
    if (!wt_fs_create_file(path, static_cast<long long>(length)) || !wt_fs_open_file(path, 1, &file)) {
        return 0;
    }
    int ok = wt_fs_write(&file, 0, bytes, length, &written) && written == length;
    wt_fs_close_file(&file);
    if (!ok) {
        wt_fs_delete_file(path);
    }
    return ok;
}

static u32 big_endian(const u8 *bytes) {
    return static_cast<u32>(bytes[0]) << 24 | static_cast<u32>(bytes[1]) << 16 | static_cast<u32>(bytes[2]) << 8 |
           bytes[3];
}

/* checked before decoding, so a large picture in the folder costs nothing */
static int has_skin_size(const u8 *png, u32 length) {
    if (length < PNG_HEADER_BYTES || png[0] != 0x89u || png[1] != 'P' || png[2] != 'N' || png[3] != 'G') {
        return 0;
    }
    u32 height = big_endian(png + 20);
    return big_endian(png + 16) == SKIN_PNG_WIDTH && (height == 32u || height == SKIN_PNG_HEIGHT);
}

/* leaves the finished 64x64 pixels in rgba */
static int read_skin(const char *png_path, u8 *rgba, u32 *height) {
    u32 length = 0;
    u32 width = 0;
    u8 *decoded = nullptr;
    u8 *png = read_file(png_path, PNG_MAX_BYTES, &length);
    int ok = png && has_skin_size(png, length) && pack_image_decode(png, length, &decoded, &width, height);
    if (ok) {
        cp(rgba, decoded, width * *height * 4u);
    }
    if (decoded) {
        s->host.heap_free(decoded);
    }
    if (png) {
        s->host.heap_free(png);
    }
    return ok;
}

int skin_png_import(const char *png_path, const char *texture_path, int own_model, int *slim_arms) {
    u32 height = 0;
    u32 length = 0;
    *slim_arms = 0;
    u8 *rgba = static_cast<u8 *>(s->host.heap_alloc(SKIN_PNG_RGBA_LENGTH));
    u8 *texture = static_cast<u8 *>(s->host.heap_alloc(TEXTURE_MAX_BYTES));
    int ok = rgba && texture && read_skin(png_path, rgba, &height);
    if (ok && !own_model) {
        *slim_arms = height == SKIN_PNG_HEIGHT && skin_png_has_slim_arms(rgba);
        skin_png_normalize(rgba, height);
        height = SKIN_PNG_HEIGHT;
    }
    ok = ok && skin_wire_encode_3dst(rgba, SKIN_PNG_WIDTH, height, texture, TEXTURE_MAX_BYTES, &length) &&
         (file_matches(texture_path, texture, length) || write_file(texture_path, texture, length));
    if (texture) {
        s->host.heap_free(texture);
    }
    if (rgba) {
        s->host.heap_free(rgba);
    }
    return ok;
}
