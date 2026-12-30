#ifndef NUMC3DS_PACK_LOOSE_TEXTURES_H
#define NUMC3DS_PACK_LOOSE_TEXTURES_H

#include "../rt.h"

/* Textures the game opens one by one (mobs, armour, held and dropped items), not through an atlas */

/* the SD file of an active pack's version of a texture, named .png as the native 3DST loader wants it */
int pack_loose_texture_path(const char *resource, char *path, u32 capacity);
/* drop the images that came from packs before and those the active packs replace, the next draw loads them again */
void pack_loose_textures_changed(void *game);

#endif
