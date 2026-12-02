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

#endif
