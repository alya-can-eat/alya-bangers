// SPDX-License-Identifier: GPL-3.0-or-later
//
// Both screens as 256x192 16-bit bitmaps. Drawing goes to a back buffer in
// RAM; gfx_present() copies changed screens to VRAM during vblank. Every
// primitive is clipped to the canvas' clip rectangle. The bottom screen has
// a second layer over it, for slides (gfx_over_...).

#ifndef DSPLAYER_GFX_H__
#define DSPLAYER_GFX_H__

#include <stdbool.h>
#include <stdint.h>

// Hot loops: ARM code in ITCM (fast memory) on the DS.
#ifdef __NDS__
#include <nds/ndstypes.h>
#define HOT ARM_CODE ITCM_CODE __attribute__((noinline))
#else
#define HOT
#endif

#define SCREEN_W 256
#define SCREEN_H 192

// Opaque BGR555 color (bit 15 must be set or the pixel is transparent).
#define COLOR(r, g, b) ((uint16_t)((r) | ((g) << 5) | ((b) << 10) | 0x8000))

typedef enum { SCREEN_TOP = 0, SCREEN_BOTTOM = 1 } Screen;

#define GFX_AREAS 8

typedef struct {
    uint16_t *px;   // SCREEN_W * SCREEN_H pixels
    bool dirty;
    int cx0, cy0, cx1, cy1;     // clip rectangle, x1/y1 exclusive
    // Drawing only inside lx0..lx1 - 1, ly0..ly1 - 1 (gfx_limit): every clip stays in it.
    bool limited;
    int lx0, ly0, lx1, ly1;
    // Only some areas changed (gfx_area, gfx_rows): gfx_present copies just
    // these; ry0..ry1 - 1 are the rows they're in.
    bool rows_only;
    int ry0, ry1;
    int n_areas;
    struct { int16_t x0, y0, x1, y1; } areas[GFX_AREAS];
} Canvas;

void gfx_init(void);
Canvas *gfx_canvas(Screen s);
// Copies what changed to the screens (all of a canvas, or its rows from gfx_rows).
// Returns the pixels copied (both screens).
uint32_t gfx_present(void);
// Only x0..x1 - 1, y0..y1 - 1 changed since the last gfx_present (more
// calls: all of them). Call before drawing there: drawing on a canvas that
// isn't marked so is copied whole.
void gfx_area(Canvas *c, int x0, int y0, int x1, int y1);
// Only rows y0..y1 - 1 changed (all of their width).
void gfx_rows(Canvas *c, int y0, int y1);

// Moves the pixels in x0..x1 - 1, y0..y1 - 1 dy rows down (up if negative):
// what leaves the box is gone, the rows it leaves keep what they had. Not
// copied to the screen until drawing there (gfx_rows) says so.
void gfx_shift(Canvas *c, int x0, int y0, int x1, int y1, int dy);
void gfx_clip(Canvas *c, int x0, int y0, int x1, int y1);
void gfx_unclip(Canvas *c);
// A redraw of only a part: the whole screen's drawing, cut to x0..x1 - 1,
// y0..y1 - 1. Whatever writes pixels itself keeps to the clip (cx0..cx1, cy0..cy1).
void gfx_limit(Canvas *c, int x0, int y0, int x1, int y1);
void gfx_unlimit(Canvas *c);
// Would something there show (it meets the clip)? Drawing that is cut away
// anyway can be skipped, with what it takes to work it out.
static inline bool gfx_seen(const Canvas *c, int x0, int y0, int x1, int y1)
{
    return x1 > c->cx0 && x0 < c->cx1 && y1 > c->cy0 && y0 < c->cy1;
}
static inline bool gfx_rows_seen(const Canvas *c, int y0, int y1)
{
    return y1 > c->cy0 && y0 < c->cy1;
}

void gfx_fill(Canvas *c, int x, int y, int w, int h, uint16_t color);
void gfx_rect(Canvas *c, int x, int y, int w, int h, uint16_t color);   // 1 px outline
void gfx_round_fill(Canvas *c, int x, int y, int w, int h, int r, uint16_t color);
void gfx_disc(Canvas *c, int cx, int cy, int r, uint16_t color);
void gfx_triangle(Canvas *c, int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color);
// A triangle pointing right (dir 1) or left (dir -1): flat side at x0 from
// cy - h to cy + h, tip len pixels away at cy. Exactly symmetric.
void gfx_arrow(Canvas *c, int x0, int cy, int h, int len, int dir, uint16_t color);
void gfx_blit(Canvas *c, int x, int y, int w, int h, const uint16_t *src);
// A 128x128 picture drawn size x size (nearest pixel).
void gfx_blit_scaled(Canvas *c, int x, int y, int size, const uint16_t *src128);

// Mix two colors: t = 0..256 parts of a.
uint16_t gfx_mix(uint16_t a, uint16_t b, int t);

// ---- the bottom screen's second layer
// A picture over the bottom canvas that the hardware moves: something sliding
// is drawn into it once, then only where it is changes (no drawing, nothing
// copied). Two screens wide (OVER_W): a page pushing another one out is both.
// Its pixels with bit 15 clear are see-through; only its rows inside the
// window (all the screen's width) show. All of it shows from the next
// gfx_present on, with what the canvas has then.
#define OVER_W      512
#define OVER_PATH   48          // where it is, vblank by vblank
#define OVER_STRIP  24          // rows of it drawn anew while it shows (gfx_over_strip)

// Rows y0..y1 - 1 of a picture (256 wide, src: its row y0) into the layer at
// x = half * 256, now (it must not be showing).
void gfx_over_load(const uint16_t *src, int half, int y0, int y1);
// The screen's rows y0..y1 - 1 as it shows them now into the layer (at x = half * 256).
void gfx_over_take(int half, int y0, int y1);
// Rows y0..y1 - 1 (at most OVER_STRIP) drawn anew while it shows: copied at the next gfx_present.
void gfx_over_strip(const uint16_t *src, int half, int y0, int y1);
// Shown from the next gfx_present (or still shown), seen in rows wy0..wy1 - 1.
void gfx_over_show(int wy0, int wy1);
void gfx_over_hide(void);
bool gfx_over_shown(void);      // (from the next gfx_present)
// Where its (0, 0) is on the screen: (xs[k], ys[k]) at vblank vbl + k, the
// last one after that; from the next gfx_present on.
void gfx_over_track(uint32_t vbl, const int16_t *xs, const int16_t *ys, int n);
// The vblank interrupt: it moves the layer.
void gfx_vblank(uint32_t vbl);

#ifndef __NDS__
// (tests) The bottom screen as it shows after the next gfx_present, at vblank
// vbl: the canvas with the layer over it.
void gfx_bottom_seen(uint16_t *out, uint32_t vbl);
// (tests) Where the layer is at vblank vbl, after the next gfx_present.
void gfx_over_where(uint32_t vbl, int *x, int *y);
#endif

#endif
