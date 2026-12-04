#ifndef VIBRATION_H
#define VIBRATION_H

// Controller vibration: the vibration pack ("Puru Puru Pack", "Jump Pack")
// plugged into the controller of a player. The effects are short and fade out
// by themselves (see vibration_dc.c). Nothing happens for a player without a
// vibration pack, in attract mode, or when save.vibration is off (Options >
// Controls > Vibration).
typedef enum {
	// from the weakest to the strongest
	VIBRATION_ELECTRO,    // electro bolt: one jolt every 0.1 s
	VIBRATION_BUMP,       // scraping a wall, touching the ground
	VIBRATION_TURBO,      // turbo, speed-up pad
	VIBRATION_CRASH,      // nose into a wall, collision with another ship
	VIBRATION_LANDING,    // landing after a jump: first contact with the ground
	VIBRATION_EXPLOSION,  // hit by a mine, a missile, a rocket or an electro bolt
	VIBRATION_NUM
} vibration_t;

// Asks for an effect for a player (0 to 3; a negative player, a ship of the
// computer, is ignored). A stronger effect replaces a weaker one; an effect
// that is not stronger than the one still running is dropped.
void vibration_play(int player, vibration_t effect);

// Stops the vibrations of all the players (pause, end of the race)
void vibration_stop_all(void);

// Sends the requests to the vibration packs, once per frame, without waiting
// for their answer
void vibration_update(void);

// Debug: counters of the commands (1 = compiled in)
#ifndef VIBRATION_STATS
#define VIBRATION_STATS 0
#endif
#if VIBRATION_STATS
typedef struct {
	int sent[VIBRATION_NUM]; // effects sent, by kind
	int stops;                // stops sent
	int answers;              // answers of the vibration packs
	int answers_ok;           // of which "OK"
	int busy;                 // sending put off to the next frame (frame busy)
	int delayed;              // sending put off to the next frame (port checked by KallistiOS)
	int no_pack;              // requests for a player without vibration pack
} vibration_stats_t;
extern volatile vibration_stats_t vibration_stats;
#endif

#endif
