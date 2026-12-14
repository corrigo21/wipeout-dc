#include "../mem.h"
#include "../input.h"
#include "../platform.h"
#include "../system.h"
#include "../utils.h"
#include "../render_stats.h"
#include <stdio.h>

#include "object.h"
#include "track.h"
#include "ship.h"
#include "weapon.h"
#include "droid.h"
#include "camera.h"
#include "object.h"
#include "scene.h"
#include "game.h"
#include "hud.h"
#include "sfx.h"
#include "race.h"
#include "particle.h"
#include "menu.h"
#include "ship_ai.h"
#include "../vibration.h"

// While there are no menus to choose the number of players, every extra
// controller plugged in takes over one more ship (up to MULTIPLAYER_MAX_PLAYERS).
// 1: ignore the menu, every controller plugged in is a player (for testing)
// 0: the number of players comes from the menu
#ifndef MULTIPLAYER_TEST
#define MULTIPLAYER_TEST 0
#endif
#ifndef MULTIPLAYER_MAX_PLAYERS
#define MULTIPLAYER_MAX_PLAYERS 4
#endif
#include "ingame_menus.h"

#define ATTRACT_DURATION 60.0

// Split screen: darkness of the background of the pause menu (0 to 255; 128
// for the other menus and with 1 player). The menu is drawn over the counters
// of the views: a darker background keeps it readable.
#define SPLIT_PAUSE_DIM 208

static bool is_paused = false;
static int paused_by = 0; // player who paused the race (any player can, see race_update())
static void race_menu_update(void);
static bool menu_is_scroll_text = false;
static int players_finished = 0; // bit mask, one bit per human player
static bool debug_capture = false; // see race_update()
static void race_debug_capture_reset(void);
static float attract_start_time;
static menu_t *active_menu = NULL;
extern volatile uint32_t last_five_tracks[5];
void race_init(void) {
	ingame_menus_load();
	menu_is_scroll_text = false;

	const circut_settings_t *cs = &def.circuts[g.circut].settings[g.race_class];
	track_load(cs->path);
	scene_load(cs->path, cs->sky_y_offset);

	if (g.circut == CIRCUT_SILVERSTREAM && g.race_class == RACE_CLASS_RAPIER) {
		scene_init_aurora_borealis();
	}

	if (g.is_attract_mode) {
		g.pilot = rand_int(0, len(def.pilots));
	}
	race_start();

	if (g.is_attract_mode) {
		attract_start_time = system_time();

		for (int i = 0; i < len(g.ships); i++) {
			flags_rm(g.ships[i].flags, SHIP_VIEW_INTERNAL);
			flags_rm(g.ships[i].flags, SHIP_RACING);
		}

		g.camera.update_func = camera_update_attract_random;
		if ((rand_int(0, 257) % 3) == 0) {
			active_menu = text_scroll_menu_init(def.credits, len(def.credits));
			menu_is_scroll_text = true;
		}
	}

	is_paused = false;

	uint32_t new_index = rand_int(0, len(def.music));

	int try_again = 0;
	for (int li_idx = 0; li_idx < 5; li_idx++) {
		if (last_five_tracks[li_idx] == new_index) {
			try_again = 1;
			break;
		}
	}
	// never repeat a song in random, and try not to repeat last 5 unique music indices
	while (try_again) {
		try_again = 0;
		new_index = rand_int(0, len(def.music));
		for (int li_idx = 0; li_idx < 5; li_idx++) {
			if (last_five_tracks[li_idx] == new_index) {
				try_again = 1;
				break;
			}
		}
	}

	for (int i = 1; i < 5; i++) {
		last_five_tracks[i-1] = last_five_tracks[i];
	}

	last_five_tracks[4] = new_index;

	sfx_music_mode(SFX_MUSIC_SCENECHANGE);
	sfx_music_play(new_index);
}

extern int sprites_to_draw;
void draw_all_sprites(void);
extern void ShakeScreen(void);

// Split screen layout (see split_viewport_rect())
static void race_viewport_rect(int player, int *x, int *y, int *w, int *h) {
	split_viewport_rect(g.num_players, player, x, y, w, h);
}

#if RENDER_STATS
// -----------------------------------------------------------------------------
// Diagnostic overlay (see render_stats.h): values averaged over 60 frames.
// Only capital letters, digits and spaces are used, like the game font.
extern uint32_t mem_hunk_used(void);

static void race_stats_overlay(void) {
	const render_stats_t *s = render_stats_average();
	char line[40];
	int y = 4;

#define STAT_LINE(...) \
	snprintf(line, sizeof(line), __VA_ARGS__); \
	ui_draw_text(line, ui_scaled_pos(UI_POS_TOP | UI_POS_LEFT, vec2i(4, y)), UI_SIZE_8, UI_COLOR_ACCENT); \
	y += 10

	STAT_LINE("%s %s", render_classic_path() ? "CLASSIC DRAW" : "OPTIMIZED DRAW", render_stats_ready() ? "" : "WAIT");
	STAT_LINE("TRK US %u %u %u %u",
		(unsigned)render_stats_view_us(0), (unsigned)render_stats_view_us(1),
		(unsigned)render_stats_view_us(2), (unsigned)render_stats_view_us(3));
	STAT_LINE("SEC CULL %u PART %u", (unsigned)s->sections_culled, (unsigned)s->sections_partial);
	STAT_LINE("SEC INSIDE %u CLS %u", (unsigned)s->sections_inside, (unsigned)s->classic_sections);
	STAT_LINE("FACE IN %u REJ %u", (unsigned)s->faces_in, (unsigned)s->faces_rejected);
	STAT_LINE("FACE FB %u SENT %u", (unsigned)s->faces_fallback, (unsigned)s->faces_sent);
	STAT_LINE("VTX REQ %u", (unsigned)s->vtx_requests);
	STAT_LINE("HIT %u MISS %u %s", (unsigned)s->vtx_hits, (unsigned)s->vtx_misses,
		((int)s->vtx_requests - (int)s->vtx_hits - (int)s->vtx_misses) <= 1 ? "OK" : "ERR");
	STAT_LINE("XFORM SHARED %u", (unsigned)s->xform_shared);
	STAT_LINE("XFORM CLASSIC %u", (unsigned)s->xform_classic);
	STAT_LINE("QUAD CALL %u REJ %u", (unsigned)s->quad_calls, (unsigned)s->quad_rejected);
	STAT_LINE("QUADS TO PVR %u", (unsigned)s->quads_to_pvr);
	STAT_LINE("HUNK KB %u OF %u", (unsigned)(mem_hunk_used() / 1024), (unsigned)(MEM_HUNK_BYTES / 1024));
#undef STAT_LINE
}
#endif

// Step 22: 1 = the opaque objects of the scenery are drawn in the opaque list
// (pass 1), the others in the transparent list as before. Measurements
// (MESURE_AUTO): 0 = everything in the transparent list, to compare.
int race_opaque_scene = 1;

// Step 26: 1 = the opaque objects of the scenery are drawn for all the views
// object by object (pass 3 of scene_draw_objects_split, see scene.c), 0 = view
// by view as at step 25 (measurements, MESURE_AUTO).
// Step 32: 0. On the console, object by object froze the whole console at 3
// and 4 players (black box of diag33: the scenery pass object by object, about
// 160 changes of the user clip per image); view by view (diag33b) finished the
// 7 circuits at 3 and 4 players, as fast (SUIVI, "Gels de la console").
#if MESURE_AUTO
int race_scene_by_object = 0;
#else
#define race_scene_by_object 0
#endif

// Step 29: 1 = the track is drawn in the opaque list (pass 1, after the
// scenery), except its pads and its faces with transparent texels, drawn in
// the transparent list at the place of the track; 0 = all the track in the
// transparent list, as at step 27 (measurements, MESURE_AUTO).
#if MESURE_AUTO
int race_opaque_track = 1;
#else
#define race_opaque_track 1
#endif

static void race_draw_split(void) {
	int x, y, w, h;
	const int opaque_scene = race_opaque_scene && !render_classic_path();
	const int by_object = opaque_scene && race_scene_by_object;
	const int opaque_track = opaque_scene && race_opaque_track;

	// Pass 1, opaque list: the sky of every viewport, and (step 22) its opaque
	// objects of the scenery
	for (int p = 0; p < g.num_players; p++) {
		race_viewport_rect(p, &x, &y, &w, &h);
		render_set_viewport(x, y, w, h);

		camera_t *camera = camera_of_player(p);
		g.render_pilot = g.human_pilot[p];
		render_set_view(camera->position, camera->angle);
		scene_draw_sky(camera);

		if (by_object) {
			// step 26: objects seen in this view, drawn below with the others
			render_set_view(camera->position, camera->angle);
			scene_cull_view(camera, p);
			render_view_save(p);
		}
		else if (opaque_scene) {
			render_set_view(camera->position, camera->angle);
			render_set_op(1);
			scene_draw_objects_split(camera, p, 1);
			render_set_op(0);
		}
	}
	if (by_object) {
		// step 26: the opaque objects of all the views, object by object
		scene_pairs_build(g.num_players);
		render_set_op(1);
		scene_draw_objects_split(camera_of_player(g.num_players - 1), g.num_players - 1, 3);
		render_set_op(0);
	}
	if (opaque_track) {
		// step 29: the track of every view, after the scenery: where a face of
		// the track and a polygon of the scenery have the same depth, the
		// scenery stays in front, as when the track was in the transparent list
		render_set_op(1);
		for (int p = 0; p < g.num_players; p++) {
			race_viewport_rect(p, &x, &y, &w, &h);
			render_set_viewport(x, y, w, h);
			camera_t *camera = camera_of_player(p);
			g.render_pilot = g.human_pilot[p];
			render_set_view(camera->position, camera->angle);
			render_track_later_begin(p);
			render_set_cull_backface(false);
			track_draw(camera);
			render_set_cull_backface(true);
		}
		render_set_op(0);
	}

	// Pass 2, transparent list: everything else, viewport by viewport
	render_begin_transparent_list();

	int saved_ui_scale = ui_get_scale();
	for (int p = 0; p < g.num_players; p++) {
		race_viewport_rect(p, &x, &y, &w, &h);
		render_set_viewport(x, y, w, h);

		camera_t *camera = camera_of_player(p);
		g.render_pilot = g.human_pilot[p];

		render_set_view(camera->position, camera->angle);

		if (opaque_scene) {
			scene_draw_objects_split(camera, p, 2); // the objects kept by pass 1
		}
		else {
			scene_draw_objects(camera);
		}

		render_set_cull_backface(false);
		if (opaque_track) {
			track_draw_later(p); // step 29: the faces kept for this list
		}
		else {
			track_draw(camera);
		}
		render_set_cull_backface(true);

		ships_draw();
		droid_draw_split(g.num_players); // step 35: droids at the same place drawn once

		weapons_draw();
		particles_draw();

		// deferred trees and other things
		if (sprites_to_draw) {
			render_set_depth_write(false);
			draw_all_sprites();
			render_set_depth_write(true);
		}

		// Draw 2d, in the viewport
		render_set_view_2d();
		ui_set_scale(1);
		if (flags_is(g.ships[g.render_pilot].flags, SHIP_RACING)) {
			hud_draw(&g.ships[g.render_pilot]);
		}
		ui_set_scale(saved_ui_scale);
	}

	// Menus use the whole screen
	render_reset_viewport();
	g.render_pilot = g.pilot;
	render_set_view_2d();

	if (debug_capture) {
		// Which drawing is it? Written in the black band between the viewports
		ui_draw_text_centered(
			render_classic_path() ? "CLASSIC DRAW" : "OPTIMIZED DRAW",
			ui_scaled_pos(UI_POS_TOP | UI_POS_CENTER, vec2i(0, 116)),
			UI_SIZE_8, UI_COLOR_DEFAULT
		);
	}

#if RENDER_STATS
	race_stats_overlay();
	render_stats_frame_end();
#endif

	if (active_menu && !debug_capture) {
		if (!menu_is_scroll_text) {
			vec2i_t size = render_size();
			render_push_2d(vec2i(0, 0), size, rgba(0, 0, 0, is_paused ? SPLIT_PAUSE_DIM : 128), RENDER_NO_TEXTURE);
		}
		race_menu_update();
	}
}

// The in-race menus read the controller of player 1, except the pause menu:
// the one of the player who paused the race (see race_update())
static void race_menu_update(void) {
	input_set_current_player(is_paused ? paused_by : 0);
	menu_update(active_menu);
	input_set_current_player(0);
}

// Step 21a: the logic of the race (pause, ships, droids, cameras, weapons,
// particles, animated scenery) is done by game_update_logic() before
// render_frame_prepare(), which waits until the graphics chip starts drawing
// the previous image: the processor works during this wait instead of after it
// (see SUIVI, step 21). race_update() does it itself when it was not done.
static bool race_logic_done = false;

void race_update_logic(void) {
	race_logic_done = true;
	if (is_paused) {
		// The player who paused the race controls the pause
		input_set_current_player(paused_by);
		if (!active_menu) {
			active_menu = pause_menu_init(paused_by);
		}
		if (input_pressed(A_MENU_QUIT)) {
			race_unpause();
		}

		// Debug: while paused, the view change button freezes the time, hides the
		// menu and switches between the classic and the optimized drawing. The two
		// images can be compared pixel by pixel (see render_set_classic_path).
		if (input_pressed(A_CHANGE_VIEW)) {
			debug_capture = true;
			system_time_scale_set(0);
			render_set_classic_path(!render_classic_path());
		}
		else if (debug_capture && (input_pressed(A_MENU_START) || input_pressed(A_MENU_BACK) || input_pressed(A_MENU_X) || input_pressed(A_MENU_SELECT))) {
			// back to the pause menu
			race_debug_capture_reset();
		}
		input_set_current_player(0);
	}
	else {
		ships_update();
		for (int p = 0; p < g.num_players; p++) {
			ship_t *player_ship = &g.ships[g.human_pilot[p]];
			droid_update(droid_of_player(p), player_ship);
			camera_update(camera_of_player(p), player_ship, droid_of_player(p));
		}
		ShakeScreen();
		weapons_update();
		particles_update();
		scene_update();
		if (g.race_type != RACE_TYPE_TIME_TRIAL) {
			track_cycle_pickups();
		}

		if (g.is_attract_mode) {
			if (input_pressed(A_MENU_START) || input_pressed(A_MENU_SELECT)) {
				render_state.in_race = 0;
				sfx_music_pause();
				game_set_scene(GAME_SCENE_MAIN_MENU);
			}
			float duration = system_time() - attract_start_time;
			float credwait = 85;
			if (ui_get_scale() == 1)
				credwait = 90;

			if ((!active_menu && duration > 35) || duration > credwait) {
				render_state.in_race = 0;
				sfx_music_pause();
				game_set_scene(GAME_SCENE_TITLE);
			}
		}
		else if (active_menu == NULL) {
			// Any player can pause the race (START)
			for (int p = 0; p < g.num_players; p++) {
				input_set_current_player(p);
				if (input_pressed(A_MENU_START) || input_pressed(A_MENU_QUIT)) {
					paused_by = p;
					race_pause();
					break;
				}
			}
			input_set_current_player(0);
		}
	}
}

void race_update(void) {
	if (!race_logic_done) {
		race_update_logic();
	}
	race_logic_done = false;

	g.render_pilot = g.pilot;
	if (g.num_players > 1) {
		race_draw_split();
		return;
	}

	// Draw 3D
	render_set_view(g.camera.position, g.camera.angle);

	scene_draw(&g.camera);

	render_set_cull_backface(false);
	track_draw(&g.camera);
	render_set_cull_backface(true);

	// fewer cache misses when disabling interrupts around some draw calls
//	irq_disable();
	ships_draw();
	droid_draw(&g.droid);

	weapons_draw();
	particles_draw();
//	irq_enable();

	// deferred trees and other things
 	if (sprites_to_draw) {
		render_set_depth_write(false);
		draw_all_sprites();
		render_set_depth_write(true);
	}

	// Draw 2d
	render_set_view_2d();

	if (g.is_attract_mode && !active_menu) {
		ui_draw_text("DEMO MODE", ui_scaled_pos(UI_POS_TOP | UI_POS_CENTER, vec2i(-56, 24)), UI_SIZE_8, UI_COLOR_ACCENT);
	}

	if (flags_is(g.ships[g.pilot].flags, SHIP_RACING)) {
		hud_draw(&g.ships[g.pilot]);
	}

#if RENDER_STATS
	race_stats_overlay();
	render_stats_frame_end();
#endif

	if (active_menu && !debug_capture) {
		if (!menu_is_scroll_text) {
			vec2i_t size = render_size();
			render_push_2d(vec2i(0, 0), size, rgba(0, 0, 0, 128), RENDER_NO_TEXTURE);
		}
		race_menu_update();
	}
}

// Is this pilot valid and not taken yet by a human player?
static bool race_pilot_is_free(int pilot) {
	if (pilot < 0 || pilot >= NUM_PILOTS) {
		return false;
	}
	for (int p = 0; p < g.num_players; p++) {
		if (g.human_pilot[p] == pilot) {
			return false;
		}
	}
	return true;
}

void race_start(void) {
	race_debug_capture_reset();

	// Human players. Player 0 is the one who picked a ship in the menus.
	g.num_players = 1;
	g.human_pilot[0] = g.pilot;
	if (!g.is_attract_mode && g.race_type != RACE_TYPE_TIME_TRIAL) {
		int wanted = g.players_chosen;
#if MULTIPLAYER_TEST
		wanted = MULTIPLAYER_MAX_PLAYERS;
#endif
		// never more players than controllers plugged in
		int controllers = platform_num_controllers();
		if (wanted > controllers) {
			wanted = controllers;
		}
		if (wanted > MULTIPLAYER_MAX_PLAYERS) {
			wanted = MULTIPLAYER_MAX_PLAYERS;
		}
		if (g.race_type != RACE_TYPE_SINGLE && !MULTIPLAYER_TEST) {
			wanted = 1;
		}
		// The other players chose their ship in the menus (see page_ships_init()).
		// Test builds, without these choices: the pilots after the one of player 1.
		int next = g.pilot;
		while (g.num_players < wanted) {
			int pilot = (g.num_players < g.players_chosen) ? g.chosen_pilot[g.num_players] : -1;
			if (!race_pilot_is_free(pilot)) {
				do {
					next = (next + 1) % NUM_PILOTS;
				} while (!race_pilot_is_free(next));
				pilot = next;
			}
			g.human_pilot[g.num_players++] = pilot;
		}
	}

	// Options of the circuits page, for a race of several players only
	g.race_without_cpu = (g.num_players > 1) && g.no_cpu_opponents;
	g.race_mirror = (g.num_players > 1) && g.mirror_mode;
	render_set_mirror(g.race_mirror);

	render_state.in_race = 1;
	active_menu = NULL;
	sfx_reset();
	scene_init();
	if (g.circut == CIRCUT_TERRAMAX) {
		render_reset_proj(256000.0f);
	} else if (g.circut == CIRCUT_ALTIMA_VII) {
		render_reset_proj(128000.0f);
	} else {
		render_reset_proj(96000.0f);
	}
	g.render_pilot = g.pilot;
	players_finished = 0;
	for (int p = 0; p < g.num_players; p++) {
		camera_init(camera_of_player(p), g.track.sections);
		camera_of_player(p)->update_func = camera_update_race_intro;
	}
	ships_init(g.track.sections);
	for (int p = 0; p < g.num_players; p++) {
		droid_init(droid_of_player(p), &g.ships[g.human_pilot[p]]);
	}
	particles_init();
	weapons_init();

	for (int i = 0; i < len(g.race_ranks); i++) {
		g.race_ranks[i].points = 0;
		g.race_ranks[i].pilot = i;
	}
	for (int i = 0; i < len(g.lap_times); i++) {
		for (int j = 0; j < len(g.lap_times[i]); j++) {
			g.lap_times[i][j] = 0;
		}
	}
	g.is_new_race_record = false;
	g.is_new_lap_record = false;
	g.best_lap = 0;
	g.race_time = 0;
}

void race_restart(void) {
	race_unpause();

	if (g.race_type == RACE_TYPE_CHAMPIONSHIP) {
		g.lives--;
		if (g.lives == 0) {
			race_release_control();
			active_menu = game_over_menu_init();
			return;
		}
	}

	race_start();
}

static bool sort_points_compare(pilot_points_t *pa, pilot_points_t *pb) {
	return (pa->points < pb->points);
}

// Single player: same as race_end(). Several players: a player who finishes
// gets his ship released (autopilot), the race ends when all of them finished.
void race_player_finished(int player) {
	if (g.num_players <= 1) {
		race_end();
		return;
	}

	players_finished |= (1 << player);

	ship_t *ship = &g.ships[g.human_pilot[player]];

	// Remember the result of this player
	player_result_t *result = &g.player_results[player];
	result->position = ship->position_rank;
	result->race_time = 0;
	result->best_lap = g.lap_times[g.human_pilot[player]][0];
	for (int i = 0; i < NUM_LAPS; i++) {
		float lap_time = g.lap_times[g.human_pilot[player]][i];
		result->race_time += lap_time;
		if (lap_time < result->best_lap) {
			result->best_lap = lap_time;
		}
	}

	flags_rm(ship->flags, SHIP_RACING);
	ship->remote_thrust_max = 3160;
	ship->remote_thrust_mag = 32;
	ship->speed = 3160;
	camera_of_player(player)->update_func = camera_update_attract_random;

	if (players_finished == ((1 << g.num_players) - 1)) {
		race_end();
	}
}

void race_end(void) {
	vibration_stop_all();
	race_release_control();

	// Several players: one results table for everybody, no highscores
	if (g.num_players > 1) {
		active_menu = race_results_menu_init();
		return;
	}

	g.race_position = g.ships[g.pilot].position_rank;

	g.race_time = 0;
	g.best_lap = g.lap_times[g.pilot][0];
	for (int i = 0; i < NUM_LAPS; i++) {
		g.race_time += g.lap_times[g.pilot][i];
		if (g.lap_times[g.pilot][i] < g.best_lap) {
			g.best_lap = g.lap_times[g.pilot][i];
		}
	}

	highscores_t *hs = &save.highscores[g.race_class][g.circut][g.highscore_tab];
	if (g.best_lap < hs->lap_record) {
		hs->lap_record = g.best_lap;
		g.is_new_lap_record = true;
		save.is_dirty = true;
	}

	for (int i = 0; i < NUM_HIGHSCORES; i++) {
		if (g.race_time < hs->entries[i].time) {
			g.is_new_race_record = true;
			break;
		}
	}

	if (g.race_type == RACE_TYPE_CHAMPIONSHIP) {
		for (int i = 0; i < len(def.race_points_for_rank); i++) {
			g.race_ranks[i].points = def.race_points_for_rank[i];

			// Find the pilot for this race rank in the championship table
			for (int j = 0; j < len(g.championship_ranks); j++) {
				if (g.race_ranks[i].pilot == g.championship_ranks[j].pilot) {
					g.championship_ranks[j].points += def.race_points_for_rank[i];
					break;
				}
			}
		}
		sort(g.championship_ranks, len(g.championship_ranks), sort_points_compare);
	}

	active_menu = race_stats_menu_init();
}

void race_next(void) {
	int next_circut = g.circut + 1;

	// Championship complete
	if (
		(save.has_bonus_circuts && next_circut >= NUM_CIRCUTS) ||
		(!save.has_bonus_circuts && next_circut >= NUM_NON_BONUS_CIRCUTS)
	) {
		if (g.race_class == RACE_CLASS_RAPIER) {
			if (save.has_bonus_circuts) {
				active_menu = text_scroll_menu_init(def.congratulations.rapier_all_circuts, len(def.congratulations.rapier_all_circuts));
			}
			else {
				save.has_bonus_circuts = true;
				active_menu = text_scroll_menu_init(def.congratulations.rapier, len(def.congratulations.rapier));
			}
		}
		else {
			save.has_rapier_class = true;
			if (save.has_bonus_circuts) {
				active_menu = text_scroll_menu_init(def.congratulations.venom_all_circuts, len(def.congratulations.venom_all_circuts));
			}
			else {
				active_menu = text_scroll_menu_init(def.congratulations.venom, len(def.congratulations.venom));
			}
		}
		save.is_dirty = true;
		menu_is_scroll_text = true;
	}

	// Next track
	else {
		g.circut = next_circut;
		sfx_music_pause();
		game_set_scene(GAME_SCENE_RACE);
	}
}

void race_release_control(void) {
	flags_rm(g.ships[g.pilot].flags, SHIP_RACING);
	g.ships[g.pilot].remote_thrust_max = 3160;
	g.ships[g.pilot].remote_thrust_mag = 32;
	g.ships[g.pilot].speed = 3160;
	g.camera.update_func = camera_update_attract_random;
}

void race_pause(void) {
	vibration_stop_all();
	sfx_pause();
	is_paused = true;
}

static void race_debug_capture_reset(void) {
	debug_capture = false;
	system_time_scale_set(1.0f);
	render_set_classic_path(0);
}

void race_unpause(void) {
	sfx_unpause();
	is_paused = false;
	paused_by = 0;
	active_menu = NULL;
	race_debug_capture_reset();
}
