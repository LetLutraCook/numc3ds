#include <3ds/types.h>
#include "terrain_vertex_order.h"
#include "../state.h"
#include "../rt.h"

/* the gpu reads vertices from memory in short bursts, so vertices that are drawn together have to lie together. the
   index lists are sorted by place and direction after the vertices were written, which leaves them scattered. this
   moves every vertex to where it is first drawn. the lists keep their order, so the picture is the same */

enum : u32 {
    TESS_STRIDE = 0x38,
    TESS_VERTEX_COUNT = 0xE4,
    TESS_DEFERRED = 0xEC,
    TESS_VERTICES = 0x110,
    TESS_VERTEX_BYTES = 0x114,
    FACE_LISTS = 7,
    MAX_STRIDE = 64,
    MAX_VERTICES = 0xFFFF,
    UNPLACED = 0xFFFF,
};

struct IndexList {
    u16 *data;
    u32 bytes, capacity;
};

template <typename T> static T field(const void *base, u32 offset) {
    return *reinterpret_cast<const T *>(static_cast<const u8 *>(base) + offset);
}

void terrain_vertex_order_apply(void *tessellator) {
    const u8 *tess = static_cast<const u8 *>(tessellator);
    if (!tess || !tess[0xE8] || tess[0xE9] != 1 || tess[0xD1] || tess[0xD2]) {
        return;
    }
    const u8 *deferred = field<const u8 *>(tess, TESS_DEFERRED);
    u8 *vertices = field<u8 *>(tess, TESS_VERTICES);
    const u32 count = field<u32>(tess, TESS_VERTEX_COUNT), stride = field<u32>(tess, TESS_STRIDE);
    if (!deferred || !vertices || !count || count > MAX_VERTICES || !stride || stride > MAX_STRIDE ||
        count > field<u32>(tess, TESS_VERTEX_BYTES) / stride) {
        return;
    }
    /* the native completion step appends the pending face lists to the first one */
    IndexList lists[FACE_LISTS + 1];
    for (u32 i = 0; i < FACE_LISTS + 1; i++) {
        lists[i] = field<IndexList>(deferred, i * 0x10);
        if (lists[i].bytes > lists[i].capacity || (lists[i].bytes && !lists[i].data)) {
            return;
        }
        for (u32 at = 0; at < lists[i].bytes / sizeof(u16); at++) {
            if (lists[i].data[at] >= count) {
                return;
            }
        }
    }
    u16 *places = static_cast<u16 *>(s->host.heap_alloc(count * sizeof(u16)));
    if (!places) {
        return;
    }
    for (u32 i = 0; i < count; i++) {
        places[i] = UNPLACED;
    }
    u32 next = 0;
    for (const IndexList &list : lists) {
        for (u32 at = 0; at < list.bytes / sizeof(u16); at++) {
            u16 &place = places[list.data[at]];
            if (place == UNPLACED) {
                place = static_cast<u16>(next++);
            }
            list.data[at] = place;
        }
    }
    for (u32 i = 0; i < count; i++) {
        if (places[i] == UNPLACED) {
            places[i] = static_cast<u16>(next++);
        }
    }
    /* each swap puts one vertex in its final place */
    for (u32 i = 0; i < count; i++) {
        while (places[i] != i) {
            const u32 to = places[i];
            u8 moved[MAX_STRIDE];
            cp(moved, vertices + to * stride, stride);
            cp(vertices + to * stride, vertices + i * stride, stride);
            cp(vertices + i * stride, moved, stride);
            places[i] = places[to];
            places[to] = static_cast<u16>(to);
        }
    }
    s->host.heap_free(places);
}
