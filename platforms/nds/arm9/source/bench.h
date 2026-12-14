// SPDX-License-Identifier: GPL-3.0-or-later
//
// The benchmark: with Settings › Misc › Debug screen on, SELECT + Y. Once the
// keys are let go it goes through the app by itself, scene after scene
// (the player, song changes, seeking, the menus, the lists, the settings,
// the search, the lid), pressing keys and tapping like a person, and
// measures each scene frame by frame (perf.h). Each scene goes to a file in
// the debug folder (bench-<date>_<time>.txt) when it's done, with a table
// of them all at the end. It takes about two minutes, the music muted.
//
// Nothing changes: what's saved is saved first and not written while it
// runs (util.h: saves_frozen), and at the end the settings, the queue, the
// song and where it was, playing or paused, the list and the screen are as
// they were. A key, a tap or the lid stops it, the same way.

#ifndef DSPLAYER_BENCH_H__
#define DSPLAYER_BENCH_H__

#include <stdbool.h>
#include <stdint.h>

// Where a scene starts (BenchHooks.go): the browser at a tab (Tab), or the player.
#define BENCH_PLAYER 16
// The keyboard's keys that aren't characters (BenchHooks.key_at).
enum { BENCH_KEY_IM = -1, BENCH_KEY_BACK = -2 };
// What the toasts say (BenchHooks.say).
enum { BENCH_SAY_SOON, BENCH_SAY_SAVED, BENCH_SAY_STOPPED, BENCH_SAY_FAILED };

// What it needs of the app (main.c).
typedef struct {
    // Everything noted and saved; the app ready (the browser, music playing,
    // muted). false: it can't (nothing changed).
    bool (*begin)(void);
    // Everything as it was noted.
    void (*end)(void);
    // Whatever is open closes; then the browser at that tab, or the player.
    void (*go)(int where);
    // Nothing moving any more (slides, menus, the song change, a toast).
    bool (*quiet)(void);
    // Where a key of the keyboard is (a character, BENCH_KEY_...); false: not there.
    bool (*key_at)(int what, int *x, int *y);
    // The song playing: to this long before its end.
    void (*near_end)(uint32_t ms);
    // The moving parts of each screen (for the debug data's "now").
    void (*moving)(int moving[2], int own[2]);
    void (*say)(int what);
} BenchHooks;

// Starts it once no key is held any more (false: running already).
bool bench_start(const BenchHooks *h);
// Started or running (saving and play counts wait meanwhile).
bool bench_on(void);
// Each frame, with the keys read: while it runs, they're its own (and the
// stylus at *tx, *ty when it touches; -1: the touch screen's own).
void bench_frame(uint32_t *down, uint32_t *rep, uint32_t *held, int *tx, int *ty);
// For the tests: its scenes, the file written last, the scene being
// measured (1..; 0: none) and its frames so far.
int bench_scenes(void);
const char *bench_file(void);
int bench_scene(uint32_t *frames);

#endif
