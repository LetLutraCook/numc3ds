#ifndef NUMC3DS_PACK_LOOSE_TEXTURES_H
#define NUMC3DS_PACK_LOOSE_TEXTURES_H

#include "../rt.h"

/* Textures the game opens one by one (mobs, armour, held and dropped items), not through an atlas */

/* loads the version of an active pack into an image container, for the resource location a texture goes by. 0: none has
   one, the native way */
int pack_loose_texture_load(const void *location, void *container);
/* every texture loaded by itself is noted here (a resource location), so that a change of packs can drop it */
void pack_loose_texture_seen(const void *location, u32 from_pack);
/* before the game reloads its textures by itself */
void pack_loose_textures_reloading();
/* drop the images that came from packs before and those the active packs replace, the next draw loads them again */
void pack_loose_textures_changed(void *game);
/* once a frame: a loaded texture that a server's pack has another version of is replaced, however it came to be loaded */
void pack_loose_textures_audit(void *game);

#endif
