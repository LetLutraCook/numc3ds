#include "terrain_spatial_order.h"
#include "chunk_layer_queue.h"
#include "../state.h"
#include "render_chunk_access.h"
#include "../seams.h"

enum {
    FACE_GROUPS = 7,
    ANY_SIDE = 6,
    BUCKETS = 64,
    QUAD_INDICES = 6,
    MAX_SCRATCH_BYTES = 64 * 1024,
    ALL_LAYERS = 10,
    LAYER_RANGES = 0x80,
    FACE_RANGES = 0xD0,
};

struct IndexSpan {
    u16 *data;
    unsigned count;
};

struct VertexBuffer {
    const u8 *vertices;
    unsigned count, stride;
};

static int read_list(const u8 *list, IndexSpan *span) {
    unsigned bytes = *reinterpret_cast<const unsigned *>(list + 4);
    span->data = *reinterpret_cast<u16 *const *>(list);
    span->count = bytes / sizeof(u16);
    return bytes <= *reinterpret_cast<const unsigned *>(list + 8) && !(bytes % (QUAD_INDICES * sizeof(u16))) &&
           (!bytes || (span->data && !(reinterpret_cast<unsigned>(span->data) & 1u)));
}

static unsigned read_spans(const u8 *header, int current, unsigned layer, IndexSpan *spans) {
    if (current == static_cast<int>(layer)) {
        unsigned count = 0;
        for (unsigned face = 0; face < FACE_GROUPS; face++) {
            if (!read_list(header + 0x10 + face * 0x10, &spans[face]) ||
                spans[face].count > MAX_SCRATCH_BYTES / sizeof(u16) - count) {
                return 0;
            }
            count += spans[face].count;
        }
        return count;
    }
    IndexSpan prefix;
    if (!read_list(header, &prefix)) {
        return 0;
    }
    const unsigned *range = reinterpret_cast<const unsigned *>(header + 0x80 + layer * 8);
    unsigned start = range[0], count = range[1];
    if (start > prefix.count || count > prefix.count - start || count > MAX_SCRATCH_BYTES / sizeof(u16) ||
        start % QUAD_INDICES || count % QUAD_INDICES || !count) {
        return 0;
    }
    spans[0] = (IndexSpan){prefix.data + start, count};
    for (unsigned face = 1; face < FACE_GROUPS; face++) {
        spans[face] = (IndexSpan){};
    }
    return count;
}

static unsigned quad_bucket(const VertexBuffer *vertices, const u16 *quad) {
    const float *first = reinterpret_cast<const float *>(vertices->vertices + quad[0] * vertices->stride);
    const float *last = reinterpret_cast<const float *>(vertices->vertices + quad[5] * vertices->stride);
    unsigned key = 0;
    for (unsigned axis = 0; axis < 3; axis++) {
        float cell = (first[axis] + last[axis]) * 0.125f;
        if (!__builtin_isfinite(cell)) {
            return BUCKETS;
        }
        unsigned coordinate = cell <= 0.0f ? 0 : cell >= 3.0f ? 3 : static_cast<unsigned>(cell);
        key |= (coordinate & 1u) << axis;
        key |= (coordinate & 2u) << (axis + 2);
    }
    return key;
}

static void order_spans(const VertexBuffer *vertices, IndexSpan *spans, u16 **scratch, unsigned capacity) {
    unsigned offsets[BUCKETS] = {};
    unsigned previous = 0;
    int sorted = 1;
    for (unsigned face = 0; face < FACE_GROUPS; face++) {
        const IndexSpan *span = &spans[face];
        for (unsigned index = 0; index < span->count; index += QUAD_INDICES) {
            const u16 *quad = span->data + index;
            for (unsigned vertex = 0; vertex < QUAD_INDICES; vertex++) {
                if (quad[vertex] >= vertices->count) {
                    return;
                }
            }
            unsigned key = quad_bucket(vertices, quad);
            if (key == BUCKETS) {
                return;
            }
            sorted &= key >= previous;
            previous = key;
            offsets[key] += QUAD_INDICES;
        }
    }
    if (sorted) {
        return;
    }
    if (!*scratch) {
        *scratch = static_cast<u16 *>(s->host.heap_alloc(capacity * sizeof(u16)));
        if (!*scratch) {
            return;
        }
    }
    unsigned cursor = 0;
    for (unsigned key = 0; key < BUCKETS; key++) {
        unsigned count = offsets[key];
        offsets[key] = cursor;
        cursor += count;
    }
    for (unsigned face = 0; face < FACE_GROUPS; face++) {
        const IndexSpan *span = &spans[face];
        for (unsigned index = 0; index < span->count; index += QUAD_INDICES) {
            const u16 *quad = span->data + index;
            unsigned key = quad_bucket(vertices, quad);
            cp(*scratch + offsets[key], quad, QUAD_INDICES * sizeof(u16));
            offsets[key] += QUAD_INDICES;
        }
    }
    cursor = 0;
    for (unsigned face = 0; face < FACE_GROUPS; face++) {
        IndexSpan *span = &spans[face];
        if (span->count) {
            cp(span->data, *scratch + cursor, span->count * sizeof(u16));
            cursor += span->count;
        }
    }
}

/* the native face list of a quad on a block border, by its real direction. everything else is seen from both sides */
static unsigned quad_face(const VertexBuffer *vertices, const u16 *quad) {
    /* negative and positive x, y, z */
    static const u8 lists[3][2] = {{4, 5}, {0, 1}, {2, 3}};
    const float *corners[3];
    for (unsigned i = 0; i < 3; i++) {
        corners[i] = reinterpret_cast<const float *>(vertices->vertices + quad[i] * vertices->stride);
    }
    for (unsigned axis = 0; axis < 3; axis++) {
        const float plane = corners[0][axis];
        if (corners[1][axis] != plane || corners[2][axis] != plane) {
            continue;
        }
        if (plane != static_cast<float>(static_cast<int>(plane))) {
            break;
        }
        const unsigned u = (axis + 1) % 3, v = (axis + 2) % 3;
        const float normal = (corners[1][u] - corners[0][u]) * (corners[2][v] - corners[0][v]) -
                             (corners[1][v] - corners[0][v]) * (corners[2][u] - corners[0][u]);
        return normal > 0.0f ? lists[axis][1] : normal < 0.0f ? lists[axis][0] : ANY_SIDE;
    }
    return ANY_SIDE;
}

/* Sorts a filed layer by direction first, then by place, and notes the range of each direction */
static void order_faces(const VertexBuffer *vertices, u8 *header, unsigned layer, u16 **scratch, unsigned capacity) {
    IndexSpan spans[FACE_GROUPS];
    const unsigned count = read_spans(header, -1, layer, spans);
    int *ranges = reinterpret_cast<int *>(header + FACE_RANGES + layer * FACE_GROUPS * 8);
    const int start = *reinterpret_cast<const int *>(header + LAYER_RANGES + layer * 8);
    u16 offsets[FACE_GROUPS * BUCKETS] = {};
    u16 *data = spans[0].data;
    int sorted = count != 0;
    for (unsigned index = 0; index < count && sorted; index += QUAD_INDICES) {
        for (unsigned vertex = 0; vertex < QUAD_INDICES; vertex++) {
            sorted &= data[index + vertex] < vertices->count;
        }
        const unsigned bucket = sorted ? quad_bucket(vertices, data + index) : static_cast<unsigned>(BUCKETS);
        sorted &= bucket != BUCKETS;
        if (sorted) {
            offsets[quad_face(vertices, data + index) * BUCKETS + bucket] += QUAD_INDICES;
        }
    }
    if (sorted && !*scratch) {
        *scratch = static_cast<u16 *>(s->host.heap_alloc(capacity * sizeof(u16)));
    }
    if (!sorted || !*scratch) {
        /* unsorted faces have to be drawn from every side */
        for (unsigned face = 0; face < FACE_GROUPS; face++) {
            ranges[face * 2] = start;
            ranges[face * 2 + 1] = face == ANY_SIDE ? static_cast<int>(count) : 0;
        }
        return;
    }
    unsigned cursor = 0;
    for (unsigned face = 0; face < FACE_GROUPS; face++) {
        ranges[face * 2] = start + static_cast<int>(cursor);
        for (unsigned bucket = 0; bucket < BUCKETS; bucket++) {
            u16 *offset = &offsets[face * BUCKETS + bucket];
            const unsigned size = *offset;
            *offset = static_cast<u16>(cursor);
            cursor += size;
        }
        ranges[face * 2 + 1] = start + static_cast<int>(cursor) - ranges[face * 2];
    }
    for (unsigned index = 0; index < count; index += QUAD_INDICES) {
        u16 *offset =
            &offsets[quad_face(vertices, data + index) * BUCKETS + quad_bucket(vertices, data + index)];
        cp(*scratch + *offset, data + index, QUAD_INDICES * sizeof(u16));
        *offset = static_cast<u16>(*offset + QUAD_INDICES);
    }
    cp(data, *scratch, count * sizeof(u16));
}

void terrain_spatial_order_apply(void *chunk) {
    const u8 *builder = static_cast<const u8 *>(static_cast<const RenderChunkView *>(chunk)->builder);
    const u8 *block_tess = builder ? *reinterpret_cast<const u8 *const *>(builder + 0x14) : nullptr;
    const u8 *tess = block_tess ? *reinterpret_cast<const u8 *const *>(block_tess + 0x2EC) : nullptr;
    if (!tess || !tess[0xE8] || tess[0xE9] != 1 || tess[0xD1] || tess[0xD2] ||
        *reinterpret_cast<const u8 *const *>(tess + 0xEC) != builder + 0x50) {
        return;
    }
    VertexBuffer vertices = {*reinterpret_cast<const u8 *const *>(tess + 0x110),
                             *reinterpret_cast<const unsigned *>(tess + 0xE4),
                             *reinterpret_cast<const unsigned *>(tess + 0x38)};
    if (!vertices.vertices || reinterpret_cast<unsigned>(vertices.vertices) & 3u || vertices.stride < 12 ||
        vertices.stride & 3u || !vertices.count ||
        vertices.count > *reinterpret_cast<const unsigned *>(tess + 0x114) / vertices.stride) {
        return;
    }
    u8 *header = const_cast<u8 *>(builder) + 0x50;
    int current = *reinterpret_cast<const s8 *>(tess + 0xFC);
    /* choosing an empty layer files the face lists of the current one, so its quads can change lists */
    if (current >= 0 && terrain_leaf_layer(static_cast<unsigned>(current))) {
        unsigned empty = 0;
        while (empty < ALL_LAYERS && chunk_layer_queue_count(builder, empty)) {
            empty++;
        }
        if (empty == ALL_LAYERS) {
            return;
        }
        reinterpret_cast<void (*)(const void *, int)>(SEAM_Tessellator_selectIndexLayer)(tess,
                                                                                        static_cast<int>(empty));
        current = static_cast<int>(empty);
    }
    /* these combined alpha-tested layers render every face and write depth */
    static const u8 layers[] = {5, 6, 8};
    IndexSpan spans[FACE_GROUPS];
    unsigned maximum = 0;
    for (unsigned i = 0; i < sizeof(layers); i++) {
        unsigned layer = layers[i];
        if (!reinterpret_cast<const u8 *>(SEAM_RenderChunk_mergedLayers)[layer] ||
            !chunk_layer_queue_count(builder, layer)) {
            continue;
        }
        unsigned count = read_spans(header, current, layer, spans);
        maximum = count > maximum ? count : maximum;
    }
    if (!maximum) {
        return;
    }
    u16 *scratch = nullptr;
    for (unsigned i = 0; i < sizeof(layers); i++) {
        unsigned layer = layers[i];
        if (reinterpret_cast<const u8 *>(SEAM_RenderChunk_mergedLayers)[layer] &&
            chunk_layer_queue_count(builder, layer) && read_spans(header, current, layer, spans)) {
            if (terrain_leaf_layer(layer)) {
                order_faces(&vertices, header, layer, &scratch, maximum);
            } else {
                order_spans(&vertices, spans, &scratch, maximum);
            }
        }
    }
    if (scratch) {
        s->host.heap_free(scratch);
    }
}
