#ifndef NUMC3DS_SKIN_PNG_PIXELS_H
#define NUMC3DS_SKIN_PNG_PIXELS_H

#include "skin_types.h"

enum : u32 {
    SKIN_PNG_WIDTH = 64u,
    SKIN_PNG_HEIGHT = 64u,
    SKIN_PNG_RGBA_LENGTH = SKIN_PNG_WIDTH * SKIN_PNG_HEIGHT * 4u,
};

/* thin arms leave the last two columns of the right arm empty, only for 64x64 skins */
int skin_png_has_slim_arms(const numc3ds_u8 *rgba);
/* the same clean-up as Java: skin.png files with 32 rows get a left arm and leg mirrored from the right ones, and the
   parts under the outer layer are made solid, rgba always has room for 64 rows */
void skin_png_normalize(numc3ds_u8 *rgba, u32 height);

#endif
