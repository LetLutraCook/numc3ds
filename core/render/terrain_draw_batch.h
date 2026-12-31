#ifndef NUMC3DS_TERRAIN_DRAW_BATCH_H
#define NUMC3DS_TERRAIN_DRAW_BATCH_H

int terrain_draw_batch_install();

/* before the terrain of a pass, the chip may have been set up for something else since */
void terrain_draw_batch_begin_pass();

#endif
