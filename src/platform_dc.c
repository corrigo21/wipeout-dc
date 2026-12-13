#include "platform.h"
#include "input.h"
#include "system.h"
#include "utils.h"
#include "mem.h"
#include "types.h"
#include "vibration.h"

#include "wipeout/game.h"

#include <string.h>
#include <sys/time.h>

#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/vmu_fb.h>
#include <dc/vmu_pkg.h>

#if MESURE_AUTO
// Measurement discs (step 25): the first 1152 bytes of the section .sub3 left
// empty, before render_track_quad() (render_dc.c), the drawing of the track as
// at step 24. platform_dc.o comes before render_dc.o in the link, so this comes
// first in .sub3; in the code cache, render_track_quad() then avoids the start
// of .sub0 (update_header() ... render_set_cull_backface(), 0x3fc bytes with
// GCC 15, a margin for another compiler) and lands on the code of the scenery
// (see CODE_DRAW in render.h).
__asm__(".section .sub3,\"ax\",@progbits\n\t.globl _mesure_sub3_pad\n_mesure_sub3_pad:\n\t.skip 1152\n\t.previous");
#endif

// Step 26: the first bytes of the section .sub4 left empty, before
// render_view_select() (render_dc.c), called during the opaque pass of the
// scenery each time the next object is drawn in another view: in the code
// cache, it then lands on the lines of the drawing of the track
// (track_face_pad() in .sub0), not used during that pass, and not on the code
// of the scenery (see CODE_DRAW in render.h). Step 27: 2048 bytes (lines 64 to
// 76; 1280 before, lines 40 to 52, now those of render_header_only()).
__asm__(".section .sub4,\"ax\",@progbits\n\t.globl _render_view_pad\n_render_view_pad:\n\t.skip 2048\n\t.previous");

// Step 27: the first 3232 bytes of the section .sub5 left empty, before
// object_draw_projected() (object.c, CODE_PROJ), which then takes lines 101 to
// 183 of the code cache: the end of render_track_faces() and
// object_draw_compact() (.sub0), which do not run while the ships, the droids
// and the weapons are drawn; nor in the scenery, where it only draws the few
// objects without a compact list (and all of them in the measurements, mode
// ANCIEN: there, object_draw_compact() does not run). outils/cache_code.py
// checks it.
__asm__(".section .sub5,\"ax\",@progbits\n\t.globl _object_proj_pad\n_object_proj_pad:\n\t.skip 3232\n\t.previous");

// Step 34: the first 2048 bytes of the section .sub6 left empty, before
// ships_draw() (ship.c, CODE_SHIPS), which then takes lines 64 to 106 of the
// code cache: those of the track (track_face_pad(), render_track_faces() in
// .sub0), not used while the ships are drawn, and not those of update_header(),
// render_sphere_frustum(), render_set_model_mat(), render_project_vertices(),
// object_draw_compact(), object_draw(), xform_all_verts(), ta_send32() (.sub0)
// or render_tri() (shadows). outils/cache_code.py checks it.
__asm__(".section .sub6,\"ax\",@progbits\n\t.globl _ship_draw_pad\n_ship_draw_pad:\n\t.skip 2048\n\t.previous");

uint16_t old_buttons = 0, rel_buttons = 0;

extern uint8_t allow_exit;
static volatile int wants_to_exit = 0;
void *gamepad;
char *path_assets = "";
char *path_userdata = "";
char *temp_path = NULL;

void draw_vmu_icon(void);

void platform_exit(void) {
	if (allow_exit)
		wants_to_exit = 1;
}

void *platform_find_gamepad(void) {
	return NULL;
}

int if_to_await = 0;

#define configDeadzone (0x04)

static uint16_t old_buttons_p[INPUT_MAX_PLAYERS];

// -----------------------------------------------------------------------------
// Controllers and players. Player N is the Nth controller found, in port order
// (A to D), but the port of each player is kept in a table (player_port)
// instead of being looked up again at every frame:
// - KallistiOS disconnects a controller that misses one of its periodic checks
//   and connects it again a few frames later (maple_irq.c). Looked up by rank,
//   the next players would shift during these frames (player 2 reading the
//   controller of player 3).
// - The table changes only when the set of controllers has stayed the same for
//   CONTROLLERS_STABLE_TIME, and never during a race (the demo excepted): a
//   player whose controller is pulled out keeps their number, and gets their
//   ship back by plugging a controller into the same port.
#define CONTROLLERS_STABLE_TIME 0.5f
#define CONTROLLER_RELEASE_TIME 0.25f // missing for longer: its buttons are released

static int player_port[INPUT_MAX_PLAYERS] = {-1, -1, -1, -1};
static uint8_t ports_mapped = 0;    // ports of the controllers in player_port
static uint8_t ports_candidate = 0; // ports seen lately, not mapped yet
static float ports_candidate_since = 0;
static bool ports_init = false;
static bool player_missing[INPUT_MAX_PLAYERS];
static float player_missing_since[INPUT_MAX_PLAYERS];
static bool player_released[INPUT_MAX_PLAYERS];

// The controller in a port (NULL: none, or disconnected for the moment)
static maple_device_t *port_controller(int port)
{
	maple_device_t *dev = maple_enum_dev(port, 0);
	return (dev && (dev->info.functions & MAPLE_FUNC_CONTROLLER)) ? dev : NULL;
}

static void players_assign(uint8_t ports)
{
	int player = 0;
	for (int port = 0; port < MAPLE_PORT_COUNT && player < INPUT_MAX_PLAYERS; port++) {
		if (ports & (1 << port))
			player_port[player++] = port;
	}
	for (; player < INPUT_MAX_PLAYERS; player++)
		player_port[player] = -1;
	ports_mapped = ports;
}

static void players_update(void)
{
	uint8_t ports = 0;
	for (int port = 0; port < MAPLE_PORT_COUNT; port++) {
		if (port_controller(port))
			ports |= 1 << port;
	}
	float now = platform_now();
	if (!ports_init) {
		ports_init = true;
		players_assign(ports);
		ports_candidate = ports;
		return;
	}
	if (ports == ports_mapped) {
		ports_candidate = ports;
		return;
	}
	if (ports != ports_candidate) {
		ports_candidate = ports;
		ports_candidate_since = now;
		return;
	}
	bool racing = render_state.in_race && !g.is_attract_mode;
	if (!racing && now - ports_candidate_since >= CONTROLLERS_STABLE_TIME)
		players_assign(ports);
}

// Port of the controller of a player (-1: no controller)
int platform_player_port(int player)
{
	if (!ports_init)
		players_update();
	return (player >= 0 && player < INPUT_MAX_PLAYERS) ? player_port[player] : -1;
}

// Number of controllers plugged in (up to INPUT_MAX_PLAYERS)
int platform_num_controllers(void)
{
	if (!ports_init)
		players_update();
	int n = __builtin_popcount(ports_mapped);
	return n < INPUT_MAX_PLAYERS ? n : INPUT_MAX_PLAYERS;
}

// All the buttons of a player released (controller missing)
static void controller_release(int player)
{
	static const button_t buttons[] = {
		INPUT_GAMEPAD_L_STICK_LEFT, INPUT_GAMEPAD_L_STICK_RIGHT, INPUT_GAMEPAD_L_STICK_UP, INPUT_GAMEPAD_L_STICK_DOWN,
		INPUT_GAMEPAD_START, INPUT_GAMEPAD_A, INPUT_GAMEPAD_B, INPUT_GAMEPAD_X, INPUT_GAMEPAD_Y,
		INPUT_GAMEPAD_L_TRIGGER, INPUT_GAMEPAD_R_TRIGGER,
		INPUT_GAMEPAD_DPAD_UP, INPUT_GAMEPAD_DPAD_DOWN, INPUT_GAMEPAD_DPAD_LEFT, INPUT_GAMEPAD_DPAD_RIGHT,
	};
	for (unsigned i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++)
		input_set_player_button_state(player, buttons[i], 0);
	old_buttons_p[player] = 0;
	if (player == 0)
		old_buttons = 0;
}

static void pump_controller(int player, cont_state_t *state)
{
	uint16_t rel = (old_buttons_p[player] ^ state->buttons);
	if (player == 0)
		rel_buttons = rel;

#if 0
	if (state->ltrig && state->rtrig) {
		char ssfn[256];
		sprintf(ssfn, "/pc/race_%d_%d.pnm", g.race_class, g.circut);
		vid_screen_shot(ssfn);
	}
#endif

	if ((state->buttons & CONT_START) && state->ltrig && state->rtrig)
		platform_exit();

	int last_joyx = state->joyx;
	int last_joyy = state->joyy;

	if (last_joyy == -128)
		last_joyy = -127;

	const uint32_t magnitude_sq = (uint32_t)(last_joyx * last_joyx) + (uint32_t)(last_joyy * last_joyy);

	float stick_x = 0;
	float stick_y = 0;

	if (magnitude_sq > (uint32_t)(configDeadzone * configDeadzone)) {
		stick_x = clamp(((float)last_joyx / 127.0f), -1.0f, 1.0f);
		stick_y = clamp(((float)last_joyy / 127.0f), -1.0f, 1.0f);
	}

	// joystick
	if (stick_x < 0) {
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_LEFT, -stick_x);
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_RIGHT, 0);
	} else {
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_RIGHT, stick_x);
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_LEFT, 0);
	}

	if (stick_y < 0) {
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_UP, -stick_y);
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_DOWN, 0);
	} else {
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_DOWN, stick_y);
		input_set_player_button_state(player, INPUT_GAMEPAD_L_STICK_UP, 0);
	}

	// work-around so the remap menu is functional
	if (if_to_await)
		input_set_player_button_state(player, INPUT_GAMEPAD_START, (state->buttons & CONT_START) && (rel & CONT_START) ? 1.0f : 0.0f);
	else
		input_set_player_button_state(player, INPUT_GAMEPAD_START, (state->buttons & CONT_START) ? 1.0f : 0.0f);

	// work-around so the remap menu is functional
	if (if_to_await)
		input_set_player_button_state(player, INPUT_GAMEPAD_A, (state->buttons & CONT_A) && (rel & CONT_A) ? 1.0f : 0.0f);
	else
		input_set_player_button_state(player, INPUT_GAMEPAD_A, (state->buttons & CONT_A) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_B, (state->buttons & CONT_B) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_X, (state->buttons & CONT_X) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_Y, (state->buttons & CONT_Y) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_L_TRIGGER, ((uint8_t)state->ltrig) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_R_TRIGGER, ((uint8_t)state->rtrig) ? 1.0f : 0.0f);

	input_set_player_button_state(player, INPUT_GAMEPAD_DPAD_UP, (state->buttons & CONT_DPAD_UP) ? 1.0f : 0.0f);
	input_set_player_button_state(player, INPUT_GAMEPAD_DPAD_DOWN, (state->buttons & CONT_DPAD_DOWN) ? 1.0f : 0.0f);
	input_set_player_button_state(player, INPUT_GAMEPAD_DPAD_LEFT, (state->buttons & CONT_DPAD_LEFT) ? 1.0f : 0.0f);
	input_set_player_button_state(player, INPUT_GAMEPAD_DPAD_RIGHT, (state->buttons & CONT_DPAD_RIGHT) ? 1.0f : 0.0f);

	old_buttons_p[player] = state->buttons;
	if (player == 0)
		old_buttons = state->buttons;
}

void platform_pump_events()
{
	players_update();
	float now = platform_now();

	for (int player = 0; player < INPUT_MAX_PLAYERS; player++) {
		if (player_port[player] < 0)
			continue;

		// The state is copied with interrupts off: a disconnection (vertical
		// blank interrupt) frees the status buffer of the controller.
		maple_device_t *cont = port_controller(player_port[player]);
		cont_state_t state;
		bool ok = false;
		int irq = irq_disable();
		if (cont && cont->valid && cont->status_valid && cont->status) {
			state = *(cont_state_t *)cont->status;
			ok = true;
		}
		irq_restore(irq);

		if (!ok) {
			// Missing: pulled out, or connected again by KallistiOS and not
			// read yet. Never wait for it (maple_dev_status() would loop until
			// the next exchange on the controller bus: up to 50 ms on a real
			// console). Its last state is kept; after CONTROLLER_RELEASE_TIME,
			// its buttons are released.
			if (!player_missing[player]) {
				player_missing[player] = true;
				player_missing_since[player] = now;
			}
			else if (!player_released[player] && now - player_missing_since[player] > CONTROLLER_RELEASE_TIME) {
				controller_release(player);
				player_released[player] = true;
			}
			continue;
		}
		player_missing[player] = false;
		player_released[player] = false;

		pump_controller(player, &state);
	}

	vibration_update();
}

static float Sys_FloatTime(void) {
  struct timeval tp;
  struct timezone tzp;
  static int secbase = 0;

  gettimeofday(&tp, &tzp);

#define divisor 0.000001f

  if (!secbase) {
    secbase = tp.tv_sec;
    return tp.tv_usec * divisor;
  }

  return (tp.tv_sec - secbase) + tp.tv_usec * divisor;
}

float platform_now(void) {
	return (float)Sys_FloatTime();
}

bool platform_get_fullscreen(void) {
	return true;
}

void platform_set_fullscreen(bool fullscreen) {
}

char platfn[256];

char *platform_get_fn(const char *name) {
	return strcat(strcpy(platfn, path_assets), name);
}

FILE *platform_open_asset(const char *name, const char *mode) {
	char *path = strcat(strcpy(temp_path, path_assets), name);
	return fopen(path, mode);
}

uint8_t *platform_load_asset(const char *name, uint32_t *bytes_read) {
	char *path = strcat(strcpy(temp_path, path_assets), name);
	return file_load(path, bytes_read);
}


char *get_vmu_fn(maple_device_t *vmudev, char *fn);
int vmu_check(void);
extern int32_t ControllerPakStatus;
extern int32_t Pak_Memory;
extern const unsigned short vmu_icon_pal[16];
extern uint8_t icon1_data[512*3];

uint8_t *platform_load_userdata(const char *name, uint32_t *bytes_read) {
	ssize_t size;
	maple_device_t *vmudev = NULL;
	uint8_t *data;
	ControllerPakStatus = 0;

	vmu_check();

	vmudev = maple_enum_type(0, MAPLE_FUNC_MEMCARD);
	if (!vmudev) {
		dbgio_printf("platform_load_userdata: could not enum\n");
		*bytes_read = 0;
		return NULL;
	}

	file_t d = fs_open(get_vmu_fn(vmudev, "wipeout.dat"), O_RDONLY | O_META);
	if (-1 == d) {
		dbgio_printf("platform_load_userdata: could not fs_open %s\n", get_vmu_fn(vmudev, "wipeout.dat"));
		*bytes_read = 0;
		return NULL;
	}

	size = fs_total(d);
	data = calloc(1, size);

	if (!data) {
		fs_close(d);
 		*bytes_read = 0;
		dbgio_printf("platform_load_userdata: could not calloc data\n");
		return NULL;
	}

	vmu_pkg_t pkg;
	memset(&pkg, 0, sizeof(pkg));
	ssize_t res = fs_read(d, data, size);

	if (res < 0) {
		fs_close(d);
 		*bytes_read = 0;
		dbgio_printf("platform_load_userdata: could not fs_read\n");
		return NULL;
	}
	ssize_t total = res;
	while (total < size) {
		res = fs_read(d, data + total, size - total);
		if (res < 0) {
			fs_close(d);
			*bytes_read = 0;
			dbgio_printf("platform_load_userdata: could not fs_read\n");
			return NULL;
		}
		total += res;
	}

	if (total != size) {
		fs_close(d);
 		*bytes_read = 0;
		dbgio_printf("platform_load_userdata: total != size\n");
		return NULL;
	}

	fs_close(d);

	if(vmu_pkg_parse(data, size, &pkg) < 0) {
		free(data);
 		*bytes_read = 0;
		dbgio_printf("platform_load_userdata: could not vmu_pkg_parse\n");
		return NULL;
	}

	uint8_t *bytes = mem_temp_alloc(pkg.data_len);
	if (!bytes) {
		free(data);
 		*bytes_read = 0;
		dbgio_printf("platform_load_userdata: could not mem_temp_alloc bytes\n");
		return NULL;
	}

	memcpy(bytes, pkg.data, pkg.data_len);
	ControllerPakStatus = 1;
	free(data);

	*bytes_read = pkg.data_len;

	return bytes;
}

#define USERDATA_BLOCK_COUNT 6

uint32_t platform_store_userdata(const char *name, void *bytes, int32_t len) {
	uint8 *pkg_out;
	ssize_t pkg_size;
	maple_device_t *vmudev = NULL;

	ControllerPakStatus = 0;

	vmu_check();

	vmudev = maple_enum_type(0, MAPLE_FUNC_MEMCARD);
	if (!vmudev) {
		dbgio_printf("platform_store_userdata: could not enum\n");
		return 0;
	}

	vmu_pkg_t pkg;
	memset(&pkg, 0, sizeof(vmu_pkg_t));
	strcpy(pkg.desc_short,"Wipeout userdata");
	strcpy(pkg.desc_long, "Wipeout userdata");
	strcpy(pkg.app_id, "Wipeout");
	pkg.icon_cnt = 3;
	pkg.icon_data = icon1_data;
	pkg.icon_anim_speed = 4;
	memcpy(pkg.icon_pal, vmu_icon_pal, sizeof(vmu_icon_pal));
	pkg.data_len = len;
	pkg.data = bytes;

	file_t d = fs_open(get_vmu_fn(vmudev, "wipeout.dat"), O_RDONLY | O_META);
	if (-1 == d) {
		if (Pak_Memory < USERDATA_BLOCK_COUNT){
			dbgio_printf("platform_store_userdata: no wipeout file and not enough space\n");
			return 0;
		}
		d = fs_open(get_vmu_fn(vmudev, "wipeout.dat"), O_RDWR | O_CREAT | O_META);
		if (-1 == d) {
			dbgio_printf("platform_store_userdata: cant open wipeout for rdwr|creat\n");
			return 0;
		}
	} else {
		fs_close(d);
		d = fs_open(get_vmu_fn(vmudev, "wipeout.dat"), O_WRONLY | O_META);
		if (-1 == d) {
			dbgio_printf("platform_store_userdata: could not open file\n");
			return 0;
		}
	}

	vmu_pkg_build(&pkg, &pkg_out, &pkg_size);
	if (!pkg_out || pkg_size <= 0) {
		dbgio_printf("platform_store_userdata: vmu_pkg_build failed\n");
		fs_close(d);
		return 0;
	}

	ssize_t rv = fs_write(d, pkg_out, pkg_size);
	ssize_t total = rv;
	while (total < pkg_size) {
		rv = fs_write(d, pkg_out + total, pkg_size - total);
		if (rv < 0) {
			dbgio_printf("platform_store_userdata: could not fs_write\n");
			fs_close(d);
			return -2;
		}
		total += rv;
	}

	fs_close(d);

	free(pkg_out);

	if (total == pkg_size) {
		ControllerPakStatus = 1;
		return len;
	} else {
	    return 0;
	}
}

#define PLATFORM_WINDOW_FLAGS 0

extern	vec2i_t screen_size;

void platform_video_init(void) {
	// wonderful banding-free dithering-free 24-bit color
	vid_set_mode(DM_640x480, PM_RGB888);
}

void platform_video_cleanup(void) {
	; //
}

void platform_prepare_frame(void) {
	; //
}

void platform_end_frame(void) {
	; //
}

vec2i_t platform_screen_size(void) {
	return screen_size;
}

KOS_INIT_FLAGS(INIT_DEFAULT | INIT_QUIET);
int main(int argc, char *argv[]) {
	// Figure out the absolute asset and userdata paths. These may either be
	// supplied at build time through -DPATH_ASSETS=.. and -DPATH_USERDATA=..
	// or received at runtime from SDL. Note that SDL may return NULL for these.
	// We fall back to the current directory (i.e. just "") in this case.
	file_t f = fs_open("/cd/wipeout/common/mine.cmp", O_RDONLY);
	if (f != -1) {
		fs_close(f);
		f = 0;
		path_assets = "/cd/";
		path_userdata = "/cd/wipeout/";
		allow_exit = 0;
	} else {
		f = fs_open("/pc/wipeout/common/mine.cmp", O_RDONLY);
		if (f != -1) {
			fs_close(f);
			f = 0;
			path_assets = "/pc/";
			path_userdata = "/pc/wipeout/";
			allow_exit = 1;
		} else {
			printf("CANT FIND ASSETS ON /PC or /CD; TERMINATING!\n");
			exit(-1);
		}
	}

	if (snd_stream_init() < 0)
		exit(-1);

	draw_vmu_icon();

	// Reserve some space for concatenating the asset and userdata paths with
	// local filenames.
	temp_path = mem_bump(max(strlen(path_assets), strlen(path_userdata)) + 64);

	gamepad = platform_find_gamepad();

	platform_video_init();
	system_init();

	while (!wants_to_exit) {
		platform_pump_events();
		platform_prepare_frame();
		system_update();
		platform_end_frame();
	}

	system_cleanup();
	platform_video_cleanup();

	return 0;
}
