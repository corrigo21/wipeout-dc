#ifndef MAIN_MENU_H
#define MAIN_MENU_H

void main_menu_init(void);
void main_menu_update(void);

// End of a race of several players: the next main menu opens directly on the
// circuits or on the ships, with the pages before it behind (B goes back as
// usual). See button_race_results_next() in ingame_menus.c.
typedef enum {
	MAIN_MENU_START_TITLE,    // normal start
	MAIN_MENU_START_CIRCUITS, // "CHANGE CIRCUIT"
	MAIN_MENU_START_SHIPS,    // "CHANGE SHIP"
} main_menu_start_t;
void main_menu_set_start(main_menu_start_t start);

#endif
