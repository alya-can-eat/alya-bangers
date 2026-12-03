// SPDX-License-Identifier: GPL-3.0-or-later

#include <string.h>

#include <nds.h>

#include "gfx.h"

static uint16_t back_top[SCREEN_W * SCREEN_H] __attribute__((aligned(32)));
static uint16_t back_bottom[SCREEN_W * SCREEN_H] __attribute__((aligned(32)));
static Canvas canvases[2] = {
    { .px = back_top, .dirty = true, .cx1 = SCREEN_W, .cy1 = SCREEN_H },
    { .px = back_bottom, .dirty = true, .cx1 = SCREEN_W, .cy1 = SCREEN_H },
};
static uint16_t *vram[2];

void gfx_init(void)
{
    videoSetMode(MODE_5_2D);
    videoSetModeSub(MODE_5_2D);
    vramSetBankA(VRAM_A_MAIN_BG);
    vramSetBankC(VRAM_C_SUB_BG);
    lcdMainOnTop();

    int top = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    int bottom = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    vram[SCREEN_TOP] = bgGetGfxPtr(top);
    vram[SCREEN_BOTTOM] = bgGetGfxPtr(bottom);
}

Canvas *gfx_canvas(Screen s)
{
    return &canvases[s];
}

// Rows y0..y1 - 1, x0..x1 - 1 to the screen. A bitmap row is 256 pixels
// both in RAM and in VRAM: whole rows are one contiguous copy; a narrow area
// (the record, the bars: a few dozen pixels wide) a short copy per row, much
// less to move than its whole rows.
static void copy_area(Canvas *c, uint16_t *to, int x0, int y0, int x1, int y1)
{
    if (x1 - x0 >= SCREEN_W * 3 / 4)
    {
        DC_FlushRange(c->px + y0 * SCREEN_W, (y1 - y0) * SCREEN_W * 2);
        dmaCopy(c->px + y0 * SCREEN_W, to + y0 * SCREEN_W, (y1 - y0) * SCREEN_W * 2);
        return;
    }
    for (int y = y0; y < y1; y++)
    {
        const uint16_t *from = c->px + y * SCREEN_W + x0;
        DC_FlushRange(from, (x1 - x0) * 2);
        dmaCopy(from, to + y * SCREEN_W + x0, (x1 - x0) * 2);
    }
}

uint32_t gfx_present(void)
{
    uint32_t pixels = 0;
    for (int i = 0; i < 2; i++)
    {
        Canvas *c = &canvases[i];
        if (!c->dirty)
            continue;
        if (!c->rows_only)
        {
            copy_area(c, vram[i], 0, 0, SCREEN_W, SCREEN_H);
            pixels += SCREEN_W * SCREEN_H;
        }
        else
            for (int k = 0; k < c->n_areas; k++)
            {
                copy_area(c, vram[i], c->areas[k].x0, c->areas[k].y0, c->areas[k].x1, c->areas[k].y1);
                pixels += (uint32_t)((c->areas[k].x1 - c->areas[k].x0) * (c->areas[k].y1 - c->areas[k].y0));
            }
        c->dirty = false;
        c->rows_only = false;
        c->n_areas = 0;
    }
    return pixels;
}

static int area_of(int x0, int y0, int x1, int y1)
{
    return (x1 - x0) * (y1 - y0);
}

void gfx_area(Canvas *c, int x0, int y0, int x1, int y1)
{
    // even x: copied two pixels (a word) at a time
    x0 = x0 < 0 ? 0 : x0 & ~1;
    x1 = x1 > SCREEN_W ? SCREEN_W : (x1 + 1) & ~1;
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > SCREEN_H ? SCREEN_H : y1;
    if (x1 <= x0 || y1 <= y0)
        return;
    if (!c->rows_only)
    {
        if (c->dirty)
            return;             // already all of it
        c->rows_only = true;
        c->n_areas = 0;
        c->ry0 = y0;
        c->ry1 = y1;
    }
    c->ry0 = y0 < c->ry0 ? y0 : c->ry0;
    c->ry1 = y1 > c->ry1 ? y1 : c->ry1;
    c->dirty = true;
    // joined with one where that copies nothing more (in it, or a neighbour
    // as wide or as high); when there's no room left, with the one that adds least
    int best = -1, best_more = 0;
    for (int k = 0; k < c->n_areas; k++)
    {
        int ux0 = x0 < c->areas[k].x0 ? x0 : c->areas[k].x0, uy0 = y0 < c->areas[k].y0 ? y0 : c->areas[k].y0;
        int ux1 = x1 > c->areas[k].x1 ? x1 : c->areas[k].x1, uy1 = y1 > c->areas[k].y1 ? y1 : c->areas[k].y1;
        int more = area_of(ux0, uy0, ux1, uy1) - area_of(c->areas[k].x0, c->areas[k].y0, c->areas[k].x1, c->areas[k].y1)
                   - area_of(x0, y0, x1, y1);
        if (best < 0 || more < best_more)
        {
            best = k;
            best_more = more;
        }
    }
    if (best >= 0 && (best_more <= 0 || c->n_areas == GFX_AREAS))
    {
        if (x0 < c->areas[best].x0) c->areas[best].x0 = (int16_t)x0;
        if (y0 < c->areas[best].y0) c->areas[best].y0 = (int16_t)y0;
        if (x1 > c->areas[best].x1) c->areas[best].x1 = (int16_t)x1;
        if (y1 > c->areas[best].y1) c->areas[best].y1 = (int16_t)y1;
        return;
    }
    c->areas[c->n_areas].x0 = (int16_t)x0;
    c->areas[c->n_areas].y0 = (int16_t)y0;
    c->areas[c->n_areas].x1 = (int16_t)x1;
    c->areas[c->n_areas].y1 = (int16_t)y1;
    c->n_areas++;
}

void gfx_rows(Canvas *c, int y0, int y1)
{
    gfx_area(c, 0, y0, SCREEN_W, y1);
}

void gfx_clip(Canvas *c, int x0, int y0, int x1, int y1)
{
    if (c->limited)
    {
        x0 = x0 < c->lx0 ? c->lx0 : x0;
        x1 = x1 > c->lx1 ? c->lx1 : x1;
        y0 = y0 < c->ly0 ? c->ly0 : y0;
        y1 = y1 > c->ly1 ? c->ly1 : y1;
    }
    c->cx0 = x0 < 0 ? 0 : x0;
    c->cy0 = y0 < 0 ? 0 : y0;
    c->cx1 = x1 > SCREEN_W ? SCREEN_W : x1;
    c->cy1 = y1 > SCREEN_H ? SCREEN_H : y1;
}

void gfx_unclip(Canvas *c)
{
    gfx_clip(c, 0, 0, SCREEN_W, SCREEN_H);
}

void gfx_limit(Canvas *c, int x0, int y0, int x1, int y1)
{
    c->limited = false;
    gfx_unclip(c);
    c->lx0 = x0;
    c->ly0 = y0;
    c->lx1 = x1;
    c->ly1 = y1;
    c->limited = true;
    gfx_unclip(c);
}

void gfx_unlimit(Canvas *c)
{
    c->limited = false;
    gfx_unclip(c);
}

void gfx_shift(Canvas *c, int x0, int y0, int x1, int y1, int dy)
{
    if (x0 < 0) x0 = 0;
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    if (y0 < 0) y0 = 0;
    if (y1 > SCREEN_H) y1 = SCREEN_H;
    if (x1 <= x0 || dy == 0 || dy >= y1 - y0 || -dy >= y1 - y0)
        return;
    size_t n = (size_t)(x1 - x0) * 2;
    if (dy < 0)
        for (int y = y0; y < y1 + dy; y++)
            memcpy(c->px + y * SCREEN_W + x0, c->px + (y - dy) * SCREEN_W + x0, n);
    else
        for (int y = y1 - 1; y >= y0 + dy; y--)
            memcpy(c->px + y * SCREEN_W + x0, c->px + (y - dy) * SCREEN_W + x0, n);
}

// x0..x1 - 1 of a row: words, eight at a time where it can.
static HOT void fill_row(uint16_t *p, uint16_t *end, uint16_t color)
{
    if (((uintptr_t)p & 2) && p < end)
        *p++ = color;
    uint32_t two = color | ((uint32_t)color << 16);
    uint32_t *w = (uint32_t *)(void *)p, *wend = (uint32_t *)(void *)(end - ((end - p) & 1));
    while (w + 8 <= wend)
    {
        w[0] = two;
        w[1] = two;
        w[2] = two;
        w[3] = two;
        w[4] = two;
        w[5] = two;
        w[6] = two;
        w[7] = two;
        w += 8;
    }
    while (w < wend)
        *w++ = two;
    p = (uint16_t *)(void *)w;
    if (p < end)
        *p = color;
}

static inline void span(Canvas *c, int y, int x0, int x1, uint16_t color)
{
    if (y < c->cy0 || y >= c->cy1)
        return;
    if (x0 < c->cx0) x0 = c->cx0;
    if (x1 > c->cx1) x1 = c->cx1;
    if (x0 >= x1)
        return;
    fill_row(c->px + y * SCREEN_W + x0, c->px + y * SCREEN_W + x1, color);
}

void gfx_fill(Canvas *c, int x, int y, int w, int h, uint16_t color)
{
    // cut to the clip once, then row after row
    int x0 = x < c->cx0 ? c->cx0 : x, x1 = x + w > c->cx1 ? c->cx1 : x + w;
    int y0 = y < c->cy0 ? c->cy0 : y, y1 = y + h > c->cy1 ? c->cy1 : y + h;
    for (int j = y0; j < y1 && x0 < x1; j++)
        fill_row(c->px + j * SCREEN_W + x0, c->px + j * SCREEN_W + x1, color);
    c->dirty = true;
}

void gfx_rect(Canvas *c, int x, int y, int w, int h, uint16_t color)
{
    span(c, y, x, x + w, color);
    span(c, y + h - 1, x, x + w, color);
    for (int j = 1; j < h - 1; j++)
    {
        span(c, y + j, x, x + 1, color);
        span(c, y + j, x + w - 1, x + w, color);
    }
    c->dirty = true;
}

// Inset of a rounded corner on row j (0 = top edge) for radius r.
static int corner_inset(int j, int r)
{
    int d = r - j;  // distance from the corner circle's centre row
    if (d <= 0)
        return 0;
    int k = 0;
    while (k < r && (r - k) * (r - k) + d * d > r * r + r)
        k++;
    return k;
}

void gfx_round_fill(Canvas *c, int x, int y, int w, int h, int r, uint16_t color)
{
    if (r * 2 > h) r = h / 2;
    if (r * 2 > w) r = w / 2;
    for (int j = 0; j < h; j++)
    {
        int k = 0;
        if (j < r)
            k = corner_inset(j, r);
        else if (j >= h - r)
            k = corner_inset(h - 1 - j, r);
        span(c, y + j, x + k, x + w - k, color);
    }
    c->dirty = true;
}

void gfx_disc(Canvas *c, int cx, int cy, int r, uint16_t color)
{
    for (int dy = -r; dy <= r; dy++)
    {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r + r)
            dx++;
        span(c, cy + dy, cx - dx, cx + dx + 1, color);
    }
    c->dirty = true;
}

void gfx_triangle(Canvas *c, int x0, int y0, int x1, int y1, int x2, int y2, uint16_t color)
{
    int ymin = y0 < y1 ? (y0 < y2 ? y0 : y2) : (y1 < y2 ? y1 : y2);
    int ymax = y0 > y1 ? (y0 > y2 ? y0 : y2) : (y1 > y2 ? y1 : y2);
    const int xs[3] = { x0, x1, x2 }, ys[3] = { y0, y1, y2 };
    for (int y = ymin; y <= ymax; y++)
    {
        // intersections of the scanline (at the pixel centre) with the edges
        int lo = 1 << 30, hi = -(1 << 30);
        for (int e = 0; e < 3; e++)
        {
            int ax = xs[e], ay = ys[e], bx = xs[(e + 1) % 3], by = ys[(e + 1) % 3];
            if (ay == by)
            {
                if (y == ay)
                {
                    if (ax < lo) lo = ax;
                    if (bx < lo) lo = bx;
                    if (ax > hi) hi = ax;
                    if (bx > hi) hi = bx;
                }
                continue;
            }
            if ((y < ay && y < by) || (y > ay && y > by))
                continue;
            // x = ax + (y - ay) * (bx - ax) / (by - ay), rounded
            int num = (y - ay) * (bx - ax) * 2 + (by - ay);
            int den = (by - ay) * 2;
            int x = ax + (num >= 0 ? num / den : -((-num + den - 1) / den));
            if (x < lo) lo = x;
            if (x > hi) hi = x;
        }
        if (lo <= hi)
            span(c, y, lo, hi + 1, color);
    }
    c->dirty = true;
}

void gfx_arrow(Canvas *c, int x0, int cy, int h, int len, int dir, uint16_t color)
{
    for (int dy = -h; dy <= h; dy++)
    {
        int w = len * (h - (dy < 0 ? -dy : dy)) / h;    // the same for dy and -dy
        if (dir > 0)
            span(c, cy + dy, x0, x0 + w + 1, color);
        else
            span(c, cy + dy, x0 - w, x0 + 1, color);
    }
    c->dirty = true;
}

void gfx_blit(Canvas *c, int x, int y, int w, int h, const uint16_t *src)
{
    int x0 = x < c->cx0 ? c->cx0 : x;
    int x1 = x + w > c->cx1 ? c->cx1 : x + w;
    if (x0 >= x1)
        return;
    for (int j = 0; j < h; j++)
    {
        int yy = y + j;
        if (yy < c->cy0 || yy >= c->cy1)
            continue;
        // pixels must already be opaque (bit 15 set), as alya-bangers-dsconv writes them
        memcpy(c->px + yy * SCREEN_W + x0, src + j * w + (x0 - x), (x1 - x0) * 2);
    }
    c->dirty = true;
}

static HOT void scaled_rows(uint16_t *px, int x, int y, int size, const uint16_t *src,
                            int cx0, int cy0, int cx1, int cy1)
{
    int step = (128 << 16) / size;
    int x0 = x < cx0 ? cx0 : x, x1 = x + size > cx1 ? cx1 : x + size;
    for (int j = 0; j < size; j++)
    {
        int yy = y + j;
        if (yy < cy0 || yy >= cy1)
            continue;
        const uint16_t *s = src + ((j * step) >> 16) * 128;
        uint16_t *d = px + yy * SCREEN_W;
        int sx = (x0 - x) * step;
        for (int xx = x0; xx < x1; xx++, sx += step)
            d[xx] = s[sx >> 16];
    }
}

void gfx_blit_scaled(Canvas *c, int x, int y, int size, const uint16_t *src128)
{
    if (size <= 0)
        return;
    if (size == 128)
    {
        gfx_blit(c, x, y, 128, 128, src128);
        return;
    }
    scaled_rows(c->px, x, y, size, src128, c->cx0, c->cy0, c->cx1, c->cy1);
    c->dirty = true;
}

uint16_t gfx_mix(uint16_t a, uint16_t b, int t)
{
    int r = ((a & 31) * t + (b & 31) * (256 - t) + 128) >> 8;
    int g = (((a >> 5) & 31) * t + ((b >> 5) & 31) * (256 - t) + 128) >> 8;
    int bl = (((a >> 10) & 31) * t + ((b >> 10) & 31) * (256 - t) + 128) >> 8;
    return COLOR(r, g, bl);
}
