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
#include <string.h>

#ifdef __NDS__
#include <malloc.h>
#include <nds.h>
#include <nds/arm9/dldi.h>
#endif

#include "app.h"
#include "debug_font.h"
#include "eq.h"
#include "library.h"
#include "perf.h"
#include "player.h"
#include "queue.h"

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
        gfx_fill(C, TITLE_W, 0, SCREEN_W - TITLE_W, 9, D_BG);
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
}
