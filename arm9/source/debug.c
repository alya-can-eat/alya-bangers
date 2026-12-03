// SPDX-License-Identifier: GPL-3.0-or-later
//
// In a 5x7 pixel font, English only: it's for telling how the app runs.
//
// Drawing it must cost little, or it measures itself: the background and the
// names are drawn once, the lagometer scrolls and only the new frames are
// drawn, and the numbers (they change once a second) a few lines at a time.

#include "debug.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <nds.h>     // (the keys' names)
#ifdef __NDS__
#include <malloc.h>
#include <nds/arm9/dldi.h>
#endif

#include "app.h"
#include "debug_font.h"
#include "eq.h"
#include "library.h"
#include "perf.h"
#include "player.h"
#include "queue.h"
#include "state.h"
#include "util.h"

#define LH      8           // a row of text
#define VAL_X   50          // values: 8 characters in
#define GRAPH_X DEBUG_GRAPH_X
#define GRAPH_Y DEBUG_GRAPH_Y
#define GRAPH_H DEBUG_GRAPH_H
#define LEGEND_Y 73
#define ROWS_Y  91

#define D_BG    COLOR(1, 1, 2)
#define D_PANEL COLOR(4, 4, 5)
#define D_TEXT  COLOR(28, 28, 28)
#define D_DIM   COLOR(15, 15, 17)
#define D_WARN  COLOR(31, 9, 7)

static const uint16_t part_color[PERF_PARTS] = {
    COLOR(6, 14, 31),       // SD: blue
    COLOR(22, 8, 31),       // EQ: purple
    COLOR(6, 26, 8),        // top: green
    COLOR(4, 22, 22),       // bottom: teal
    COLOR(31, 25, 4),       // copy: yellow
    COLOR(16, 16, 16),      // rest: grey
};
static const char *const part_name[PERF_PARTS] = { "SD", "EQ", "top", "bottom", "copy", "rest" };

static Canvas *C;

// The title's middle: how to save, or how it went.
#define NOTE_X (TITLE_W + 4)
static const char *note_text;
static uint32_t note_until;
static bool note_shown;

static int put(int x, int y, const char *s, uint16_t col)
{
    for (; *s; s++, x += 6)
    {
        unsigned ch = (unsigned char)*s;
        const uint8_t *g = dbg_font[(ch >= 32 && ch < 127 ? ch : '?') - 32];
        for (int j = 0; j < 8; j++)
        {
            int yy = y + j;
            if (!g[j] || yy < 0 || yy >= SCREEN_H)
                continue;
            uint16_t *row = C->px + yy * SCREEN_W;
            for (int i = 0; i < 5; i++)
                if ((g[j] & (0x10 >> i)) && x + i >= 0 && x + i < SCREEN_W)
                    row[x + i] = col;
        }
    }
    return x;
}

static int putf(int x, int y, uint16_t col, const char *fmt, ...)
{
    char s[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    return put(x, y, s, col);
}

// A row's values (its name is drawn once).
static void row(int r, uint16_t col, const char *fmt, ...)
{
    char s[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    gfx_fill(C, VAL_X, ROWS_Y + r * LH, SCREEN_W - VAL_X, LH, D_BG);
    put(VAL_X, ROWS_Y + r * LH, s, col);
}

// Numbers as text, several in one line: a few buffers in turn.
static char pool[12][16];
static int pool_i;
static char *buf(void)
{
    pool_i = (pool_i + 1) % 12;
    return pool[pool_i];
}

// 1'234'567
static const char *th(uint32_t n)
{
    char d[12];
    int len = snprintf(d, sizeof(d), "%lu", (unsigned long)n);
    char *o = buf();
    int k = 0;
    for (int i = 0; i < len; i++)
    {
        if (i && (len - i) % 3 == 0)
            o[k++] = '\'';
        o[k++] = d[i];
    }
    o[k] = 0;
    return o;
}

// tenths: 42 -> "4.2"
static const char *dec1(uint32_t tenths)
{
    char *o = buf();
    snprintf(o, 16, "%lu.%lu", (unsigned long)(tenths / 10), (unsigned long)(tenths % 10));
    return o;
}

static const char *ms1(uint32_t ticks)
{
    return dec1((perf_us(ticks) + 50) / 100);
}

static const char *mmss(uint32_t ms)
{
    char *o = buf();
    uint32_t s = ms / 1000;
    snprintf(o, 16, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    return o;
}

#define LINE_Y  (GRAPH_Y + GRAPH_H - 1 - (int)(PERF_VBLANK * 2 / (PERF_HZ / 1000)))   // 16.7 ms
#define LABEL_X (PERF_HIST - 7 * 6)     // "16.7 ms" in the graph, its first column
#define TITLE_W (6 * 20 + 2)            // "alya-bangers pre-1.1"
#define UP_X    (NOTE_X + 10 * 6)       // the time running: right of the note (10 characters)
#define TEXT_LINES 17
#define LINES_PER_DRAW 6

static bool fresh = true;           // draw it all
static uint32_t graph_frames;       // perf.frames_total the lagometer shows
static uint32_t text_second;        // perf.seconds the numbers show
static int text_next = TEXT_LINES;  // the next line of numbers to draw

void debug_invalidate(void)
{
    fresh = true;
}

// Columns from..to - 1 of the lagometer (0: the oldest of the PERF_HIST frames),
// each a bar of its frame's parts, 2 px per ms. The dashed line: a frame's
// time (16.7 ms); a frame that came a vblank late gets a red mark on top.
static void columns(int from, int to)
{
    if (from < 0)
        from = 0;
    if (to > PERF_HIST)
        to = PERF_HIST;
    for (int i = from; i < to; i++)
    {
        int f = (perf.hist_head + i) % PERF_HIST;
        uint32_t frame_no = perf.frames_total - PERF_HIST + (uint32_t)i;   // the dashes move with the bars
        uint16_t *col = C->px + GRAPH_X + i;
        for (int y = GRAPH_Y; y < GRAPH_Y + GRAPH_H; y++)
            col[y * SCREEN_W] = D_PANEL;
        if ((frame_no & 3) < 2)
            col[LINE_Y * SCREEN_W] = D_WARN;
        uint32_t acc = 0;       // tenths of a ms, stacked
        int bottom = GRAPH_Y + GRAPH_H;
        for (int p = 0; p < PERF_PARTS; p++)
        {
            int y0 = bottom - (int)(acc / 5);
            acc += perf.hist[f][p];
            int y1 = bottom - (int)(acc / 5);
            if (y1 < GRAPH_Y)
                y1 = GRAPH_Y;
            for (int y = y1; y < y0; y++)
                col[y * SCREEN_W] = part_color[p];
        }
        if (perf.hist_missed[f])
        {
            col[GRAPH_Y * SCREEN_W] = D_WARN;
            col[(GRAPH_Y + 1) * SCREEN_W] = D_WARN;
        }
    }
}

static void line_label(void)
{
    put(GRAPH_X + LABEL_X, LINE_Y - 8, "16.7 ms", D_DIM);
}

// The frames since the last time: the graph moves left by as many.
static void graph_update(void)
{
    uint32_t n = perf.frames_total - graph_frames;
    if (n == 0)
        return;
    gfx_rows(C, GRAPH_Y, GRAPH_Y + GRAPH_H);     // only these go to the screen
    graph_frames = perf.frames_total;
    int k = n >= PERF_HIST ? PERF_HIST : (int)n;
    if (k < PERF_HIST)
        for (int y = GRAPH_Y; y < GRAPH_Y + GRAPH_H; y++)
        {
            uint16_t *r = C->px + y * SCREEN_W + GRAPH_X;
            memmove(r, r + k, (size_t)(PERF_HIST - k) * 2);
        }
    columns(PERF_HIST - k, PERF_HIST);
    columns(LABEL_X - k, LABEL_X + 7 * 6);     // the label moved too: under it again, then it
    line_label();
}

// What stays: the background, the names, the legend's colors.
static void labels(void)
{
    gfx_fill(C, 0, 0, SCREEN_W, SCREEN_H, D_BG);
    put(2, 1, "alya-bangers " APP_VERSION, C_ACC);
    put(NOTE_X, 1, "SEL+A save", D_DIM);
    put(2, 10, "frame", D_DIM);
    put(2, 18, "missed", D_DIM);
    gfx_fill(C, GRAPH_X - 1, GRAPH_Y, 1, GRAPH_H, D_PANEL);
    gfx_fill(C, GRAPH_X + PERF_HIST, GRAPH_Y, 1, GRAPH_H, D_PANEL);
    for (int p = 0; p < PERF_PARTS; p++)
    {
        int lx = 2 + (p % 3) * 84, ly = LEGEND_Y + (p / 3) * LH;
        gfx_fill(C, lx, ly + 1, 5, 5, part_color[p]);
        put(lx + 8, ly, part_name[p], D_DIM);
    }
    static const char *const names[] = { "card", "block", "open", "total", "ring", "song", "next", "queue",
                                         "library", "heap", "power", "DLDI" };
    for (int r = 0; r < 12; r++)
        put(2, ROWS_Y + r * LH, names[r], D_DIM);
}

// A line of numbers: 0 the time running, 1 and 2 the frames, 3 and 4 the
// parts, 5.. the rows.
static void text_line(int i)
{
    int y = i == 0 ? 0 : (i <= 2 ? 10 + (i - 1) * LH : (i <= 4 ? LEGEND_Y + (i - 3) * LH : ROWS_Y + (i - 5) * LH));
    gfx_rows(C, y, y + (i == 0 ? 9 : LH));
    uint32_t frames = perf.frames ? perf.frames : 1;
    switch (i)
    {
    case 0:
    {
        uint32_t up = (uint32_t)((uint64_t)perf.vblanks_total * 10000 / 598261);
        char s[24];
        snprintf(s, sizeof(s), "up %lu:%02lu:%02lu", (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60),
                 (unsigned long)(up % 60));
        gfx_fill(C, UP_X, 0, SCREEN_W - UP_X, 9, D_BG);
        put(SCREEN_W - 2 - 6 * (int)strlen(s), 1, s, D_DIM);
        break;
    }
    case 1:
    {
        uint32_t cpu = perf.vblanks ? (uint32_t)((uint64_t)perf.work * 100 / ((uint64_t)perf.vblanks * PERF_VBLANK)) : 0;
        gfx_fill(C, VAL_X, 10, SCREEN_W - VAL_X, LH, D_BG);
        int x = putf(VAL_X, 10, D_TEXT, "%s ms  max ", ms1(perf.work / frames));
        x = putf(x, 10, perf.work_max > PERF_VBLANK ? D_WARN : D_TEXT, "%s ms", ms1(perf.work_max));
        putf(x, 10, cpu >= 90 ? D_WARN : D_TEXT, "  CPU %lu %%", (unsigned long)cpu);
        break;
    }
    case 2:
    {
        gfx_fill(C, VAL_X, 18, SCREEN_W - VAL_X, LH, D_BG);
        int x = putf(VAL_X, 18, perf.missed ? D_WARN : D_TEXT, "%lu/s", (unsigned long)perf.missed);
        putf(x, 18, D_TEXT, "  %s in all  draws %lu+%lu/s", th(perf.missed_total),
             (unsigned long)perf.draws[0], (unsigned long)perf.draws[1]);
        break;
    }
    case 3:
    case 4:
        // what a frame spent its time on, on average (ms)
        for (int p = (i - 3) * 3; p < (i - 3) * 3 + 3; p++)
        {
            int lx = 2 + (p % 3) * 84, ly = LEGEND_Y + (p / 3) * LH;
            gfx_fill(C, lx + 50, ly, 30, LH, D_BG);
            putf(lx + 50, ly, D_TEXT, "%5s", ms1(perf.part[p] / frames));
        }
        break;
    case 5:
    {
        // the card: speed while reading, how much per second, reads per second
        uint32_t mbs = perf.sd_ticks ? (uint32_t)((uint64_t)perf.sd_bytes * PERF_HZ / perf.sd_ticks / 10000) : 0;
        uint32_t vbl = perf.vblanks ? perf.vblanks : 60;        // the second measured: 59.8261 of them
        uint32_t kbs = (uint32_t)((uint64_t)perf.sd_bytes * 598261 / ((uint64_t)vbl * 10000) / 1000);
        row(0, D_TEXT, "%s.%02lu MB/s  %s kB/s  %lu reads/s", th(mbs / 100), (unsigned long)(mbs % 100), th(kbs),
            (unsigned long)perf.sd_reads);
        break;
    }
    case 6:
        row(1, perf.block_max > PERF_HZ / 20 || perf.sd_errors ? D_WARN : D_TEXT, "%s/%s ms of 125  errors %lu",
            ms1(perf.block_last), ms1(perf.block_max), (unsigned long)perf.sd_errors);
        break;
    case 7:
        row(2, D_TEXT, "%s/%s ms  save %s/%s ms", ms1(perf.open_last), ms1(perf.open_max),
            ms1(perf.save_last), ms1(perf.save_max));
        break;
    case 8:
        row(3, D_TEXT, "%s MB  %s reads  %s seeks", dec1((uint32_t)(perf.sd_bytes_total / 100000)),
            th(perf.sd_reads_total), th(perf.seeks));
        break;
    case 9:
    {
        int ready = perf.ring_now;
        if (ready >= 0)
            row(4, perf.ring_min >= 0 && perf.ring_min < 3 ? D_WARN : D_TEXT, "%d/%d ready  lowest %d  dropouts %lu",
                ready, player_ring_blocks(), perf.ring_min < 0 ? ready : perf.ring_min, (unsigned long)perf.dropouts);
        else
            row(4, D_DIM, "-  dropouts %lu", (unsigned long)perf.dropouts);
        break;
    }
    case 10:
    {
        const DsaHeader *h = player_header();
        static const char *const states[] = { "idle", "playing", "paused", "ended" };
        PlayerState st = player_state();
        const char *state = (unsigned)st < 4 ? states[st] : "?";
        if (h && st != PLAYER_IDLE && h->timer_divider)
            row(5, D_TEXT, "%s %s/%s  %s kHz %s", state, mmss(player_position_ms()), mmss(player_duration_ms()),
                dec1((h->sound_clock_hz / h->timer_divider + 50) / 100), h->channels == 2 ? "stereo" : "mono");
        else
            row(5, D_DIM, "%s", state);
        break;
    }
    case 11:
    {
        static const char *const nexts[] = { "none", "opened", "in the ring" };
        int ns = player_next_state();
        row(6, D_TEXT, "%-12s EQ %s  cut %d%s", nexts[ns < 0 || ns > 2 ? 0 : ns], eq_active() ? "on" : "off",
            app.set.highcut, app.set.dither ? "  dither" : "");
        break;
    }
    case 12:
    {
        static const char *const shuffles[] = { "off", "songs", "albums" };
        static const char *const repeats[] = { "off", "all", "one" };
        int sh = queue_shuffle_mode(), rp = queue_repeat();
        row(7, D_TEXT, "%d/%d  shuffle %s  repeat %s", queue_pos() + 1, queue_count(),
            shuffles[sh >= 0 && sh < 3 ? sh : 0], repeats[rp >= 0 && rp < 3 ? rp : 0]);
        break;
    }
    case 13:
        row(8, D_TEXT, "%s songs  %s albums", th(lib_track_count()), th(lib_album_count()));
        break;
    case 14:
    {
#ifdef __NDS__
        struct mallinfo mi = mallinfo();
        uint32_t free_kb = (uint32_t)((mi.fordblks + (size_t)(getHeapLimit() - getHeapEnd())) / 1000);
        row(9, D_TEXT, "%s kB used  %s kB free", th((uint32_t)(mi.uordblks / 1000)), th(free_kb));
#else
        row(9, D_DIM, "-");
#endif
        break;
    }
    case 15:
        row(10, app.batt_low ? D_WARN : D_TEXT, "battery %d%s  brightness %d", app.batt_level & 15,
            app.batt_level & 0x80 ? " charging" : "", app.set.brightness);
        break;
    case 16:
    {
#ifdef __NDS__
        const char *dldi = io_dldi_data ? io_dldi_data->friendlyName : "?";
#else
        const char *dldi = "host";
#endif
        row(11, D_TEXT, "%.39s", dldi);
        break;
    }
    }
}

// The note in the title: saved / not saved for a while, then the hint again.
static void note_update(void)
{
    bool on = note_text != NULL && (int32_t)(note_until - perf.vblanks_total) > 0;
    if (on == note_shown && !fresh)
        return;
    note_shown = on;
    gfx_rows(C, 0, 9);
    gfx_fill(C, NOTE_X, 0, UP_X - NOTE_X, 9, D_BG);
    put(NOTE_X, 1, on ? note_text : "SEL+A save", on ? D_TEXT : D_DIM);
}

void debug_note(const char *note, uint32_t until)
{
    note_text = note;
    note_until = until;
}

void debug_draw(Canvas *c)
{
    C = c;
    gfx_unclip(C);
    if (fresh)
    {
        fresh = false;
        labels();
        graph_frames = perf.frames_total;
        columns(0, PERF_HIST);
        line_label();
        text_second = perf.seconds;
        for (int i = 0; i < TEXT_LINES; i++)
            text_line(i);
        text_next = TEXT_LINES;
        note_shown = !note_shown;
        note_update();
        return;
    }
    graph_update();
    if (perf.seconds != text_second)
    {
        text_second = perf.seconds;
        text_next = 0;
    }
    for (int n = 0; n < LINES_PER_DRAW && text_next < TEXT_LINES; n++)
        text_line(text_next++);
    note_update();
}

// ---- saving it all to a file

static char save_dir[200] = "/_nds/alya-bangers/debug";

void debug_set_dir(const char *dir)
{
    snprintf(save_dir, sizeof(save_dir), "%s", dir);
}

static const char *const ov_names[] = { "-", "sort", "row menu", "settings", "info", "queue", "filter", "input",
                                        "equalizer", "name", "add to playlist", "playlist ask", "language", "sleep" };
_Static_assert(sizeof(ov_names) / sizeof(ov_names[0]) == OV_SLEEP + 1, "a name for every overlay (app.h)");
static const char *const tab_names[] = { "artists", "albums", "songs", "folders", "search", "?", "?", "?" };
static const char *const list_names[] = { "-", "list", "results", "results on top", "queue", "?", "?", "?" };
static const char *const at_names[] = { "off", "top", "bottom", "?" };

// What was shown, in words (DEBUG_VIEW).
static void view_words(uint16_t v, char *out, size_t size)
{
    int ov = v >> 11 & 15;
    snprintf(out, size, "%s%s%s%s%s%s%s%s%s", v >> 15 ? "player" : "browse ", v >> 15 ? "" : tab_names[v >> 8 & 7],
             ov ? " +" : "", ov ? (ov < (int)(sizeof(ov_names) / sizeof(ov_names[0])) ? ov_names[ov] : "?") : "",
             (v >> 5 & 7) ? " list:" : "", (v >> 5 & 7) ? list_names[v >> 5 & 7] : "",
             v & 4 ? " sliding" : "", v & 2 ? " lid closed" : "", v & 1 ? " toast" : "");
    if (v >> 3 & 3)
        snprintf(out + strlen(out), size - strlen(out), " debug:%s", at_names[v >> 3 & 3]);
}

// Keys pressed, one letter each.
static void key_letters(uint16_t k, char *out)
{
    static const struct { uint16_t key; char c; } keys[] = {
        { KEY_A, 'A' }, { KEY_B, 'B' }, { KEY_X, 'X' }, { KEY_Y, 'Y' }, { KEY_L, 'L' }, { KEY_R, 'R' },
        { KEY_SELECT, 's' }, { KEY_START, 'S' }, { KEY_UP, '^' }, { KEY_DOWN, 'v' }, { KEY_LEFT, '<' },
        { KEY_RIGHT, '>' }, { KEY_TOUCH, 'T' }, { KEY_LID, 'h' },
    };
    int n = 0;
    for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); i++)
        if (k & keys[i].key)
            out[n++] = keys[i].c;
    if (n == 0)
        out[n++] = '-';
    out[n] = 0;
}

// 10 us units as ms with two decimals.
static const char *ms2(uint32_t u)
{
    char *o = buf();
    snprintf(o, 16, "%lu.%02lu", (unsigned long)(u / 100), (unsigned long)(u % 100));
    return o;
}

static void draw_word(char *out, uint8_t draw, uint8_t why)
{
    if (draw == 0)
        strcpy(out, "-");
    else if (draw < 255)
        sprintf(out, "p%u", draw);
    else
        sprintf(out, "W%s%s%s%s", why & PERF_WHY_ASKED ? "a" : "", why & PERF_WHY_ANIM ? "n" : "",
                why & PERF_WHY_10S ? "t" : "", why & PERF_WHY_DEBUG ? "d" : "");
}

// Saving takes a while (1'800 lines to write, about 170 kB: 2 s on a DS
// Lite), so it's spread over the frames, a few milliseconds each, and the
// music goes on. What's written is how things stood when it began.
static struct {
    FILE *f;
    PerfLog *log;       // the frames when it began (a copy)
    uint32_t n, i, first;
} sv;
static char sv_buf[1024];       // the file's buffer: a few sectors written at a time

bool debug_saving(void)
{
    return sv.f != NULL;
}

// One frame's line.
static void save_frame(FILE *f, uint32_t k, const PerfLog *l)
{
    char words[160];
    uint32_t all = 0;
    for (int p = 0; p < PERF_PARTS; p++)
        all += l->part[p];
    uint32_t ms = (uint32_t)((uint64_t)l->vblank * 1000000 / 59826);    // 1 / 59.8261 s
    char td[8], bd[8], keys[16], ev[8];
    draw_word(td, l->draw[0], l->why[0]);
    draw_word(bd, l->draw[1], l->why[1]);
    key_letters(l->keys, keys);
    int e = 0;
    static const struct { uint8_t bit; char c; } evs[] = {
        { PERF_EV_SONG, 'S' }, { PERF_EV_OPEN, 'O' }, { PERF_EV_BLOCK, 'K' },
        { PERF_EV_SAVE, 'W' }, { PERF_EV_PLAY, 'P' }, { PERF_EV_SHIFT, 'M' },
    };
    for (unsigned j = 0; j < sizeof(evs) / sizeof(evs[0]); j++)
        if (l->events & evs[j].bit)
            ev[e++] = evs[j].c;
    if (e == 0)
        ev[e++] = '-';
    ev[e] = 0;
    view_words(l->view, words, sizeof(words));
    pool_i = 0;
    fprintf(f, "%lu,%lu.%03lu,%u,%s,%s,%s,%s,%s,%s,%s,%s,%s,%lu,%d,%u,%u,%s,%s,%s\n", (unsigned long)k,
            (unsigned long)(ms / 1000), (unsigned long)(ms % 1000), l->vblanks, ms2(l->part[PERF_SD]),
            ms2(l->part[PERF_EQ]), ms2(l->part[PERF_TOP]), ms2(l->part[PERF_BOTTOM]), ms2(l->part[PERF_COPY]),
            ms2(l->part[PERF_REST]), ms2(all), td, bd, (unsigned long)l->copied, l->ring, l->sd_kib,
            l->eq_frames, keys, ev, words);
}

int debug_save_step(uint32_t until)
{
    if (sv.f == NULL)
        return 0;
    // at least a line, then as long as there's time
    while (sv.i < sv.n)
    {
        save_frame(sv.f, sv.first + sv.i, &sv.log[sv.i]);
        sv.i++;
        if ((int32_t)(until - perf_ticks()) <= 0)
            break;
    }
    if (sv.i < sv.n && !ferror(sv.f))
        return 1;
    bool ok = !ferror(sv.f);
    ok = fclose(sv.f) == 0 && ok;
    sv.f = NULL;
    free(sv.log);
    sv.log = NULL;
    return ok ? 0 : -1;
}

bool debug_save_start(char *name, int size, const int moving[2], const int own[2])
{
    if (sv.f != NULL)
        return false;
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    char path[300];
    snprintf(name, (size_t)size, "%04d-%02d-%02d_%02d-%02d-%02d.txt", tm->tm_year + 1900, tm->tm_mon + 1,
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    snprintf(path, sizeof(path), "%s/%s", save_dir, name);
    make_dirs_for(path);
    uint32_t n0 = perf_logged < PERF_LOG ? perf_logged : PERF_LOG;
    PerfLog *log = malloc(n0 ? n0 * sizeof(PerfLog) : 1);
    FILE *f = log ? fopen(path, "w") : NULL;
    if (f == NULL)
    {
        free(log);
        return false;
    }
    setvbuf(f, sv_buf, _IOFBF, sizeof(sv_buf));
    uint32_t up = (uint32_t)((uint64_t)perf.vblanks_total * 10000 / 598261);
    uint32_t n = n0;
    fprintf(f, "alya-bangers %s debug data (built %s %s)\n", APP_VERSION, __DATE__, __TIME__);
    fprintf(f, "saved %04d-%02d-%02d %02d:%02d:%02d, running %lu:%02lu:%02lu, %lu frames so far (the last %lu below)\n",
            tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
            (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60),
            (unsigned long)perf_logged, (unsigned long)n);

    // what the app is doing
    char words[160];
    fprintf(f, "\n== now\n");
    view_words(n ? perf_log[(perf_logged - 1) % PERF_LOG].view : 0, words, sizeof(words));
    fprintf(f, "shown: %s\n", words);
    fprintf(f, "moving parts: top %d (%d in place), bottom %d (%d in place)\n", moving[0], own[0], moving[1], own[1]);
    const DsaHeader *h = player_header();
    static const char *const states[] = { "idle", "playing", "paused", "ended" };
    PlayerState st = player_state();
    fprintf(f, "song: %s, %s", player_path() ? player_path() : "-", (unsigned)st < 4 ? states[st] : "?");
    if (h && st != PLAYER_IDLE && h->timer_divider)
        fprintf(f, " %s/%s, %s kHz %s", mmss(player_position_ms()), mmss(player_duration_ms()),
                dec1((h->sound_clock_hz / h->timer_divider + 50) / 100), h->channels == 2 ? "stereo" : "mono");
    static const char *const nexts[] = { "none", "opened", "in the ring" };
    int ns = player_next_state();
    fprintf(f, "; next: %s\n", nexts[ns < 0 || ns > 2 ? 0 : ns]);
    static const char *const shuffles[] = { "off", "songs", "albums" };
    static const char *const repeats[] = { "off", "all", "one" };
    int sh = queue_shuffle_mode(), rp = queue_repeat();
    fprintf(f, "queue: %d/%d, shuffle %s, repeat %s\n", queue_pos() + 1, queue_count(),
            shuffles[sh >= 0 && sh < 3 ? sh : 0], repeats[rp >= 0 && rp < 3 ? rp : 0]);
    const Settings *se = &app.set;
    fprintf(f, "equalizer: %s, profile %d, bass %+d mid %+d treble %+d dB, high cut %d, dither %s\n",
            eq_active() ? "on" : "off (flat)", se->eq_profile, se->eq_gain[0], se->eq_gain[1], se->eq_gain[2],
            se->highcut, se->dither ? "on" : "off");
    fprintf(f, "settings: scroll_all %d, cover_bg %d, show_remaining %d, replaygain %d, case_sensitive %d, "
               "shuffle_weighted %d, play_at_start %d, pause_on_lid %d, lr_skip_lid %d, lang %d, keyboard %d, "
               "clock_12h %d, date_fmt %d, pl_sort %d, pride %d, brightness %d\n",
            se->scroll_all, !se->plain_bg, se->show_remaining, se->rg_mode, se->case_sensitive, se->shuffle_weighted,
            se->play_at_start, se->pause_on_lid, se->lr_skip_lid, se->lang, se->keyboard, se->clock_12h, se->date_fmt,
            se->pl_sort, se->pride, se->brightness);
    fprintf(f, "library: %lu songs, %lu albums\n", (unsigned long)lib_track_count(), (unsigned long)lib_album_count());
#ifdef __NDS__
    struct mallinfo mi = mallinfo();
    uint32_t free_kb = (uint32_t)((mi.fordblks + (size_t)(getHeapLimit() - getHeapEnd())) / 1000);
    fprintf(f, "heap: %lu kB used, %lu kB free\n", (unsigned long)(mi.uordblks / 1000), (unsigned long)free_kb);
    fprintf(f, "card: %s\n", io_dldi_data ? io_dldi_data->friendlyName : "?");
#endif
    fprintf(f, "power: battery %d%s\n", app.batt_level & 15, app.batt_level & 0x80 ? " charging" : "");

    // the last whole second and since the start, as the debug screen has them
    uint32_t frames = perf.frames ? perf.frames : 1;
    uint32_t cpu = perf.vblanks ? (uint32_t)((uint64_t)perf.work * 100 / ((uint64_t)perf.vblanks * PERF_VBLANK)) : 0;
    fprintf(f, "\n== the last second\n");
    fprintf(f, "frames %lu, vblanks %lu, missed %lu; frame %s ms on average, the longest %s ms; CPU %lu %%\n",
            (unsigned long)perf.frames, (unsigned long)perf.vblanks, (unsigned long)perf.missed,
            ms1(perf.work / frames), ms1(perf.work_max), (unsigned long)cpu);
    fprintf(f, "a frame on average (ms):");
    for (int p = 0; p < PERF_PARTS; p++)
        fprintf(f, " %s %s", part_name[p], ms1(perf.part[p] / frames));
    fprintf(f, "\ndrawn: top %lu, bottom %lu times\n", (unsigned long)perf.draws[0], (unsigned long)perf.draws[1]);
    uint32_t mbs = perf.sd_ticks ? (uint32_t)((uint64_t)perf.sd_bytes * PERF_HZ / perf.sd_ticks / 10000) : 0;
    fprintf(f, "card: %lu.%02lu MB/s while reading, %lu bytes, %lu reads\n", (unsigned long)(mbs / 100),
            (unsigned long)(mbs % 100), (unsigned long)perf.sd_bytes, (unsigned long)perf.sd_reads);
    fprintf(f, "ring: %d ready now, lowest %d\n", perf.ring_now, perf.ring_min);
    fprintf(f, "\n== since the start\n");
    fprintf(f, "missed %lu vblanks of %lu; dropouts %lu\n", (unsigned long)perf.missed_total,
            (unsigned long)perf.vblanks_total, (unsigned long)perf.dropouts);
    fprintf(f, "a block (125 ms of music) read in %s ms, at most %s; a song opened in %s ms, at most %s\n",
            ms1(perf.block_last), ms1(perf.block_max), ms1(perf.open_last), ms1(perf.open_max));
    fprintf(f, "saving (state, plays): %s ms, at most %s\n", ms1(perf.save_last), ms1(perf.save_max));
    fprintf(f, "card: %lu bytes in %lu reads, %lu seeks, %lu errors\n", (unsigned long)perf.sd_bytes_total,
            (unsigned long)perf.sd_reads_total, (unsigned long)perf.seeks, (unsigned long)perf.sd_errors);

    // frame by frame
    fprintf(f, "\n== the frames, oldest first\n");
    fprintf(f, "# time: seconds running at its end; vbl: vblanks since the one before (2 and more: missed)\n"
               "# sd..rest: its parts in ms (copy: to the screens, at its start), all: their sum\n"
               "# top, bottom: - not drawn, pN in N parts, W whole (a: asked for, n: animating, t: every 10 s, d: the debug screen)\n"
               "# copied: pixels copied to the screens; ring: blocks of music ready (-1 not playing)\n"
               "# sd_kib: read from the card; eq: samples equalized; keys: A B X Y L R s(elect) S(tart) ^ v < > T(ouch) h(inge)\n"
               "# events: S another song, O a song opened, K a block read, W saved, P a play counted, M a list's rows moved\n");
    fprintf(f, "frame,time,vbl,sd,eq,top,bottom,copy,rest,all,top,bottom,copied,ring,sd_kib,eq,keys,events,shown\n");
    for (uint32_t i = 0; i < n0; i++)
        log[i] = perf_log[(perf_logged - n0 + i) % PERF_LOG];
    sv = (typeof(sv)){ f, log, n0, 0, perf_logged - n0 };
    if (ferror(f))
    {
        fclose(f);
        free(log);
        sv.f = NULL;
        sv.log = NULL;
        return false;
    }
    return true;
}
