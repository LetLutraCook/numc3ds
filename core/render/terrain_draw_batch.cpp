#include "terrain_draw_batch.h"
#include "terrain_direct_draw.h"
#include "held_light.h"
#include "terrain_mesh_culling.h"
#include "terrain_spatial_order.h"
#include "../hook_manager.h"
#include "../seams.h"
#include "../settings/video_settings.h"
#include "../../diagnostics/terrain_render_timing.h"
#include "../../diagnostics/sd_logger.h"

enum {
    CHUNK_MESH = 0x6C,
    MESH_PRIMITIVE = 0x54,
    QUADS = 1,
    FACE_RANGES = 0x1B0,
    MERGED_RANGES = 0x160,
    LAYER_STRIDE = 0x38,
    FACE_MASK = 0x3E0,
    LAYERS = 10,
    FACE_GROUPS = 7,
    ANY_SIDE = 6,
    MAX_RANGE = 0x7FFFFFFF,
    MAX_CULL_GAP_INDICES = 16 * 6,
    ALL_FINE_VISIBLE = (1u << TERRAIN_FINE_PER_CLUSTER) - 1,
};

using EmitFaces = void (*)(void *, int, int, void *, void *, void *);

struct Batch {
    void *chunk, *material, *texture, *second_texture;
    unsigned start, count;
    bool timing;
};

constinit static NuMC3DS_Hook emit_hook{};

static int whole_quads(unsigned indices) {
    /* the inverse of three modulo 2^32 tests divisibility without integer division */
    return !(indices & 1u) && (indices >> 1) * 0xAAAAAAABu <= 0x55555555u;
}

static unsigned quad_offset(unsigned indices) {
    /* selected ranges have six indices per quad, so division by three is exact */
    return (indices >> 1) * 0xAAAAAAABu;
}

static void flush(Batch *batch) {
    if (batch->count) {
        if (batch->timing) {
            terrain_render_timing_draw(batch->count);
        }
        terrain_direct_draw(static_cast<unsigned char *>(batch->chunk) + CHUNK_MESH, batch->material, batch->texture,
                            batch->second_texture, batch->start, batch->count);
        batch->count = 0;
    }
}

static void append_range(Batch *batch, unsigned start, unsigned count) {
    if (batch->count && batch->start + batch->count != start) {
        flush(batch);
    }
    if (!batch->count) {
        batch->start = start;
    }
    batch->count += count;
}

static void native_emit(void *chunk, int layer, int fog, void *material, void *texture, void *second_texture) {
    terrain_direct_draw_forget();
    reinterpret_cast<EmitFaces>(emit_hook.trampoline)(chunk, layer, fog, material, texture, second_texture);
}

/* The two-sided materials have no one-sided or solid version, so these places of the chip are changed in the commands
   themselves. All that is drawn between begin and end is changed. Solid leaves far away need no back sides: nothing shows
   through them */
static u32 *&command_end = *reinterpret_cast<u32 **>(SEAM_GpuCommands_writePointer);

struct LeafRegister {
    u16 number;
    u32 value;
};
/* leave out the back, no test for holes, no mixing with what is behind */
static constexpr LeafRegister LEAF_REGISTERS[] = {{0x40, 2}, {0x104, 0}, {0x101, 0x01010000}};
enum { LEAF_CULLING = 1, LEAF_SOLID = 6, LEAF_REGISTER_COUNT = 3, WHOLE_REGISTER = 0xF << 16 };

/* what the material of the leaves drawn last wants there, and which of them it has set in this pass */
constinit static u32 leaf_material[LEAF_REGISTER_COUNT]{};
constinit static unsigned leaf_known{};
constinit static const void *leaf_material_of{};

struct LeafLook {
    u32 *start, *drawn;
    unsigned changes;
};

static void set_registers(unsigned which, bool changed) {
    for (unsigned i = 0; i < LEAF_REGISTER_COUNT; i++) {
        if (which >> i & 1u) {
            command_end[0] = changed ? LEAF_REGISTERS[i].value : leaf_material[i];
            command_end[1] = LEAF_REGISTERS[i].number | WHOLE_REGISTER;
            command_end += 2;
        }
    }
}

static LeafLook leaf_look_begin(const void *material, unsigned changes) {
    if (leaf_material_of != material) {
        leaf_material_of = material;
        leaf_known = 0;
    }
    u32 *start = command_end;
    set_registers(changes & leaf_known, true);
    return {start, command_end, changes};
}

static void leaf_look_end(const LeafLook &look) {
    if (command_end == look.drawn) {
        command_end = look.start;
        return;
    }
    /* a command is a value, a header and more values, in pairs. the values go to one place or to places in a row */
    for (u32 *at = look.drawn; at < command_end;) {
        const u32 first = at[1] & 0xFFFFu, extra = at[1] >> 20 & 0x7FFu, row = at[1] >> 31 ? extra : 0;
        for (unsigned i = 0; i < LEAF_REGISTER_COUNT; i++) {
            const u32 place = LEAF_REGISTERS[i].number - first;
            if (place <= row) {
                u32 *value = place ? at + 1 + place : at;
                leaf_material[i] = *value;
                leaf_known |= 1u << i;
                if (look.changes >> i & 1u) {
                    *value = LEAF_REGISTERS[i].value;
                }
            }
        }
        at += 2 + ((extra + 1u) & ~1u);
    }
    set_registers(look.changes & leaf_known, false);
}

void terrain_draw_batch_begin_pass() {
    leaf_material_of = nullptr;
}

/* Adjacent selected ranges share their material, textures, mesh and index buffer */
static void emit(void *chunk, int layer, int fog, void *material, void *texture, void *second_texture) {
    held_light_section(chunk);
    unsigned char *bytes = static_cast<unsigned char *>(chunk);
    if (static_cast<unsigned>(layer) >= LAYERS || bytes[CHUNK_MESH + MESH_PRIMITIVE] != QUADS) {
        native_emit(chunk, layer, fog, material, texture, second_texture);
        return;
    }
    int merged = reinterpret_cast<const unsigned char *>(SEAM_RenderChunk_mergedLayers)[layer] != 0;
    int timing = sd_logger_enabled();
    TerrainMeshCull cull;
    int culling = terrain_mesh_culling_begin(chunk, static_cast<unsigned>(layer), material, &cull);
    const bool leaves =
        terrain_leaf_layer(static_cast<unsigned>(layer)) && video_settings_get(VIDEO_LEAF_FACE_CULLING);
    const bool by_face = !merged || leaves,
               solid = leaves && terrain_leaf_solid(chunk),
               fronts_only = leaves && (solid || terrain_leaf_fronts_only(chunk));
    if (!by_face && !culling) {
        if (timing) {
            int count = *reinterpret_cast<const int *>(bytes + MERGED_RANGES + layer * 8 + 4);
            if (count > 0) {
                terrain_render_timing_pass(static_cast<unsigned>(count), TERRAIN_TIMING_NATIVE);
                terrain_render_timing_draw(static_cast<unsigned>(count));
            }
        }
        native_emit(chunk, layer, fog, material, texture, second_texture);
        return;
    }
    const int *ranges = reinterpret_cast<const int *>(
        bytes + (by_face ? FACE_RANGES + layer * LAYER_STRIDE : MERGED_RANGES + layer * 8));
    /* the mask leaves out the sides that face away */
    unsigned mask = !by_face                 ? 1u
                    : leaves && !fronts_only ? ~0u
                                             : *reinterpret_cast<const unsigned *>(bytes + FACE_MASK);
    mask &= (1u << FACE_GROUPS) - 1;
    unsigned indices = culling ? cull.indices : static_cast<int>(MAX_RANGE);
    unsigned requested = 0;
    for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
        unsigned face = static_cast<unsigned>(__builtin_ctz(remaining));
        int start = ranges[face * 2], count = ranges[face * 2 + 1];
        if (count > 0 && (start < 0 || static_cast<unsigned>(start) > indices ||
             static_cast<unsigned>(count) > indices - static_cast<unsigned>(start) ||
             !whole_quads(static_cast<unsigned>(start)) || !whole_quads(static_cast<unsigned>(count)))) {
            native_emit(chunk, layer, fog, material, texture, second_texture);
            return;
        }
        if (timing && count > 0) {
            requested += static_cast<unsigned>(count);
        }
    }
    if (timing) {
        terrain_render_timing_pass(
            requested, culling ? (cull.fine ? TERRAIN_TIMING_FINE : TERRAIN_TIMING_COARSE) : TERRAIN_TIMING_NATIVE);
    }
    if (merged) {
        *reinterpret_cast<unsigned *>(bytes + CHUNK_MESH + 0x58) = 0;
    }
    Batch batch = {chunk, material, texture, second_texture, 0, 0, timing != 0};
    unsigned cached_parent = ~0u, children = 0;
    const bool culled = terrain_material_one_sided(material) != 0;
    const unsigned changes = (fronts_only && !culled ? LEAF_CULLING : 0u) | (solid ? LEAF_SOLID : 0u);
    LeafLook look = {};
    if (leaves) {
        look = leaf_look_begin(material, changes);
    }
    for (unsigned remaining = mask; remaining; remaining &= remaining - 1) {
        unsigned face = static_cast<unsigned>(__builtin_ctz(remaining));
        if (ranges[face * 2 + 1] <= 0) {
            continue;
        }
        if (look.start && changes && face == ANY_SIDE) {
            flush(&batch);
            leaf_look_end(look);
            look.start = nullptr;
            cull.back_faces = culled;
            cached_parent = ~0u;
        }
        unsigned start = static_cast<unsigned>(ranges[face * 2]),
                 end = start + static_cast<unsigned>(ranges[face * 2 + 1]);
        if (!culling) {
            append_range(&batch, start, end - start);
            continue;
        }
        unsigned run_start = 0, run_end = 0;
        int pending = 0;
        unsigned quad = quad_offset(start), quad_end = quad_offset(end);
        while (quad < quad_end) {
            unsigned parent = quad >> TERRAIN_CLUSTER_SHIFT;
            if (parent != cached_parent) {
                children =
                    terrain_mesh_culling_front_faces(&cull, parent, terrain_mesh_culling_children(&cull, parent));
                cached_parent = parent;
            }
            unsigned step = TERRAIN_CLUSTER_QUADS - (quad & (TERRAIN_CLUSTER_QUADS - 1));
            int visible = children != 0;
            if (children && children != ALL_FINE_VISIBLE) {
                unsigned child = quad >> TERRAIN_FINE_SHIFT;
                unsigned child_offset = child % TERRAIN_FINE_PER_CLUSTER;
                unsigned tail = children >> child_offset;
                visible = (tail & 1u) != 0;
                unsigned transitions = visible ? ~tail : tail;
                if (transitions) {
                    unsigned run_quads = static_cast<unsigned>(__builtin_ctz(transitions)) * TERRAIN_FINE_QUADS;
                    unsigned run_step = run_quads - (quad & (TERRAIN_FINE_QUADS - 1));
                    if (run_step < step) {
                        step = run_step;
                    }
                }
            }
            unsigned next = quad_end - quad < step ? quad_end : quad + step;
            start = quad * 6;
            if (visible) {
                /* keep short off-screen gaps to limit native draw calls */
                if (pending && start - run_end > MAX_CULL_GAP_INDICES) {
                    append_range(&batch, run_start, run_end - run_start);
                    pending = 0;
                }
                if (!pending) {
                    run_start = start;
                    pending = 1;
                }
                run_end = next * 6;
            }
            quad = next;
        }
        if (pending) {
            append_range(&batch, run_start, run_end - run_start);
        }
    }
    flush(&batch);
    if (look.start) {
        leaf_look_end(look);
    }
}

int terrain_draw_batch_install() {
    const int result = terrain_direct_draw_install();
    if (result) {
        return result;
    }
    return hook_install_layer_pair(&emit_hook, SEAM_RenderChunk_emitFaces, emit, 0xE92D4FF0u, 0xE1A04000u);
}
