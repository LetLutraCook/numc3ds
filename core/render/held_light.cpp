#include "held_light.h"
#include "../hook_manager.h"
#include "../seams.h"
#include "../settings/video_settings.h"
#include "../state.h"
#include <3ds/types.h>

/* The terrain shaders take the brighter of the light of a corner and the held light less one level for each block of
   distance, so no section has to be built again. Mobs, items, particles and the hand get it where their light is read.
   Dropped glowing items do the same: a section gets the few that reach it, and skips the work when there are none */

enum {
    BLOCK_IDS = 256,
    LAVA_BUCKET = 327,
    LAVA = 11,
    BRIGHTEST = 15,
    UNIFORM = 80, /* no shader of the game uses this register */
    DROPPED_UNIFORM = UNIFORM + 1,
    /* the register number goes into one place of the chip, then all values into the next. counting up would run into
       the places that load shader code */
    UNIFORM_NUMBER_COMMAND = 0x2C0 | 0xF << 16,
    UNIFORM_VALUE_COMMAND = 0x2C1 | 0xF << 16,
    UNIFORM_COUNT_SHIFT = 20,
    DROPPED = 24,        /* dropped lights kept, the nearest ones */
    SECTION_LIGHTS = 6,  /* what the shaders have room for, in two groups */
    LOST_AFTER = 5,      /* ticks without a sign of the item */
    ENTITY_POSITION = 0x1C0,
    ITEM_ENTITY_ITEM = 0xE74,
    CHUNK_POSITION = 8,
    SECTION_SIZE = 16,
    NONE = -1,
    UNIFORM_IS_FLOAT = 1 << 31,
};
static constexpr float LEVEL = 1.0f / 16.0f;
/* levels a frame, so that switching items does not flash */
static constexpr float FADE = 2.0f;
/* an item moves twenty times a second, its light glides after it */
static constexpr float GLIDE = 0.35f, JUMP_SQUARED = 16.0f;
/* a light this close to a stronger one hardly shows. decided once for all sections, or their borders would show */
static constexpr float PILE_SQUARED = 4.0f;
/* so dark that the shaders skip it */
static constexpr float OFF = -100.0f;

struct LightPair {
    u8 sky, block;
};
using ReadLight = LightPair *(*)(LightPair *, const void *, const int *, const LightPair *);

struct HeldLight {
    float level, eye[3];
};
/* the item is only a name here: it may be gone */
struct DroppedLight {
    const void *entity;
    u32 seen;
    float level, position[3], target[3];
};
constinit static HeldLight held{};

constinit static DroppedLight dropped[DROPPED]{};
constinit static NuMC3DS_Hook item_tick{}, level_tick{};
constinit static u32 ticks{};
constinit static signed char shining[DROPPED]{};
constinit static unsigned shining_count{};
constinit static signed char bound_lights[SECTION_LIGHTS]{};

static float level_of(int item) {
    if (item == LAVA_BUCKET) {
        item = LAVA;
    }
    if (item <= 0 || item >= BLOCK_IDS) {
        return 0.0f;
    }
    const u8 level = reinterpret_cast<const u8 *>(SEAM_Block_mLightEmission)[item];
    return static_cast<float>(level < BRIGHTEST ? level : BRIGHTEST);
}

static float item_level(const void *item) {
    return item ? level_of(reinterpret_cast<int (*)(const void *)>(SEAM_ItemInstance_getId)(item)) : 0.0f;
}

static float distance_squared(const float *a, const float *b) {
    const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2];
    return x * x + y * y + z * z;
}

static void count_tick(void *level) {
    ticks++;
    reinterpret_cast<void (*)(void *)>(level_tick.trampoline)(level);
}

static void see_item(const u8 *entity) {
    if (!video_settings_get(VIDEO_DYNAMIC_LIGHTS)) {
        return;
    }
    const float level = item_level(entity + ITEM_ENTITY_ITEM);
    if (level <= 0.0f) {
        return;
    }
    const float *position = reinterpret_cast<const float *>(entity + ENTITY_POSITION);
    DroppedLight *slot = nullptr;
    float farthest = distance_squared(position, held.eye);
    for (DroppedLight &light : dropped) {
        if (light.level > 0.0f && light.entity == entity) {
            slot = &light;
            break;
        }
        /* an empty place is as far as can be */
        const float away = light.level > 0.0f ? distance_squared(light.target, held.eye) : __builtin_huge_valf();
        if (away > farthest) {
            farthest = away;
            slot = &light;
        }
    }
    if (!slot) {
        return;
    }
    if (slot->entity != entity || slot->level <= 0.0f || distance_squared(slot->position, position) > JUMP_SQUARED) {
        __builtin_memcpy(slot->position, position, sizeof(slot->position));
    }
    __builtin_memcpy(slot->target, position, sizeof(slot->target));
    slot->entity = entity;
    slot->level = level;
    slot->seen = ticks;
}

static void tick_item(void *entity) {
    reinterpret_cast<void (*)(void *)>(item_tick.trampoline)(entity);
    see_item(static_cast<const u8 *>(entity));
}

static void update_dropped(bool on) {
    for (DroppedLight &light : dropped) {
        if (!on || ticks - light.seen > LOST_AFTER) {
            light.level = 0.0f;
        }
        for (unsigned axis = 0; axis < 3; axis++) {
            light.position[axis] += (light.target[axis] - light.position[axis]) * GLIDE;
        }
    }
    shining_count = 0;
    for (unsigned index = 0; index < DROPPED; index++) {
        const DroppedLight &light = dropped[index];
        bool alone = light.level > 0.0f;
        for (unsigned other = 0; other < DROPPED && alone; other++) {
            const DroppedLight &near = dropped[other];
            alone = other == index || near.level < light.level || (near.level == light.level && other > index) ||
                    distance_squared(near.position, light.position) >= PILE_SQUARED;
        }
        if (alone) {
            shining[shining_count++] = static_cast<signed char>(index);
        }
    }
}

void held_light_prepare(const float *eye) {
    const bool on = video_settings_get(VIDEO_DYNAMIC_LIGHTS) != 0;
    void *player = reinterpret_cast<void *(*)(void *)>(SEAM_Player_getPlayer)(s->host.minecraft_game);
    /* despite its name in seams.h this gives the item, not its number */
    const void *item =
        player ? reinterpret_cast<const void *(*)(const void *)>(SEAM_Player_getSelectedItemId)(player) : nullptr;
    const float target = on ? item_level(item) : 0.0f;
    if (held.level < target) {
        held.level = held.level + FADE < target ? held.level + FADE : target;
    } else {
        held.level = held.level - FADE > target ? held.level - FADE : target;
    }
    __builtin_memcpy(held.eye, eye, sizeof(held.eye));
    update_dropped(on);
}

static void set_uniforms(unsigned first, const float (*values)[4], unsigned count) {
    u32 *&end = *reinterpret_cast<u32 **>(SEAM_GpuCommands_writePointer);
    const unsigned numbers = count * 4;
    end[0] = UNIFORM_IS_FLOAT | first;
    end[1] = UNIFORM_NUMBER_COMMAND;
    /* a command is a value, a header and more values, in pairs */
    __builtin_memcpy(end + 2, values, sizeof(u32));
    end[3] = UNIFORM_VALUE_COMMAND | (numbers - 1) << UNIFORM_COUNT_SHIFT;
    __builtin_memcpy(end + 4, &values[0][1], (numbers - 1) * sizeof(u32));
    end[3 + numbers] = 0;
    end += 4 + numbers;
}

static void bind_dropped(const signed char *lights) {
    /* the last value of each comes first. the first light of each half also tells the shaders
       whether to skip it */
    float values[SECTION_LIGHTS][4];
    for (unsigned i = 0; i < SECTION_LIGHTS; i++) {
        bound_lights[i] = lights[i];
        if (lights[i] == NONE) {
            values[i][0] = OFF;
            values[i][1] = values[i][2] = values[i][3] = 0.0f;
            continue;
        }
        const DroppedLight &light = dropped[static_cast<unsigned>(lights[i])];
        values[i][0] = light.level * LEVEL;
        for (unsigned axis = 0; axis < 3; axis++) {
            values[i][3 - axis] = (held.eye[axis] - light.position[axis]) * LEVEL;
        }
    }
    set_uniforms(DROPPED_UNIFORM, values, SECTION_LIGHTS);
}

void held_light_bind() {
    const float values[1][4] = {{0.0f, -1.0f, LEVEL, held.level * LEVEL}};
    set_uniforms(UNIFORM, values, 1);
    signed char none[SECTION_LIGHTS];
    __builtin_memset(none, NONE, sizeof(none));
    bind_dropped(none);
}

void held_light_section(const void *chunk) {
    if (!shining_count) {
        return;
    }
    const int *corner = reinterpret_cast<const int *>(static_cast<const u8 *>(chunk) + CHUNK_POSITION);
    signed char lights[SECTION_LIGHTS];
    float strength[SECTION_LIGHTS] = {};
    __builtin_memset(lights, NONE, sizeof(lights));
    for (unsigned place = 0; place < shining_count; place++) {
        const DroppedLight &light = dropped[static_cast<unsigned>(shining[place])];
        float square = 0.0f;
        for (unsigned axis = 0; axis < 3; axis++) {
            const float low = static_cast<float>(corner[axis]) - light.position[axis], high = -low - SECTION_SIZE;
            const float away = low > high ? low : high;
            square += away > 0.0f ? away * away : 0.0f;
        }
        if (square >= light.level * light.level) {
            continue;
        }
        float reach = light.level - __builtin_sqrtf(square);
        signed char which = shining[place];
        for (unsigned i = 0; i < SECTION_LIGHTS; i++) {
            if (reach > strength[i]) {
                const float weaker = strength[i];
                const signed char moved = lights[i];
                strength[i] = reach;
                lights[i] = which;
                reach = weaker;
                which = moved;
            }
        }
    }
    /* the shaders skip a half that is nowhere brighter than what they have, so its highest level goes first */
    for (unsigned half = 0; half < SECTION_LIGHTS; half += SECTION_LIGHTS / 2) {
        for (unsigned i = half + 1; i < half + SECTION_LIGHTS / 2 && lights[i] != NONE; i++) {
            if (dropped[static_cast<unsigned>(lights[i])].level > dropped[static_cast<unsigned>(lights[half])].level) {
                const signed char moved = lights[half];
                lights[half] = lights[i];
                lights[i] = moved;
            }
        }
    }
    if (__builtin_memcmp(lights, bound_lights, sizeof(lights))) {
        bind_dropped(lights);
    }
}

static LightPair *read_light(LightPair *out, const void *region, const int *position, const LightPair *least) {
    reinterpret_cast<ReadLight>(SEAM_BlockSource_getLightColor)(out, region, position, least);
    const float middle[3] = {static_cast<float>(position[0]) + 0.5f, static_cast<float>(position[1]) + 0.5f,
                             static_cast<float>(position[2]) + 0.5f};
    const auto shine = [&](float from, const float *place) {
        const float left = from - static_cast<float>(out->block);
        if (left > 0.0f && distance_squared(middle, place) < left * left) {
            out->block = static_cast<u8>(from - __builtin_sqrtf(distance_squared(middle, place)));
        }
    };
    shine(held.level, held.eye);
    for (const DroppedLight &light : dropped) {
        shine(light.level, light.position);
    }
    return out;
}

int held_light_install() {
    /* every place that lights something other than blocks */
    static constexpr struct {
        u32 call, word;
    } calls[] = {
        {0x002E6A14u, 0xEBFA3D43u},
        {0x003BB6ECu, 0xEBF6EA0Du},
        {0x003BB7D0u, 0xEBF6E9D4u},
        {0x003BB9E4u, 0xEBF6E94Fu},
        {0x003BBA30u, 0xEBF6E93Cu},
        {0x003BBB30u, 0xEBF6E8FCu},
        {0x003BBBACu, 0xEBF6E8DDu},
        {0x003BBC40u, 0xEBF6E8B8u},
        {0x003BBCBCu, 0xEBF6E899u},
        {0x003BE68Cu, 0xEBF6DE25u},
        {0x0065CDECu, 0xEBEC644Du},
        {0x0065CE38u, 0xEBEC643Au},
        {0x0065CEB4u, 0xEBEC641Bu},
        {0x0065CF34u, 0xEBEC63FBu},
        {0x0065CFB4u, 0xEBEC63DBu},
        {0x0065D034u, 0xEBEC63BBu},
        {0x0065D0B4u, 0xEBEC639Bu},
    };
    for (const auto &entry : calls) {
        const int result = hook_manager_patch_call(entry.call, entry.word, reinterpret_cast<u32>(read_light));
        if (result) {
            return result;
        }
    }
    const int result = hook_install_layer_pair(&item_tick, SEAM_ItemEntity_normalTick, tick_item, 0xE92D43F0u, 0xE1A04000u);
    if (result) {
        return result;
    }
    return hook_install_layer_pair(&level_tick, SEAM_Level_tick, count_tick, 0xE92D47F0u, 0xE24DD028u);
}
