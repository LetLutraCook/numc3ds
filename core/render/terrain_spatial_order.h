#ifndef NUMC3DS_TERRAIN_SPATIAL_ORDER_H
#define NUMC3DS_TERRAIN_SPATIAL_ORDER_H

void terrain_spatial_order_apply(void *chunk);
/* leaves and other full see-through blocks. their faces are kept apart by direction, although the game draws the layer
   as one range */
inline bool terrain_leaf_layer(unsigned layer) {
    return layer == 5 || layer == 8;
}

#endif
