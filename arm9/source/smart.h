// SPDX-License-Identifier: GPL-3.0-or-later
//
// Smart playlists: worked out from the ratings and plays (stats.c) whenever
// they're shown, never saved. On top of the playlists.

#ifndef DSPLAYER_SMART_H__
#define DSPLAYER_SMART_H__

#include <stdint.h>

typedef enum {
    SMART_TOP_RATED,        // 5 stars, then 4; the more played first
    SMART_MOST_PLAYED,      // the most plays
    SMART_RECENT,           // the last played, newest first
    SMART_FORGOTTEN,        // played, but not for SMART_FORGET_DAYS; the more played first
    SMART_NEVER,            // no plays yet, in a new order each time it opens
    SMART_YEAR,             // the most plays in a year
} SmartKind;

// One of them: its kind and (SMART_YEAR) the year.
#define SMART_ID(kind, year)    ((uint32_t)(kind) | ((uint32_t)(year) << 8))
#define SMART_KIND(id)          ((int)((id) & 0xFF))
#define SMART_YEAR_OF(id)       ((int)((id) >> 8))

#define SMART_LIMIT         50  // songs at most (Top rated: all with 4 or 5 stars)
#define SMART_MAX           24  // lists at most (with the years)
#define SMART_FORGET_DAYS   60

// The ones with songs, in order (the years newest first), and how many each has.
int smart_lists(uint32_t *ids, int *counts, int max);
int smart_count(void);
int smart_size(uint32_t id);    // its songs (0: it has none)
// Its songs, in its order (Never played: in the order of seed).
int smart_tracks(uint32_t id, uint32_t seed, uint32_t *out, int max);
void smart_name(uint32_t id, char *buf, int size);
uint32_t smart_icon(uint32_t id);

#endif
