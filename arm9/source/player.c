// SPDX-License-Identifier: GPL-3.0-or-later
//
// Streaming: two ring buffers (left, right) of RING_BLOCKS blocks each. The
// ARM7 plays them in a loop and reports every finished block; we then load
// the next block of the file into the slot that was just freed.
//
// A .dsa block stores all left samples, then all right samples, so each half
// is read straight from the card into its ring with no copying. A mono song
// is read into the left ring and copied into the right one.
//
// Gapless: the song after this one can wait in the player (player_set_next).
// Where this one ends, in the middle of a block, the next one's samples follow
// in the same block, and on from there: the hardware never stops. Its blocks
// then lie across the ring's, so each ring block takes the end of one of its
// blocks and the start of the next. When playback has reached it, the caller
// takes it over (player_next_due, player_take_next).
//
// The equalizer runs over the samples in the ring, in place, over all that's
// read ahead in the frames' spare time (7 blocks): then a slide or a song
// change, which take the frames' time, needs none of it for a while. Its
// share every frame, whatever the time, only once fewer than EQ_OWED_BELOW
// blocks are done ahead. While its menu is open (player_eq_quick) it stays
// EQ_LEAD_QUICK blocks ahead: a change is heard within half a second.
//
// Pause fades out (the ARM7 turns the volume down) and tells us the exact
// sample it stopped at. Resume starts the hardware at that block's start, with
// silence up to that sample and a fade in from there, so nothing is heard twice.
//
// A start (a song, a resume, a seek) is made ready over a few frames: the
// first START_BLOCKS blocks read and START_EQ of them equalized (about 100 ms
// of work on a DSpico) in the time the frames have left, but at least
// START_SLICE each, before drawing (instead of the equalizer's usual share).
// All at once it was one long frame on every song change. Another start
// before it's ready (skipping on and on) just drops what was done.

#include <limits.h>
#include <stdio.h>
#include <string.h>

#include <nds.h>

#include "eq.h"
#include "ipc.h"
#include "perf.h"
#include "player.h"
#include "i18n.h"

#define RING_BLOCKS     8                       // 8 x 125 ms = 1 s of buffer
#define START_BLOCKS    4                       // read before starting; the rest follows
#define BLOCK_FRAMES    4096
#define BLOCK_BYTES     (BLOCK_FRAMES * 2)      // per channel
#define RING_BYTES      (RING_BLOCKS * BLOCK_BYTES)
#define EQ_LEAD         (RING_BLOCKS - 1)       // blocks equalized ahead of the one playing
#define EQ_LEAD_QUICK   4                       // the same, its menu open (player_eq_quick)
#define EQ_URGENT       2                       // fewer ready: all that's missing at once
#define EQ_OWED_BELOW   3                       // fewer: its share every frame, whatever the time
#define EQ_PER_VBLANK   640                     // that share: this many frames per vblank (playback: 548)
#define READ_NEEDED     4                       // fewer blocks ready (half a second): read now, whatever the time
#define READ_STEP       4096                    // bytes read in one step (about 2 ms on a DSpico)
#define FADE_FRAMES     480                     // pause and resume: 15 ms
#define START_EQ        (EQ_URGENT + 1)         // equalized before a start: also the ones urgent right after it
#define START_SLICE     (PERF_HZ / 125)         // a start's work each frame at least (8 ms), the rest as time allows

static int16_t ring_l[RING_BLOCKS * BLOCK_FRAMES] __attribute__((aligned(32)));
static int16_t ring_r[RING_BLOCKS * BLOCK_FRAMES] __attribute__((aligned(32)));
static uint16_t covers[2][DSA_COVER_SIZE * DSA_COVER_SIZE] __attribute__((aligned(32)));
static uint16_t *cover = covers[0];     // the one playing's
// The next one's, read a piece at a time in the frames' spare time once it's
// opened (player_next_cover_step): it comes on with the song (gapless,
// Next), not read then (32 KiB, about 20 ms on the DS).
static uint16_t *nxt_cover = covers[1];
static uint32_t nxt_cover_got;          // bytes of it read (NXT_COVER_NONE: it can't be)
#define NXT_COVER_NONE  0xFFFFFFFFu
#define NXT_COVER_MOST  8               // sectors read at a time at the most
// How long a sector of it takes on this card (ticks; 0: not known yet):
// each piece is as many sectors as fit in the frame's time left, so a slow
// card or driver reads smaller pieces instead of making frames late.
static uint32_t nxt_sector_ticks;
static bool ring_mono[RING_BLOCKS];     // only mono songs (or silence) in it: the right is the left

// A song being read: the one playing, or the one after it.
typedef struct {
    FILE *f;
    DsaHeader hdr;
    long file_pos;          // where the file is (-1: not known)
    char path[512];
    int16_t *stage;         // a whole block of it, for parts of blocks (stages[])
    int32_t stage_block;    // which (-1: none)
} Song;

// Blocks are read whole and in order, straight into the ring when a ring
// block is one of the song's. Parts of them (a song that started inside a
// ring block, a song's end) come from a whole block read here first: the
// reads stay whole sectors into word-aligned memory, as the card wants.
static int16_t stages[2][2 * BLOCK_FRAMES] __attribute__((aligned(32)));

static Song cur, nxt;               // nxt.f: the next one is waiting
static DsaTags tags;
static bool has_cover;
static PlayerState state = PLAYER_IDLE;

// Stream frames count from the hardware's start: block b of the ring's run
// holds stream frames b * BLOCK_FRAMES on.
static int64_t song0;               // the stream frame the song's first frame is at (<= 0 if it started inside)
static bool nxt_in;                 // the next one's start is in the ring (from then on it can't change)
static int64_t nxt0;                // the stream frame it starts at

static bool running;                // hardware is playing
static bool starting;               // its start being made ready (hw_start_at): not playing yet
static uint32_t start_block, start_from;    // where it starts: the block, from that sample (with a fade)
static bool start_fade;
static uint32_t start_spent;        // ticks of this frame's start work so far (player_tick: a new frame)
static uint32_t start_slice = START_SLICE;  // (tests: smaller, and no more than it: as slow as on the DS)
static bool start_exact;
static uint32_t loaded;             // blocks loaded since start
static uint32_t paused_block;       // where to continue after a pause
static uint32_t paused_frame;       // and the sample in that block
static volatile uint32_t stop_frame;    // from the ARM7: samples played of the block after `played`
static volatile uint32_t played;    // blocks finished since start, from the ARM7
static volatile bool stop_ack;
static uint8_t generation;
static uint32_t underruns;
static uint8_t volume = 127;
static uint32_t fade_in_len, fade_in_t;     // a fade in: its length and how far, in vblanks
static uint32_t fade_out_len, fade_out_t;   // a fade out (it stays silent at the end)
static uint8_t sent_volume;                 // the volume the ARM7 has
static bool muted;                          // player_mute

// The volume to play at now: during a fade in, rising like t², during a fade
// out falling the same way back, else the song's.
static uint8_t out_volume(void)
{
    if (muted)
        return 0;
    uint32_t v = volume;
    if (fade_in_t < fade_in_len)
    {
        uint32_t q = fade_in_t * 256 / fade_in_len;     // 0 .. 255
        v = v * q * q / 65536;
    }
    if (fade_out_len)
    {
        uint32_t q = fade_out_t >= fade_out_len ? 0 : 256 - fade_out_t * 256 / fade_out_len;
        v = v * q * q / 65536;
    }
    return (uint8_t)v;
}
static uint32_t tick_played, tick_frames;   // last report seen, frames since: player_peek, smooth position
static EqState eq_st;
static uint32_t eq_blk, eq_off;     // the next frame to equalize: block since start, frame in it
static bool eq_was_on;
static uint32_t eq_credit;          // frames the equalizer may do now (EQ_PER_VBLANK a vblank)
static uint32_t eq_lead = EQ_LEAD;  // blocks it goes ahead (player_eq_quick)
static uint32_t eq_cost = 200;      // ticks per frame, measured (2 channels: about 6 µs)
static bool limited;                // player_service_until: optional work only before the deadline
static uint32_t deadline;

// Ticks left for work that can wait (INT32_MAX: no limit).
static int32_t time_left(void)
{
    return limited ? (int32_t)(deadline - perf_ticks()) : INT32_MAX;
}

static void event_handler(u32 value, void *userdata)
{
    if (STREAM_EVT_GEN(value) != (generation & 0xF))
        return; // left over from a previous start
    uint32_t type = value & STREAM_EVT_TYPE_MASK;
    if (type == STREAM_EVT_FRAME)
    {
        stop_frame = STREAM_EVT_COUNT(value);
        return;
    }
    played = STREAM_EVT_COUNT(value);
    if (type == STREAM_EVT_STOPPED)
        stop_ack = true;
}

void player_init(void)
{
    fifoSetValue32Handler(FIFO_STREAM_EVENT, event_handler, NULL);
}

static void send_cmd(const StreamCmd *c)
{
    fifoSendDatamsg(FIFO_STREAM_CMD, sizeof(*c), (u8 *)c);
}

static void send_volume(void)
{
    StreamCmd c = { 0 };
    c.cmd = STREAM_CMD_VOLUME;
    c.volume = sent_volume = out_volume();
    send_cmd(&c);
}

// Stop the hardware (after fading out over `fade` samples) and wait until the
// ARM7 has confirmed, so `played` and `stop_frame` are final and the rings may
// be overwritten.
static void hw_stop_fade(uint16_t fade)
{
    starting = false;           // a start not ready yet: given up
    if (!running)
        return;
    StreamCmd c = { 0 };
    c.cmd = STREAM_CMD_STOP;
    c.generation = generation;
    c.fade_frames = fade;
    stop_ack = false;
    stop_frame = 0;
    send_cmd(&c);
    for (int i = 0; i < 60000 && !stop_ack; i++)
        swiDelay(100);
    running = false;
}

static void hw_stop(void)
{
    hw_stop_fade(0);
}

// Up to `bytes` from offset `off` of a song's file; how many came.
static size_t song_read(Song *s, long off, void *dst, size_t bytes)
{
    uint32_t t0 = perf_ticks();
    bool seek = off != s->file_pos;
    if (seek && fseek(s->f, off, SEEK_SET) != 0)
    {
        s->file_pos = -1;
        perf_read(bytes, 0, perf_ticks() - t0, true);
        return 0;
    }
    size_t got = fread(dst, 1, bytes, s->f);
    s->file_pos = off + (long)got;
    perf_read(bytes, got, perf_ticks() - t0, seek);
    return got;
}

// Frames [f, f + n) of a song into l and r: block by block (one that starts
// inside a block takes the end of one and the start of the next). Mono: the
// same into both.
// Loading a ring block goes in steps (a read of at most READ_STEP bytes, a
// copy, silence), so it can be spread over a few frames, in the time each has
// left. They are planned when the block starts and run in order.
enum { OP_READ, OP_COPY, OP_ZERO };
typedef struct {
    uint8_t kind;
    Song *s;                // OP_READ: whose file (cur or nxt: neither changes while a block loads)
    long at;                // OP_READ: where in it
    uint8_t *dst;
    const uint8_t *src;     // OP_COPY
    uint32_t bytes, done;
} LoadOp;
#define MAX_OPS 24
static LoadOp ops[MAX_OPS];
static int op_n, op_i;              // planned, the next to run
static bool op_busy;                // ring block `loaded` is being loaded
static bool op_mono;                // it is mono (or silence)
static uint32_t op_ticks;           // time it took so far
static uint32_t step_ticks;         // a read step's time, smoothed: what the next will take
static int step_limit;              // tests: optional steps per call (0: as time allows)

static void op_add(int kind, Song *s, long at, void *dst, const void *src, uint32_t bytes)
{
    if (op_n < MAX_OPS)
        ops[op_n++] = (LoadOp){ (uint8_t)kind, s, at, dst, src, bytes, 0 };
}

static void song_frames(Song *s, int64_t f, int n, int16_t *l, int16_t *r)
{
    bool stereo = s->hdr.channels == 2;
    while (n > 0)
    {
        uint32_t b = (uint32_t)(f / BLOCK_FRAMES), off = (uint32_t)(f % BLOCK_FRAMES);
        int k = BLOCK_FRAMES - (int)off < n ? BLOCK_FRAMES - (int)off : n;
        long at = (long)s->hdr.audio_offset + (long)b * BLOCK_BYTES * s->hdr.channels;
        if (k == BLOCK_FRAMES)
        {
            // a whole block: straight into the rings
            op_add(OP_READ, s, at, l, NULL, BLOCK_BYTES);
            if (stereo)
                op_add(OP_READ, s, at + BLOCK_BYTES, r, NULL, BLOCK_BYTES);
            else
                op_add(OP_COPY, NULL, 0, r, l, BLOCK_BYTES);
        }
        else
        {
            // a part: the block once into the stage, the part from there
            if (s->stage_block != (int32_t)b)
            {
                op_add(OP_READ, s, at, s->stage, NULL, BLOCK_BYTES);
                if (stereo)
                    op_add(OP_READ, s, at + BLOCK_BYTES, s->stage + BLOCK_FRAMES, NULL, BLOCK_BYTES);
                s->stage_block = (int32_t)b;
            }
            op_add(OP_COPY, NULL, 0, l, s->stage + off, (uint32_t)k * 2);
            op_add(OP_COPY, NULL, 0, r, s->stage + (stereo ? BLOCK_FRAMES : 0) + off, (uint32_t)k * 2);
        }
        f += k;
        n -= k;
        l += k;
        r += k;
    }
}

// How many frames of a song there are from frame f within n.
static int frames_left(const Song *s, int64_t f, int n)
{
    int64_t left = (int64_t)s->hdr.frame_count - f;
    return left <= 0 ? 0 : (left < n ? (int)left : n);
}

// Plans ring block `loaded`: the song playing, then (where it has ended) the
// next one, then silence.
static void plan_block(void)
{
    uint32_t rel = loaded;
    op_n = op_i = 0;
    op_ticks = 0;
    int slot = rel % RING_BLOCKS;
    int16_t *l = ring_l + slot * BLOCK_FRAMES;
    int16_t *r = ring_r + slot * BLOCK_FRAMES;
    int64_t s0 = (int64_t)rel * BLOCK_FRAMES;

    int pos = 0;
    bool mono = true;
    int64_t f = s0 - song0;
    if (f >= 0)
    {
        pos = frames_left(&cur, f, BLOCK_FRAMES);
        song_frames(&cur, f, pos, l, r);
        mono = pos == 0 || cur.hdr.channels != 2;
    }
    if (pos < BLOCK_FRAMES && nxt.f)
    {
        if (!nxt_in)
        {
            // the next one starts right where this one ends (or here, if it came late)
            nxt_in = true;
            nxt0 = s0 + pos;
        }
        int64_t g = s0 + pos - nxt0;
        int n = frames_left(&nxt, g, BLOCK_FRAMES - pos);
        song_frames(&nxt, g, n, l + pos, r + pos);
        mono = mono && (n == 0 || nxt.hdr.channels != 2);
        pos += n;
    }
    if (pos < BLOCK_FRAMES)
    {
        op_add(OP_ZERO, NULL, 0, l + pos, NULL, (uint32_t)(BLOCK_FRAMES - pos) * 2);
        op_add(OP_ZERO, NULL, 0, r + pos, NULL, (uint32_t)(BLOCK_FRAMES - pos) * 2);
    }
    op_mono = mono;
    op_busy = true;
}

// The next step of the block being loaded. True when that finished it.
static bool op_step(void)
{
    uint32_t t0 = perf_ticks();
    LoadOp *o = &ops[op_i];
    if (o->kind == OP_READ)
    {
        uint32_t n = o->bytes - o->done < READ_STEP ? o->bytes - o->done : READ_STEP;
        size_t got = song_read(o->s, o->at + (long)o->done, o->dst + o->done, n);
        if (got < n)
        {
            // what can't be read is silence
            memset(o->dst + o->done + got, 0, o->bytes - o->done - got);
            o->done = o->bytes;
        }
        else
            o->done += n;
        if (o->done >= o->bytes)
            op_i++;
        // Mostly like the last ones. A slow one (the card still busy
        // writing, a seek) counts as twice the usual at most: alone, it
        // would keep reading ahead from fitting into any frame until the
        // ring ran low (half a second) and had to be read all at once.
        uint32_t t = perf_ticks() - t0;
        if (step_ticks == 0)
            step_ticks = t;
        else
        {
            if (t > 2 * step_ticks)
                t = 2 * step_ticks;
            step_ticks = (3 * step_ticks + t) / 4;
        }
    }
    else
    {
        if (o->kind == OP_COPY)
            memcpy(o->dst, o->src, o->bytes);
        else
            memset(o->dst, 0, o->bytes);
        op_i++;
    }
    op_ticks += perf_ticks() - t0;
    if (op_i < op_n)
        return false;
    int slot = loaded % RING_BLOCKS;
    ring_mono[slot] = op_mono;
    // The sound hardware reads main RAM, not the ARM9 cache.
    DC_FlushRange(ring_l + slot * BLOCK_FRAMES, BLOCK_BYTES);
    DC_FlushRange(ring_r + slot * BLOCK_FRAMES, BLOCK_BYTES);
    perf_block(op_ticks);
    op_busy = false;
    loaded++;
    return true;
}

// Ring block `loaded`, all of it now (or the rest of it).
static void load_block(void)
{
    if (!op_busy)
        plan_block();
    while (!op_step())
        ;
}

// A block half loaded is given up (playback starts over elsewhere). Its
// stages may be half read: read again when needed.
static void op_cancel(void)
{
    op_busy = false;
    op_n = op_i = 0;
    cur.stage_block = -1;
    nxt.stage_block = -1;
}

// Equalize n frames of a loaded block, both channels (mono: the left, copied).
static void eq_part(uint32_t rel, uint32_t off, int n)
{
    uint32_t t0 = perf_ticks();
    int slot = rel % RING_BLOCKS;
    int16_t *l = ring_l + slot * BLOCK_FRAMES + off;
    int16_t *r = ring_r + slot * BLOCK_FRAMES + off;
    eq_run(&eq_st, l, n, 0);
    if (ring_mono[slot])
    {
        memcpy(r, l, (size_t)n * 2);
        // the right's filters as the left's: a stereo song after it goes on from there
        memcpy(eq_st.b[1], eq_st.b[0], sizeof(eq_st.b[0]));
        memcpy(eq_st.hc[1], eq_st.hc[0], sizeof(eq_st.hc[0]));
        memcpy(eq_st.ns[1], eq_st.ns[0], sizeof(eq_st.ns[0]));
    }
    else
        eq_run(&eq_st, r, n, 1);
    DC_FlushRange(l, n * 2);
    DC_FlushRange(r, n * 2);
    uint32_t t = perf_ticks() - t0;
    perf_add(PERF_EQ, t);
    perf_eq_frames(n);
    if (n >= 256)
        eq_cost = t / (uint32_t)n + 1;
}

// Keep the equalizer ahead of playback, over what's loaded. The block playing
// isn't touched: if the equalizer fell behind it, it goes on after it.
static void eq_ahead(void)
{
    uint32_t p = played;
    if (!eq_active())
    {
        eq_was_on = false;
        eq_blk = p + 1;
        eq_off = 0;
        return;
    }
    if (!eq_was_on || eq_blk < p + 1)
    {
        eq_state_reset(&eq_st);
        eq_blk = p + 1;
        eq_off = 0;
        eq_was_on = true;
    }
    // In the time a frame has left; fewer than EQ_OWED_BELOW blocks ahead, at
    // least a little every frame (a whole block at once, 25 ms, would make the
    // frame late).
    uint32_t target = p + 1 + eq_lead < loaded ? p + 1 + eq_lead : loaded;
    while (eq_blk < target)
    {
        int n = BLOCK_FRAMES - eq_off;
        bool urgent = eq_blk < p + 1 + EQ_URGENT;
        if (!urgent)
        {
            int32_t left = time_left();
            int fit = left == INT32_MAX ? n : (left > 0 ? (int)(left / (int32_t)eq_cost) : 0);
            bool owed = eq_blk < p + 1 + EQ_OWED_BELOW;
            int may = owed && (int)eq_credit > fit ? (int)eq_credit : fit;
            if (may < 64)
                break;
            if (n > may)
                n = may;
            eq_credit = eq_credit > (uint32_t)n ? eq_credit - (uint32_t)n : 0;
        }
        eq_part(eq_blk, eq_off, n);
        eq_off += n;
        if (eq_off == BLOCK_FRAMES)
        {
            eq_blk++;
            eq_off = 0;
        }
    }
}

// Silence before sample `from` of the first block, then a fade in, in both
// rings (after the equalizer, which already ran over these blocks).
static void fade_in(uint32_t from)
{
    int16_t *rings[2] = { ring_l, ring_r };
    for (int c = 0; c < 2; c++)
    {
        int16_t *x = rings[c];
        memset(x, 0, from * 2);
        for (uint32_t i = 0; i < FADE_FRAMES; i++)
            x[from + i] = (int16_t)((int32_t)x[from + i] * (int32_t)i / FADE_FRAMES);
        DC_FlushRange(x, (from + FADE_FRAMES) * 2);
    }
}

// Start at `block`; with `fade`, from sample `from` of it with a fade in.
// A next song waiting stays, its start in the ring is made again.
static void hw_start_at(uint32_t block, uint32_t from, bool fade)
{
    hw_stop();

    song0 = -(int64_t)block * BLOCK_FRAMES;
    nxt_in = false;
    generation = (generation + 1) & 0xF; // first, so late events of the old run are ignored
    played = 0;
    tick_played = 0;
    tick_frames = 0;
    op_cancel();
    loaded = 0;
    // the first blocks equalized before the hardware starts on them
    eq_state_reset(&eq_st);
    eq_blk = eq_off = 0;
    eq_was_on = eq_active();
    starting = true;
    start_block = block;
    start_from = fade ? (from < BLOCK_FRAMES ? from : 0) : 0;
    start_fade = fade;
    // ready over the next frames (start_work)
}

// The start ready: the hardware starts (resuming: silence before the sample
// it was paused at, then a fade in).
static void hw_go(void)
{
    if (start_fade)
        fade_in(start_from);
    starting = false;
    StreamCmd c = { 0 };
    c.cmd = STREAM_CMD_START;
    c.left = (uint32_t)ring_l;
    c.right = (uint32_t)ring_r;         // mono songs are in both
    c.ring_bytes = RING_BYTES;
    c.block_frames = BLOCK_FRAMES;
    c.timer_divider = cur.hdr.timer_divider;
    c.volume = sent_volume = out_volume();
    c.generation = generation;
    send_cmd(&c);
    running = true;
}

static int32_t step_cost(void);

// Work on the start: what's left of this frame's START_SLICE, then as long as
// the frame has time (no limit: all of it). Started when it's ready.
static void start_work(void)
{
    while (starting)
    {
        bool owed = start_spent < start_slice;
        if (!owed && start_exact)
            break;
        int32_t left = owed ? (int32_t)(start_slice - start_spent) : time_left();
        uint32_t t0 = perf_ticks();
        if (loaded < START_BLOCKS)
        {
            if (!owed && left < step_cost())
                break;
            if (!op_busy)
                plan_block();
            op_step();
        }
        else if (eq_was_on && eq_blk < START_EQ)
        {
            int n = BLOCK_FRAMES - (int)eq_off;
            if (left != INT32_MAX)
            {
                int fit = left > 0 ? (int)(left / (int32_t)eq_cost) : 0;
                if (fit < 256)
                {
                    if (!owed)
                        break;
                    fit = 256;          // what's owed: at least a piece
                }
                n = fit < n ? fit : n;
            }
            eq_part(eq_blk, eq_off, n);
            eq_off += n;
            if (eq_off == BLOCK_FRAMES)
            {
                eq_blk++;
                eq_off = 0;
            }
        }
        else
            hw_go();
        start_spent += perf_ticks() - t0;
    }
}

static void hw_start(uint32_t block)
{
    hw_start_at(block, 0, false);
}

static void song_close(Song *s)
{
    if (s->f != NULL)
        fclose(s->f);
    s->f = NULL;
    s->file_pos = -1;
    if (s == &nxt)
        nxt_cover_got = 0;
}

static void close_file(void)
{
    hw_stop();
    op_cancel();
    song_close(&cur);
    song_close(&nxt);
    nxt_in = false;
    has_cover = false;
    state = PLAYER_IDLE;
}

// Open a song and check its header; false with a reason in err.
static bool song_open(Song *s, const char *path, char *err, int err_size)
{
    const Song *other = s == &cur ? &nxt : &cur;
    s->stage = other->stage == stages[0] ? stages[1] : stages[0];
    s->stage_block = -1;
    if (s == &nxt)
        nxt_cover_got = 0;
    s->f = fopen(path, "rb");
    s->file_pos = -1;
    if (s->f == NULL)
    {
        snprintf(err, err_size, "%s", txt(S_ERR_OPEN));
        return false;
    }
    if (!dsa_read_header(s->f, &s->hdr, err, err_size))
    {
        song_close(s);
        return false;
    }
    if (s->hdr.block_frames != BLOCK_FRAMES)
    {
        snprintf(err, err_size, txt(S_ERR_BLOCK), (unsigned long)s->hdr.block_frames);
        song_close(s);
        return false;
    }
    snprintf(s->path, sizeof(s->path), "%s", path);
    return true;
}

// The song playing was the next one (cur = nxt): its cover as read ahead,
// if all of it was.
static bool take_next_cover(void)
{
    bool all = dsa_cover_ok(&cur.hdr) && nxt_cover_got == cur.hdr.cover_size;
    nxt_cover_got = 0;
    if (!all)
        return false;
    uint16_t *t = cover;
    cover = nxt_cover;
    nxt_cover = t;
    return true;
}

// The tags and the cover of the song playing (was_next: it was the next one).
static void read_extras(bool was_next)
{
    uint32_t t0 = perf_ticks();
    dsa_read_tags(cur.f, &cur.hdr, &tags);
    has_cover = (was_next && take_next_cover()) || dsa_read_cover(cur.f, &cur.hdr, cover);
    cur.file_pos = -1;
    perf_extras(perf_ticks() - t0);
}

bool player_next_cover_step(uint32_t ticks)
{
    if (nxt.f == NULL || !dsa_cover_ok(&nxt.hdr) || nxt_cover_got >= nxt.hdr.cover_size)
        return false;
    uint32_t sectors = nxt_sector_ticks ? ticks / nxt_sector_ticks : 1;     // (the first: one, to see)
    if (sectors == 0)
        return false;               // not even one this frame
    if (sectors > NXT_COVER_MOST)
        sectors = NXT_COVER_MOST;
    // up to a sector's end in the file: from the second piece on whole sectors
    uint32_t off = nxt.hdr.cover_offset + nxt_cover_got, left = nxt.hdr.cover_size - nxt_cover_got;
    uint32_t n = sectors * 512 - off % 512;
    n = n < left ? n : left;
    uint32_t t0 = perf_ticks();
    if (song_read(&nxt, (long)off, (uint8_t *)nxt_cover + nxt_cover_got, n) != n)
    {
        nxt_cover_got = NXT_COVER_NONE;
        return false;
    }
    // a sector's time: a slower one counts at once, a quicker one a little
    uint32_t per = (perf_ticks() - t0) / ((n + 511) / 512) + 1;
    nxt_sector_ticks = per > nxt_sector_ticks ? per : (nxt_sector_ticks * 7 + per) / 8;
    nxt_cover_got += n;
    if (nxt_cover_got == nxt.hdr.cover_size)
        for (int i = 0; i < DSA_COVER_SIZE * DSA_COVER_SIZE; i++)
            nxt_cover[i] |= 0x8000;     // opaque (as dsa_read_cover)
    return true;
}

static uint32_t ms_to_block(uint32_t ms)
{
    uint64_t frames = (uint64_t)ms * cur.hdr.sound_clock_hz / cur.hdr.timer_divider / 1000;
    uint32_t block = (uint32_t)((frames + BLOCK_FRAMES / 2) / BLOCK_FRAMES);
    if (cur.hdr.block_count && block >= cur.hdr.block_count)
        block = cur.hdr.block_count - 1;
    return block;
}

bool player_open(const char *path, uint32_t start_ms, bool play, char *err, int err_size)
{
    uint32_t t0 = perf_ticks();
    bool was_next = nxt.f != NULL && strcmp(nxt.path, path) == 0;
    if (was_next)
    {
        // the one ready as the next (gapless): taken as it is, not opened
        // again (finding it in its folders took 10 to 40 ms on the DS)
        hw_stop();
        op_cancel();
        int16_t *free_stage = cur.stage;
        song_close(&cur);
        cur = nxt;
        nxt.f = NULL;
        nxt.file_pos = -1;
        nxt.stage = free_stage;
        nxt.stage_block = -1;
        nxt_in = false;
        has_cover = false;
        state = PLAYER_IDLE;
    }
    else
    {
        close_file();
        if (!song_open(&cur, path, err, err_size))
        {
            close_file();
            return false;
        }
    }
    read_extras(was_next);

    underruns = 0;
    uint32_t block = start_ms ? ms_to_block(start_ms) : 0;
    if (play)
    {
        hw_start(block);
        state = PLAYER_PLAYING;
    }
    else
    {
        paused_block = block;
        paused_frame = 0;
        state = PLAYER_PAUSED;
    }
    perf_open(perf_ticks() - t0);
    return true;
}

bool player_play(const char *path, char *err, int err_size)
{
    return player_open(path, 0, true, err, err_size);
}

int player_set_next(const char *path)
{
    if (nxt_in)
        return PLAYER_NEXT_LATE;
    song_close(&nxt);
    if (path == NULL || state == PLAYER_IDLE)
        return PLAYER_NEXT_NONE;
    char err[64];
    uint32_t t0 = perf_ticks();
    bool ok = song_open(&nxt, path, err, sizeof(err));
    perf_open(perf_ticks() - t0);
    if (!ok)
        return PLAYER_NEXT_NONE;
    if (nxt.hdr.sound_clock_hz != cur.hdr.sound_clock_hz || nxt.hdr.timer_divider != cur.hdr.timer_divider)
    {
        song_close(&nxt);       // another rate: it starts on its own, after a stop
        return PLAYER_NEXT_NONE;
    }
    return PLAYER_NEXT_SET;
}

// Playback has reached the next song's first frame.
static bool next_reached(void)
{
    return nxt_in && (int64_t)played * BLOCK_FRAMES >= nxt0;
}

int player_next_thumb(uint16_t *dst)
{
    if (nxt.f == NULL || nxt_in)
        return -1;
    if (!(nxt.hdr.flags & DSA_FLAG_COVER))
        return 0;
    int ok = dsa_read_thumb(nxt.f, &nxt.hdr, dst) ? 1 : -1;
    nxt.file_pos = -1;
    return ok;
}

bool player_next_due(void)
{
    return state == PLAYER_PLAYING && next_reached();
}

void player_take_next(void)
{
    if (!nxt_in)
        return;
    uint32_t t0 = perf_ticks();
    if (op_busy)
        load_block();               // its steps name the songs as they are now
    int16_t *free_stage = cur.stage;
    song_close(&cur);
    cur = nxt;
    nxt.f = NULL;
    nxt.file_pos = -1;
    nxt.stage = free_stage;
    song0 = nxt0;
    nxt_in = false;
    read_extras(true);
    underruns = 0;
    perf_open(perf_ticks() - t0);
}

void player_service_until(uint32_t until)
{
    limited = true;
    deadline = until;
    player_service();
    limited = false;
}

// A read step, as long as they take and a bit (2.5 ms before the first).
static int32_t step_cost(void)
{
    return step_ticks ? (int32_t)(step_ticks + step_ticks / 4) : (int32_t)(PERF_HZ / 400);
}

// The equalizer's share of this frame that it gets whatever the time (its
// credit, as far as there's music to equalize): reading ahead leaves it that.
static int32_t eq_owed(void)
{
    if (!eq_active() || !eq_was_on)
        return 0;
    uint32_t target = played + 1 + EQ_OWED_BELOW < loaded ? played + 1 + EQ_OWED_BELOW : loaded;
    uint32_t left = eq_blk < target ? (target - eq_blk) * BLOCK_FRAMES - eq_off : 0;
    uint32_t n = eq_credit < left ? eq_credit : left;
    return (int32_t)(n * eq_cost);
}

void player_eq_quick(bool on)
{
    eq_lead = on ? EQ_LEAD_QUICK : EQ_LEAD;
}

void player_limit_steps(int n)
{
    step_limit = n;
}

void player_start_slice(uint32_t ticks)
{
    start_slice = ticks ? ticks : START_SLICE;
    start_exact = ticks != 0;
}

bool player_starting(void)
{
    return state == PLAYER_PLAYING && starting;
}

bool player_loading(void)
{
    return op_busy;
}

void player_service(void)
{
    if (state != PLAYER_PLAYING)
        return;
    if (starting)
    {
        start_work();
        if (starting)
            return;                 // not yet: nothing plays
    }

    uint32_t p = played;
    if (next_reached())
        ;   // into the next one: the caller takes it over (player_next_due)
    else if (!nxt_in && (int64_t)p * BLOCK_FRAMES - song0 >= (int64_t)cur.hdr.frame_count)
    {
        hw_stop();
        state = PLAYER_ENDED;
        return;
    }
    if (loaded <= p)
    {
        // The card was too slow and the hardware is already playing a slot
        // that wasn't refilled. Skip ahead to the present, starting with the
        // slot being played, so the rest of it is already right again.
        underruns++;
        perf.dropouts++;
        op_cancel();
        loaded = p;
    }
    // Playback comes first, but the reading is spread out: while at least
    // READ_NEEDED blocks (0.5 s) are ready ahead, a step at a time (a read of
    // 4 KiB, about 2 ms) while the frame has the time (without a limit: one
    // block per call); below that, all that's missing at once, however long
    // drawing has to wait.
    bool loaded_needed = false;
    int optional_blocks = 0, optional_steps = 0;
    while (loaded < p + RING_BLOCKS)
    {
        bool needed = loaded < p + READ_NEEDED;
        if (!needed)
        {
            if (loaded_needed)
                break;
            if (limited ? time_left() - eq_owed() < step_cost() || (step_limit && optional_steps >= step_limit)
                        : optional_blocks > 0)
                break;
            optional_steps++;
        }
        if (!op_busy)
            plan_block();
        if (op_step())
        {
            p = played;
            if (needed)
                loaded_needed = true;
            else
                optional_blocks++;
        }
    }
    eq_ahead();
}

// Where in the song (frames), from the hardware's run: 0 .. its length.
static int64_t song_frame_at(int64_t stream)
{
    int64_t f = stream - song0;
    return f < 0 ? 0 : (f > (int64_t)cur.hdr.frame_count ? (int64_t)cur.hdr.frame_count : f);
}

static uint32_t current_block(void)
{
    if (state == PLAYER_PAUSED)
        return paused_block;
    return (uint32_t)(song_frame_at((int64_t)played * BLOCK_FRAMES) / BLOCK_FRAMES);
}

void player_toggle_pause(void)
{
    if (state == PLAYER_PLAYING && starting)
    {
        // not started yet: paused where it would have
        hw_stop();
        paused_block = start_block;
        paused_frame = start_from;
        nxt_in = false;
        state = PLAYER_PAUSED;
    }
    else if (state == PLAYER_PLAYING)
    {
        hw_stop_fade(FADE_FRAMES);
        int64_t f = song_frame_at((int64_t)played * BLOCK_FRAMES + (stop_frame < BLOCK_FRAMES ? stop_frame : 0));
        if (f >= (int64_t)cur.hdr.frame_count)
            f = cur.hdr.frame_count ? cur.hdr.frame_count - 1 : 0;   // the next had begun: this one's end again
        paused_block = (uint32_t)(f / BLOCK_FRAMES);
        paused_frame = (uint32_t)(f % BLOCK_FRAMES);
        nxt_in = false;         // the ring is made again from here on
        state = PLAYER_PAUSED;
    }
    else if (state == PLAYER_PAUSED)
    {
        hw_start_at(paused_block, paused_frame, true);
        state = PLAYER_PLAYING;
    }
}

static void jump_to_block(int64_t block)
{
    if (block < 0)
        block = 0;
    if (block >= cur.hdr.block_count)
        block = cur.hdr.block_count ? cur.hdr.block_count - 1 : 0;
    if (state == PLAYER_PAUSED)
    {
        paused_block = block;
        paused_frame = 0;
    }
    else if (state == PLAYER_PLAYING || state == PLAYER_ENDED)
    {
        hw_start(block);
        state = PLAYER_PLAYING;
    }
}

void player_seek_seconds(int seconds)
{
    if (state == PLAYER_IDLE)
        return;
    // frames per second = clock / divider; round to the nearest block
    int64_t frames = (int64_t)seconds * cur.hdr.sound_clock_hz / cur.hdr.timer_divider;
    int64_t delta = (frames + (frames >= 0 ? BLOCK_FRAMES / 2 : -BLOCK_FRAMES / 2)) / BLOCK_FRAMES;
    jump_to_block((int64_t)current_block() + delta);
}

void player_seek_ms(uint32_t ms)
{
    if (state != PLAYER_IDLE)
        jump_to_block(ms_to_block(ms));
}

void player_fade_in(uint32_t vblanks)
{
    fade_in_len = vblanks;
    fade_in_t = 0;
}

void player_fade_out(uint32_t vblanks)
{
    fade_out_len = vblanks;
    fade_out_t = 0;
    if (!vblanks && state == PLAYER_PLAYING && sent_volume != out_volume())
        send_volume();          // called off: the song's volume again
}

void player_set_volume(uint8_t v)
{
    if (v > 127)
        v = 127;
    if (v == volume)
        return;
    volume = v;
    if (state == PLAYER_PLAYING)
        send_volume();          // right away, without a stop (gapless: the next song's)
}

void player_mute(bool on)
{
    muted = on;
    if (state == PLAYER_PLAYING && sent_volume != out_volume())
        send_volume();
}

bool player_muted(void)
{
    return muted;
}

void player_tick(uint32_t elapsed)
{
    start_spent = 0;                // a new frame: its share of a start
    eq_credit += elapsed * EQ_PER_VBLANK;
    if (eq_credit > 2 * EQ_PER_VBLANK)
        eq_credit = 2 * EQ_PER_VBLANK;      // after a long frame: not all of it at once
    if ((fade_in_len || fade_out_len) && state == PLAYER_PLAYING && !starting)
    {
        // the fade: a step every frame (the ARM7 sets it right away)
        fade_in_t += elapsed;
        if (fade_in_t >= fade_in_len)
            fade_in_len = fade_in_t = 0;
        if (fade_out_len && fade_out_t < fade_out_len)
            fade_out_t += elapsed;
        if (out_volume() != sent_volume)
            send_volume();
    }
    uint32_t p = played;
    if (p != tick_played)
    {
        tick_played = p;
        tick_frames = 0;
    }
    else if (tick_frames < 1000 && !starting)
        tick_frames += elapsed;     // (not started yet: it stays where it starts)
}

bool player_peek(int16_t *out, int n)
{
    if (state != PLAYER_PLAYING || starting || n > BLOCK_FRAMES)
        return false;
    // The ARM7 reports whole blocks; within one, estimate from the frames
    // since the last report (60 frames per second).
    uint32_t rate = cur.hdr.sound_clock_hz / cur.hdr.timer_divider;
    uint32_t off = tick_frames * rate / 60;
    if (off > BLOCK_FRAMES - (uint32_t)n)
        off = BLOCK_FRAMES - n;
    uint32_t start = (tick_played % RING_BLOCKS) * BLOCK_FRAMES + off;
    for (int i = 0; i < n; i++)
    {
        uint32_t k = (start + i) % (RING_BLOCKS * BLOCK_FRAMES);
        out[i] = (int16_t)(((int32_t)ring_l[k] + ring_r[k]) >> 1);
    }
    return true;
}

uint32_t player_position_smooth_ms(void)
{
    if (state != PLAYER_PLAYING)
        return player_position_ms();
    // the ARM7 reports whole 125 ms blocks; in between, count the frames. Both
    // from player_tick's snapshot: a report arriving in the middle of a frame
    // would otherwise move the bar a block ahead and then back again.
    uint64_t frames = (uint64_t)song_frame_at((int64_t)tick_played * BLOCK_FRAMES);
    uint32_t ms = (uint32_t)(frames * 1000 * cur.hdr.timer_divider / cur.hdr.sound_clock_hz);
    uint32_t in_block = tick_frames * 1000 / 60;
    uint32_t block_ms = (uint32_t)((uint64_t)BLOCK_FRAMES * 1000 * cur.hdr.timer_divider / cur.hdr.sound_clock_hz);
    if (in_block > block_ms)
        in_block = block_ms;
    uint32_t dur = player_duration_ms();
    return ms + in_block > dur ? dur : ms + in_block;
}

const DsaHeader *player_header(void)
{
    return state == PLAYER_IDLE ? NULL : &cur.hdr;
}

void player_restart(void)
{
    if (state != PLAYER_IDLE)
        jump_to_block(0);
}

void player_stop(void)
{
    close_file();
}

PlayerState player_state(void)
{
    return state;
}

uint32_t player_position_ms(void)
{
    if (state == PLAYER_IDLE)
        return 0;
    uint64_t frames = state == PLAYER_PAUSED ? (uint64_t)paused_block * BLOCK_FRAMES + paused_frame
                                             : (uint64_t)song_frame_at((int64_t)played * BLOCK_FRAMES);
    if (frames > cur.hdr.frame_count)
        frames = cur.hdr.frame_count;
    return (uint32_t)(frames * 1000 * cur.hdr.timer_divider / cur.hdr.sound_clock_hz);
}

uint32_t player_duration_ms(void)
{
    return state == PLAYER_IDLE ? 0 : cur.hdr.duration_ms;
}

const char *player_path(void)
{
    return state == PLAYER_IDLE ? NULL : cur.path;
}

const DsaTags *player_tags(void)
{
    return state == PLAYER_IDLE ? NULL : &tags;
}

const uint16_t *player_cover(void)
{
    return (state != PLAYER_IDLE && has_cover) ? cover : NULL;
}

// ---- the chime: two bell-like notes, A5 then F5, as 16-bit samples at the
// mixer's rate. Made once, without floating point: each partial a resonator
// (y[n] = 2 cos(w) y[n-1] - y[n-2]), times a fast rise and an exponential decay.

#define CHIME_FRAMES    22912               // 0.7 s (a multiple of 2: whole words)
#define CHIME_SECOND    9819                // where the second note starts (0.3 s)
#define CHIME_RISE      164                 // 5 ms
#define CHIME_DECAY     1073523129          // per sample, Q30: a time constant of 0.15 s
#define CHIME_PEAK      14000

static int16_t chime[CHIME_FRAMES] __attribute__((aligned(32)));
static bool chime_made;

typedef struct { int64_t c; int64_t y1, y2; } Osc;     // Q30 coefficient, Q24 samples

static Osc osc(int64_t c, int64_t sin_w)
{
    return (Osc){ c, sin_w, 0 };      // y[0] = 0, y[1] = sin(w): a sine from the start
}

static int64_t osc_next(Osc *o)
{
    int64_t y = ((o->c * o->y1) >> 30) - o->y2;
    o->y2 = o->y1;
    o->y1 = y;
    return o->y2;
}

static void chime_make(void)
{
    // 2 cos(w) in Q30 and sin(w) in Q24 for 880, 1760, 698.46 and 1396.91 Hz at 32728.5 Hz
    Osc notes[2][2] = {
        { osc(2116910538, 2820905), osc(2026061731, 5561490) },
        { osc(2128206636, 2242916), osc(2070722775, 4445534) },
    };
    for (int n = 0; n < 2; n++)
    {
        int start = n ? CHIME_SECOND : 0;
        int64_t env = 0;
        for (int i = start; i < CHIME_FRAMES; i++)
        {
            int k = i - start;
            env = k < CHIME_RISE ? ((int64_t)k << 30) / CHIME_RISE
                                 : (k == CHIME_RISE ? (1 << 30) : (env * CHIME_DECAY) >> 30);
            int64_t tone = (osc_next(&notes[n][0]) * 4 + osc_next(&notes[n][1])) / 5;    // Q24
            int64_t e = env;
            if (CHIME_FRAMES - i < 656)
                e = e * (CHIME_FRAMES - i) / 656;           // the last 20 ms: down to silence
            int32_t v = (int32_t)(((tone * e) >> 30) * CHIME_PEAK >> 24);
            int32_t sum = chime[i] + v;
            chime[i] = (int16_t)(sum > 32767 ? 32767 : (sum < -32768 ? -32768 : sum));
        }
    }
    DC_FlushRange(chime, sizeof(chime));
    chime_made = true;
}

void player_chime(void)
{
    if (!chime_made)
        chime_make();
    StreamCmd c = { 0 };
    c.cmd = STREAM_CMD_CHIME;
    c.left = c.right = (uint32_t)(uintptr_t)chime;
    c.ring_bytes = sizeof(chime);
    c.timer_divider = 512;
    c.volume = 127;
    send_cmd(&c);
}

int player_ring_ready(void)
{
    if (state != PLAYER_PLAYING || starting)
        return -1;
    int n = (int)(loaded - played);
    return n < 0 ? 0 : n;
}

int player_ring_blocks(void)
{
    return RING_BLOCKS;
}

int player_next_state(void)
{
    return nxt_in ? 2 : (nxt.f ? 1 : 0);
}

uint32_t player_underruns(void)
{
    return underruns;
}
