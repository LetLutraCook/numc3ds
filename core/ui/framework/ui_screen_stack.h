#ifndef NUMC3DS_UI_SCREEN_STACK_H
#define NUMC3DS_UI_SCREEN_STACK_H

int ui_screen_stack_install();
/* false while a menu is open over the screen */
bool ui_screen_on_top(void *screen);

#endif
