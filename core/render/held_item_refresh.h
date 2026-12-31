#ifndef NUMC3DS_HELD_ITEM_REFRESH_H
#define NUMC3DS_HELD_ITEM_REFRESH_H

int held_item_refresh_install();
/* the textures changed: every held or dropped item's mesh is made again the next time it's drawn */
void held_item_refresh();

#endif
