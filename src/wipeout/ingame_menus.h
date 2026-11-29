#ifndef PAUSE_MENU_H
#define PAUSE_MENU_H

#include "menu.h"

void ingame_menus_load(void);

// player: the one who paused the race (0 to 3), named under the title in
// split screen; the pause menu reads their controller (see race_update())
menu_t *pause_menu_init(int player);
menu_t *game_over_menu_init(void);
menu_t *race_stats_menu_init(void);
menu_t *race_results_menu_init(void);
menu_t *text_scroll_menu_init(char * const *lines, int len);

#endif
