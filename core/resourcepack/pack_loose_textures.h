#ifndef NUMC3DS_PACK_LOOSE_TEXTURES_H
#define NUMC3DS_PACK_LOOSE_TEXTURES_H

#include "../rt.h"

/* Textures the game opens one by one (mobs, armour, held and dropped items), not through an atlas */

/* loads the version of an active pack into an image container, for the resource location a texture goes by. 0: none has
   one, the native way */
int pack_loose_texture_load(const void *location, void *container);
/* a texture of that kind, not an atlas or a picture of the interface */
int pack_loose_texture_name(const char *resource);
/* the SD file for one inside a downloaded pack (numpack:/...3dst), named .png too */
int pack_loose_texture_copy(const char *source, char *path, u32 capacity);
/* every texture loaded by itself is noted here (a resource location), so that a change of packs can drop it */
void pack_loose_texture_seen(const void *location, int from_pack);
/* drop the images that came from packs before and those the active packs replace, the next draw loads them again */
void pack_loose_textures_changed(void *game);
/* once a frame: a loaded texture that a server's pack has another version of is replaced, however it came to be loaded */
void pack_loose_textures_audit(void *game);

#endif
