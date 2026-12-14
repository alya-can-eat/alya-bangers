// SPDX-License-Identifier: GPL-3.0-or-later
//
// Measurements for the debug screen (Settings › Misc): what each frame spends
// its time on and what is read from the card. It runs always and costs a few
// timer reads per frame.

#ifndef DSPLAYER_PERF_H__
#define DSPLAYER_PERF_H__

#include <stdbool.h>
#include <stdint.h>

#define PERF_HZ     33513982u       // the clock it counts in (the DS's bus clock)
#define PERF_VBLANK 560190u         // a frame: 1 / 59.8261 Hz in ticks (16.715 ms)
#define PERF_HIST   240             // frames the lagometer shows (4 s)

// The parts of a frame. REST: everything else (keys, lists, the queue, ...).
typedef enum { PERF_SD, PERF_EQ, PERF_TOP, PERF_BOTTOM, PERF_COPY, PERF_REST, PERF_PARTS } PerfPart;

typedef struct {
    // the last whole second
    uint32_t frames, vblanks, missed;       // loops run, vblanks gone by, vblanks without a loop
    uint32_t work, work_max;                // ticks: all frames, the longest one
    uint32_t part[PERF_PARTS];              // ticks
    uint32_t draws[2];                      // the top screen drawn, the bottom one
    uint32_t sd_bytes, sd_ticks, sd_reads;  // songs read from the card
    int ring_min;                           // the fewest blocks ready while playing (-1: not playing)
    int ring_now;                           // blocks ready after the last frame (-1: not playing)
    // since the start
    uint32_t seconds;                       // whole seconds measured (the ones above are the last)
    uint32_t frames_total;                  // frames in the lagometer so far
    uint32_t vblanks_total, missed_total;
    uint64_t sd_bytes_total;
    uint32_t sd_reads_total, seeks, sd_errors;
    uint32_t block_last, block_max;         // a ring block (125 ms of music): ticks to read it
    uint32_t open_last, open_max;           // ticks to open a song (and read its start)
    uint32_t extras_last, extras_max;       // of that: its tags and cover read
    uint32_t open_most, extras_most;        // the longest of both since perf_most_reset (the benchmark's scenes)
    uint32_t save_last, save_max;           // ticks to write what's saved (the state, the play counts)
    uint32_t dropouts;                      // the card was too slow: a block played twice
    // the lagometer: per frame, each part in 1/10 ms (255: 25.5 ms or more)
    uint8_t hist[PERF_HIST][PERF_PARTS];
    bool hist_missed[PERF_HIST];            // the frame came at least a vblank late
    int hist_head;                          // the next one written
} Perf;

extern Perf perf;

// The last frames one by one, for saving them (debug_save): what each took,
// what it drew and copied to the screens, what was shown and what happened.
#define PERF_LOG 1800               // 30 s
// Why a screen was drawn whole (PerfLog.why).
enum { PERF_WHY_ASKED = 1, PERF_WHY_ANIM = 2, PERF_WHY_10S = 4, PERF_WHY_DEBUG = 8 };
// What happened in a frame (PerfLog.events).
enum {
    PERF_EV_SONG = 1,       // another song (the queue's position)
    PERF_EV_SAVE = 2,       // state.bin or stats.bin written
    PERF_EV_PLAY = 4,       // a play counted
    PERF_EV_SHIFT = 8,      // a list's rows moved (scrolled)
    PERF_EV_OPEN = 16,      // a song opened
    PERF_EV_BLOCK = 32,     // a block of music read whole
    PERF_EV_HW = 64,        // the hardware slides something on the bottom screen
    PERF_EV_THUMB = 128,    // the Next song's picture read
};
typedef struct {
    uint32_t vblank;                // the vblank count at its end
    uint32_t copied;                // pixels copied to the screens at its start
    uint32_t part[PERF_PARTS];      // in 10 us
    uint16_t keys;                  // keys pressed in it (KEY_TOUCH: touching)
    uint16_t view;                  // what was shown (debug.c: view_code)
    uint16_t eq_frames;             // samples equalized (each channel)
    uint16_t sd_kib;                // read from the card (KiB, rounded up)
    uint8_t vblanks;                // since the one before (2 and more: missed)
    uint8_t draw[2];                // top, bottom: 0 not drawn, 1..254 parts, 255 whole
    uint8_t why[2];                 // drawn whole: PERF_WHY_...
    int8_t ring;                    // blocks of music ready (-1: not playing)
    uint8_t events;                 // PERF_EV_...
} PerfLog;
extern PerfLog perf_log[PERF_LOG];
extern uint32_t perf_logged;        // frames logged so far: the newest is (perf_logged - 1) % PERF_LOG

// For the frame going on: a screen drawn (parts 0: whole, why), pixels copied,
// keys, what's shown, something that happened, samples equalized.
void perf_draw(int screen, int parts, uint8_t why);
void perf_copied(uint32_t pixels);
void perf_keys(uint16_t keys);
void perf_view(uint16_t view);
void perf_event(uint8_t ev);
void perf_eq_frames(int n);

uint32_t perf_ticks(void);
static inline uint32_t perf_us(uint32_t ticks) { return (uint32_t)((uint64_t)ticks * 1000000u / PERF_HZ); }

// Time spent in a part of this frame.
void perf_add(PerfPart part, uint32_t ticks);
// Ticks this frame has spent so far outside app_tick (the copy to the screens).
uint32_t perf_spent(void);
// A read of a song: bytes asked for, how many came, the ticks it took, whether it
// had to seek first. Its time counts as PERF_SD.
void perf_read(uint32_t asked, uint32_t got, uint32_t ticks, bool seeked);
void perf_block(uint32_t ticks);
void perf_open(uint32_t ticks);
void perf_extras(uint32_t ticks);
void perf_most_reset(void);
void perf_save(uint32_t ticks);
// A frame is done: the vblank count now, ticks it took in all (with
// PERF_COPY, added before), blocks of music ready (-1: not playing).
void perf_frame(uint32_t vblank, uint32_t work, int ring_ready);

#endif
