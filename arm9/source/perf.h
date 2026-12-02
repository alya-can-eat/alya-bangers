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
    uint32_t save_last, save_max;           // ticks to write what's saved (the state, the play counts)
    uint32_t dropouts;                      // the card was too slow: a block played twice
    // the lagometer: per frame, each part in 1/10 ms (255: 25.5 ms or more)
    uint8_t hist[PERF_HIST][PERF_PARTS];
    bool hist_missed[PERF_HIST];            // the frame came at least a vblank late
    int hist_head;                          // the next one written
} Perf;

extern Perf perf;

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
void perf_save(uint32_t ticks);
// A frame is done: the vblank count now, ticks it took in all (with
// PERF_COPY, added before), blocks of music ready (-1: not playing).
void perf_frame(uint32_t vblank, uint32_t work, int ring_ready);

#endif
