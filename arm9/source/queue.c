// SPDX-License-Identifier: GPL-3.0-or-later

#include <stdlib.h>
#include <string.h>

#include "queue.h"

#define SEQ_STEP 1024u

static QueueEntry *q;
static int count, cap;
static int pos = -1;
static bool shuffle_on;
static int shuffle_mode;            // SHUFFLE_SONGS or SHUFFLE_ALBUMS while shuffle_on
static int repeat_mode;
static uint32_t rng = 0x2545F491u;
static uint32_t (*weight_fn)(uint32_t track);
static uint32_t (*album_fn)(uint32_t track), (*order_fn)(uint32_t track);
static uint32_t songs_changed;      // counts every change of which songs are in it

#define NO_ALBUM 0xFFFFFFFFu

static uint32_t rand32(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static bool reserve(int n)
{
    if (n <= cap)
        return true;
    int c = cap ? cap : 256;
    while (c < n)
        c *= 2;
    QueueEntry *nq = realloc(q, c * sizeof(QueueEntry));
    if (nq == NULL)
        return false;
    q = nq;
    cap = c;
    return true;
}

// Without shuffle the list order is the original order.
static void renumber(void)
{
    if (shuffle_on)
        return;
    for (int i = 0; i < count; i++)
        q[i].seq = (uint32_t)i * SEQ_STEP;
}

// Weighted order, drawn like names from a hat where each song has as many
// tickets as its weight (and leaves the hat when drawn). A Fenwick tree of
// the weights finds the drawn ticket's song in log n steps.
static bool shuffle_weighted(int from)
{
    int m = count - from;
    uint32_t *tree = malloc((m + 1) * sizeof(uint32_t));
    uint8_t *w = malloc(m);
    QueueEntry *out = malloc(m * sizeof(QueueEntry));
    if (!tree || !w || !out)
    {
        free(tree);
        free(w);
        free(out);
        return false;
    }
    uint32_t total = 0;
    tree[0] = 0;
    for (int i = 0; i < m; i++)
    {
        uint32_t x = weight_fn(q[from + i].track);
        w[i] = (uint8_t)(x < 1 ? 1 : (x > 255 ? 255 : x));
        tree[i + 1] = w[i];
        total += w[i];
    }
    for (int i = 1; i <= m; i++)
    {
        int p = i + (i & -i);
        if (p <= m)
            tree[p] += tree[i];
    }
    int top = 1;
    while (top * 2 <= m)
        top *= 2;
    for (int k = 0; k < m; k++)
    {
        uint32_t r = rand32() % total;
        int idx = 0;
        for (int step = top; step; step >>= 1)
        {
            if (idx + step <= m && tree[idx + step] <= r)
            {
                idx += step;
                r -= tree[idx];
            }
        }
        out[k] = q[from + idx];
        for (int i = idx + 1; i <= m; i += i & -i)
            tree[i] -= w[idx];
        total -= w[idx];
    }
    memcpy(q + from, out, m * sizeof(QueueEntry));
    free(tree);
    free(w);
    free(out);
    return true;
}

// A song with what shuffle by album sorts it by.
typedef struct {
    QueueEntry e;
    uint32_t album;         // its album, or (none) one of its own
    uint32_t order;         // its place in it
} AlbumSong;

static int cmp_album_song(const void *pa, const void *pb)
{
    const AlbumSong *a = pa, *b = pb;
    if (a->album != b->album)
        return a->album < b->album ? -1 : 1;
    if (a->order != b->order)
        return a->order < b->order ? -1 : 1;
    return a->e.seq < b->e.seq ? -1 : (a->e.seq > b->e.seq);
}

// The songs from `from` on by album: the rest of the album playing first (the
// song before `from`), then the albums in random order, each in its order.
static bool shuffle_albums(int from)
{
    int m = count - from;
    AlbumSong *s = malloc(m * sizeof(AlbumSong));
    int *start = malloc((m + 1) * sizeof(int));
    QueueEntry *out = malloc(m * sizeof(QueueEntry));
    if (!s || !start || !out)
    {
        free(s);
        free(start);
        free(out);
        return false;
    }
    for (int i = 0; i < m; i++)
    {
        uint32_t t = q[from + i].track;
        uint32_t a = album_fn(t);
        s[i] = (AlbumSong){ q[from + i], a == NO_ALBUM ? 0x80000000u | (uint32_t)i : a, order_fn(t) };
    }
    qsort(s, m, sizeof(AlbumSong), cmp_album_song);
    // the album playing: what comes after the song playing, right after it
    int n = 0;
    uint32_t cur_album = from > 0 ? album_fn(q[from - 1].track) : NO_ALBUM;
    uint32_t cur_order = from > 0 ? order_fn(q[from - 1].track) : 0;
    bool *taken = calloc(m, 1);
    if (cur_album != NO_ALBUM && taken)
        for (int i = 0; i < m; i++)
            if (s[i].album == cur_album && s[i].order > cur_order)
            {
                out[n++] = s[i].e;
                taken[i] = true;
            }
    // the albums (what's left of them), then their order drawn
    int groups = 0;
    for (int i = 0; i < m; i++)
        if (!(taken && taken[i]) && (groups == 0 || s[i].album != s[start[groups - 1]].album))
            start[groups++] = i;
    for (int g = groups - 1; g > 0; g--)
    {
        int j = (int)(rand32() % (uint32_t)(g + 1));
        int t = start[g];
        start[g] = start[j];
        start[j] = t;
    }
    for (int g = 0; g < groups; g++)
        for (int i = start[g]; i < m && s[i].album == s[start[g]].album; i++)
            if (!(taken && taken[i]))
                out[n++] = s[i].e;
    memcpy(q + from, out, n * sizeof(QueueEntry));
    free(taken);
    free(s);
    free(start);
    free(out);
    return n == m;
}

static int cmp_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return x < y ? -1 : x > y;
}

bool queue_has_albums(void)
{
    static uint32_t seen = 0xFFFFFFFFu;
    static bool has;
    if (seen != songs_changed)
    {
        // the queue's albums sorted: two the same next to each other
        has = false;
        uint32_t *a = album_fn && count > 1 ? malloc(count * sizeof(uint32_t)) : NULL;
        if (a)
        {
            for (int i = 0; i < count; i++)
                a[i] = album_fn(q[i].track);
            qsort(a, count, sizeof(uint32_t), cmp_u32);
            for (int i = 1; i < count && !has; i++)
                has = a[i] == a[i - 1] && a[i] != NO_ALBUM;
            free(a);
        }
        seen = songs_changed;
    }
    return has;
}

int queue_shuffle_shown(void)
{
    int m = queue_shuffle_mode();
    return m == SHUFFLE_ALBUMS && !queue_has_albums() ? SHUFFLE_SONGS : m;
}

static void shuffle_rest(int from)
{
    if (count - from < 1)
        return;
    if (shuffle_mode == SHUFFLE_ALBUMS && album_fn && order_fn && queue_has_albums() && shuffle_albums(from))
        return;
    if (count - from < 2)
        return;
    if (weight_fn && shuffle_weighted(from))
        return;
    for (int i = count - 1; i > from; i--)
    {
        int j = from + (int)(rand32() % (uint32_t)(i - from + 1));
        QueueEntry t = q[i];
        q[i] = q[j];
        q[j] = t;
    }
}

void queue_set_weight_fn(uint32_t (*weight)(uint32_t track))
{
    weight_fn = weight;
}

void queue_set_album_fn(uint32_t (*album)(uint32_t track), uint32_t (*order)(uint32_t track))
{
    album_fn = album;
    order_fn = order;
    songs_changed++;
}

void queue_reshuffle_rest(void)
{
    if (shuffle_on)
        shuffle_rest(pos + 1);
}

void queue_clear(void)
{
    count = 0;
    pos = -1;
    songs_changed++;
}

bool queue_set(const uint32_t *tracks, int n, int start)
{
    if (!reserve(n))
        return false;
    for (int i = 0; i < n; i++)
        q[i] = (QueueEntry){ tracks[i], (uint32_t)i * SEQ_STEP };
    count = n;
    pos = n ? (start >= 0 && start < n ? start : 0) : -1;
    songs_changed++;
    if (shuffle_on && n)
    {
        // the chosen song first, the rest in random order
        QueueEntry t = q[0];
        q[0] = q[pos];
        q[pos] = t;
        pos = 0;
        shuffle_rest(1);
    }
    return true;
}

static uint32_t max_seq(void)
{
    uint32_t m = 0;
    for (int i = 0; i < count; i++)
        if (q[i].seq > m)
            m = q[i].seq;
    return m;
}

bool queue_insert_next(const uint32_t *tracks, int n)
{
    if (n <= 0 || !reserve(count + n))
        return false;
    int at = pos + 1;
    memmove(&q[at + n], &q[at], (count - at) * sizeof(QueueEntry));
    uint32_t base = pos >= 0 ? q[pos].seq : 0;
    for (int i = 0; i < n; i++)
        q[at + i] = (QueueEntry){ tracks[i], base + 1 + (uint32_t)i };
    count += n;
    songs_changed++;
    if (pos < 0)
        pos = 0;
    renumber();
    return true;
}

bool queue_append(const uint32_t *tracks, int n)
{
    if (n <= 0 || !reserve(count + n))
        return false;
    uint32_t s = count ? max_seq() : 0;
    for (int i = 0; i < n; i++)
        q[count + i] = (QueueEntry){ tracks[i], s + SEQ_STEP * (uint32_t)(i + 1) };
    count += n;
    songs_changed++;
    if (pos < 0)
        pos = 0;
    renumber();
    return true;
}

void queue_remove(int p)
{
    if (p < 0 || p >= count)
        return;
    memmove(&q[p], &q[p + 1], (count - p - 1) * sizeof(QueueEntry));
    count--;
    songs_changed++;
    if (p < pos)
        pos--;
    if (pos >= count)
        pos = count - 1;
    renumber();
}

void queue_move(int from, int to)
{
    if (from < 0 || from >= count || to < 0 || to >= count || from == to)
        return;
    QueueEntry e = q[from];
    if (from < to)
        memmove(&q[from], &q[from + 1], (to - from) * sizeof(QueueEntry));
    else
        memmove(&q[to + 1], &q[to], (from - to) * sizeof(QueueEntry));
    q[to] = e;
    if (pos == from)
        pos = to;
    else if (from < pos && to >= pos)
        pos--;
    else if (from > pos && to <= pos)
        pos++;
    if (shuffle_on)
    {
        // keep the original order roughly in step with what the user wants
        uint32_t lo = to > 0 ? q[to - 1].seq : 0;
        q[to].seq = lo + 1;
    }
    renumber();
}

int queue_count(void) { return count; }
int queue_pos(void) { return pos; }
uint32_t queue_track(int p) { return q[p].track; }
const QueueEntry *queue_entries(void) { return q; }

void queue_jump(int p)
{
    if (p >= 0 && p < count)
        pos = p;
}

bool queue_shuffle(void) { return shuffle_on; }
int queue_shuffle_mode(void) { return shuffle_on ? shuffle_mode : SHUFFLE_OFF; }
int queue_repeat(void) { return repeat_mode; }
void queue_set_repeat(int mode) { repeat_mode = mode; }

static int cmp_seq(const void *a, const void *b)
{
    const QueueEntry *x = a, *y = b;
    if (x->seq != y->seq)
        return x->seq < y->seq ? -1 : 1;
    return x->track < y->track ? -1 : x->track > y->track;
}

void queue_set_shuffle(bool on)
{
    queue_set_shuffle_mode(on ? SHUFFLE_SONGS : SHUFFLE_OFF);
}

void queue_set_shuffle_mode(int mode)
{
    bool on = mode != SHUFFLE_OFF;
    if (on && shuffle_on && mode != shuffle_mode)
    {
        // songs <-> albums: what's still to come, the new way
        shuffle_mode = mode;
        shuffle_rest(pos + 1);
        return;
    }
    if (on)
        shuffle_mode = mode;
    if (on == shuffle_on)
        return;
    shuffle_on = on;
    if (count == 0)
        return;
    if (on)
    {
        if (pos > 0)
        {
            QueueEntry t = q[0];
            q[0] = q[pos];
            q[pos] = t;
        }
        pos = pos < 0 ? -1 : 0;
        shuffle_rest(pos < 0 ? 0 : 1);
    }
    else
    {
        QueueEntry cur = pos >= 0 ? q[pos] : (QueueEntry){ 0, 0 };
        qsort(q, count, sizeof(QueueEntry), cmp_seq);
        if (pos >= 0)
            for (int i = 0; i < count; i++)
                if (q[i].seq == cur.seq && q[i].track == cur.track)
                    pos = i;
        renumber();
    }
}

int queue_next_pos(bool automatic)
{
    if (count == 0)
        return -1;
    if (pos < 0)
        return 0;
    if (automatic && repeat_mode == REPEAT_ONE)
        return pos;
    if (pos + 1 < count)
        return pos + 1;
    return repeat_mode != REPEAT_OFF ? 0 : -1;
}

int queue_prev_pos(void)
{
    if (count == 0)
        return -1;
    if (pos > 0)
        return pos - 1;
    return repeat_mode != REPEAT_OFF ? count - 1 : 0;     // round, like Next
}

bool queue_restore(const QueueEntry *e, int n, int p, int shuffle, int repeat)
{
    if (!reserve(n))
        return false;
    memcpy(q, e, n * sizeof(QueueEntry));
    count = n;
    songs_changed++;
    pos = (p >= 0 && p < n) ? p : (n ? 0 : -1);
    shuffle_on = shuffle != SHUFFLE_OFF;
    shuffle_mode = shuffle == SHUFFLE_ALBUMS ? SHUFFLE_ALBUMS : SHUFFLE_SONGS;
    repeat_mode = repeat;
    return true;
}
