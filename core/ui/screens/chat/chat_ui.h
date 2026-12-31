#ifndef NUMC3DS_CHAT_UI_H
#define NUMC3DS_CHAT_UI_H

#include "rt.h"
#include "text_entry_session.h"

int chat_ui_install_hooks();
void chat_ui_set_input(const char *text);
void chat_ui_flush_session();
void chat_ui_invalidate_cache();
/* the newest messages between these heights of the bottom screen, with the line to tap below them */
void chat_ui_draw_panel(void *screen, int top, int bottom);
void chat_ui_receive_message(const char *source, const char *message);

void *chat_ui_current_screen();
void *chat_ui_session_game();

#endif
