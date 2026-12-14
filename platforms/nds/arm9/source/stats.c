// SPDX-License-Identifier: GPL-3.0-or-later
//
// A song is found by a 64-bit hash of its path below the music root, so its
// numbers stay when the library is converted again, as long as the file keeps
// its path.
//
// The file: a header ("ABST", version, size, record count), the records
// sorted by key, then (version 2) the plays per year: their count and the
// records sorted by key and year; then a CRC-32. It is written to stats.new
// first and then renamed, so a save cut short (empty battery, power switch)
// can't lose what was there. A version 1 file is read too: its plays go to
// the year each song was last played.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "stats.h"
#include "util.h"

#define STATS_VERSION 2
#define ZERO_STARS    6     // rating byte: rated, with no stars

typedef struct {
    char magic[4];
    uint16_t version;
    uint16_t header_size;
    uint32_t count;
    uint32_t record_size;
} StatsHeader;

typedef struct {
    uint64_t key;
    uint32_t plays;
    uint32_t last_played;   // Unix time of the last counted play, 0 = never
    uint8_t rating;         // 0 = not rated, 1..5 stars, ZERO_STARS
    uint8_t reserved[7];
} StatRec;

_Static_assert(sizeof(StatRec) == 24, "24 bytes per song in the file");

typedef struct {
    uint64_t key;
    uint16_t year;
    uint16_t reserved;
    uint32_t plays;
} YearRec;

_Static_assert(sizeof(YearRec) == 16, "16 bytes per song and year in the file");

static char file_path[256] = "/_nds/alya-bangers/stats.bin";
static StatRec *recs;
static uint32_t n_recs, cap_recs;
static YearRec *yrecs;
static uint32_t n_yrecs, cap_yrecs;
static bool dirty;
static uint32_t changes;

static int year_of(uint32_t unix_time)
{
    time_t t = (time_t)unix_time;
    struct tm tmv;
    localtime_r(&t, &tmv);
    return tmv.tm_year + 1900;
}

static bool year_before(uint64_t key, int year, const YearRec *r)
{
    return r->key < key || (r->key == key && r->year < year);
}

// Index of (key, year) among the plays per year, or where it would go.
static uint32_t year_find(uint64_t key, int year, bool *found)
{
    uint32_t lo = 0, hi = n_yrecs;
    while (lo < hi)
    {
        uint32_t mid = (lo + hi) / 2;
        if (year_before(key, year, &yrecs[mid]))
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = lo < n_yrecs && yrecs[lo].key == key && yrecs[lo].year == year;
    return lo;
}

static void year_add(uint64_t key, int year, uint32_t plays)
{
    bool found;
    uint32_t i = year_find(key, year, &found);
    if (found)
    {
        yrecs[i].plays += plays;
        return;
    }
    if (n_yrecs == cap_yrecs)
    {
        uint32_t cap = cap_yrecs ? cap_yrecs * 2 : 256;
        YearRec *r = realloc(yrecs, cap * sizeof(YearRec));
        if (!r)
            return;
        yrecs = r;
        cap_yrecs = cap;
    }
    memmove(&yrecs[i + 1], &yrecs[i], (n_yrecs - i) * sizeof(YearRec));
    yrecs[i] = (YearRec){ key, (uint16_t)year, 0, plays };
    n_yrecs++;
}

static uint64_t key_of(const char *rel)
{
    uint64_t h = 0xCBF29CE484222325ull;     // FNV-1a
    for (const uint8_t *p = (const uint8_t *)rel; *p; p++)
    {
        h ^= *p;
        h *= 0x100000001B3ull;
    }
    return h;
}

// Index of the key, or where it would go (with *found = false).
static uint32_t find(uint64_t key, bool *found)
{
    uint32_t lo = 0, hi = n_recs;
    while (lo < hi)
    {
        uint32_t mid = (lo + hi) / 2;
        if (recs[mid].key < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    *found = lo < n_recs && recs[lo].key == key;
    return lo;
}

static StatRec *get(const char *rel)
{
    bool found;
    uint32_t i = find(key_of(rel), &found);
    return found ? &recs[i] : NULL;
}

static StatRec *get_or_add(const char *rel)
{
    uint64_t key = key_of(rel);
    bool found;
    uint32_t i = find(key, &found);
    if (found)
        return &recs[i];
    if (n_recs == cap_recs)
    {
        uint32_t cap = cap_recs ? cap_recs * 2 : 256;
        StatRec *r = realloc(recs, cap * sizeof(StatRec));
        if (!r)
            return NULL;
        recs = r;
        cap_recs = cap;
    }
    memmove(&recs[i + 1], &recs[i], (n_recs - i) * sizeof(StatRec));
    memset(&recs[i], 0, sizeof(StatRec));
    recs[i].key = key;
    n_recs++;
    return &recs[i];
}

static bool dirs_made;          // its folder made (once, not at every save)

void stats_set_file(const char *path)
{
    snprintf(file_path, sizeof(file_path), "%s", path);
    dirs_made = false;
}

static void new_path(char *out, int size)
{
    snprintf(out, size, "%s", file_path);
    char *dot = strrchr(out, '.');
    if (dot && !strchr(dot, '/'))
        *dot = 0;
    strncat(out, ".new", size - strlen(out) - 1);
}

static bool load_from(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    StatsHeader h;
    bool ok = fread(&h, 1, sizeof(h), f) == sizeof(h) && memcmp(h.magic, "ABST", 4) == 0
              && (h.version == 1 || h.version == STATS_VERSION) && h.header_size == sizeof(h)
              && h.record_size == sizeof(StatRec) && h.count <= 1000000;
    StatRec *r = NULL;
    YearRec *y = NULL;
    uint32_t ny = 0;
    if (ok && h.count)
    {
        r = malloc(h.count * sizeof(StatRec));
        ok = r && fread(r, sizeof(StatRec), h.count, f) == h.count;
    }
    if (ok && h.version >= 2)
    {
        ok = fread(&ny, 1, 4, f) == 4 && ny <= 4000000;
        if (ok && ny)
        {
            y = malloc(ny * sizeof(YearRec));
            ok = y && fread(y, sizeof(YearRec), ny, f) == ny;
        }
    }
    uint32_t crc = 0;
    if (ok)
    {
        uint32_t c = crc32(&h, sizeof(h)) ^ (h.count ? crc32(r, h.count * sizeof(StatRec)) : 0);
        if (h.version >= 2)
            c ^= crc32(&ny, 4) ^ (ny ? crc32(y, ny * sizeof(YearRec)) : 0);
        ok = fread(&crc, 1, 4, f) == 4 && crc == c;
    }
    for (uint32_t i = 1; ok && i < h.count; i++)
        ok = r[i - 1].key < r[i].key;
    for (uint32_t i = 1; ok && i < ny; i++)
        ok = year_before(y[i].key, y[i].year, &y[i - 1]);       // strictly ascending
    fclose(f);
    if (!ok)
    {
        free(r);
        free(y);
        return false;
    }
    free(recs);
    recs = r;
    n_recs = cap_recs = h.count;
    free(yrecs);
    yrecs = y;
    n_yrecs = cap_yrecs = ny;
    if (h.version == 1)
    {
        // from before the years: each song's plays in the year it was last played
        for (uint32_t i = 0; i < n_recs; i++)
            if (recs[i].plays && recs[i].last_played)
                year_add(recs[i].key, year_of(recs[i].last_played), recs[i].plays);
        dirty = true;
    }
    return true;
}

void stats_load(void)
{
    char tmp[256];
    new_path(tmp, sizeof(tmp));
    dirty = false;
    // (what was in memory goes: none on the card is none)
    n_recs = n_yrecs = 0;
    if (!load_from(file_path))
        load_from(tmp);     // a save that stopped between the two steps
    changes++;
}

uint32_t stats_changes(void)
{
    return changes;
}

bool stats_dirty(void)
{
    return dirty;
}

bool stats_save(void)
{
    if (saves_frozen)
        return false;
    char tmp[256];
    new_path(tmp, sizeof(tmp));
    if (!dirs_made)
        make_dirs_for(file_path);
    dirs_made = true;
    StatsHeader h;
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, "ABST", 4);
    h.version = STATS_VERSION;
    h.header_size = sizeof(h);
    h.count = n_recs;
    h.record_size = sizeof(StatRec);
    uint32_t crc = crc32(&h, sizeof(h)) ^ (n_recs ? crc32(recs, n_recs * sizeof(StatRec)) : 0)
                   ^ crc32(&n_yrecs, 4) ^ (n_yrecs ? crc32(yrecs, n_yrecs * sizeof(YearRec)) : 0);
    FILE *f = fopen(tmp, "wb");
    if (!f)
        return false;
    bool ok = fwrite(&h, 1, sizeof(h), f) == sizeof(h)
              && (n_recs == 0 || fwrite(recs, sizeof(StatRec), n_recs, f) == n_recs)
              && fwrite(&n_yrecs, 1, 4, f) == 4
              && (n_yrecs == 0 || fwrite(yrecs, sizeof(YearRec), n_yrecs, f) == n_yrecs)
              && fwrite(&crc, 1, 4, f) == 4;
    ok = fclose(f) == 0 && ok;
    if (!ok)
        return false;
    remove(file_path);
    if (rename(tmp, file_path) != 0)
        return false;
    dirty = false;
    return true;
}

int stats_rating(const char *rel)
{
    const StatRec *r = get(rel);
    if (!r || r->rating == 0)
        return STATS_UNRATED;
    return r->rating == ZERO_STARS ? 0 : r->rating;
}

void stats_set_rating(const char *rel, int stars)
{
    if (saves_frozen)
        return;
    if (stars > 5)
        stars = 5;
    StatRec *r = stars == STATS_UNRATED ? get(rel) : get_or_add(rel);
    if (!r)
        return;
    r->rating = stars == STATS_UNRATED ? 0 : (stars <= 0 ? ZERO_STARS : (uint8_t)stars);
    dirty = true;
    changes++;
}

uint32_t stats_plays(const char *rel)
{
    const StatRec *r = get(rel);
    return r ? r->plays : 0;
}

void stats_count_play(const char *rel, uint32_t unix_time)
{
    if (saves_frozen)
        return;
    StatRec *r = get_or_add(rel);
    if (!r)
        return;
    r->plays++;
    r->last_played = unix_time;
    year_add(r->key, year_of(unix_time), 1);
    dirty = true;
    changes++;
}

void stats_pretend(const char *rel, int stars, const int *years, const uint32_t *plays, int n, uint32_t last_played)
{
    StatRec *r = get_or_add(rel);
    if (!r)
        return;
    r->rating = stars == STATS_UNRATED ? 0 : (stars <= 0 ? ZERO_STARS : (uint8_t)(stars > 5 ? 5 : stars));
    uint32_t total = 0;
    for (int i = 0; i < n; i++)
        if (plays[i])
        {
            year_add(r->key, years[i], plays[i]);       // (the years' own list: r stays)
            total += plays[i];
        }
    r->plays = total;
    r->last_played = total ? last_played : 0;
    changes++;
}

uint64_t stats_key(const char *rel)
{
    return key_of(rel);
}

void stats_info(uint64_t key, StatsInfo *out)
{
    bool found;
    uint32_t i = find(key, &found);
    const StatRec *r = found ? &recs[i] : NULL;
    out->plays = r ? r->plays : 0;
    out->last_played = r ? r->last_played : 0;
    out->rating = !r || r->rating == 0 ? STATS_UNRATED : (r->rating == ZERO_STARS ? 0 : r->rating);
}

uint32_t stats_plays_in(uint64_t key, int year)
{
    bool found;
    uint32_t i = year_find(key, year, &found);
    return found ? yrecs[i].plays : 0;
}

int stats_years(int *out, int max)
{
    int n = 0;
    for (uint32_t i = 0; i < n_yrecs; i++)
    {
        int y = yrecs[i].year, k = 0;
        while (k < n && out[k] != y)
            k++;
        if (k == n && n < max)
        {
            // newest first
            int j = n++;
            while (j > 0 && out[j - 1] < y)
            {
                out[j] = out[j - 1];
                j--;
            }
            out[j] = y;
        }
    }
    return n;
}
