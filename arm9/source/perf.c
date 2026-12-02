// SPDX-License-Identifier: GPL-3.0-or-later

#include "perf.h"

#include <string.h>

#ifdef __NDS__
#include <nds.h>
#else
#include <time.h>
#endif

Perf perf;

// this second so far
static struct {
    uint32_t frames, vblanks, work, work_max, part[PERF_PARTS], draws[2];
    uint32_t sd_bytes, sd_ticks, sd_reads;
    int ring_min;
} sec = { .ring_min = -1 };
static uint32_t frame_part[PERF_PARTS];

uint32_t perf_ticks(void)
{
#ifdef __NDS__
    // timers 2 and 3 in a row: 32 bits at the bus clock (it goes round every 128 s)
    static bool started;
    if (!started)
    {
        cpuStartTiming(2);
        started = true;
    }
    return cpuGetTiming();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * PERF_HZ + (uint64_t)ts.tv_nsec * PERF_HZ / 1000000000u);
#endif
}

void perf_add(PerfPart part, uint32_t ticks)
{
    frame_part[part] += ticks;
    if (part == PERF_TOP || part == PERF_BOTTOM)
        sec.draws[part - PERF_TOP]++;
}

uint32_t perf_spent(void)
{
    return frame_part[PERF_COPY];
}

void perf_read(uint32_t asked, uint32_t got, uint32_t ticks, bool seeked)
{
    frame_part[PERF_SD] += ticks;
    sec.sd_bytes += got;
    sec.sd_ticks += ticks;
    sec.sd_reads++;
    perf.sd_bytes_total += got;
    perf.sd_reads_total++;
    if (seeked)
        perf.seeks++;
    if (got == 0 && asked > 0)
        perf.sd_errors++;
}

void perf_block(uint32_t ticks)
{
    perf.block_last = ticks;
    if (ticks > perf.block_max)
        perf.block_max = ticks;
}

void perf_open(uint32_t ticks)
{
    perf.open_last = ticks;
    if (ticks > perf.open_max)
        perf.open_max = ticks;
}

void perf_save(uint32_t ticks)
{
    perf.save_last = ticks;
    if (ticks > perf.save_max)
        perf.save_max = ticks;
}

static uint8_t tenths(uint32_t ticks)
{
    uint32_t t = ticks / (PERF_HZ / 10000);     // 0.1 ms
    return t > 255 ? 255 : (uint8_t)t;
}

void perf_frame(uint32_t vblank, uint32_t work, int ring_ready)
{
    static uint32_t last;
    uint32_t vblanks = last && vblank != last ? vblank - last : 1;     // the first: what came before isn't a frame
    last = vblank;
    work += frame_part[PERF_COPY];
    uint32_t known = 0;
    for (int i = 0; i < PERF_REST; i++)
        known += frame_part[i];
    frame_part[PERF_REST] = work > known ? work - known : 0;

    uint8_t *h = perf.hist[perf.hist_head];
    for (int i = 0; i < PERF_PARTS; i++)
    {
        h[i] = tenths(frame_part[i]);
        sec.part[i] += frame_part[i];
    }
    perf.hist_missed[perf.hist_head] = vblanks > 1;
    perf.hist_head = (perf.hist_head + 1) % PERF_HIST;
    perf.frames_total++;
    memset(frame_part, 0, sizeof(frame_part));

    sec.frames++;
    sec.vblanks += vblanks;
    sec.work += work;
    if (work > sec.work_max)
        sec.work_max = work;
    perf.ring_now = ring_ready;
    if (ring_ready >= 0 && (sec.ring_min < 0 || ring_ready < sec.ring_min))
        sec.ring_min = ring_ready;
    perf.vblanks_total += vblanks;
    if (vblanks > 1)
        perf.missed_total += vblanks - 1;

    if (sec.vblanks >= 60)
    {
        perf.frames = sec.frames;
        perf.vblanks = sec.vblanks;
        perf.missed = sec.vblanks - sec.frames;
        perf.work = sec.work;
        perf.work_max = sec.work_max;
        memcpy(perf.part, sec.part, sizeof(perf.part));
        memcpy(perf.draws, sec.draws, sizeof(perf.draws));
        perf.sd_bytes = sec.sd_bytes;
        perf.sd_ticks = sec.sd_ticks;
        perf.sd_reads = sec.sd_reads;
        perf.ring_min = sec.ring_min;
        perf.seconds++;
        memset(&sec, 0, sizeof(sec));
        sec.ring_min = -1;
    }
}
