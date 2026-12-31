#include "terrain_direct_draw.h"
#include "held_light.h"
#include "terrain_draw_batch.h"
#include "../hook_manager.h"
#include "../seams.h"
#include "../settings/video_settings.h"
#include <cstddef>
#include <3ds/types.h>

/* Mesh::renderThreeTextures looks up textures, render state, vertex layout and every shader constant for each draw.
   The chunks of a pass share all of these except their buffers and their position */

enum { BUFFER_EMPTY = 3, QUADS = 1, PASS_WORDS = 3, MAX_LEAVES = 256 };

struct MeshView {
    u8 vertex_buffer[0x1C];
    u8 index_buffer[0x1C];
    u32 format[2];
    void *immediate_vertices;
    u8 reserved44[4];
    unsigned index_count;
    unsigned vertex_count;
    u8 reserved50[4];
    u8 primitive;
    u8 reserved55[3];
    int shared_indices;
};

static_assert(offsetof(MeshView, format) == 0x38);
static_assert(offsetof(MeshView, immediate_vertices) == 0x40);
static_assert(offsetof(MeshView, index_count) == 0x48);
static_assert(offsetof(MeshView, vertex_count) == 0x4C);
static_assert(offsetof(MeshView, primitive) == 0x54);
static_assert(offsetof(MeshView, shared_indices) == 0x58);

struct ConstantView {
    const void *const *vtable;
    u8 reserved04[0xD];
    u8 changed;
    u8 reserved12[2];
    float *values;
};

static_assert(offsetof(ConstantView, changed) == 0x11);
static_assert(offsetof(ConstantView, values) == 0x14);

struct UniformView {
    u32 location, count;
    u8 reserved08[8];
    ConstantView *constant;
};

struct ShaderView {
    u8 reserved00[0x1C];
    UniformView *const *uniforms_begin;
    UniformView *const *uniforms_end;
};

struct MaterialDataView {
    u8 reserved00[0x30];
    const ShaderView *shader;
};

struct MaterialView {
    u32 reserved00;
    const MaterialDataView *data;
};

struct ShaderColorView {
    float color[4];
    u8 changed;
};

struct Leaves {
    void *chunk;
    float position[4];
};

struct Bound {
    const void *mesh, *material, *texture, *second_texture;
    u32 format[2];
    const UniformView *position;
};

using DrawLayer = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, const u32 *, double);
using DrawPass = void (*)(void *, void *, void *);
using RenderMesh = void (*)(void *, void *, void *, void *, const void *, unsigned, unsigned);
using DrawIndexed = void (*)(void *, unsigned, unsigned, unsigned);
using BindBuffer = void (*)(const void *, void *);
using Upload = void (*)(const UniformView *, int);

constinit static NuMC3DS_Hook pass_hook{};
constinit static bool in_pass{};
constinit static Bound bound{};
constinit static Leaves leaves[MAX_LEAVES]{};
constinit static unsigned leaf_count{};
constinit static u32 leaf_pass[PASS_WORDS]{};
constinit static double leaf_time{};

void terrain_direct_draw_forget() {
    bound.mesh = nullptr;
}

/* the constant block with the position of the chunk */
static ConstantView *position_constant() {
    const u32 *world = *reinterpret_cast<const u32 *const *>(SEAM_WorldConstants_instance);
    return world ? reinterpret_cast<ConstantView *>(world[2]) : nullptr;
}

static const UniformView *find_position(const void *material) {
    const MaterialDataView *data = static_cast<const MaterialView *>(material)->data;
    const ConstantView *constant = position_constant();
    if (!data || !data->shader || !constant) {
        return nullptr;
    }
    for (UniformView *const *uniform = data->shader->uniforms_begin; uniform != data->shader->uniforms_end; uniform++) {
        if ((*uniform)->constant == constant) {
            return *uniform;
        }
    }
    return nullptr;
}

/* the conditions on which Mesh::render reaches its plain indexed draw */
static bool plain(const MeshView *mesh) {
    const u32 *views = *reinterpret_cast<const u32 *const *>(SEAM_RenderViews_instance);
    return in_pass && mesh->primitive == QUADS && !mesh->immediate_vertices && mesh->vertex_count &&
           mesh->vertex_buffer[0] != BUFFER_EMPTY && views && views[0x38 / 4] < 2;
}

static bool colors_unchanged() {
    return !reinterpret_cast<const ShaderColorView *>(SEAM_UiShaderColorGlobal)->changed &&
           !reinterpret_cast<const ShaderColorView *>(SEAM_ShaderDarkenColorGlobal)->changed;
}

static void bind_buffers(const MeshView *mesh, void *context) {
    BindBuffer bind = reinterpret_cast<BindBuffer>(SEAM_GpuBuffer_bind);
    bind(mesh->vertex_buffer, context);
    if (mesh->index_count && !mesh->shared_indices) {
        bind(mesh->index_buffer, context);
    } else {
        bind(reinterpret_cast<const void *(*)(void *, unsigned)>(SEAM_RenderContext_quadIndices)(context,
                                                                                               mesh->vertex_count),
             context);
    }
}

void terrain_direct_draw(void *address, void *material, void *texture, void *second_texture, unsigned start,
                         unsigned count) {
    const MeshView *mesh = static_cast<const MeshView *>(address);
    const bool direct = plain(mesh);
    if (direct && bound.mesh && bound.material == material && bound.texture == texture &&
        bound.second_texture == second_texture && bound.format[0] == mesh->format[0] &&
        bound.format[1] == mesh->format[1] && colors_unchanged()) {
        void *context = reinterpret_cast<void *(*)()>(SEAM_RenderContext_getImmediate)();
        if (bound.mesh != mesh) {
            bind_buffers(mesh, context);
            reinterpret_cast<Upload>(SEAM_ShaderUniform_upload)(bound.position, 1);
            bound.mesh = mesh;
        }
        reinterpret_cast<DrawIndexed>(SEAM_RenderContext_drawIndexed)(context, mesh->primitive, count, start);
        return;
    }
    reinterpret_cast<RenderMesh>(SEAM_Mesh_renderThreeTextures)(
        address, material, texture, second_texture, reinterpret_cast<const void *>(SEAM_RenderChunk_defaultThirdTexture),
        start, count);
    const UniformView *position = direct ? find_position(material) : nullptr;
    bound = {position ? mesh : nullptr, material, texture, second_texture, {mesh->format[0], mesh->format[1]}, position};
}

bool terrain_direct_draw_leaves_later(void *chunk, const u32 *pass, double time) {
    const ConstantView *constant = position_constant();
    if (!in_pass || !constant || leaf_count == MAX_LEAVES) {
        return false;
    }
    if (!leaf_count) {
        __builtin_memcpy(leaf_pass, pass, sizeof(leaf_pass));
        leaf_time = time;
    }
    Leaves *entry = &leaves[leaf_count++];
    entry->chunk = chunk;
    __builtin_memcpy(entry->position, constant->values, sizeof(entry->position));
    return true;
}

static void draw_leaves() {
    ConstantView *constant = position_constant();
    for (unsigned i = 0; i < leaf_count; i++) {
        __builtin_memcpy(constant->values, leaves[i].position, sizeof(leaves[i].position));
        constant->changed = 1;
        reinterpret_cast<DrawLayer>(SEAM_RenderChunk_drawLayer)(leaves[i].chunk, leaf_pass, leaf_time);
    }
    leaf_count = 0;
}

static void draw_pass(void *camera, void *parameters, void *pass) {
    /* with the option off every draw takes the native path */
    in_pass = video_settings_get(VIDEO_FAST_CHUNK_DRAWING) != 0;
    held_light_bind();
    terrain_direct_draw_forget();
    terrain_draw_batch_begin_pass();
    reinterpret_cast<DrawPass>(pass_hook.trampoline)(camera, parameters, pass);
    draw_leaves();
    in_pass = false;
    terrain_direct_draw_forget();
}

int terrain_direct_draw_install() {
    return hook_install_layer_pair(&pass_hook, SEAM_LevelRendererCamera_drawPass, draw_pass, 0xE92D4FF7u, 0xE1A05000u);
}
