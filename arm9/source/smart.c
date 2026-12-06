// SPDX-License-Identifier: GPL-3.0-or-later
//
// Each list goes through all songs of the library once (a song's path to its
// key, its numbers from stats.c), keeps the ones that belong and sorts them.
// Which lists have songs is counted in one go and kept while neither the
// numbers nor the library change.

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "i18n.h"
#include "library.h"
#include "smart.h"
#include "stats.h"

typedef struct {
    uint32_t track;
    uint32_t a, b;          // sorted by a, then b, both the larger first
} Cand;

static int cmp_cand(const void *pa, const void *pb)
{
    const Cand *x = pa, *y = pb;
    if (x->a != y->a)
        return x->a > y->a ? -1 : 1;
    if (x->b != y->b)
        return x->b > y->b ? -1 : 1;
    return x->track < y->track ? -1 : 1;
}

// A song's place in Never played: from its number and the seed.
static uint32_t mix(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

// Played, but not for a while (the DS's clock has to be right for it).
static bool forgotten(const StatsInfo *s, uint32_t now)
{
    uint32_t span = SMART_FORGET_DAYS * 86400u;
    return s->plays > 0 && s->last_played && now > span && s->last_played < now - span;
}

static int limit(uint32_t id, int n)
{
    int lim = SMART_KIND(id) == SMART_TOP_RATED ? n : SMART_LIMIT;
    return n < lim ? n : lim;
}

// Each song's key in the play counts (its path's hash), made once for the
// library; and the lists' sizes counted again after each play counted. Both
// a few songs at a time in the frames' spare time (smart_step), the rest at
// once when the lists are shown before that's done (the folders' tab came
// in after 150 ms the first time on the DS, a thousand and a half songs).
static uint64_t *t_keys;
static uint32_t t_keys_fp, t_keys_n, t_keys_done;

static bool keys_for_library(void)
{
    if (t_keys && t_keys_fp == lib_fingerprint() && t_keys_n == lib_track_count())
        return true;
    free(t_keys);
    t_keys_n = lib_track_count();
    t_keys_done = 0;
    t_keys_fp = lib_fingerprint();
    t_keys = malloc((t_keys_n ? t_keys_n : 1) * sizeof(uint64_t));
    return t_keys != NULL;
}

static uint64_t track_key(uint32_t t)
{
    if (!keys_for_library())
        return stats_key(lib_path(t));
    while (t_keys_done <= t)
    {
        t_keys[t_keys_done] = stats_key(lib_path(t_keys_done));
        t_keys_done++;
    }
    return t_keys[t];
}

static uint32_t c_changes = 0xFFFFFFFFu, c_fp;
static uint32_t c_ids[SMART_MAX];       // all with songs: Most played's (all time, the years) too
static int c_counts[SMART_MAX], c_n;

// The counting going on: for which plays and library, how far.
static struct {
    bool on;
    uint32_t changes, fp, t, now;
    int count[SMART_MAX], years[SMART_MAX - SMART_YEAR], ny;
} rc;

// n songs more of the counting (and their keys); true while there's more.
static bool count_step(uint32_t n)
{
    if (!lib_loaded())
    {
        c_n = 0;
        c_changes = 0xFFFFFFFFu;
        rc.on = false;
        return false;
    }
    if (c_changes == stats_changes() && c_fp == lib_fingerprint())
        return false;                   // counted as they are
    if (!rc.on || rc.changes != stats_changes() || rc.fp != lib_fingerprint())
    {
        memset(&rc, 0, sizeof(rc));
        rc.on = true;
        rc.changes = stats_changes();
        rc.fp = lib_fingerprint();
        rc.ny = stats_years(rc.years, SMART_MAX - SMART_YEAR);
        rc.now = (uint32_t)time(NULL);
    }
    for (; n > 0 && rc.t < lib_track_count(); n--, rc.t++)
    {
        uint64_t key = track_key(rc.t);
        StatsInfo s;
        stats_info(key, &s);
        rc.count[SMART_TOP_RATED] += s.rating >= 4;
        rc.count[SMART_MOST_PLAYED] += s.plays > 0;
        rc.count[SMART_RECENT] += s.last_played > 0;
        rc.count[SMART_FORGOTTEN] += forgotten(&s, rc.now);
        rc.count[SMART_NEVER] += s.plays == 0;
        for (int k = 0; k < rc.ny && s.plays; k++)
            rc.count[SMART_YEAR + k] += stats_plays_in(key, rc.years[k]) > 0;
    }
    if (rc.t < lib_track_count())
        return true;
    c_n = 0;
    for (int k = 0; k < SMART_YEAR + rc.ny; k++)
    {
        uint32_t id = k < SMART_YEAR ? SMART_ID(k, 0) : SMART_ID(SMART_YEAR, rc.years[k - SMART_YEAR]);
        if (rc.count[k] > 0)
        {
            c_ids[c_n] = id;
            c_counts[c_n++] = limit(id, rc.count[k]);
        }
    }
    c_changes = rc.changes;
    c_fp = rc.fp;
    rc.on = false;
    return false;
}

bool smart_step(int n)
{
    return count_step((uint32_t)n);
}

static void refresh(void)
{
    while (count_step(0xFFFFFFFFu))
        ;
}

bool smart_is_child(uint32_t id)
{
    return SMART_KIND(id) == SMART_MOST_PLAYED || SMART_KIND(id) == SMART_YEAR;
}

int smart_children(uint32_t group, uint32_t *ids, int max)
{
    refresh();
    int n = 0;
    for (int i = 0; i < c_n && n < max && SMART_KIND(group) == SMART_MOST_GROUP; i++)
        if (smart_is_child(c_ids[i]))
            ids[n++] = c_ids[i];
    return n;
}

int smart_size(uint32_t id)
{
    refresh();
    if (SMART_KIND(id) == SMART_MOST_GROUP)
    {
        uint32_t kids[SMART_MAX];
        return smart_children(id, kids, SMART_MAX);
    }
    for (int i = 0; i < c_n; i++)
        if (c_ids[i] == id)
            return c_counts[i];
    return 0;
}

int smart_lists(uint32_t *ids, int *counts, int max)
{
    refresh();
    // on top: Most played stands for all time and the years
    int n = 0;
    for (int i = 0; i < c_n && n < max; i++)
    {
        uint32_t id = c_ids[i];
        if (SMART_KIND(id) == SMART_YEAR)
            continue;
        if (SMART_KIND(id) == SMART_MOST_PLAYED)
            id = SMART_ID(SMART_MOST_GROUP, 0);
        ids[n] = id;
        if (counts)
            counts[n] = smart_size(id);
        n++;
    }
    return n;
}

int smart_count(void)
{
    uint32_t ids[SMART_MAX];
    return smart_lists(ids, NULL, SMART_MAX);
}

int smart_tracks(uint32_t id, uint32_t seed, uint32_t *out, int max)
{
    uint32_t total = lib_loaded() ? lib_track_count() : 0;
    Cand *c = total ? malloc(total * sizeof(Cand)) : NULL;
    if (!c)
        return 0;
    int kind = SMART_KIND(id) == SMART_MOST_GROUP ? SMART_MOST_PLAYED : SMART_KIND(id);   // its songs: all time
    int year = SMART_YEAR_OF(id), n = 0;
    uint32_t now = (uint32_t)time(NULL);
    for (uint32_t t = 0; t < total; t++)
    {
        uint64_t key = track_key(t);
        StatsInfo s;
        stats_info(key, &s);
        Cand k = { t, 0, 0 };
        bool in = false;
        switch (kind)
        {
        case SMART_TOP_RATED: in = s.rating >= 4, k.a = (uint32_t)s.rating, k.b = s.plays; break;
        case SMART_MOST_PLAYED: in = s.plays > 0, k.a = s.plays, k.b = s.last_played; break;
        case SMART_RECENT: in = s.last_played > 0, k.a = s.last_played; break;
        case SMART_FORGOTTEN: in = forgotten(&s, now), k.a = s.plays, k.b = ~s.last_played; break;
        case SMART_NEVER: in = s.plays == 0, k.a = mix(t ^ mix(seed)); break;
        case SMART_YEAR:
            if (s.plays)
            {
                k.a = stats_plays_in(key, year);
                k.b = s.plays;
                in = k.a > 0;
            }
            break;
        default: break;
        }
        if (in)
            c[n++] = k;
    }
    qsort(c, n, sizeof(Cand), cmp_cand);
    n = limit(id, n);
    n = n < max ? n : max;
    for (int i = 0; i < n; i++)
        out[i] = c[i].track;
    free(c);
    return n;
}

void smart_name(uint32_t id, char *buf, int size)
{
    int k = SMART_KIND(id);
    if (k == SMART_YEAR)
        snprintf(buf, size, "%s %d", txt(S_SMART_MOST), SMART_YEAR_OF(id));
    else
        snprintf(buf, size, "%s", txt(k == SMART_MOST_GROUP ? S_SMART_MOST : S_SMART_TOP + k));
}

void smart_short_name(uint32_t id, char *buf, int size)
{
    if (SMART_KIND(id) == SMART_YEAR)
        snprintf(buf, size, "%d", SMART_YEAR_OF(id));
    else if (SMART_KIND(id) == SMART_MOST_PLAYED)
        snprintf(buf, size, "%s", txt(S_SMART_ALL_TIME));
    else
        smart_name(id, buf, size);
}

uint32_t smart_icon(uint32_t id)
{
    // ★ 🔥 🕒 💤 ✨ 📅 🔥
    static const uint32_t icons[] = { 0x2605, 0x1F525, 0x1F552, 0x1F4A4, 0x2728, 0x1F4C5, 0x1F525 };
    int k = SMART_KIND(id);
    return k <= SMART_MOST_GROUP ? icons[k] : 0x1F3B5;
}
