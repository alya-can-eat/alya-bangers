// SPDX-License-Identifier: GPL-3.0-or-later
//
// In a 5x7 pixel font, English only: it's for telling how the app runs.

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
#define GRAPH_X 8
#define GRAPH_Y 26
#define GRAPH_H 44          // 2 px per ms: 22 ms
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

// A row: its name, then the values.
static void row(int r, const char *name, uint16_t col, const char *fmt, ...)
{
    char s[64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof(s), fmt, ap);
    va_end(ap);
    put(2, ROWS_Y + r * LH, name, D_DIM);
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

// The lagometer: the last PERF_HIST frames, oldest on the left, each a bar of
// its parts (2 px per ms). The line: a frame's time (16.7 ms); a frame that
// came a vblank late gets a red mark on top.
static void lagometer(void)
{
    gfx_fill(C, GRAPH_X - 1, GRAPH_Y, PERF_HIST + 2, GRAPH_H, D_PANEL);
    int line = GRAPH_Y + GRAPH_H - 1 - (int)(PERF_VBLANK * 2 / (PERF_HZ / 1000));
    for (int i = 0; i < PERF_HIST; i++)
    {
        int f = (perf.hist_head + i) % PERF_HIST;
        int x = GRAPH_X + i;
        uint32_t acc = 0;      // tenths of a ms, stacked
        int y_bottom = GRAPH_Y + GRAPH_H;
        for (int p = 0; p < PERF_PARTS; p++)
        {
            int y0 = y_bottom - (int)(acc / 5);
            acc += perf.hist[f][p];
            int y1 = y_bottom - (int)(acc / 5);
            if (y1 < GRAPH_Y)
                y1 = GRAPH_Y;
            for (int y = y1; y < y0; y++)
                C->px[y * SCREEN_W + x] = part_color[p];
        }
        if (perf.hist_missed[f])
        {
            C->px[GRAPH_Y * SCREEN_W + x] = D_WARN;
            C->px[(GRAPH_Y + 1) * SCREEN_W + x] = D_WARN;
        }
        if ((x & 3) < 2 && C->px[line * SCREEN_W + x] == D_PANEL)
            C->px[line * SCREEN_W + x] = D_WARN;
    }
    put(GRAPH_X + PERF_HIST - 6 * 7, line - 8, "16.7 ms", D_DIM);
}

void debug_draw(Canvas *c)
{
    C = c;
    gfx_unclip(C);
    gfx_fill(C, 0, 0, SCREEN_W, SCREEN_H, D_BG);

    // the version, how long it runs
    uint32_t up = (uint32_t)((uint64_t)perf.vblanks_total * 10000 / 598261);
    put(2, 1, "alya-bangers " APP_VERSION, C_ACC);
    char s[24];
    snprintf(s, sizeof(s), "up %lu:%02lu:%02lu", (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60),
             (unsigned long)(up % 60));
    put(SCREEN_W - 2 - 6 * (int)strlen(s), 1, s, D_DIM);

    // frames: the last second
    uint32_t frames = perf.frames ? perf.frames : 1;
    uint32_t cpu = perf.vblanks ? (uint32_t)((uint64_t)perf.work * 100 / ((uint64_t)perf.vblanks * PERF_VBLANK)) : 0;
    int x = put(2, 10, "frame", D_DIM);
    x = putf(VAL_X, 10, D_TEXT, "%s ms  max ", ms1(perf.work / frames));
    x = putf(x, 10, perf.work_max > PERF_VBLANK ? D_WARN : D_TEXT, "%s ms", ms1(perf.work_max));
    putf(x, 10, cpu >= 90 ? D_WARN : D_TEXT, "  CPU %lu %%", (unsigned long)cpu);
    put(2, 18, "missed", D_DIM);
    x = putf(VAL_X, 18, perf.missed ? D_WARN : D_TEXT, "%lu/s", (unsigned long)perf.missed);
    putf(x, 18, D_TEXT, "  %s in all  draws %lu+%lu/s", th(perf.missed_total),
         (unsigned long)perf.draws[0], (unsigned long)perf.draws[1]);

    lagometer();

    // what a frame spent its time on, on average (ms), the colors of the lagometer
    for (int p = 0; p < PERF_PARTS; p++)
    {
        int lx = 2 + (p % 3) * 84, ly = LEGEND_Y + (p / 3) * LH;
        gfx_fill(C, lx, ly + 1, 5, 5, part_color[p]);
        put(lx + 8, ly, part_name[p], D_DIM);
        putf(lx + 8 + 7 * 6, ly, D_TEXT, "%5s", ms1(perf.part[p] / frames));
    }

    // the card: speed while reading, how much per second, reads per second
    uint32_t mbs = perf.sd_ticks ? (uint32_t)((uint64_t)perf.sd_bytes * PERF_HZ / perf.sd_ticks / 10000) : 0;
    uint32_t vbl = perf.vblanks ? perf.vblanks : 60;        // the second measured: 59.8261 of them
    uint32_t kbs = (uint32_t)((uint64_t)perf.sd_bytes * 598261 / ((uint64_t)vbl * 10000) / 1000);
    row(0, "card", D_TEXT, "%s.%02lu MB/s  %s kB/s  %lu reads/s", th(mbs / 100),
        (unsigned long)(mbs % 100), th(kbs), (unsigned long)perf.sd_reads);
    row(1, "block", perf.block_max > PERF_HZ / 20 ? D_WARN : D_TEXT, "%s ms  max %s ms  (of 125 ms)",
        ms1(perf.block_last), ms1(perf.block_max));
    row(2, "open", D_TEXT, "%s ms  max %s ms  errors %lu", ms1(perf.open_last), ms1(perf.open_max),
        (unsigned long)perf.sd_errors);
    row(3, "total", D_TEXT, "%s MB  %s reads  %s seeks", dec1((uint32_t)(perf.sd_bytes_total / 100000)),
        th(perf.sd_reads_total), th(perf.seeks));

    // playback
    int ready = perf.ring_now, blocks = player_ring_blocks();
    if (ready >= 0)
        row(4, "ring", perf.ring_min >= 0 && perf.ring_min < 3 ? D_WARN : D_TEXT, "%d/%d ready  lowest %d  dropouts %lu",
            ready, blocks, perf.ring_min < 0 ? ready : perf.ring_min, (unsigned long)perf.dropouts);
    else
        row(4, "ring", D_DIM, "-  dropouts %lu", (unsigned long)perf.dropouts);
    const DsaHeader *h = player_header();
    static const char *const states[] = { "idle", "playing", "paused", "ended" };
    PlayerState st = player_state();
    const char *state = (unsigned)st < 4 ? states[st] : "?";
    if (h && st != PLAYER_IDLE && h->timer_divider)
        row(5, "song", D_TEXT, "%s %s/%s  %s kHz %s", state, mmss(player_position_ms()), mmss(player_duration_ms()),
            dec1((h->sound_clock_hz / h->timer_divider + 50) / 100), h->channels == 2 ? "stereo" : "mono");
    else
        row(5, "song", D_DIM, "%s", state);
    static const char *const nexts[] = { "none", "opened", "in the ring" };
    int ns = player_next_state();
    row(6, "next", D_TEXT, "%-12s EQ %s  cut %d%s", nexts[ns < 0 || ns > 2 ? 0 : ns], eq_active() ? "on" : "off",
        app.set.highcut, app.set.dither ? "  dither" : "");
    static const char *const shuffles[] = { "off", "songs", "albums" };
    static const char *const repeats[] = { "off", "all", "one" };
    int sh = queue_shuffle_mode(), rp = queue_repeat();
    row(7, "queue", D_TEXT, "%d/%d  shuffle %s  repeat %s", queue_pos() + 1, queue_count(),
        shuffles[sh >= 0 && sh < 3 ? sh : 0], repeats[rp >= 0 && rp < 3 ? rp : 0]);
    row(8, "library", D_TEXT, "%s songs  %s albums", th(lib_track_count()), th(lib_album_count()));

    // the DS
#ifdef __NDS__
    struct mallinfo mi = mallinfo();
    uint32_t free_kb = (uint32_t)((mi.fordblks + (size_t)(getHeapLimit() - getHeapEnd())) / 1000);
    row(9, "heap", D_TEXT, "%s kB used  %s kB free", th((uint32_t)(mi.uordblks / 1000)), th(free_kb));
    const char *dldi = io_dldi_data ? io_dldi_data->friendlyName : "?";
#else
    row(9, "heap", D_DIM, "-");
    const char *dldi = "host";
#endif
    row(10, "power", app.batt_low ? D_WARN : D_TEXT, "battery %d%s  brightness %d", app.batt_level & 15,
        app.batt_level & 0x80 ? " charging" : "", app.set.brightness);
    char name[40];
    snprintf(name, sizeof(name), "%.39s", dldi);
    row(11, "DLDI", D_TEXT, "%s", name);
}
