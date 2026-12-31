#ifndef NUMC3DS_EXPERIENCE_HUD_H
#define NUMC3DS_EXPERIENCE_HUD_H

int experience_hud_install();
/* the experience bar at another place and width. false when the game mode has none */
bool experience_hud_draw_bar(void *screen, int x, int y, int width);

#endif
