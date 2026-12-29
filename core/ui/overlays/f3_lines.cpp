#include "f3_lines.h"
#include "game_views.h"
#include "rt.h"
#include "seams.h"
#include "../../state.h"

/* Same wording as the F3 screen of Java Edition 1.9. Everything is read from the client's own copy of the world */

enum {
    BIOME_NAME = 0x38,
    WORLD_HEIGHT = 256,
    SECTION_SHIFT = 4,
    SECTION_MASK = 15,
};

struct LightPair {
    u8 sky, block;
};
using ReadLight = LightPair *(*)(LightPair *, const void *, const int *, const LightPair *);
using ReadBiome = const u8 *(*)(const void *, const int *);

struct Line {
    char *text;
    unsigned length;

    explicit Line(char *buffer) : text(buffer), length(0) {
        text[0] = 0;
    }
    Line &operator<<(const char *part) {
        append(text, F3_LINE_SIZE, &length, part);
        return *this;
    }
    Line &operator<<(int value) {
        append_int(text, F3_LINE_SIZE, &length, value);
        return *this;
    }
    Line &decimal(float value, int places) {
        if (value < 0.0f) {
            *this << "-";
            value = -value;
        }
        const int whole = static_cast<int>(value);
        *this << whole << ".";
        float rest = value - static_cast<float>(whole);
        while (places--) {
            rest *= 10.0f;
            const int digit = static_cast<int>(rest);
            *this << digit;
            rest -= static_cast<float>(digit);
        }
        return *this;
    }
};

static int floor_of(float value) {
    const int whole = static_cast<int>(value);
    return static_cast<float>(whole) > value ? whole - 1 : whole;
}

/* -180 up to 180, as on Java */
static float wrap_degrees(float angle) {
    return angle - 360.0f * static_cast<float>(floor_of((angle + 180.0f) / 360.0f));
}

static void format_facing(char *text, char *angles, float pitch, float yaw) {
    static constexpr const char *directions[] = {"south (Towards positive Z)", "west (Towards negative X)",
                                                 "north (Towards negative Z)", "east (Towards positive X)"};
    yaw = wrap_degrees(yaw);
    Line line(text);
    line << "Facing: " << directions[floor_of(yaw / 90.0f + 0.5f) & 3];
    Line numbers(angles);
    numbers << "(";
    numbers.decimal(yaw, 1) << " / ";
    numbers.decimal(pitch, 1) << ")";
}

int f3_lines_format(char lines[F3_LINES][F3_LINE_SIZE]) {
    const auto *player = reinterpret_cast<const EntityView *(*)(void *)>(SEAM_Player_getPlayer)(s->host.minecraft_game);
    if (!player || !player->region) {
        return 0;
    }
    /* the position is at the eyes, Java shows the feet */
    const float place[3] = {player->position[0], player->bounds[1], player->position[2]};
    int block[3];
    for (unsigned axis = 0; axis < 3; axis++) {
        if (!__builtin_isfinite(place[axis])) {
            return 0;
        }
        block[axis] = floor_of(place[axis]);
    }

    Line xyz(lines[0]);
    xyz << "XYZ: ";
    xyz.decimal(place[0], 3) << " / ";
    xyz.decimal(place[1], 3) << " / ";
    xyz.decimal(place[2], 3);
    Line(lines[1]) << "Block: " << block[0] << " " << block[1] << " " << block[2];
    Line(lines[2]) << "Chunk: " << (block[0] & SECTION_MASK) << " " << (block[1] & SECTION_MASK) << " "
                   << (block[2] & SECTION_MASK) << " in " << (block[0] >> SECTION_SHIFT) << " "
                   << (block[1] >> SECTION_SHIFT) << " " << (block[2] >> SECTION_SHIFT);
    format_facing(lines[F3_FACING], lines[F3_ANGLES], player->rotation[0], player->rotation[1]);

    const u8 *biome = reinterpret_cast<ReadBiome>(SEAM_BlockSource_getBiome)(player->region, block);
    const char *name = biome ? *reinterpret_cast<const char *const *>(biome + BIOME_NAME) : nullptr;
    Line(lines[5]) << "Biome: " << (name ? name : "--");

    Line light(lines[6]);
    light << "Light: ";
    if (block[1] < 0 || block[1] >= WORLD_HEIGHT) {
        light << "--";
        return 1;
    }
    static constexpr LightPair least{};
    LightPair level{};
    reinterpret_cast<ReadLight>(SEAM_BlockSource_getLightColor)(&level, player->region, block, &least);
    light << (level.sky > level.block ? level.sky : level.block) << " (" << static_cast<int>(level.sky) << " sky, "
          << static_cast<int>(level.block) << " block)";
    return 1;
}
