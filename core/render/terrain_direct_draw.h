#ifndef NUMC3DS_TERRAIN_DIRECT_DRAW_H
#define NUMC3DS_TERRAIN_DIRECT_DRAW_H

#include <3ds/types.h>

/* Draw a range of a chunk mesh. Inside one terrain pass, state that the draw before already set is not set again */
void terrain_direct_draw(void *mesh, void *material, void *texture, void *second_texture, unsigned start,
                         unsigned count);
/* Put the leaves of a far chunk off until the solid parts of all chunks in the pass are drawn, so the two materials do
   not take turns. False when they have to be drawn right away */
bool terrain_direct_draw_leaves_later(void *chunk, const u32 *pass, double time);
/* call after anything else drew */
void terrain_direct_draw_forget();
int terrain_direct_draw_install();

#endif
