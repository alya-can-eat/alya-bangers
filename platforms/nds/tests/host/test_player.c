// SPDX-License-Identifier: GPL-3.0-or-later
//
// Streams real .dsa files through player.c with a simulated ARM7 and checks,
// sample by sample, that what the hardware would play is the file's audio.
//
//   ./test_player song.dsa [more.dsa ...]

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eq.h"
#include "hostsim.h"
#include "perf.h"
#include "player.h"

// Steps mode: the app's way, a block loaded in steps (here at most one
// optional step per call, so blocks stay half loaded between calls).
static bool steps_mode;
static int half_loaded;     // calls that left a block half loaded (steps mode)
static void service(void)
{
    if (steps_mode)
    {
        player_limit_steps(1);
        player_service_until(perf_ticks() + PERF_HZ);
        half_loaded += player_loading();
    }
    else
        player_service();
}

#define BF 4096

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);   \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
            failures++;                                     \
        }                                                   \
    } while (0)

typedef struct {
    DsaHeader h;
    int16_t *left, *right; // whole song, block_count * BF samples per channel
} Song;

// Independent reader: the expected audio, straight from the file.
static bool load_song(const char *path, Song *s)
{
    FILE *f = fopen(path, "rb");
    char err[64];
    if (f == NULL || !dsa_read_header(f, &s->h, err, sizeof(err)))
    {
        printf("  can't read %s\n", path);
        if (f)
            fclose(f);
        return false;
    }
    size_t n = (size_t)s->h.block_count * BF;
    s->left = calloc(n, 2);
    s->right = calloc(n, 2);
    for (uint32_t b = 0; b < s->h.block_count; b++)
    {
        fseek(f, s->h.audio_offset + (long)b * BF * 2 * s->h.channels, SEEK_SET);
        if (fread(s->left + (size_t)b * BF, 2, BF, f) != BF)
            printf("  short read in block %lu\n", (unsigned long)b);
        if (s->h.channels == 2)
        {
            if (fread(s->right + (size_t)b * BF, 2, BF, f) != BF)
                printf("  short read in block %lu\n", (unsigned long)b);
        }
        else
        {
            memcpy(s->right + (size_t)b * BF, s->left + (size_t)b * BF, BF * 2);
        }
    }
    fclose(f);
    return true;
}

static int16_t heard_l[BF], heard_r[BF];

// Play one block in the simulator; return which song block it was, or -1.
static long play_and_identify(const Song *s, long expected)
{
    if (!sim_play_block(heard_l, heard_r))
        return -2;
    if (expected >= 0 && expected < (long)s->h.block_count
        && memcmp(heard_l, s->left + expected * BF, sizeof(heard_l)) == 0
        && memcmp(heard_r, s->right + expected * BF, sizeof(heard_r)) == 0)
        return expected;
    for (uint32_t b = 0; b < s->h.block_count; b++)
    {
        if (memcmp(heard_l, s->left + (size_t)b * BF, sizeof(heard_l)) == 0
            && memcmp(heard_r, s->right + (size_t)b * BF, sizeof(heard_r)) == 0)
            return b;
    }
    return -1;
}

// Play one block and check it's block b of the song, silent before sample
// `from`, fading in over the next 480 samples (as the player does on resume).
static bool play_faded_in(const Song *s, long b, uint32_t from)
{
    if (!sim_play_block(heard_l, heard_r) || b < 0 || b >= (long)s->h.block_count)
        return false;
    const int16_t *l = s->left + (size_t)b * BF, *r = s->right + (size_t)b * BF;
    for (uint32_t i = 0; i < BF; i++)
    {
        int32_t el = l[i], er = r[i];
        if (i < from)
            el = er = 0;
        else if (i < from + 480)
        {
            el = el * (int32_t)(i - from) / 480;
            er = er * (int32_t)(i - from) / 480;
        }
        if (heard_l[i] != el || heard_r[i] != er)
            return false;
    }
    return true;
}

static void test_straight(const char *path, const Song *s)
{
    char err[64];
    CHECK(player_play(path, err, sizeof(err)), "play: %s", err);
    service();                      // (the start: made ready, then the hardware)
    CHECK(sim_hw.timer_divider == 512, "timer divider %u", sim_hw.timer_divider);
    CHECK(sim_hw.left != sim_hw.right, "two rings, also for mono (it's copied into both)");
    long next = 0;
    int guard = 0;
    while (player_state() == PLAYER_PLAYING && guard++ < 1000000)
    {
        service();
        if (player_state() != PLAYER_PLAYING)
            break;
        long b = play_and_identify(s, next);
        CHECK(b == next, "heard block %ld, expected %ld", b, next);
        if (b != next)
            return;
        next++;
    }
    CHECK(next == (long)s->h.block_count, "played %ld of %lu blocks", next,
          (unsigned long)s->h.block_count);
    CHECK(player_state() == PLAYER_ENDED, "state %d at the end", player_state());
    CHECK(player_underruns() == 0, "%lu dropouts", (unsigned long)player_underruns());
    CHECK(!sim_hw.running, "hardware stopped at the end");
    CHECK(player_position_ms() == s->h.duration_ms
          || player_position_ms() + 1 == s->h.duration_ms,
          "position %lu at the end, duration %lu", (unsigned long)player_position_ms(),
          (unsigned long)s->h.duration_ms);
}

// With the equalizer on, what's heard is the song run through it in one
// go; switched off, the plain song is back within the equalizer's lead (7
// blocks; 4 with its menu open: quick). tight: frames never have time to
// spare (the app's player_service_until): only what's needed is read, the
// equalizer does its minimum, all the same.
static void test_eq(const char *path, const Song *s, bool tight, bool quick)
{
    player_eq_quick(quick);
    char err[64];
    size_t n = (size_t)s->h.block_count * BF;
    int16_t *l = malloc(n * 2), *r = malloc(n * 2);
    memcpy(l, s->left, n * 2);
    memcpy(r, s->right, n * 2);
    const int8_t g[EQ_BANDS] = { 6, -3, 4 };
    eq_set(g);
    eq_set_output(5, true);         // the high cut and dither too
    EqState st;
    eq_state_reset(&st);
    for (uint32_t b = 0; b < s->h.block_count; b++)
    {
        eq_run(&st, l + (size_t)b * BF, BF, 0);
        if (s->h.channels == 2)
            eq_run(&st, r + (size_t)b * BF, BF, 1);
        else
            memcpy(r + (size_t)b * BF, l + (size_t)b * BF, BF * 2);
    }
    CHECK(player_play(path, err, sizeof(err)), "play: %s", err);
    uint32_t b = 0;
    int off_at = -1;
    for (; b < s->h.block_count && player_state() == PLAYER_PLAYING; b++)
    {
        // a block lasts 7.5 vblanks: the equalizer does a little each (parts of blocks)
        for (int k = 0; k < 7; k++)
        {
            player_tick(1);
            if (tight)
            {
                player_service_until(perf_ticks());
                int ready = player_ring_ready();
                CHECK(ready < 0 || ready >= 3, "no time to spare: still %d blocks ready", ready);
            }
            else
                service();
        }
        if (player_state() != PLAYER_PLAYING || !sim_play_block(heard_l, heard_r))
            break;
        bool eq_ok = memcmp(heard_l, l + (size_t)b * BF, BF * 2) == 0 && memcmp(heard_r, r + (size_t)b * BF, BF * 2) == 0;
        bool plain = memcmp(heard_l, s->left + (size_t)b * BF, BF * 2) == 0
                     && memcmp(heard_r, s->right + (size_t)b * BF, BF * 2) == 0;
        if (off_at < 0)
        {
            CHECK(eq_ok, "equalized block %lu as run in one go", (unsigned long)b);
            if (!eq_ok)
                break;
            if (b == 10)
            {
                const int8_t flat[EQ_BANDS] = { 0, 0, 0 };
                eq_set(flat);
                eq_set_output(0, false);
                off_at = (int)b;
            }
        }
        else if ((int)b > off_at + 1 + (quick ? 4 : 7))
            CHECK(plain, "block %lu: plain again after switching it off", (unsigned long)b);
        else if (!quick && !tight && (int)b == off_at + 1 + 6)
            CHECK(eq_ok, "with time to spare, equalized 7 blocks ahead (block %lu still as it was)", (unsigned long)b);
    }
    CHECK(off_at >= 0 || s->h.block_count <= 10, "the equalizer was switched off during the song");
    CHECK(player_underruns() == 0, "%lu dropouts with the equalizer", (unsigned long)player_underruns());
    player_stop();
    const int8_t flat[EQ_BANDS] = { 0, 0, 0 };
    eq_set(flat);
    player_eq_quick(false);
    free(l);
    free(r);
}

static void test_pause_seek(const char *path, const Song *s)
{
    char err[64];
    if (s->h.block_count < 200)
    {
        printf("  (pause/seek test needs a song longer than 25 s, skipped)\n");
        return;
    }
    CHECK(player_play(path, err, sizeof(err)), "play: %s", err);
    long next = 0;
    for (int i = 0; i < 20; i++, next++)
    {
        service();
        CHECK(play_and_identify(s, next) == next, "block %ld", next);
    }

    // Pause: fades out, no sound until resumed, then continue exactly where we
    // were, fading in.
    player_toggle_pause();
    CHECK(player_state() == PLAYER_PAUSED && !sim_hw.running, "paused");
    CHECK(sim_hw.last_fade == 480, "pause fades out over 480 samples (%u)", sim_hw.last_fade);
    uint32_t pos = player_position_ms();
    CHECK(pos == (uint32_t)((uint64_t)20 * BF * 1000 * 512 / 16756991), "pause position %lu",
          (unsigned long)pos);
    player_toggle_pause();
    service();
    CHECK(player_state() == PLAYER_PLAYING && sim_hw.running, "resumed");
    CHECK(play_faded_in(s, next, 0), "after resume: block %ld, fading in", next);
    next++;
    for (int i = 0; i < 4; i++, next++)
    {
        service();
        CHECK(play_and_identify(s, next) == next, "after resume: block %ld", next);
    }

    // Paused in the middle of a block (sample 1000): the position says so, and
    // the music goes on from that very sample, silent before it.
    sim_hw.stop_frame = 1000;
    player_toggle_pause();
    sim_hw.stop_frame = 0;
    pos = player_position_ms();
    CHECK(pos == (uint32_t)(((uint64_t)next * BF + 1000) * 1000 * 512 / 16756991), "pause position %lu mid-block",
          (unsigned long)pos);
    player_toggle_pause();
    service();
    CHECK(play_faded_in(s, next, 1000), "resumed from sample 1000 of block %ld", next);
    next++;
    for (int i = 0; i < 3; i++, next++)
    {
        service();
        CHECK(play_and_identify(s, next) == next, "then: block %ld", next);
    }

    // +10 s = 80 blocks (327285 frames / 4096 = 79.9, rounded)
    player_seek_seconds(10);
    CHECK(sim_hw.last_fade == 0, "seeking jumps right away, no fade");
    next += 80;
    for (int i = 0; i < 5; i++, next++)
    {
        service();
        long b = play_and_identify(s, next);
        CHECK(b == next, "after +10 s: heard %ld, expected %ld", b, next);
    }

    // -10 s
    player_seek_seconds(-10);
    next -= 80;
    service();
    long b = play_and_identify(s, next);
    CHECK(b == next, "after -10 s: heard %ld, expected %ld", b, next);
    next++;

    // Seeking while paused moves the resume point.
    player_toggle_pause();
    player_seek_seconds(-1000);
    player_toggle_pause();
    service();
    CHECK(play_faded_in(s, 0, 0), "seek far back clamps to the start, fading in");

    // Restart (L near the start of a song).
    for (int i = 0; i < 3; i++)
    {
        service();
        play_and_identify(s, -1);
    }
    player_restart();
    service();
    CHECK(play_and_identify(s, 0) == 0, "restart plays block 0");

    // A slow card: no refills for 6 blocks. Expect dropouts, then recovery.
    for (int i = 0; i < 6; i++)
        play_and_identify(s, -1);
    service();
    CHECK(player_underruns() > 0, "dropouts are counted");
    // Restart was at block 0, then 1 block (0) + 6 unserviced blocks were played.
    long cur = 7;
    for (int i = 0; i < 3; i++, cur++)
    {
        service();
        long got = play_and_identify(s, cur);
        CHECK(got == cur, "after a dropout: heard %ld, expected %ld", got, cur);
    }
    player_stop();
    CHECK(player_state() == PLAYER_IDLE && !sim_hw.running, "stopped");
}

// A frame of the app with no time to spare: the start's share only.
static void frame_no_time(void)
{
    player_tick(1);
    player_service_until(perf_ticks());
}

// A start is made ready over frames that have no time to spare (here a piece
// a frame): nothing heard before, then the song from its start, equalized.
// Another start before it's ready (skipping on) drops it: the hardware starts
// once, on the last. Paused before it's ready: from there on resume.
static void test_start(const char *path, const Song *s)
{
    char err[64];
    if (s->h.block_count < 12)
        return;
    player_start_slice(1);
    const int8_t g[EQ_BANDS] = { 6, -3, 4 };
    eq_set(g);
    int starts = sim_hw.starts;
    CHECK(player_play(path, err, sizeof(err)), "play: %s", err);
    int frames = 0;
    for (; frames < 2000 && sim_hw.starts == starts; frames++)
    {
        CHECK(player_state() == PLAYER_PLAYING && player_starting() && player_position_ms() == 0
                  && player_ring_ready() == -1,
              "starting: playing, nothing heard yet");
        frame_no_time();
    }
    CHECK(frames > 20 && sim_hw.starts == starts + 1 && !player_starting(), "the start over %d frames", frames);
    EqState st;
    eq_state_reset(&st);
    static int16_t l[3 * BF], r[3 * BF];
    memcpy(l, s->left, sizeof(l));
    memcpy(r, s->right, sizeof(r));
    for (int b = 0; b < 3; b++)
    {
        eq_run(&st, l + b * BF, BF, 0);
        eq_run(&st, r + b * BF, BF, 1);
    }
    for (int b = 0; b < 3; b++)
    {
        for (int k = 0; k < 7; k++)
            frame_no_time();
        CHECK(sim_play_block(heard_l, heard_r) && memcmp(heard_l, l + b * BF, BF * 2) == 0
                  && memcmp(heard_r, r + b * BF, BF * 2) == 0,
              "block %d: equalized, as run in one go", b);
    }
    player_stop();
    const int8_t flat[EQ_BANDS] = { 0, 0, 0 };
    eq_set(flat);

    // skipping on: a start, a few frames, another (each song afresh)
    starts = sim_hw.starts;
    for (int i = 0; i < 5; i++)
    {
        CHECK(player_play(path, err, sizeof(err)), "play: %s", err);
        for (int k = 0; k < 5; k++)
            frame_no_time();
    }
    CHECK(sim_hw.starts == starts && player_starting(), "skipping on: nothing started yet");
    player_seek_ms(0);
    for (frames = 0; frames < 2000 && player_starting(); frames++)
        frame_no_time();
    CHECK(sim_hw.starts == starts + 1, "then started once (%d)", sim_hw.starts - starts);
    long next = 0;
    for (int i = 0; i < 4; i++, next++)
    {
        service();
        CHECK(play_and_identify(s, next) == next, "skipped on: block %ld", next);
    }

    // paused before it's ready: where it would have started
    player_seek_ms(player_duration_ms() / 2);
    uint32_t at = player_position_ms();
    frame_no_time();
    CHECK(player_starting(), "a seek: starting");
    player_toggle_pause();
    CHECK(player_state() == PLAYER_PAUSED && !player_starting() && player_position_ms() == at,
          "paused before it started: there (%lu, %lu)", (unsigned long)player_position_ms(), (unsigned long)at);
    starts = sim_hw.starts;
    player_start_slice(0);
    player_toggle_pause();
    service();
    // (the block the seek went to: the nearest)
    long b = (long)(((uint64_t)(player_duration_ms() / 2) * 16756991 / 512 / 1000 + BF / 2) / BF);
    CHECK(sim_hw.starts == starts + 1 && play_faded_in(s, b, 0), "resumed: block %ld, fading in", b);
    player_stop();
}

// ---- gapless: songs one after another in one stream, sample for sample

static int16_t *got_l, *got_r;
static size_t got_n, got_cap;

static void heard_block(void)
{
    if (got_n + BF > got_cap)
    {
        got_cap = got_cap ? got_cap * 2 : 64 * BF;
        got_l = realloc(got_l, got_cap * 2);
        got_r = realloc(got_r, got_cap * 2);
    }
    memcpy(got_l + got_n, heard_l, BF * 2);
    memcpy(got_r + got_n, heard_r, BF * 2);
    got_n += BF;
}

// What was heard from frame `at` on is song s, all of it.
static bool heard_song(size_t at, const Song *s)
{
    size_t n = s->h.frame_count;
    return at + n <= got_n && memcmp(got_l + at, s->left, n * 2) == 0 && memcmp(got_r + at, s->right, n * 2) == 0;
}

static bool heard_silence(size_t from, size_t to)
{
    for (size_t i = from; i < to && i < got_n; i++)
        if (got_l[i] || got_r[i])
            return false;
    return true;
}

// Play on, taking over the next song when it's due and arming the one after
// it from paths (k: the one playing). Returns the number of songs taken over.
static int play_through(char **paths, int n, int k, int late_at)
{
    int taken = 0, guard = 0;
    while (player_state() == PLAYER_PLAYING && guard++ < 100000)
    {
        service();
        if (player_next_due())
        {
            player_take_next();
            taken++;
            k++;
            CHECK(strcmp(player_path(), paths[k]) == 0, "now playing %s", player_path());
            CHECK(player_position_ms() < 130, "the next song's position at the start: %lu ms",
                  (unsigned long)player_position_ms());
            if (k + 1 < n)
                CHECK(player_set_next(paths[k + 1]) == PLAYER_NEXT_SET, "the one after it armed");
        }
        if (player_state() != PLAYER_PLAYING || !sim_play_block(heard_l, heard_r))
            break;
        heard_block();
        if (late_at >= 0 && got_n / BF == (size_t)late_at)
            CHECK(player_set_next(paths[k + 1]) == PLAYER_NEXT_SET, "armed late");
    }
    return taken;
}

static void test_gapless(char **paths, int n)
{
    Song s[3];
    for (int i = 0; i < n; i++)
        if (!load_song(paths[i], &s[i]))
        {
            failures++;
            for (int k = 0; k < i; k++)
            {
                free(s[k].left);
                free(s[k].right);
            }
            return;
        }
    char err[64];
    printf("gapless: %d songs\n", n);
    int before = failures;

    // all of them in a row, the hardware never stopping
    got_n = 0;
    int starts = sim_hw.starts;
    CHECK(player_play(paths[0], err, sizeof(err)), "play: %s", err);
    CHECK(player_set_next(paths[1]) == PLAYER_NEXT_SET, "the next armed");
    CHECK(player_set_next(paths[1]) == PLAYER_NEXT_SET, "armed again (not in the ring yet): fine");
    int taken = play_through(paths, n, 0, -1);
    CHECK(taken == n - 1, "took over %d of %d", taken, n - 1);
    size_t at = 0;
    for (int i = 0; i < n; i++)
    {
        CHECK(heard_song(at, &s[i]), "song %d heard from frame %lu on, right after the one before", i,
              (unsigned long)at);
        at += s[i].h.frame_count;
    }
    CHECK(heard_silence(at, got_n), "silence after the last");
    CHECK(sim_hw.starts == starts + 1, "the hardware started once (%d)", sim_hw.starts - starts);
    CHECK(player_state() == PLAYER_ENDED && strcmp(player_path(), paths[n - 1]) == 0, "ended on the last");
    CHECK(player_underruns() == 0, "%lu dropouts", (unsigned long)player_underruns());

    // its start in the ring: it can't be changed any more
    got_n = 0;
    CHECK(player_play(paths[0], err, sizeof(err)), "play: %s", err);
    CHECK(player_set_next(paths[1]) == PLAYER_NEXT_SET, "the next armed");
    // up to two blocks before its end: read to past it
    while (got_n / BF + 2 < s[0].h.block_count)
    {
        service();
        CHECK(!player_next_due(), "not due yet");
        if (!sim_play_block(heard_l, heard_r))
            break;
        heard_block();
    }
    service();
    CHECK(player_set_next(paths[2 % n]) == PLAYER_NEXT_LATE, "its start already in the ring: too late to change");
    CHECK(player_set_next(NULL) == PLAYER_NEXT_LATE, "nor to drop it");

    // a seek back: the ring made again, the next still follows
    player_seek_ms(0);
    got_n = 0;
    play_through(paths, 2, 0, -1);
    CHECK(heard_song(0, &s[0]) && heard_song(s[0].h.frame_count, &s[1]), "after a seek back: the song, then the next, gapless");

    // armed late (the song's end already read, with silence after it): the
    // next starts at the next block after a short pause, without a stop
    got_n = 0;
    starts = sim_hw.starts;
    CHECK(player_play(paths[0], err, sizeof(err)), "play: %s", err);
    int late = (int)(s[0].h.frame_count / BF) - 1;     // A's end read by then
    play_through(paths, 2, 0, late);
    size_t b1 = 0;
    for (size_t b = s[0].h.frame_count / BF; b * BF < got_n; b++)
        if (heard_song(b * BF, &s[1]))
        {
            b1 = b * BF;
            break;
        }
    CHECK(heard_song(0, &s[0]) && b1 > s[0].h.frame_count && heard_silence(s[0].h.frame_count, b1),
          "armed late: the song, silence up to a block, the next (at %lu)", (unsigned long)b1);
    CHECK(sim_hw.starts == starts + 1, "no stop in between");

    // skipped (R) to the one ready as the next: taken as it is, not opened
    // again; it plays from its start, all of it
    for (int k = 0; k < 2; k++)
    {
        CHECK(player_play(paths[0], err, sizeof(err)), "play: %s", err);
        CHECK(player_set_next(paths[1]) == PLAYER_NEXT_SET, "the next armed");
        for (int i = 0; i < 3 + k * 2; i++)
        {
            service();
            sim_play_block(heard_l, heard_r);
        }
        CHECK(player_open(paths[1], 0, true, err, sizeof(err)), "skip to it: %s", err);
        got_n = 0;
        for (uint32_t i = 0; i < s[1].h.block_count + 2; i++)
        {
            service();
            if (!sim_play_block(heard_l, heard_r))
                break;
            heard_block();
        }
        CHECK(heard_song(0, &s[1]) && player_set_next(NULL) != PLAYER_NEXT_LATE,
              "skipped to the next one ready (%d blocks in): heard from its start, all of it", 3 + k * 2);
    }

    player_stop();
    printf("  %s\n", failures == before ? "ok" : "FAILED");
    for (int i = 0; i < n; i++)
    {
        free(s[i].left);
        free(s[i].right);
    }
    free(got_l);
    free(got_r);
    got_l = got_r = NULL;
    got_n = got_cap = 0;
}

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        fprintf(stderr, "usage: %s song.dsa [...]\n", argv[0]);
        return 2;
    }
    player_init();
    if (strcmp(argv[1], "--gapless") == 0)
    {
        for (int m = 0; m < 2; m++)
        {
            steps_mode = m;
            printf("%s\n", m ? "in steps:" : "whole blocks:");
            test_gapless(argv + 2, argc - 2 > 3 ? 3 : argc - 2);
        }
        printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
        return failures ? 1 : 0;
    }
    for (int i = 1; i < argc; i++)
    {
        Song s;
        printf("%s\n", argv[i]);
        if (!load_song(argv[i], &s))
        {
            failures++;
            continue;
        }
        int before = failures;
        for (int m = 0; m < 2; m++)
        {
            steps_mode = m;             // whole blocks, then in steps
            test_straight(argv[i], &s);
            test_eq(argv[i], &s, false, false);
            test_eq(argv[i], &s, true, false);
            test_eq(argv[i], &s, false, true);
            test_pause_seek(argv[i], &s);
        }
        test_start(argv[i], &s);
        CHECK(half_loaded > 0, "in steps, blocks were half loaded between calls (%d times)", half_loaded);
        half_loaded = 0;
        steps_mode = false;
        printf("  %s (%lu blocks, %u ch)\n", failures == before ? "ok" : "FAILED",
               (unsigned long)s.h.block_count, s.h.channels);
        free(s.left);
        free(s.right);
    }
    printf("%s: %d failure(s)\n", failures ? "FAILED" : "PASSED", failures);
    return failures ? 1 : 0;
}
