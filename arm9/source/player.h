// SPDX-License-Identifier: GPL-3.0-or-later
//
// Streams one .dsa file from the card into the sound hardware.

#ifndef DSPLAYER_PLAYER_H__
#define DSPLAYER_PLAYER_H__

#include <stdbool.h>
#include <stdint.h>

#include "dsa.h"

typedef enum {
    PLAYER_IDLE,     // nothing loaded
    PLAYER_PLAYING,
    PLAYER_PAUSED,
    PLAYER_ENDED,    // reached the end of the song (the caller picks the next one)
} PlayerState;

void player_init(void);

// Open a song and start playing it. On failure returns false and fills err.
bool player_play(const char *path, char *err, int err_size);

// Open a song at a position, playing or paused.
bool player_open(const char *path, uint32_t start_ms, bool play, char *err, int err_size);

// Gapless: the song after this one (NULL: none). Where this one ends playback
// goes on into it without a stop (same rate only; mono and stereo mix).
// LATE: its start is already in the buffer, it stays the one it was.
enum { PLAYER_NEXT_LATE = -1, PLAYER_NEXT_NONE = 0, PLAYER_NEXT_SET = 1 };
int player_set_next(const char *path);
// The next song's small picture (DSA_THUMB_SIZE square) from its file, as
// it's open: 1 read, 0 it has none, -1 not open (or unreadable).
int player_next_thumb(uint16_t *dst);
// A piece of the next one's cover read ahead (in the frames' spare time), as
// much as this card reads in about ticks; false: nothing read (none to read,
// all of it read, or not even a sector fits).
bool player_next_cover_step(uint32_t ticks);
// Playback has gone on into the next song: take it over (it is then the
// song playing: its path, tags, cover, position).
bool player_next_due(void);
void player_take_next(void);

// Jump to a position (rounded to the nearest 125 ms block).
void player_seek_ms(uint32_t ms);

// Hardware volume 0..127 (ReplayGain is applied this way).
void player_set_volume(uint8_t v);

// Call every loop with the vblanks since the last call: tracks where inside
// a block playback is.
void player_tick(uint32_t elapsed);

// The n (<= 4096) mono samples playing right now, for the visualizer.
bool player_peek(int16_t *out, int n);

// Like player_position_ms(), but moving smoothly between block reports.
uint32_t player_position_smooth_ms(void);

const DsaHeader *player_header(void);

// Keep the ring buffers full. Call often: every frame, and inside long loops.
void player_service(void);
// The same, but reading ahead and equalizing beyond what's needed only while
// time is left before `deadline` (perf_ticks()): what a frame has to spare.
void player_service_until(uint32_t deadline);
// The equalizer's menu open: it goes ahead only half a second, so a change
// is heard that soon (otherwise as far as the music is read, about a second).
void player_eq_quick(bool on);
// Tests: at most n optional loading steps per call of player_service_until (0: as time allows).
void player_limit_steps(int n);
// Tests: a start's work each frame, in ticks, and no more (0: as in the app).
void player_start_slice(uint32_t ticks);
// Playing, but the start isn't ready yet (nothing heard so far).
bool player_starting(void);
// A ring block is half loaded (its steps go on in the next calls).
bool player_loading(void);

void player_toggle_pause(void);
void player_stop(void);

// Jump by a number of seconds (negative = back), clamped to the song.
void player_seek_seconds(int seconds);

// Restart the current song from the beginning.
void player_restart(void);

PlayerState player_state(void);
uint32_t player_position_ms(void);
uint32_t player_duration_ms(void);
const char *player_path(void);
const DsaTags *player_tags(void);
// 128x128 BGR555 cover, or NULL.
const uint16_t *player_cover(void);
uint32_t player_underruns(void);
// For the debug screen: blocks read ahead of the hardware (-1: not playing), of
// how many; the next song: 0 none, 1 opened, 2 its start is in the ring.
int player_ring_ready(void);
int player_ring_blocks(void);
int player_next_state(void);

// The music fades in over this many vblanks (60 per second) from the next
// start on: the volume rises from 0, slowly at first.
void player_fade_in(uint32_t vblanks);
// The music fades out over this many vblanks and stays silent (0: back to
// the song's volume).
void player_fade_out(uint32_t vblanks);

// Silent while on (the benchmark), whatever the volume and the fades; it
// plays on as it would.
void player_mute(bool on);
bool player_muted(void);

// A short two-note sound over the music (the low battery warning), on a
// sound channel of its own: heard whether a song plays or not.
void player_chime(void);

#endif
