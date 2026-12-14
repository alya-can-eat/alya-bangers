// SPDX-License-Identifier: GPL-3.0-or-later
//
// Ratings and plays made on the DS. The library index comes from alya-bangers-dsconv and
// is only read, so these live in their own file (/_nds/alya-bangers/stats.bin).
// Songs are found by their path relative to the music root.

#ifndef DSPLAYER_STATS_H__
#define DSPLAYER_STATS_H__

#include <stdbool.h>
#include <stdint.h>

#define STATS_UNRATED (-1)

void stats_set_file(const char *path);
// Reads the file (a missing or damaged one: no stats yet).
void stats_load(void);
// Changed since the last save.
bool stats_dirty(void);
bool stats_save(void);

// Stars given on the DS, 0..5, or STATS_UNRATED.
int stats_rating(const char *rel);
// 0..5 stars, or STATS_UNRATED to forget the rating.
void stats_set_rating(const char *rel, int stars);

// Plays counted on the DS (in the year of unix_time, too).
uint32_t stats_plays(const char *rel);
void stats_count_play(const char *rel, uint32_t unix_time);

// For going through many songs (the smart playlists): a song's key once,
// then what there is about it.
typedef struct {
    uint32_t plays;
    uint32_t last_played;   // Unix time, 0: never
    int rating;             // 0..5, STATS_UNRATED
} StatsInfo;
uint64_t stats_key(const char *rel);
void stats_info(uint64_t key, StatsInfo *out);
uint32_t stats_plays_in(uint64_t key, int year);
// The years with plays, newest first.
int stats_years(int *out, int max);
// Counts every change (and loading): what was worked out from them is still right while it stays.
uint32_t stats_changes(void);
// Mockup mode (saves frozen): a made-up rating and plays for a song, only in
// memory (stats_load forgets them): plays[i] in years[i], the last at last_played.
void stats_pretend(const char *rel, int stars, const int *years, const uint32_t *plays, int n, uint32_t last_played);

#endif
