// SPDX-License-Identifier: GPL-3.0-or-later
//
// The benchmark (bench.h): a script of scenes, played back a step a frame
// with keys and taps of its own; each scene's frames from perf_log to a file.

#include "bench.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>

#include <nds.h>

#include "app.h"
#include "debug.h"
#include "perf.h"
#include "search.h"
#include "util.h"

// ---- the script

enum {
    OP_END,
    OP_GO,          // a: where (BenchHooks.go); not measured
    OP_QUIET,       // until nothing moves (at most QUIET_MAX frames)
    OP_SCENE,       // s: its name; measured from here
    OP_DONE,        // to here; written
    OP_WAIT,        // n frames
    OP_KEY,         // k pressed for KEY_FRAMES, then let go a frame
    OP_HOLD,        // k held n frames (repeating like the DS's: keysSetRepeat(15, 4)), then let go
    OP_TAP,         // at a, b for TAP_FRAMES, then let go
    OP_DRAG,        // from a, b to c, d in n frames, then let go
    OP_TYPE,        // s: each character's key tapped (TYPE_FRAMES each)
    OP_KBKEY,       // a: BENCH_KEY_..., tapped
    OP_NEAR_END,    // n: the song to n ms before its end
    OP_LID,         // the lid closed n frames, then opened
};

typedef struct {
    uint8_t op;
    uint32_t k;
    int16_t a, b, c, d, n;
    const char *s;
} Step;

#define KEY_FRAMES  5           // a press: down, held, then let go
#define TAP_FRAMES  4
#define TYPE_FRAMES 8           // a typed key: TAP_FRAMES on it, then off
#define QUIET_MAX   600         // frames: then it goes on anyway
#define SETTLE      15          // frames after it's quiet, before a scene

#define END             { .op = OP_END }
#define GO(w)           { .op = OP_GO, .a = (w) }
#define QUIET           { .op = OP_QUIET }
#define SCENE(name)     { .op = OP_SCENE, .s = (name) }
#define DONE            { .op = OP_DONE }
#define WAIT(f)         { .op = OP_WAIT, .n = (f) }
#define KEY(key)        { .op = OP_KEY, .k = (key) }
#define HOLD(key, f)    { .op = OP_HOLD, .k = (key), .n = (f) }
#define TAP(...)        TAP_(__VA_ARGS__)    // (a place's macro gives both)
#define TAP_(x, y)      { .op = OP_TAP, .a = (x), .b = (y) }
#define DRAG(x0, y0, x1, y1, f) { .op = OP_DRAG, .a = (x0), .b = (y0), .c = (x1), .d = (y1), .n = (f) }
#define TYPE(text)      { .op = OP_TYPE, .s = (text) }
#define KBKEY(what)     { .op = OP_KBKEY, .a = (what) }
#define NEAR_END(ms)    { .op = OP_NEAR_END, .n = (ms) }
#define LID(f)          { .op = OP_LID, .n = (f) }
// a scene starting at `where` once nothing moves
#define AT(where, name) GO(where), QUIET, WAIT(SETTLE), SCENE(name)

// where things are on the bottom screen (app.h, main.c's taps)
#define P_PREV      74, 100
#define P_PLAY      128, 100
#define P_NEXT      180, 100
#define P_INFO      17, 148
#define P_EQ        48, 148
#define P_SLEEP     (SLEEP_X0 + SLEEP_X1) / 2, 148
#define P_QUEUE     236, 146
#define P_UP        128, 148        // the player: back to the list
#define P_CLOSE     240, 8          // a menu's ×
#define SEEK_Y      41
#define B_DOWN      128, BAR_Y + 14 // the browser: to the player
#define B_SORT      176, BAR_Y + 14
#define B_SETTINGS  240, BAR_Y + 14
#define BAR_X       (SCROLL_X + 6)  // a list's scroll bar
#define LIST_TOP    (LIST_Y + 4)
#define LIST_BOT    (BAR_Y - 4)

#define B_ARTISTS   TAB_ARTIST
#define B_ALBUMS    TAB_ALBUM
#define B_SONGS     TAB_TITLE
#define B_FOLDERS   TAB_FOLDER
#define B_SEARCH    TAB_SEARCH

#define SKIP(key)   KEY(key), WAIT(4)
#define SKIP8(key)  SKIP(key), SKIP(key), SKIP(key), SKIP(key), SKIP(key), SKIP(key), SKIP(key), SKIP(key)
// a settings page from the top page: the next row, in, Down a while, back
#define SET_PAGE    KEY(KEY_DOWN), KEY(KEY_A), WAIT(25), HOLD(KEY_DOWN, 40), KEY(KEY_B), WAIT(25)

static const Step script[] = {
    // the browser and the player, the way between them
    AT(B_ARTISTS, "browser: idle, music playing"), WAIT(180), DONE,
    AT(B_ARTISTS, "browser: to the player (B)"), KEY(KEY_B), WAIT(45), DONE,
    AT(BENCH_PLAYER, "player: idle"), WAIT(180), DONE,
    AT(BENCH_PLAYER, "player: to the browser (B)"), KEY(KEY_B), WAIT(45), DONE,
    AT(B_ARTISTS, "browser: to the player by touch, and back"),
        TAP(B_DOWN), WAIT(45), TAP(P_UP), WAIT(45), DONE,

    // songs
    AT(BENCH_PLAYER, "player: pause, play (A)"), KEY(KEY_A), WAIT(45), KEY(KEY_A), WAIT(60), DONE,
    AT(BENCH_PLAYER, "player: next song (R)"), KEY(KEY_R), WAIT(90), DONE,
    AT(BENCH_PLAYER, "player: back to the start, previous song (L, L)"), KEY(KEY_L), WAIT(20), KEY(KEY_L), WAIT(90), DONE,
    AT(BENCH_PLAYER, "player: skipping ahead (R 8 times)"), SKIP8(KEY_R), WAIT(120), DONE,
    AT(BENCH_PLAYER, "player: skipping back (L 8 times)"), SKIP8(KEY_L), WAIT(120), DONE,
    AT(BENCH_PLAYER, "player: buttons by touch (next, previous, pause, play)"),
        TAP(P_NEXT), WAIT(60), TAP(P_PREV), WAIT(60), TAP(P_PLAY), WAIT(40), TAP(P_PLAY), WAIT(60), DONE,
    AT(B_ARTISTS, "browser: next song (R), previous (L, L)"), KEY(KEY_R), WAIT(90), KEY(KEY_L), WAIT(20), KEY(KEY_L), WAIT(90), DONE,
    AT(B_ARTISTS, "browser: skipping ahead (R 8 times)"), SKIP8(KEY_R), WAIT(120), DONE,
    GO(BENCH_PLAYER), QUIET, NEAR_END(4000), WAIT(30),
        SCENE("player: the song ends, the next goes on (gapless)"), WAIT(300), DONE,

    // seeking
    AT(BENCH_PLAYER, "player: seeking (Right, Right, Left, Left)"),
        KEY(KEY_RIGHT), WAIT(30), KEY(KEY_RIGHT), WAIT(30), KEY(KEY_LEFT), WAIT(30), KEY(KEY_LEFT), WAIT(45), DONE,
    AT(BENCH_PLAYER, "player: seeking held (Right, 1 s)"), HOLD(KEY_RIGHT, 60), WAIT(45), DONE,
    AT(BENCH_PLAYER, "player: taps on the seek bar"),
        TAP(40, SEEK_Y), WAIT(40), TAP(200, SEEK_Y), WAIT(40), TAP(80, SEEK_Y), WAIT(45), DONE,
    AT(BENCH_PLAYER, "player: the seek knob dragged"),
        DRAG(40, SEEK_Y, 200, SEEK_Y, 60), WAIT(20), DRAG(200, SEEK_Y, 60, SEEK_Y, 30), WAIT(45), DONE,

    // the player's menus
    AT(BENCH_PLAYER, "player: queue (Y), Down and Up held, closed (B)"),
        KEY(KEY_Y), WAIT(30), HOLD(KEY_DOWN, 90), WAIT(15), HOLD(KEY_UP, 60), WAIT(15), KEY(KEY_B), WAIT(30), DONE,
    AT(BENCH_PLAYER, "player: queue by touch, its scroll bar dragged, closed"),
        TAP(P_QUEUE), WAIT(30), DRAG(BAR_X, 24, BAR_X, 160, 45), WAIT(15), DRAG(BAR_X, 160, BAR_X, 24, 20), WAIT(15),
        TAP(P_CLOSE), WAIT(30), DONE,
    AT(BENCH_PLAYER, "player: song info (X), closed (B)"), KEY(KEY_X), WAIT(40), KEY(KEY_B), WAIT(30), DONE,
    AT(BENCH_PLAYER, "player: equalizer (tap), closed (B)"), TAP(P_EQ), WAIT(40), KEY(KEY_B), WAIT(30), DONE,
    AT(BENCH_PLAYER, "player: sleep timer (tap), closed (B)"), TAP(P_SLEEP), WAIT(40), KEY(KEY_B), WAIT(30), DONE,
    AT(BENCH_PLAYER, "player: the lid closed 2 s, opened"), LID(120), WAIT(60), DONE,

    // the lists
    AT(B_SONGS, "songs: Down held 3 s, Up held 3 s"), HOLD(KEY_DOWN, 180), WAIT(15), HOLD(KEY_UP, 180), WAIT(30), DONE,
    AT(B_SONGS, "songs: the scroll bar dragged"),
        DRAG(BAR_X, LIST_TOP, BAR_X, LIST_BOT, 60), WAIT(15), DRAG(BAR_X, LIST_BOT, BAR_X, LIST_TOP, 30), WAIT(30), DONE,
    AT(B_ARTISTS, "browser: tabs (Right 3 times, Left 3 times)"),
        KEY(KEY_RIGHT), WAIT(25), KEY(KEY_RIGHT), WAIT(25), KEY(KEY_RIGHT), WAIT(25),
        KEY(KEY_LEFT), WAIT(25), KEY(KEY_LEFT), WAIT(25), KEY(KEY_LEFT), WAIT(30), DONE,
    AT(B_ARTISTS, "browser: tabs by touch"),
        TAP(108, 10), WAIT(30), TAP(168, 10), WAIT(30), TAP(208, 10), WAIT(30), TAP(36, 10), WAIT(30), DONE,
    AT(B_ARTISTS, "browser: into an artist (A), back (the tab)"), KEY(KEY_A), WAIT(40), TAP(36, 10), WAIT(40), DONE,
    AT(B_ALBUMS, "browser: into an album (A), back (the tab)"), KEY(KEY_A), WAIT(40), TAP(108, 10), WAIT(40), DONE,
    AT(B_ARTISTS, "browser: row menu (Y), closed (B)"), KEY(KEY_Y), WAIT(30), KEY(KEY_B), WAIT(30), DONE,
    AT(B_ARTISTS, "browser: sort menu (tap), closed (B)"), TAP(B_SORT), WAIT(30), KEY(KEY_B), WAIT(30), DONE,

    // the settings: each page of the top one, in and out
    AT(B_ARTISTS, "settings: opened, each page in and out, closed"),
        TAP(B_SETTINGS), WAIT(30), SET_PAGE, SET_PAGE, SET_PAGE, SET_PAGE, SET_PAGE, SET_PAGE, SET_PAGE, SET_PAGE,
        KEY(KEY_B), WAIT(30), DONE,

    // the search
    AT(B_FOLDERS, "search: in (Right), the keyboard rises"), KEY(KEY_RIGHT), WAIT(45), DONE,
    AT(B_SEARCH, "search: typing"), TYPE("love"), WAIT(30), DONE,
    SCENE("search: deleting (4 times)"),
        KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK), WAIT(30), DONE,
    AT(B_SEARCH, "search: kana, pinyin, cyrillic, back to abc"),
        KBKEY(BENCH_KEY_IM), WAIT(30), TYPE("あい"), WAIT(20), KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK),
        KBKEY(BENCH_KEY_IM), WAIT(30), TYPE("ni"), WAIT(30), KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK),
        KBKEY(BENCH_KEY_IM), WAIT(30), TYPE("да"), WAIT(20), KBKEY(BENCH_KEY_BACK), KBKEY(BENCH_KEY_BACK),
        KBKEY(BENCH_KEY_IM), WAIT(30), DONE,
    AT(B_SEARCH, "search: results, the keyboard down (B), Down held, cleared"),
        TYPE("a"), WAIT(30), KEY(KEY_B), WAIT(30), HOLD(KEY_DOWN, 90), WAIT(20), TAP(240, FIELD_Y + 10), WAIT(40), DONE,
    END,
};

#define STEPS ((int)(sizeof(script) / sizeof(script[0])))

int bench_scenes(void)
{
    int n = 0;
    for (int i = 0; i < STEPS; i++)
        n += script[i].op == OP_SCENE;
    return n;
}

// ---- a scene's numbers

#define MAX_SCENES 64

typedef struct {
    const char *name;
    uint32_t frames, late, missed, over;    // late: a vblank or more missed; over: longer than a vblank
    uint32_t sum[PERF_PARTS], max[PERF_PARTS], all_sum, all_max;    // 10 us
    uint32_t whole[2], parts[2];
    uint32_t sd_kib, eq, songs, opens, dropouts;
    uint32_t open_most, extras_most;        // 10 us
    uint32_t slog0, slog1;                  // its searches: search_log_at(slog0 .. slog1 - 1)
    int ring_min;
    bool stopped;
} Sum;

static struct {
    enum { IDLE, ARMED, RUN, RELEASE } phase;
    const BenchHooks *h;
    int i, t;               // the step, frames into it
    int kx, ky;             // a typed key's place (-1: none)
    int fd;
    bool failed;
    char path[300];
    int scenes;             // begun
    bool in_scene;
    uint32_t from, drop0;   // the scene's first frame (perf_logged), perf.dropouts then
    uint32_t slog0;         // search_log_count() then
    uint32_t started;       // perf.vblanks_total at the start
    bool was_frozen;        // saves frozen before (mockup mode): they stay so
} b = { .fd = -1 };

static Sum sums[MAX_SCENES];

bool bench_on(void)
{
    return b.phase == ARMED || b.phase == RUN;
}

const char *bench_file(void)
{
    return b.path;
}

int bench_scene(uint32_t *frames)
{
    *frames = b.in_scene ? perf_logged - b.from : 0;
    return b.in_scene ? b.scenes : 0;
}

// ---- the file: put together here, written in big pieces

static char wbuf[8192];
static int wlen;

static void wflush(void)
{
    if (wlen > 0 && b.fd >= 0 && write(b.fd, wbuf, (size_t)wlen) != wlen)
        b.failed = true;
    wlen = 0;
}

// Text to the file: as is; put together (a piece of 1 KiB at most).
static void wput(const char *t, int len)
{
    while (len > 0)
    {
        if (wlen == (int)sizeof(wbuf))
            wflush();
        int k = (int)sizeof(wbuf) - wlen < len ? (int)sizeof(wbuf) - wlen : len;
        memcpy(wbuf + wlen, t, (size_t)k);
        wlen += k;
        t += k;
        len -= k;
    }
}

static void wstr(const char *t)
{
    wput(t, (int)strlen(t));
}

static char wpiece[1024];
#define w(...) wput(wpiece, clamp_piece(snprintf(wpiece, sizeof(wpiece), __VA_ARGS__)))

static int clamp_piece(int k)
{
    return k < 0 ? 0 : (k < (int)sizeof(wpiece) ? k : (int)sizeof(wpiece) - 1);
}

// 10 us units as ms, 2 decimals (a few at a time).
static const char *ms(uint32_t v)
{
    static char buf[8][16];
    static int k;
    char *o = buf[k++ & 7];
    snprintf(o, 16, "%lu.%02lu", (unsigned long)(v / 100), (unsigned long)(v % 100));
    return o;
}

// The frames' lines' header: the legend's last line.
static const char *frames_header(void)
{
    const char *lg = debug_frames_legend();
    size_t n = strlen(lg);
    const char *p = lg + (n > 1 ? n - 2 : 0);
    while (p > lg && p[-1] != '\n')
        p--;
    return p;
}

static void scene_end(bool stopped)
{
    b.in_scene = false;
    Sum *s = &sums[b.scenes - 1];
    s->stopped = stopped;
    uint32_t to = perf_logged, from = b.from;
    if (to - from > PERF_LOG)
        from = to - PERF_LOG;       // (no scene is that long)
    s->frames = to - from;
    s->ring_min = -1;
    s->dropouts = perf.dropouts - b.drop0;
    s->slog0 = b.slog0;
    s->slog1 = search_log_count();
    s->open_most = (uint32_t)((uint64_t)perf.open_most * 100000 / PERF_HZ);
    s->extras_most = (uint32_t)((uint64_t)perf.extras_most * 100000 / PERF_HZ);
    for (uint32_t k = from; k < to; k++)
    {
        const PerfLog *l = &perf_log[k % PERF_LOG];
        uint32_t all = 0;
        for (int p = 0; p < PERF_PARTS; p++)
        {
            all += l->part[p];
            s->sum[p] += l->part[p];
            if (l->part[p] > s->max[p])
                s->max[p] = l->part[p];
        }
        s->all_sum += all;
        if (all > s->all_max)
            s->all_max = all;
        s->over += all > (uint32_t)((uint64_t)PERF_VBLANK * 100000 / PERF_HZ);
        s->late += l->vblanks >= 2;
        s->missed += l->vblanks >= 2 ? l->vblanks - 1u : 0;
        for (int sc = 0; sc < 2; sc++)
        {
            s->whole[sc] += l->draw[sc] == 255;
            s->parts[sc] += l->draw[sc] && l->draw[sc] != 255;
        }
        s->sd_kib += l->sd_kib;
        s->eq += l->eq_frames;
        s->songs += (l->events & PERF_EV_SONG) != 0;
        s->opens += (l->events & PERF_EV_OPEN) != 0;
        if (l->ring >= 0 && (s->ring_min < 0 || l->ring < s->ring_min))
            s->ring_min = l->ring;
    }
    uint32_t n = s->frames ? s->frames : 1;
    w("\n== scene %d/%d: %s%s\n", b.scenes, bench_scenes(), s->name, stopped ? " (stopped there)" : "");
    w("frames %lu: %lu late, %lu vblanks missed; a frame %s ms on average, the longest %s ms, %lu longer than a vblank\n",
        (unsigned long)s->frames, (unsigned long)s->late, (unsigned long)s->missed, ms(s->all_sum / n),
        ms(s->all_max), (unsigned long)s->over);
    static const char *const names[PERF_PARTS] = { "SD", "EQ", "top", "bottom", "copy", "rest" };
    w("parts (ms, on average / the longest):");
    for (int p = 0; p < PERF_PARTS; p++)
        w(" %s %s/%s", names[p], ms(s->sum[p] / n), ms(s->max[p]));
    w("\ndrawn: top %lu whole, %lu in parts; bottom %lu whole, %lu in parts\n", (unsigned long)s->whole[0],
        (unsigned long)s->parts[0], (unsigned long)s->whole[1], (unsigned long)s->parts[1]);
    w("music: %lu KiB read, %lu samples equalized, ring %d at the lowest, %lu dropouts; songs changed %lu, opened %lu",
        (unsigned long)s->sd_kib, (unsigned long)s->eq, s->ring_min, (unsigned long)s->dropouts,
        (unsigned long)s->songs, (unsigned long)s->opens);
    if (s->open_most || s->extras_most)
        w(" (an open %s ms at the most; tags and cover read %s ms at the most)", ms(s->open_most), ms(s->extras_most));
    w("\n");
    // each search: how long, how (the index, a query kept before, the long way)
    static const char *const hows[] = { "all of it", "what a query before found", "the long way" };
    bool any = false;
    for (uint32_t i = s->slog0; i < s->slog1; i++)
    {
        const SearchLogEntry *e = search_log_at(i);
        if (e == NULL)
            continue;
        w("%s\"%s\" %s ms (%u rows, %s", any ? "; " : "searched: ", e->q,
          ms((uint32_t)((uint64_t)e->ticks * 100000 / PERF_HZ)), (unsigned)e->rows, hows[e->how < 3 ? e->how : 2]);
        if (e->folded)
            w(", %lu values put in the index first", (unsigned long)e->folded);
        w(")");
        any = true;
    }
    if (any)
        w("\n");
    wstr(frames_header());
    char line[DEBUG_LINE_MAX];
    for (uint32_t k = from; k < to; k++)
        wput(line, debug_frame_line(line, k));
    wflush();
}

static void summary(bool stopped)
{
    w("\n== summary (ms; late: frames a vblank or more late; over: frames longer than a vblank)\n");
    w("scene,name,frames,late,missed,avg,max,over,sd,eq,top,bottom,copy,rest,"
      "top_whole,top_parts,bottom_whole,bottom_parts,sd_kib,dropouts,ring_min\n");
    uint32_t frames = 0, late = 0, missed = 0, drops = 0, longest = 0;
    int worst = -1;
    for (int i = 0; i < b.scenes && i < MAX_SCENES; i++)
    {
        const Sum *s = &sums[i];
        uint32_t n = s->frames ? s->frames : 1;
        w("%d,\"%s\",%lu,%lu,%lu,%s,%s,%lu", i + 1, s->name, (unsigned long)s->frames, (unsigned long)s->late,
            (unsigned long)s->missed, ms(s->all_sum / n), ms(s->all_max), (unsigned long)s->over);
        for (int p = 0; p < PERF_PARTS; p++)
            w(",%s", ms(s->sum[p] / n));
        w(",%lu,%lu,%lu,%lu,%lu,%lu,%d\n", (unsigned long)s->whole[0], (unsigned long)s->parts[0],
            (unsigned long)s->whole[1], (unsigned long)s->parts[1], (unsigned long)s->sd_kib,
            (unsigned long)s->dropouts, s->ring_min);
        frames += s->frames;
        late += s->late;
        missed += s->missed;
        drops += s->dropouts;
        if (s->all_max > longest || worst < 0)
            longest = s->all_max, worst = i;
    }
    uint32_t secs = (perf.vblanks_total - b.started) * 10 / 598;
    w("\nall scenes: %lu frames, %lu late, %lu vblanks missed, %lu dropouts", (unsigned long)frames,
        (unsigned long)late, (unsigned long)missed, (unsigned long)drops);
    if (worst >= 0)
        w("; the longest frame %s ms (scene %d)", ms(longest), worst + 1);
    w("; %lu s in all\n", (unsigned long)secs);
    w("%s\n", stopped ? "stopped by a key, a tap or the lid" : "done");
    wflush();
}

// ---- starting, stopping

bool bench_start(const BenchHooks *h)
{
    if (b.phase != IDLE)
        return false;
    b.h = h;
    b.phase = ARMED;
    return true;
}

static void begin(void)
{
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    snprintf(b.path, sizeof(b.path), "%s/bench-%04d-%02d-%02d_%02d-%02d-%02d.txt", debug_dir(), tm->tm_year + 1900,
        tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
    make_dirs_for(b.path);
    b.fd = open(b.path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (b.fd < 0)
    {
        b.h->say(BENCH_SAY_FAILED);
        b.phase = RELEASE;
        return;
    }
    b.failed = false;
    wlen = 0;
    if (!b.h->begin())              // (saves first)
    {
        close(b.fd);
        b.fd = -1;
        remove(b.path);
        b.h->say(BENCH_SAY_FAILED);
        b.phase = RELEASE;
        return;
    }
    b.was_frozen = saves_frozen;
    saves_frozen = true;
    b.i = b.t = 0;
    b.scenes = 0;
    b.in_scene = false;
    b.started = perf.vblanks_total;
    memset(sums, 0, sizeof(sums));
    b.phase = RUN;

    w("alya-bangers %s benchmark (built %s %s)\n", APP_VERSION, __DATE__, __TIME__);
    w("started %04d-%02d-%02d %02d:%02d:%02d; %d scenes. Before each the app is put where it starts and waits until\n"
      "nothing moves (not measured); then each is measured frame by frame, from its first key press or tap to its end.\n"
      "The music plays muted. Times in ms; a vblank is 16.7 ms.\n",
        tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, bench_scenes());
    int moving[2] = { 0, 0 }, own[2] = { 0, 0 };
    b.h->moving(moving, own);
    static char now_text[4096];
    debug_now_text(now_text, sizeof(now_text), moving, own);
    wstr(now_text);
    wstr("\n== the frames' lines\n");
    wstr(debug_frames_legend());
    wflush();
    b.h->say(BENCH_SAY_SOON);
}

static void finish(bool stopped)
{
    if (b.in_scene)
        scene_end(true);
    summary(stopped);
    wflush();
    if (close(b.fd) != 0)
        b.failed = true;
    b.fd = -1;
    b.h->end();
    saves_frozen = b.was_frozen;
    b.h->say(b.failed ? BENCH_SAY_FAILED : stopped ? BENCH_SAY_STOPPED : BENCH_SAY_SAVED);
    b.phase = RELEASE;
}

// ---- the steps

static int step_frames(const Step *s)
{
    switch (s->op)
    {
    case OP_WAIT: return s->n;
    case OP_KEY: return KEY_FRAMES + 1;
    case OP_HOLD: return s->n + 1;
    case OP_TAP: return TAP_FRAMES + 1;
    case OP_KBKEY: return TAP_FRAMES + 1;
    case OP_DRAG: return s->n + 2;
    case OP_LID: return s->n + 1;
    case OP_TYPE:
    {
        int n = 0;
        for (const char *p = s->s; utf8_next(&p);)
            n++;
        return n * TYPE_FRAMES;
    }
    default: return 0;
    }
}

// The n-th character of s.
static uint32_t nth_char(const char *s, int n)
{
    uint32_t c = 0;
    for (int i = 0; i <= n; i++)
        if ((c = utf8_next(&s)) == 0)
            return 0;
    return c;
}

// This frame's keys and stylus from the step going on; false: it takes no
// frame (it's done in passing), the next one goes on in this frame.
static bool step(uint32_t *down, uint32_t *rep, uint32_t *held, int *tx, int *ty)
{
    const Step *s = &script[b.i];
    int t = b.t;
    switch (s->op)
    {
    case OP_END:
        finish(false);
        return true;
    case OP_GO:
        b.h->go(s->a);
        break;
    case OP_QUIET:
        if (!b.h->quiet() && b.t < QUIET_MAX)
        {
            b.t++;
            return true;
        }
        break;
    case OP_SCENE:
        if (b.scenes < MAX_SCENES)
        {
            sums[b.scenes].name = s->s;
            b.scenes++;
            b.in_scene = true;
            b.from = perf_logged;
            b.drop0 = perf.dropouts;
            b.slog0 = search_log_count();
            perf_most_reset();
        }
        break;
    case OP_DONE:
        if (b.in_scene)
            scene_end(false);
        break;
    case OP_NEAR_END:
        b.h->near_end((uint32_t)s->n);
        break;
    case OP_KEY:
    case OP_HOLD:
        if (t == 0)
            *down = *rep = *held = s->k;
        else if (t < (s->op == OP_KEY ? KEY_FRAMES : s->n))
        {
            *held = s->k;
            if (s->op == OP_HOLD && t >= 15 && (t - 15) % 4 == 0)
                *rep = s->k;
        }
        break;
    case OP_LID:
        if (t < s->n)
        {
            *held = KEY_LID;
            *down = t == 0 ? KEY_LID : 0;
        }
        break;
    case OP_TAP:
    case OP_KBKEY:
        if (t == 0)
        {
            b.kx = s->a, b.ky = s->b;
            if (s->op == OP_KBKEY && !b.h->key_at(s->a, &b.kx, &b.ky))
                b.kx = -1;
        }
        if (t < TAP_FRAMES && b.kx >= 0)
        {
            *held = KEY_TOUCH;
            *down = t == 0 ? KEY_TOUCH : 0;
            *tx = b.kx, *ty = b.ky;
        }
        break;
    case OP_TYPE:
    {
        int ph = t % TYPE_FRAMES;
        if (ph == 0)
        {
            uint32_t c = nth_char(s->s, t / TYPE_FRAMES);
            if (!c || !b.h->key_at((int)c, &b.kx, &b.ky))
                b.kx = -1;
        }
        if (ph < TAP_FRAMES && b.kx >= 0)
        {
            *held = KEY_TOUCH;
            *down = ph == 0 ? KEY_TOUCH : 0;
            *tx = b.kx, *ty = b.ky;
        }
        break;
    }
    case OP_DRAG:
        if (t <= s->n)
        {
            *held = KEY_TOUCH;
            *down = t == 0 ? KEY_TOUCH : 0;
            *tx = s->a + (s->c - s->a) * t / (s->n ? s->n : 1);
            *ty = s->b + (s->d - s->b) * t / (s->n ? s->n : 1);
        }
        break;
    default:
        break;
    }
    int len = step_frames(s);
    if (len == 0)
    {
        b.i++;
        b.t = 0;
        return false;
    }
    if (++b.t >= len)
    {
        b.i++;
        b.t = 0;
    }
    return true;
}

void bench_frame(uint32_t *down, uint32_t *rep, uint32_t *held, int *tx, int *ty)
{
    *tx = *ty = -1;
    switch (b.phase)
    {
    case IDLE:
        return;
    case ARMED:
        // once the keys that started it are let go
        if (!(*held & ~KEY_LID))
            begin();
        *down = *rep = *held = 0;
        return;
    case RELEASE:
        // what stopped it does nothing else
        if (!(*held & ~KEY_LID))
            b.phase = IDLE;
        *down = *rep = *held = 0;
        return;
    case RUN:
        break;
    }
    if ((*down & ~KEY_LID) || (*held & (KEY_TOUCH | KEY_LID)))
    {
        finish(true);
        *down = *rep = *held = 0;
        return;
    }
    *down = *rep = *held = 0;
    for (int guard = 0; guard < STEPS + 1 && b.phase == RUN; guard++)
        if (step(down, rep, held, tx, ty))
            return;
}
