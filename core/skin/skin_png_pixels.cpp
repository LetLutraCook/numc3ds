#include "skin_png_pixels.h"

struct SkinArea {
    u8 left, top, right, bottom;
};
struct MirroredPart {
    u8 to_x, to_y, from_x, from_y, height;
};

static numc3ds_u8 *pixel_at(numc3ds_u8 *rgba, u32 x, u32 y) {
    return rgba + (y * SKIN_PNG_WIDTH + x) * 4u;
}

int skin_png_has_slim_arms(const numc3ds_u8 *rgba) {
    for (u32 y = 20; y < 32; y++) {
        for (u32 x = 54; x < 56; x++) {
            if (rgba[(y * SKIN_PNG_WIDTH + x) * 4u + 3u]) {
                return 0;
            }
        }
    }
    return 1;
}

static void make_solid(numc3ds_u8 *rgba, const SkinArea &area) {
    for (u32 y = area.top; y < area.bottom; y++) {
        for (u32 x = area.left; x < area.right; x++) {
            pixel_at(rgba, x, y)[3] = 255u;
        }
    }
}

/* old skins without transparency fill the unused hat with a solid color */
static void hide_solid_hat(numc3ds_u8 *rgba) {
    for (u32 y = 0; y < 32; y++) {
        for (u32 x = 32; x < 64; x++) {
            if (pixel_at(rgba, x, y)[3] < 128u) {
                return;
            }
        }
    }
    for (u32 y = 0; y < 32; y++) {
        for (u32 x = 32; x < 64; x++) {
            pixel_at(rgba, x, y)[3] = 0;
        }
    }
}

static void add_left_limbs(numc3ds_u8 *rgba) {
    static const MirroredPart parts[] = {
        {20, 48, 4, 16, 4},   {24, 48, 8, 16, 4},   {16, 52, 8, 20, 12},  {20, 52, 4, 20, 12},
        {24, 52, 0, 20, 12},  {28, 52, 12, 20, 12}, {36, 48, 44, 16, 4},  {40, 48, 48, 16, 4},
        {32, 52, 48, 20, 12}, {36, 52, 44, 20, 12}, {40, 52, 40, 20, 12}, {44, 52, 52, 20, 12},
    };
    for (u32 i = SKIN_PNG_WIDTH * 32u * 4u; i < SKIN_PNG_RGBA_LENGTH; i++) {
        rgba[i] = 0;
    }
    for (const MirroredPart &part : parts) {
        for (u32 y = 0; y < part.height; y++) {
            for (u32 x = 0; x < 4; x++) {
                const numc3ds_u8 *from = pixel_at(rgba, part.from_x + x, part.from_y + y);
                numc3ds_u8 *to = pixel_at(rgba, part.to_x + 3u - x, part.to_y + y);
                for (u32 channel = 0; channel < 4; channel++) {
                    to[channel] = from[channel];
                }
            }
        }
    }
}

void skin_png_normalize(numc3ds_u8 *rgba, u32 height) {
    if (height == 32u) {
        add_left_limbs(rgba);
    }
    make_solid(rgba, {0, 0, 32, 16});
    if (height == 32u) {
        hide_solid_hat(rgba);
    }
    make_solid(rgba, {0, 16, 64, 32});
    make_solid(rgba, {16, 48, 48, 64});
}
