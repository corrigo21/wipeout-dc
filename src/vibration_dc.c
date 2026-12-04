#include <kos.h>
#include <dc/maple.h>
#include <dc/maple/purupuru.h>

#include "vibration.h"
#include "input.h"
#include "platform.h"
#include "wipeout/game.h"

// Effects, all fading out ("convergent"): the vibration starts at fpow (1 to 7)
// and goes down one step every inc periods of freq Hz, so it lasts about
// inc * fpow / freq seconds (as Flycast emulates it; vibration packs are not
// all alike, the KOS documentation warns).
typedef struct {
	purupuru_effect_t effect;
	float duration;
} vibration_effect_t;

#define FADING(pow, f, i) { \
	.effect = {.cont = false, .motor = 1, .fpow = (pow), .conv = true, .freq = (f), .inc = (i)}, \
	.duration = (float)(i) * (pow) / (f) \
}

static const vibration_effect_t effects[VIBRATION_NUM] = {
	[VIBRATION_ELECTRO]   = FADING(3, 37, 1), // 0.08 s
	[VIBRATION_BUMP]      = FADING(3, 40, 2), // 0.15 s
	[VIBRATION_TURBO]     = FADING(4, 40, 5), // 0.5 s
	[VIBRATION_CRASH]     = FADING(5, 50, 3), // 0.3 s
	[VIBRATION_LANDING]   = FADING(6, 30, 1), // 0.2 s: over before the next bump
	[VIBRATION_EXPLOSION] = FADING(7, 40, 4), // 0.7 s
};

// Power 0: stops the vibration
static const purupuru_effect_t effect_stop = {.cont = false, .motor = 1};

// Per player: requested effect (effect + 1, 0 = none), stop requested, effect
// running (effect + 1) and until when, time of the last command sent
static int requested[INPUT_MAX_PLAYERS];
static bool stop_requested[INPUT_MAX_PLAYERS];
static int running[INPUT_MAX_PLAYERS];
static float running_until[INPUT_MAX_PLAYERS];
static float sent_at[INPUT_MAX_PLAYERS];

#if VIBRATION_STATS
volatile vibration_stats_t vibration_stats;
#define STAT(x) (x)
#else
#define STAT(x) ((void)0)
#endif

void vibration_play(int player, vibration_t effect) {
	if (player < 0 || player >= INPUT_MAX_PLAYERS || effect >= VIBRATION_NUM || g.is_attract_mode || !save.vibration) {
		return;
	}
	int wanted = effect + 1;
	if (wanted <= requested[player]) {
		return; // a stronger one is already waiting
	}
	if (platform_now() < running_until[player] && wanted <= running[player]) {
		return; // not stronger than the one still running
	}
	requested[player] = wanted;
}

void vibration_stop_all(void) {
	for (int p = 0; p < INPUT_MAX_PLAYERS; p++) {
		requested[p] = 0;
		running[p] = 0;
		running_until[p] = 0;
		stop_requested[p] = true;
	}
}

// The vibration pack plugged into the controller of a player (same port as in
// platform_pump_events())
static maple_device_t *vibration_pack(int player) {
	int port = platform_player_port(player);
	if (port < 0) {
		return NULL;
	}
	for (int unit = 1; unit < MAPLE_UNIT_COUNT; unit++) {
		maple_device_t *dev = maple_enum_dev(port, unit);
		if (dev && (dev->info.functions & MAPLE_FUNC_PURUPURU)) {
			return dev;
		}
	}
	return NULL;
}

static void vibration_sent(maple_state_t *st, maple_frame_t *frame) {
	(void)st;
	STAT(vibration_stats.answers++);
	STAT(vibration_stats.answers_ok += (((int8_t *)frame->recv_buf)[0] == MAPLE_RESPONSE_OK));
	maple_frame_unlock(frame);
}

// As purupuru_rumble_raw() in KOS, but without waiting for the answer of the
// vibration pack (it comes with the next exchange on the controller bus, up to
// one video frame later): the frame of the device stays locked until then, and
// a new command waits for the next call. Returns false when the frame is busy.
static bool vibration_send(maple_device_t *dev, uint32_t effect) {
	if (maple_frame_lock(&dev->frame) < 0) {
		return false;
	}
	maple_frame_init(&dev->frame);
	uint32_t *send_buf = (uint32_t *)dev->frame.recv_buf;
	send_buf[0] = MAPLE_FUNC_PURUPURU;
	send_buf[1] = effect;
	dev->frame.cmd = MAPLE_COMMAND_SETCOND;
	dev->frame.dst_port = dev->port;
	dev->frame.dst_unit = dev->unit;
	dev->frame.length = 2;
	dev->frame.callback = vibration_sent;
	dev->frame.send_buf = send_buf;
	maple_queue_frame(&dev->frame);
	return true;
}

void vibration_update(void) {
	float now = platform_now();
	for (int p = 0; p < INPUT_MAX_PLAYERS; p++) {
		if (!requested[p] && !stop_requested[p]) {
			continue;
		}
		maple_device_t *pack = vibration_pack(p);
		if (!pack) {
			STAT(vibration_stats.no_pack += (requested[p] != 0));
			requested[p] = 0; // no vibration pack: forget it
			stop_requested[p] = false;
			continue;
		}
		uint32_t effect = requested[p] ? effects[requested[p] - 1].effect.raw : effect_stop.raw;
		// KallistiOS checks one port per vertical blank, in turn (vbl_autodetect,
		// maple_irq.c). Measured on a real console with official vibration packs
		// (03/12): an order sent to a pack in the same exchange as the check of
		// its port makes the check fail about once in four, and KallistiOS then
		// disconnects the whole port (controller, memory card, pack) for about
		// 0.1 s. When the port of the pack is the next one checked, the order
		// waits for the next frame. Interrupts are off so that no vertical blank
		// comes between the test and the queueing of the order.
		int irq = irq_disable();
		bool checked_next = maple_state.detect_port_next == pack->port;
		bool sent = !checked_next && vibration_send(pack, effect);
		irq_restore(irq);
		if (checked_next) {
			STAT(vibration_stats.delayed++);
			continue;
		}
		if (!sent) {
			STAT(vibration_stats.busy++);
			// Busy: try again at the next frame. No answer after half a second
			// (pack pulled out?): free the frame, as purupuru_rumble_raw() does.
			if (now - sent_at[p] > 0.5f && pack->frame.state != MAPLE_FRAME_VACANT && !pack->frame.queued) {
				pack->frame.state = MAPLE_FRAME_VACANT;
			}
			continue;
		}
		sent_at[p] = now;
		if (requested[p]) {
			STAT(vibration_stats.sent[requested[p] - 1]++);
			running[p] = requested[p];
			running_until[p] = now + effects[requested[p] - 1].duration;
		}
		else {
			STAT(vibration_stats.stops++);
		}
		requested[p] = 0;
		stop_requested[p] = false;
	}
}
