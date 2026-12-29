#ifndef NUMC3DS_CHAT_LAYOUT_H
#define NUMC3DS_CHAT_LAYOUT_H

/* the bottom screen with live chat in place of the map: experience bar, hotbar, chat, three buttons, armor and
   coordinates. a button switches between the chat and the map */

enum ChatLayoutPress { CHAT_LAYOUT_PRESS_NONE, CHAT_LAYOUT_PRESS_HANDLED, CHAT_LAYOUT_PRESS_TYPE };

int chat_layout_install();
bool chat_layout_active();
/* the chat lines are on the bottom screen now, so the top screen doesn't repeat them */
bool chat_layout_shows_chat();
/* creates and places the buttons for the layout in use. the default layout's chat and pause buttons are passed in */
void chat_layout_update(void *screen, void *chat_button, void *pause_button);
ChatLayoutPress chat_layout_press(void *screen, void *button);

#endif
