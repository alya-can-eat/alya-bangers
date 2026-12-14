// SPDX-License-Identifier: GPL-3.0-or-later
//
// The debug screen: Settings › Misc › Debug screen, then hold SELECT. It takes
// the top screen and shows what perf.c measures (the frame's parts, a
// lagometer, the card's reads), how playback stands and what is loaded.

#ifndef DSPLAYER_DEBUG_H__
#define DSPLAYER_DEBUG_H__

#include "gfx.h"

#define DEBUG_EVERY 4       // vblanks between redraws (15 per second)
enum { DEBUG_OFF, DEBUG_TOP, DEBUG_BOTTOM };    // where it shows (App.debug_at); holding SELECT goes round
#define DEBUG_GRAPH_X 8     // the lagometer: 240 frames wide
#define DEBUG_GRAPH_Y 26
#define DEBUG_GRAPH_H 44    // 2 px per ms: 22 ms

// Draws what changed since the last time (all of it after debug_invalidate()).
void debug_draw(Canvas *c);
// The top screen had something else on it: all of it again next time.
void debug_invalidate(void);

// What was shown in a frame (perf_view), in 16 bits: the player (15), the
// overlay shown (11..14, Overlay), the browser's tab (8..10), the list
// holding still (5..7: 0 none, 1 the browser's, 2 the search results under
// the filters, 3 on the top screen, 4 the queue), the debug screen (3..4),
// something sliding (2), the lid closed (1), a toast (0).
#define DEBUG_VIEW(player, ov, tab, list, debug_at, sliding, lid, toast)                                    \
    (uint16_t)((player) << 15 | ((ov) & 15) << 11 | ((tab) & 7) << 8 | ((list) & 7) << 5 | ((debug_at) & 3) << 3 \
               | (sliding) << 2 | (lid) << 1 | (toast))

// SELECT + A: the measurements (the last 30 s frame by frame) and what the
// app is doing, as a text file in /_nds/alya-bangers/debug/ (named by the
// date and time). Its name goes into name; false: it couldn't be begun.
// moving: the moving parts of the screens (main.c knows them), in place.
// The file is opened and written by debug_save_step, a bit each frame
// (till perf_ticks() reaches until; a line at least, a write to the card
// when there's the time for it or it has waited 30 frames): 1 still going,
// 0 saved, -1 not saved.
bool debug_save_start(char *name, int size, const int moving[2], const int own[2]);
int debug_save_step(uint32_t until);
bool debug_saving(void);
// Where the files go (the tests: elsewhere).
void debug_set_dir(const char *dir);
const char *debug_dir(void);
// For the benchmark (bench.c): what the app is doing (the debug data's
// "now"), into buf; a frame's line (k: its number, still in perf_log); what
// the lines' columns mean (with the header line).
int debug_now_text(char *buf, int cap, const int moving[2], const int own[2]);
int debug_frame_line(char *out, uint32_t k);
const char *debug_frames_legend(void);
#define DEBUG_LINE_MAX 320      // the longest a frame's line can be
// The title's note after saving ("saved", "not saved") until perf.vblanks_total is this.
void debug_note(const char *note, uint32_t until);

#endif
