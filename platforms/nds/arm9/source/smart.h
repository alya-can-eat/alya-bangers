// SPDX-License-Identifier: GPL-3.0-or-later
//
// Smart playlists: worked out from the ratings and plays (stats.c) whenever
// they're shown, never saved. On top of the playlists.

#ifndef DSPLAYER_SMART_H__
#define DSPLAYER_SMART_H__

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    SMART_TOP_RATED,        // 5 stars, then 4; the more played first
    SMART_MOST_PLAYED,      // the most plays
    SMART_RECENT,           // the last played, newest first
    SMART_FORGOTTEN,        // played, but not for SMART_FORGET_DAYS; the more played first
    SMART_NEVER,            // no plays yet, in a new order each time it opens
    SMART_YEAR,             // the most plays in a year
    SMART_MOST_GROUP,       // "Most played" on top: all time, then a year each (so the top stays short)
} SmartKind;

// One of them: its kind and (SMART_YEAR) the year.
#define SMART_ID(kind, year)    ((uint32_t)(kind) | ((uint32_t)(year) << 8))
#define SMART_KIND(id)          ((int)((id) & 0xFF))
#define SMART_YEAR_OF(id)       ((int)((id) >> 8))

#define SMART_LIMIT         50  // songs at most (Top rated: all with 4 or 5 stars)
#define SMART_MAX           24  // lists at most (with the years)
#define SMART_FORGET_DAYS   60

// The ones on top with songs, in order, and how many each has (Most played:
// how many lists are in it).
int smart_lists(uint32_t *ids, int *counts, int max);
int smart_count(void);
// The counting after a play (and each song's key), n songs at a time in a
// frame's spare time: true while there's more (showing the lists does the rest).
bool smart_step(int n);
// What's in Most played: all time, then the years newest first.
int smart_children(uint32_t group, uint32_t *ids, int max);
int smart_size(uint32_t id);    // its songs (0: it has none); Most played: its lists
bool smart_is_child(uint32_t id);   // in Most played (all time, a year)
// Its songs, in its order (Never played: in the order of seed).
int smart_tracks(uint32_t id, uint32_t seed, uint32_t *out, int max);
// Its name: on top ("Most played"), and in Most played ("All time", "2026").
void smart_name(uint32_t id, char *buf, int size);
void smart_short_name(uint32_t id, char *buf, int size);
uint32_t smart_icon(uint32_t id);

#endif
