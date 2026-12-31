#ifndef NUMC3DS_TERRAIN_VERTEX_ORDER_H
#define NUMC3DS_TERRAIN_VERTEX_ORDER_H

/* call after everything that changes the index lists and before the vertices are uploaded */
void terrain_vertex_order_apply(void *tessellator);

#endif
