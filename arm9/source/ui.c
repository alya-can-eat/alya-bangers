// SPDX-License-Identifier: GPL-3.0-or-later
//
// Drawing of both screens, following the mockup pixel for pixel: 256x192 per
// screen, Unifont 16 px, BGR555 colors.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "app.h"
#include "debug.h"
#include "default_cover.h"
#include "eq.h"
#include "eqprof.h"
#include "font.h"
#include "keyboard.h"
#include "player.h"
#include "playlist.h"
#include "pride.h"
#include "smart.h"
#include "queue.h"
#include "stats.h"
#include "util.h"
#include "viz.h"

const int tab_x[TAB_COUNT + 1] = { 0, 72, 144, 192, 224, 256 };

static Canvas *T, *B;

#define HOLD_FRAMES 30      // scrolling text waits 1 s before it moves
#define GAP 32              // space between the end and the start of scrolling text

// ------------------------------------------------------------ small helpers

static int utf8_put(char *out, uint32_t cp)
{
    if (cp < 0x80) { out[0] = (char)cp; out[1] = 0; return 1; }
    if (cp < 0x800) { out[0] = 0xC0 | (cp >> 6); out[1] = 0x80 | (cp & 63); out[2] = 0; return 2; }
    if (cp < 0x10000)
    {
        out[0] = 0xE0 | (cp >> 12); out[1] = 0x80 | ((cp >> 6) & 63); out[2] = 0x80 | (cp & 63);
        out[3] = 0;
        return 3;
    }
    out[0] = 0xF0 | (cp >> 18); out[1] = 0x80 | ((cp >> 12) & 63);
    out[2] = 0x80 | ((cp >> 6) & 63); out[3] = 0x80 | (cp & 63); out[4] = 0;
    return 4;
}

// A 16 px symbol centered in a 16x16 cell.
static void icon(Canvas *c, int x, int y, uint32_t cp, uint16_t color)
{
    char s[8];
    utf8_put(s, cp);
    int w = font_text_width(s);
    font_draw_ex(c, x + (16 - w) / 2, y, 0, SCREEN_W, s, color, 0, 1);
}

static void text_r(Canvas *c, int xr, int y, const char *s, uint16_t color)
{
    font_draw_ex(c, xr - font_text_width(s), y, 0, SCREEN_W, s, color, -1, 1);
}

static void text(Canvas *c, int x, int y, const char *s, uint16_t color)
{
    font_draw_ex(c, x, y, 0, SCREEN_W, s, color, -1, 1);
}

// A selection highlight at y (it glides between rows), cut to the rows y0..y1.
static void highlight(int x, int y, int w, int h, int y0, int y1, uint16_t color)
{
    int top = y < y0 ? y0 : y, bottom = y + h > y1 ? y1 : y + h;
    if (bottom > top)
        gfx_fill(B, x, top, w, bottom - top, color);
}

static void mmss(char *buf, int size, uint32_t ms)
{
    format_time(buf, size, ms);
}

// Right of a progress bar: the song's length, or the time left (setting).
static void right_time(char *buf, int size, uint32_t pos, uint32_t dur)
{
    if (!app.set.show_remaining)
    {
        mmss(buf, size, dur);
        return;
    }
    buf[0] = '-';
    mmss(buf + 1, size - 1, dur > pos ? dur - pos : 0);
}

// Scrolling text fades out over EDGE_W pixels at each end instead of being
// cut off: save the 16 px tall strips at both ends, draw the text, then blend
// the strips back towards what was under them, more the closer to the end.
// amount (0..256) scales the whole fade.
#define EDGE_W 8
#define EDGE_RAMP 16    // the left fade comes and goes over this many px of scrolling
enum { EDGE_SAVE, EDGE_LEFT, EDGE_RIGHT };

static void edge(Canvas *c, int x, int y, uint16_t *buf, int mode, int amount)
{
    // how much of what was under it each column gets back (worked out once: a
    // division per pixel is a library call in Thumb code)
    int mix[EDGE_W];
    for (int i = 0; i < EDGE_W; i++)
    {
        int k = mode == EDGE_LEFT ? i + 1 : EDGE_W - i;   // 1 at the outer end
        mix[i] = 256 - (EDGE_W + 1 - k) * amount / (EDGE_W + 1);
    }
    for (int j = 0; j < ROW_H; j++)
    {
        int yy = y + j;
        if (yy < c->cy0 || yy >= c->cy1)
            continue;
        for (int i = 0; i < EDGE_W; i++)
        {
            int xx = x + i;
            if (xx < c->cx0 || xx >= c->cx1)
                continue;
            uint16_t *p = &c->px[yy * SCREEN_W + xx];
            uint16_t *b = &buf[j * EDGE_W + i];
            if (mode == EDGE_SAVE)
                *b = *p;
            else if (*p != *b)
                *p = gfx_mix(*p, *b, mix[i]);
        }
    }
}

// Where things move on each screen (ui_moving), from the last drawing.
static UiRect mv[2][UI_MOVING_MAX];
static bool mv_alone[2][UI_MOVING_MAX];     // never merged (the record's marks)
static bool mv_apart[2][UI_MOVING_MAX];     // drawn the usual way, but never merged (moving_apart)
static int mv_n[2];
bool ui_again;

static void moving_clear(Screen s)
{
    if (!ui_again)
        mv_n[s] = 0;
}

// x is kept to even pixels (the background is copied two at a time). alone:
// a part drawn its own way (the record's marks), never one with another.
// apart: drawn the usual way, never one with another either.
static void moving_put_as(Screen s, int x0, int y0, int x1, int y1, bool alone, bool apart)
{
    x0 = x0 < 0 ? 0 : x0 & ~1;
    x1 = x1 > SCREEN_W ? SCREEN_W : (x1 + 1) & ~1;
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > SCREEN_H ? SCREEN_H : y1;
    if (x1 <= x0 || y1 <= y0)
        return;
    const int near = 8;     // closer than this: one part
    for (int i = 0; i < mv_n[s]; i++)
    {
        UiRect *r = &mv[s][i];
        if (alone || apart || mv_alone[s][i] || mv_apart[s][i])
        {
            if (alone == mv_alone[s][i] && apart == mv_apart[s][i] && r->x0 == x0 && r->y0 == y0 && r->x1 == x1
                && r->y1 == y1)
                return;     // there already
            continue;
        }
        if (x0 <= r->x1 + near && r->x0 <= x1 + near && y0 <= r->y1 + near && r->y0 <= y1 + near)
        {
            r->x0 = x0 < r->x0 ? x0 : r->x0;
            r->y0 = y0 < r->y0 ? y0 : r->y0;
            r->x1 = x1 > r->x1 ? x1 : r->x1;
            r->y1 = y1 > r->y1 ? y1 : r->y1;
            return;
        }
    }
    if (mv_n[s] < UI_MOVING_MAX)
    {
        mv_alone[s][mv_n[s]] = alone;
        mv_apart[s][mv_n[s]] = apart;
        mv[s][mv_n[s]++] = (UiRect){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
    }
    else
    {
        // no room: together with one (not one drawn its own way, unless all are)
        int i = 0;
        while (i < mv_n[s] - 1 && mv_alone[s][i])
            i++;
        UiRect *r = &mv[s][i];
        r->x0 = x0 < r->x0 ? x0 : r->x0;
        r->y0 = y0 < r->y0 ? y0 : r->y0;
        r->x1 = x1 > r->x1 ? x1 : r->x1;
        r->y1 = y1 > r->y1 ? y1 : r->y1;
        mv_alone[s][i] = false;
        mv_apart[s][i] = false;
    }
}

static void moving_put(Screen s, int x0, int y0, int x1, int y1, bool alone)
{
    moving_put_as(s, x0, y0, x1, y1, alone, false);
}

static void moving_add(Screen s, int x0, int y0, int x1, int y1)
{
    moving_put_as(s, x0, y0, x1, y1, false, false);
}

// A part that would take in much that doesn't move, were it one with a part
// near it (the song change's: the record left of the cover and below it).
static void moving_apart(Screen s, int x0, int y0, int x1, int y1)
{
    moving_put_as(s, x0, y0, x1, y1, false, true);
}

int ui_moving_own(Screen s)
{
    int n = 0;
    for (int i = 0; i < mv_n[s]; i++)
        n += mv_alone[s][i];
    return n;
}

int ui_moving(Screen s, UiRect *out, int max)
{
    int n = mv_n[s] < max ? mv_n[s] : max;
    memcpy(out, mv[s], (size_t)n * sizeof(UiRect));
    return n;
}

// Scrolling text drawn again in place: what is under it kept from the last
// whole drawing, the text drawn over that where it has moved to. Only if
// nothing was drawn over it after it (checked at the end of the drawing);
// else its part is drawn again the usual way, cut to it. A drawing cut to a
// part that meets it takes what it drew under the text anew; one where the
// text no longer is (its row no longer the selected one) ends it.
// Drawn again in place only when it has moved (not while it waits). What's
// under it: the screen's width for a few, narrow ones (a row's number) for more.
#define MQ_MAX      16
#define MQ_WIDE     4
#define MQ_W        256
#define MQ_NARROW_W 40
typedef struct {
    bool fresh;                 // made in this drawing: still to be checked
    bool hit, kept;             // a drawing cut to a part met it / it was drawn again in it
    UiRect part;                // as moving_put keeps it
    int x, y, w, n, tw, jp;
    bool hard;                  // its ends cut hard, not faded (a number)
    int drawn;                  // where the text was when drawn (marquee_off), -1: unknown
    uint32_t base;              // its time: app.frame - base
    uint16_t col[4];
    char text[4][160];
    uint32_t sum;               // the pixels as it left them
    int slot;                   // where what's under it is kept
    uint16_t *under;
} Mq;
static Mq mq[2][MQ_MAX];
static int mq_n[2];
static uint16_t mq_wide[2][MQ_WIDE][MQ_W * ROW_H];
static uint16_t mq_narrow[2][MQ_MAX - MQ_WIDE][MQ_NARROW_W * ROW_H];
static uint32_t mq_used[2];     // the slots taken: bit i (below MQ_WIDE: wide ones)

// A free slot for what's under text w wide (narrow ones first), -1: none.
static int mq_slot(Screen s, int w)
{
    if (w <= MQ_NARROW_W)
        for (int i = MQ_WIDE; i < MQ_MAX; i++)
            if (!(mq_used[s] & 1u << i))
                return i;
    if (w <= MQ_W)
        for (int i = 0; i < MQ_WIDE; i++)
            if (!(mq_used[s] & 1u << i))
                return i;
    return -1;
}

static uint16_t *mq_slot_px(Screen s, int i)
{
    return i < MQ_WIDE ? mq_wide[s][i] : mq_narrow[s][i - MQ_WIDE];
}

// Where scrolling text is at time t (pixels it has moved, left: a row's number right).
static int marquee_off(uint32_t t, int tw)
{
    uint32_t tt = t % (HOLD_FRAMES + (uint32_t)(tw + GAP));
    return tt < HOLD_FRAMES ? 0 : (int)(tt - HOLD_FRAMES);
}

// What a marquee's box holds, as two running sums (to tell whether something
// was drawn over its text). No division: "% 65521" per pixel was two library
// calls in Thumb code, about 6 ms for a box as wide as the screen, done twice
// in each whole drawing for each line of scrolling text (the album line in
// the player: a whole top screen 29 ms instead of 10).
static uint32_t box_sum(const Canvas *c, int x, int y, int w)
{
    uint32_t a = 1, b = 0;
    for (int j = 0; j < ROW_H; j++)
    {
        const uint16_t *p = c->px + (y + j) * SCREEN_W + x;
        for (int i = 0; i < w; i++)
        {
            a += p[i];
            b += a;
        }
    }
    return b ^ (a * 0x9E3779B1u);
}

// The moving part of a marquee, in place if it can be. -1: the usual way.
static int mq_add(Screen s, const Canvas *c, int x, int y, int w, const char *const *p, const uint16_t *col,
                  int n, uint32_t t, int tw, int jp, bool hard)
{
    int h = ROW_H > FONT_HEIGHT ? ROW_H : FONT_HEIGHT;
    if (c->limited)
    {
        // drawn again cut to a part: keeps what it had, with what's under it
        // there drawn anew
        for (int k = 0; k < mq_n[s]; k++)
        {
            Mq *m = &mq[s][k];
            if (m->x != x || m->y != y || m->w != w)
                continue;
            // another text in its box now, or one fading: it can't go on in
            // place (it would come back as it was); it ends (mq_end)
            bool same = m->n == n && m->tw == tw && m->hard == hard && m->base == app.frame - t && font_alpha() == 256;
            for (int i = 0; i < n && same; i++)
                same = m->col[i] == col[i] && strcmp(m->text[i], p[i]) == 0;
            if (!same)
                break;
            int x0 = x > c->lx0 ? x : c->lx0, x1 = x + w < c->lx1 ? x + w : c->lx1;
            int y0 = y > c->ly0 ? y : c->ly0, y1 = y + ROW_H < c->ly1 ? y + ROW_H : c->ly1;
            for (int j = y0; j < y1 && x1 > x0; j++)
                memcpy(m->under + (j - y) * w + (x0 - x), c->px + j * SCREEN_W + x0, (size_t)(x1 - x0) * 2);
            m->kept = true;
            // drawn here all of it: as it is now; only some: again next time
            m->drawn = x0 == x && x1 == x + w && y0 == y && y1 == y + ROW_H ? marquee_off(t, tw) : -1;
            moving_put(s, x, y, x + w, y + h, true);
            return -1;
        }
        moving_add(s, x, y, x + w, y + h);
        return -1;
    }
    int slot = mq_n[s] < MQ_MAX ? mq_slot(s, w) : -1;
    bool fits = n <= 4 && w <= MQ_W && slot >= 0 && font_alpha() == 256 && x >= c->cx0 && x + w <= c->cx1
                && y >= c->cy0 && y + h <= c->cy1;
    for (int i = 0; i < n && fits; i++)
        fits = strlen(p[i]) < sizeof(mq[0][0].text[0]);
    if (!fits)
    {
        moving_add(s, x, y, x + w, y + h);
        return -1;
    }
    int k = mq_n[s]++;
    Mq *m = &mq[s][k];
    m->fresh = true;
    m->hit = m->kept = false;
    m->x = x, m->y = y, m->w = w, m->n = n, m->tw = tw, m->jp = jp;
    m->hard = hard;
    m->drawn = marquee_off(t, tw);
    m->slot = slot;
    m->under = mq_slot_px(s, slot);
    mq_used[s] |= 1u << slot;
    m->base = app.frame - t;
    for (int i = 0; i < n; i++)
    {
        m->col[i] = col[i];
        snprintf(m->text[i], sizeof(m->text[i]), "%s", p[i]);
    }
    for (int j = 0; j < ROW_H; j++)
        memcpy(m->under + j * w, c->px + (y + j) * SCREEN_W + x, (size_t)w * 2);
    moving_put(s, x, y, x + w, y + h, true);
    // as moving_put keeps it (even x)
    m->part = (UiRect){ (int16_t)(x & ~1), (int16_t)y, (int16_t)((x + w + 1) & ~1), (int16_t)(y + h) };
    return k;
}

static void marquee_scroll(Canvas *c, int x, int y, int w, const char *const *s, const uint16_t *col, int n,
                           uint32_t t, int tw, int jp, bool hard);

// A whole drawing begins: the in-place marquees are made anew. One cut to a
// part: those it meets are noted.
static void mq_begin(Screen s, const Canvas *c)
{
    if (!c->limited)
    {
        if (!ui_again)
        {
            mq_n[s] = 0;
            mq_used[s] = 0;
        }
        return;
    }
    for (int k = 0; k < mq_n[s]; k++)
    {
        Mq *m = &mq[s][k];
        m->hit = m->x < c->lx1 && m->x + m->w > c->lx0 && m->y < c->ly1 && m->y + ROW_H > c->ly0;
        m->kept = false;
    }
}

// The in-place marquee k ends: its part goes the usual way.
static void mq_drop(Screen s, int k)
{
    Mq *m = &mq[s][k];
    for (int i = 0; i < mv_n[s]; i++)
        if (mv_alone[s][i] && mv[s][i].x0 == m->part.x0 && mv[s][i].y0 == m->part.y0
            && mv[s][i].x1 == m->part.x1 && mv[s][i].y1 == m->part.y1)
            mv_alone[s][i] = false;
    mq_used[s] &= ~(1u << m->slot);
    *m = mq[s][--mq_n[s]];
}

// A whole drawing ends: a marquee something was drawn over goes the usual way.
static void mq_end(Screen s, const Canvas *c)
{
    if (c->limited)
    {
        // cut to a part: one it met but that wasn't drawn again there is gone
        for (int k = 0; k < mq_n[s]; k++)
            if (mq[s][k].hit && !mq[s][k].kept)
                mq_drop(s, k--);
        return;
    }
    for (int k = 0; k < mq_n[s]; k++)
    {
        Mq *m = &mq[s][k];
        if (!m->fresh)
            continue;
        m->fresh = false;
        if (box_sum(c, m->x, m->y, m->w) != m->sum)
            mq_drop(s, k--);
    }
}

// Drawing just one marquee's part (a limit that is exactly it): in place. True if it was one.
static bool mq_in_place(Screen s, Canvas *c)
{
    for (int k = 0; k < mq_n[s]; k++)
    {
        Mq *m = &mq[s][k];
        if (c->lx0 != m->part.x0 || c->ly0 != m->part.y0 || c->lx1 != m->part.x1 || c->ly1 != m->part.y1)
            continue;
        for (int i = 0; i < mq_n[s]; i++)
            mq[s][i].hit = false;   // (only this one drawn, in its own box)
        int off = marquee_off(app.frame - m->base, m->tw);
        if (off != m->drawn)
        {
            // (waiting at its start: it's there already)
            gfx_unclip(c);
            for (int j = 0; j < ROW_H; j++)
                memcpy(c->px + (m->y + j) * SCREEN_W + m->x, m->under + j * m->w, (size_t)m->w * 2);
            const char *p[4] = { m->text[0], m->text[1], m->text[2], m->text[3] };
            marquee_scroll(c, m->x, m->y, m->w, p, m->col, m->n, app.frame - m->base, m->tw, m->jp, m->hard);
            m->drawn = off;
        }
        c->dirty = true;
        moving_put(s, m->x, m->y, m->x + m->w, m->part.y1, true);
        return true;
    }
    return false;
}

void ui_shifted(Screen s, int x0, int y0, int x1, int y1, int dy)
{
    // text kept in place: along, if it stays in the box (what's under it moved too)
    for (int k = 0; k < mq_n[s]; k++)
    {
        Mq *m = &mq[s][k];
        if (m->part.x1 <= x0 || m->part.x0 >= x1 || m->part.y1 <= y0 || m->part.y0 >= y1)
            continue;
        if (m->part.x0 >= x0 && m->part.x1 <= x1 && m->part.y0 + dy >= y0 && m->part.y1 + dy <= y1
            && m->part.y0 >= y0 && m->part.y1 <= y1)
        {
            m->y += dy;
            m->part.y0 += dy;
            m->part.y1 += dy;
        }
        else
            mq_drop(s, k--);
    }
    // the parts in it: along, cut to it (one partly in it stays: drawn again there)
    for (int i = 0; i < mv_n[s]; i++)
    {
        UiRect *r = &mv[s][i];
        if (r->x0 < x0 || r->x1 > x1 || r->y0 < y0 || r->y1 > y1)
            continue;
        int a = r->y0 + dy, b = r->y1 + dy;
        a = a < y0 ? y0 : a;
        b = b > y1 ? y1 : b;
        if (a < b)
        {
            r->y0 = (int16_t)a;
            r->y1 = (int16_t)b;
            continue;
        }
        for (int j = i; j + 1 < mv_n[s]; j++)
        {
            mv[s][j] = mv[s][j + 1];
            mv_alone[s][j] = mv_alone[s][j + 1];
            mv_apart[s][j] = mv_apart[s][j + 1];
        }
        mv_n[s]--;
        i--;
    }
}

// Scrolling text made of colored pieces. Returns false even when it scrolls:
// it moves in its own box (ui_moving), the rest of the screen needn't be
// drawn again for it.
static bool marquee_ex(Canvas *c, int x, int y, int w, const char *const *s, const uint16_t *col,
                       int n, uint32_t t, bool center, bool hard)
{
    if (w <= 0 || !gfx_seen(c, x, y, x + w, y + ROW_H))
        return false;
    char all[600];
    all[0] = 0;
    for (int i = 0; i < n; i++)
        strncat(all, s[i], sizeof(all) - strlen(all) - 1);
    int jp = font_has_kana(all);
    int tw = 0;
    for (int i = 0; i < n; i++)
        tw += font_draw_ex(c, SCREEN_W, -100, 0, 0, s[i], 0, jp, 1);   // measure only
    if (tw <= w)
    {
        int pen = x + (center ? (w - tw) / 2 : 0);
        for (int i = 0; i < n; i++)
            pen += font_draw_ex(c, pen, y, x, x + w, s[i], col[i], jp, 1);
        return false;
    }
    int k = -1;
    for (int sc = 0; sc < 2; sc++)
        if (c == gfx_canvas((Screen)sc))
        {
            k = mq_add((Screen)sc, c, x, y, w, s, col, n, t, tw, jp, hard);
            marquee_scroll(c, x, y, w, s, col, n, t, tw, jp, hard);
            if (k >= 0)
                mq[sc][k].sum = box_sum(c, x, y, w);
            return false;
        }
    marquee_scroll(c, x, y, w, s, col, n, t, tw, jp, hard);
    return false;
}

static bool marquee(Canvas *c, int x, int y, int w, const char *const *s, const uint16_t *col,
                    int n, uint32_t t, bool center)
{
    return marquee_ex(c, x, y, w, s, col, n, t, center, false);
}

// The scrolling itself: where the text is at time t, with soft ends. Hard
// (a row's number): cut, a soft end would eat a digit in its 20 px; and the
// other way round, resting right-aligned on its last digits (they're what
// tells numbers apart) and moving right, the first ones coming in from the left.
static void marquee_scroll(Canvas *c, int x, int y, int w, const char *const *s, const uint16_t *col, int n,
                           uint32_t t, int tw, int jp, bool hard)
{
    int period = tw + GAP;
    int off = marquee_off(t, tw);
    if (hard)
    {
        for (int k = 0; k < 2; k++)
        {
            int pen = x + w - tw + off - k * period;
            for (int i = 0; i < n; i++)
                pen += font_draw_ex(c, pen, y, x, x + w, s[i], col[i], jp, 1);
        }
        return;
    }
    // soft edges: keep what is under both ends, draw, then blend the ends back
    uint16_t left[EDGE_W * ROW_H], right[EDGE_W * ROW_H];
    edge(c, x, y, left, EDGE_SAVE, 0);
    edge(c, x + w - EDGE_W, y, right, EDGE_SAVE, 0);
    for (int k = 0; k < 2; k++)
    {
        int pen = x - off + k * period;
        for (int i = 0; i < n; i++)
            pen += font_draw_ex(c, pen, y, x, x + w, s[i], col[i], jp, 1);
    }
    // the start is cut off only while it's away: the fade grows as the text
    // leaves and shrinks as it comes back, instead of switching on and off
    int away = off < period - off ? off : period - off;
    if (away > 0)
        edge(c, x, y, left, EDGE_LEFT, (away > EDGE_RAMP ? EDGE_RAMP : away) * 256 / EDGE_RAMP);
    edge(c, x + w - EDGE_W, y, right, EDGE_RIGHT, 256);
}

static bool marquee1(Canvas *c, int x, int y, int w, const char *s, uint16_t col, uint32_t t,
                     bool center)
{
    return marquee(c, x, y, w, &s, &col, 1, t, center);
}

// A row's number on the bottom screen, before its text at x 28: right-aligned
// in its 20 px. More than that (three digits or more), it scrolls there with
// the same wait and speed as all scrolling text, but resting on its last
// digits and moving right (marquee_scroll), every such number in step.
static void row_number(int y, int n, uint16_t col)
{
    char num[12];
    snprintf(num, sizeof(num), "%d", n);
    if (font_text_width(num) <= 20)
        text_r(B, 20, y, num, col);
    else
        marquee_ex(B, 0, y, 20, &(const char *){ num }, &col, 1, app.frame, false, true);
}

static int smooth256(int p)
{
    if (p <= 0) return 0;
    if (p >= 256) return 256;
    return (int)((int64_t)p * p * (768 - 2 * p) >> 16);
}

int app_slide_p256(void)
{
    return app.slide * 256 / SLIDE_TICKS;
}

int app_panel_offset(void)
{
    return PANEL_DOWN * smooth256(app_slide_p256()) / 256;
}

uint32_t app_current_track(void)
{
    const char *p = player_path();
    if (p == NULL || !lib_loaded() || queue_pos() < 0)
        return LIB_NONE;
    return queue_track(queue_pos());
}

int app_song_rating(uint32_t t)
{
    int r = stats_rating(lib_path(t));
    if (r != STATS_UNRATED)
        return r;
    const char *tag = lib_tag(t, "~#rating");      // 0..1
    r = tag ? (int)(atof(tag) * 5 + 0.5) : 0;
    return r < 0 ? 0 : (r > 5 ? 5 : r);
}

uint32_t app_song_plays(uint32_t t)
{
    const char *tag = lib_tag(t, "~#playcount");
    long n = tag ? atol(tag) : 0;
    return (n > 0 ? (uint32_t)n : 0) + stats_plays(lib_path(t));
}

// ------------------------------------------------------------ text for things

static void basename_no_ext(const char *path, char *buf, int size)
{
    const char *b = strrchr(path, '/');
    b = b ? b + 1 : path;
    snprintf(buf, size, "%s", b);
    char *dot = strrchr(buf, '.');
    if (dot && dot != buf)
        *dot = 0;
}

static void track_title(uint32_t t, char *buf, int size)
{
    const LibTrack *tr = lib_track(t);
    if (tr->title != LIB_NONE)
        snprintf(buf, size, "%s", lib_value(tr->title));
    else
        basename_no_ext(lib_path(t), buf, size);
}

void ui_item_label(const Item *it, char *buf, int size)
{
    switch (it->kind)
    {
    case ITEM_ARTIST:
    {
        uint32_t v = lib_group_name(it->id);
        snprintf(buf, size, "%s", v == LIB_NONE ? txt(S_NO_ARTIST) : lib_value(v));
        break;
    }
    case ITEM_ALBUM:
        snprintf(buf, size, "%s", lib_value(lib_album(it->id)->name));
        break;
    case ITEM_TRACK:
        if (app.tab == TAB_FOLDER && app.pl == PL_FOLDERS)     // a playlist shows titles
            basename_no_ext(lib_path(it->id), buf, size);
        else
            track_title(it->id, buf, size);
        break;
    case ITEM_FOLDER:
        lib_folder_name(it, app.folder, buf, size);
        break;
    case ITEM_TAG:
        snprintf(buf, size, "%s", lib_value(TAG_ITEM_VALUE(it->id)));
        break;
    case ITEM_PLAYLISTS:
        snprintf(buf, size, "%s", txt(S_PLAYLISTS));
        break;
    case ITEM_PLAYLIST:
        snprintf(buf, size, "%s", pl_name((int)it->id));
        break;
    case ITEM_SMART:
        if (smart_is_child(it->id))
            smart_short_name(it->id, buf, size);    // in Most played: "All time", "2026"
        else
            smart_name(it->id, buf, size);
        break;
    case ITEM_UP:
    {
        if (app.pl != PL_FOLDERS)
        {
            // "Playlists", "Playlists › Night drive", "Playlists › Most played › 2026"
            char name[96];
            if (PL_IS_SMART(app.pl) && smart_is_child(PL_SMART_ID(app.pl)))
            {
                char sub[32];
                smart_short_name(PL_SMART_ID(app.pl), sub, sizeof(sub));
                snprintf(name, sizeof(name), "%s › %s", txt(S_SMART_MOST), sub);
            }
            else if (PL_IS_SMART(app.pl))
                smart_name(PL_SMART_ID(app.pl), name, sizeof(name));
            if (app.pl >= 0 || PL_IS_SMART(app.pl))
                snprintf(buf, size, "%s › %s", txt(S_PLAYLISTS), app.pl >= 0 ? pl_name(app.pl) : name);
            else
                snprintf(buf, size, "%s", txt(S_PLAYLISTS));
            break;
        }
        // "Bandcamp › Kivara"
        int n = 0;
        buf[0] = 0;
        for (const char *p = app.folder; *p && n < size - 4; p++)
        {
            if (*p == '/')
                n += snprintf(buf + n, size - n, " › ");
            else
                buf[n++] = *p, buf[n] = 0;
        }
        utf8_trim_partial(buf);
        break;
    }
    }
}

static void item_meta(const Item *it, char *buf, int size)
{
    buf[0] = 0;
    switch (it->kind)
    {
    case ITEM_ARTIST:
        snprintf(buf, size, "%d", lib_group_size(it->id));
        break;
    case ITEM_ALBUM:
        if (lib_album(it->id)->year)
            snprintf(buf, size, "%d", lib_album(it->id)->year);
        break;
    case ITEM_TRACK:
        mmss(buf, size, lib_track(it->id)->duration_ms);
        break;
    case ITEM_PLAYLISTS:
        if (pl_count())
            snprintf(buf, size, "%d", pl_count());      // mine (the smart ones don't count)
        break;
    case ITEM_PLAYLIST:
        snprintf(buf, size, "%d", pl_size((int)it->id));
        break;
    case ITEM_SMART:
        snprintf(buf, size, "%d", smart_size(it->id));
        break;
    default:
        break;
    }
}

int ui_sort_slot(void)
{
    switch (app.tab)
    {
    case TAB_ARTIST: return SLOT_ARTIST;
    case TAB_ALBUM: return SLOT_ALBUM;
    case TAB_TITLE: return app.album != LIB_NONE ? SLOT_TITLE_IN_ALBUM : SLOT_TITLE;
    case TAB_FOLDER: return app.pl >= 0 || PL_IS_SMART(app.pl) ? SLOT_PLAYLIST : SLOT_FOLDER;
    default: return SLOT_FOLDER;
    }
}

static const uint8_t sort_names[SORT_SLOTS + 1][4] = {
    { S_SORT_NAME_UP, S_SORT_NAME_DOWN },
    { S_SORT_NAME_UP, S_SORT_NAME_DOWN, S_SORT_YEAR_UP, S_SORT_YEAR_DOWN },
    { S_SORT_NAME_UP, S_SORT_NAME_DOWN, S_SORT_YEAR_UP },
    { S_SORT_TRACK, S_SORT_NAME_UP, S_SORT_NAME_DOWN },
    { S_SORT_NAME_UP, S_SORT_NAME_DOWN },
    { S_SORT_PL_ORDER, S_SORT_NAME_UP, S_SORT_NAME_DOWN, S_SORT_YEAR_UP },   // SLOT_PLAYLIST
};

int ui_sort_option_count(int slot)
{
    int n = 0;
    while (n < 4 && sort_names[slot][n])
        n++;
    return n;
}

const char *ui_sort_option(int slot, int i)
{
    return txt(sort_names[slot][i]);
}

// ------------------------------------------------------------ top screen

static void vinyl_tables(void);

void ui_init(void)
{
    // float math that takes a moment on the DS: do it before music plays
    vinyl_tables();
    viz_init();
}

// The date in the format of Settings › Regional: 27.11.2026, 2026-11-27, 11/27/2026.
static void ui_date_as(const struct tm *t, int fmt, char *buf, int size)
{
    int d = t->tm_mday, m = t->tm_mon + 1, y = t->tm_year + 1900;
    switch (fmt)
    {
    case DATE_YMD: snprintf(buf, size, "%04d-%02d-%02d", y, m, d); break;
    case DATE_MDY: snprintf(buf, size, "%02d/%02d/%04d", m, d, y); break;
    default: snprintf(buf, size, "%02d.%02d.%04d", d, m, y); break;
    }
}

static void ui_date(const struct tm *t, char *buf, int size)
{
    ui_date_as(t, app.set.date_fmt, buf, size);
}

// The time: 18:40, or 6:40 pm.
static void clock_text(const struct tm *t, char *buf, int size)
{
    if (app.set.clock_12h)
    {
        int h = t->tm_hour % 12;
        snprintf(buf, size, "%d:%02d %s", h ? h : 12, t->tm_min, t->tm_hour < 12 ? "am" : "pm");
    }
    else
        snprintf(buf, size, "%02d:%02d", t->tm_hour, t->tm_min);
}

static void header(void)
{
    if (!gfx_rows_seen(T, 0, HEADER_H))
        return;
    gfx_fill(T, 0, 0, SCREEN_W, HEADER_H, C_PANEL);
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    char s[64], d[40];
    clock_text(&tmv, s, sizeof(s));
    text(T, 4, 0, s, C_TEXT);
    int after_clock = 4 + font_text_width(s) + 8;
    if (app.sleep)
    {
        icon(T, after_clock, 0, ICON_SLEEP, C_ACC);     // the sleep timer runs: the crescent after the time
        after_clock += 16 + 8;
    }
    ui_date(&tmv, d, sizeof(d));
    snprintf(s, sizeof(s), "%s %s", txt(S_SUN + tmv.tm_wday % 7), d);
    text_r(T, 252, 0, s, C_DIM);
    if (app.batt_low)
        icon(T, 252 - font_text_width(s) - 22, 0, 0x1FAAB, COLOR(31, 12, 10));     // 🪫 next to the date
    // the card was too slow somewhere (should never show)
    if (player_underruns())
    {
        snprintf(s, sizeof(s), txt(S_DROPS), (unsigned long)player_underruns());
        text(T, after_clock, 0, s, COLOR(31, 12, 10));
    }
}

typedef struct {
    char title[200], artist[200], album[200], extra[48];
} SongText;

#define ARTIST_SEP ", "     // between the artists of a song

// All artists of a song, e.g. "Ken Aoba, Aethel".
static void artists_of(uint32_t t, char *out, size_t size)
{
    if (lib_tag_joined(t, "artist", ARTIST_SEP, out, size) == 0)
    {
        const LibTrack *tr = lib_track(t);
        snprintf(out, size, "%s", tr->artist != LIB_NONE ? lib_value(tr->artist) : "");
    }
}

static void song_text(uint32_t t, SongText *st)
{
    memset(st, 0, sizeof(*st));
    if (t == LIB_NONE)
    {
        const DsaTags *tg = player_tags();
        if (tg)
        {
            snprintf(st->title, sizeof(st->title), "%s", tg->title);
            snprintf(st->artist, sizeof(st->artist), "%s", tg->artist);
            snprintf(st->album, sizeof(st->album), "%s", tg->album);
        }
        return;
    }
    const LibTrack *tr = lib_track(t);
    track_title(t, st->title, sizeof(st->title));
    artists_of(t, st->artist, sizeof(st->artist));
    if (tr->album != LIB_NONE)
        snprintf(st->album, sizeof(st->album), "%s", lib_value(lib_album(tr->album)->name));
    int n = 0;
    if (tr->year)
        n += snprintf(st->extra + n, sizeof(st->extra) - n, "%d", tr->year);
    if (tr->track && tr->album != LIB_NONE)
        snprintf(st->extra + n, sizeof(st->extra) - n, "%s%d/%d", n ? " · " : "", tr->track,
                 lib_album(tr->album)->count);
    else if (tr->track)
        snprintf(st->extra + n, sizeof(st->extra) - n, "%s%d", n ? " · " : "", tr->track);
}

static bool top_text_column(int x0, const SongText *st, uint32_t t, int alpha)
{
    if (x0 >= SCREEN_W)
        return false;
    int w = 104 < SCREEN_W - x0 ? 104 : SCREEN_W - x0;
    bool anim = false;
    if (player_path() == NULL)
    {
        font_draw_ex(T, x0, 24, x0, x0 + w, txt(S_NOTHING_1), C_DIM, 0, 1);
        font_draw_ex(T, x0, 40, x0, x0 + w, txt(S_NOTHING_2), C_DIM, 0, 1);
        return false;
    }
    font_set_alpha(alpha);      // fading in or out on a song change
    anim |= marquee1(T, x0, 24, w, st->title, C_TEXT, t, false);
    anim |= marquee1(T, x0, 44, w, st->artist, C_ACC, t, false);
    anim |= marquee1(T, x0, 64, w, st->album, C_DIM, t, false);
    font_draw_ex(T, x0, 84, x0, x0 + w, st->extra, C_DIM, -1, 1);
    font_set_alpha(256);
    // shuffle and repeat, since the controls are hidden while browsing
    icon(T, x0, 136, queue_shuffle_shown() == SHUFFLE_ALBUMS ? ICON_SHUFFLE_ALBUMS : 0x1F500,
         queue_shuffle() ? C_ACC : C_FAINT);
    icon(T, x0 + 20, 136, queue_repeat() == REPEAT_ONE ? 0x1F502 : 0x1F501,
         queue_repeat() != REPEAT_OFF ? C_ACC : C_FAINT);
    return anim;
}

// The progress bars, where last drawn (their y), how far filled at f (of BAR_ONE).
static int bar_y[2] = { 162, 40 };
static int bar_px(int w, uint32_t f) { return (int)((uint64_t)w * (f > BAR_ONE ? BAR_ONE : f) >> 20); }

// The bar on screen s gone from f0 to f1: what to draw again of it, and the
// rows of the times under it (when the seconds change).
void ui_bar_changed(Screen s, uint32_t f0, uint32_t f1, UiRect *bar, UiRect *times)
{
    int y = bar_y[s];
    if (f0 > f1)
    {
        uint32_t t = f0;
        f0 = f1;
        f1 = t;
    }
    if (s == SCREEN_BOTTOM)
    {
        // the knob (7 at most across its middle, dragged) on the bar
        *bar = (UiRect){ (int16_t)(16 + bar_px(224, f0) - 8), (int16_t)(y - 8), (int16_t)(16 + bar_px(224, f1) + 9),
                         (int16_t)(y + 10) };
        *times = (UiRect){ 0, (int16_t)(y + 8), SCREEN_W, (int16_t)(y + 28) };
    }
    else
    {
        *bar = (UiRect){ (int16_t)(8 + bar_px(240, f0)), (int16_t)y, (int16_t)(8 + bar_px(240, f1) + 1), (int16_t)(y + 4) };
        *times = (UiRect){ 0, (int16_t)(y + 4), SCREEN_W, (int16_t)(y + 28 < SCREEN_H ? y + 28 : SCREEN_H) };
    }
}

static void top_progress(int y)
{
    if (y >= SCREEN_H || player_path() == NULL)
        return;
    bar_y[SCREEN_TOP] = y;
    uint32_t pos = player_position_smooth_ms(), dur = player_duration_ms();
    int fill = bar_px(240, app.bar_f);
    gfx_fill(T, 8, y, 240, 4, C_LINE);
    gfx_fill(T, 8, y, fill, 4, C_ACC);
    char s[16];
    mmss(s, sizeof(s), pos);
    text(T, 8, y + 8, s, C_TEXT);
    right_time(s, sizeof(s), pos, dur);
    text_r(T, 248, y + 8, s, C_DIM);
}

// ---- the record: per-pixel distance and angle around its centre, computed once

#define VR 64                   // the record's radius
#define VD (2 * VR + 1)
#define V_LABEL 21              // its centre, in the accent's colour (radius)
#define V_GROOVE(d) ((d) == 55 || (d) == 45 || (d) == 34)
static uint8_t *v_dist;
static uint16_t *v_angle;
static uint8_t v_span[VD][2];   // each row's pixels on the record: from, to (after)
static uint16_t v_groove[360], v_edge[360];     // their colors by angle, with the glare

// The record lies behind its cover (128 px, rows 24 to 152): in the player its
// centre is REC_DX right of the cover's left edge and REC_Y down, so it shows
// left of the cover and a little below it. Rolling out (out: 0 behind the
// cover .. 256 out) it starts travel px further right and at the cover's
// middle (88), and drops into place as it rolls.
#define REC_DX 28               // (its left edge at x = 28 in the player: the bars keep their room)
#define REC_Y 96                // (its bottom 8 px below the cover's)
#define COVER_Y1 152            // the cover's bottom edge

static void rec_at(int cover_x, int travel, int out, int *cx, int *cy)
{
    *cx = cover_x + REC_DX + travel;
    *cy = 88 + (REC_Y - 88) * out / 256;
}

// The cover's shadow on the record, so the cover is in front: darker towards
// its left and bottom edges, 8 px wide, 45 % at the edge. What's left of the
// colour by the squared distance to the cover (1..64), in 65536ths.
static uint16_t v_keep[65];

static void shade_table(void)
{
    for (int d2 = 1; d2 <= 64; d2++)
    {
        float t = (9.0f - sqrtf((float)d2)) / 8.0f;
        if (t > 1.0f)
            t = 1.0f;
        v_keep[d2] = (uint16_t)((1.0f - 0.45f * powf(t, 1.6f)) * 65536.0f);
    }
}

// The record's body colour in the shadow, by the squared distance (made with
// the glare, once per theme): most shaded pixels are of its body.
static uint16_t v_body_keep[65];

static inline uint16_t keep_of(uint16_t col, uint32_t k)
{
    int r = (col & 31) * k >> 16, g = ((col >> 5) & 31) * k >> 16, b = ((col >> 10) & 31) * k >> 16;
    return COLOR(r, g, b);
}

// A record pixel at (x, y), its cover's left edge at cover_x: in its shadow?
static inline uint16_t shaded(uint16_t col, int x, int y, int cover_x)
{
    int ox = x < cover_x ? cover_x - x : 0, oy = y >= COVER_Y1 ? y - COVER_Y1 + 1 : 0;
    int d2 = ox * ox + oy * oy;
    if (d2 == 0 || d2 > 64)
        return col;
    return col == pal[P_VINYL] ? v_body_keep[d2] : keep_of(col, v_keep[d2]);
}

// The rim fades towards the record's colour on its way down from the left
// side's middle (180°, angles clockwise from the right) to where it goes under
// the cover's bottom edge (61°: 56 px below the centre), 45 % there: softer
// at its end, still a line of its own.
#define RIM_FADE_FROM 180
#define RIM_FADE_TO 61
#define RIM_FADE_PCT 45

// A soft glare on the grooves and the rim, brightest at the top left (225°).
// Called again when the theme colors change.
static void vinyl_glare(void)
{
    const uint16_t c_edge = pal[P_RIM], c_groove = pal[P_GROOVE], c_vinyl = pal[P_VINYL];
    for (int a = 0; a < 360; a++)
    {
        int d = a - 225;
        if (d < 0) d = -d;
        if (d > 180) d = 360 - d;
        int w = 0;
        if (d < 56)
        {
            int t = 256 - d * d * 256 / (56 * 56);     // 1 - (d/56)^2, squared
            w = t * t / 256;
        }
        v_groove[a] = gfx_mix(C_GLARE, c_groove, w * 45 / 100);
        v_edge[a] = gfx_mix(C_GLARE, c_edge, w * 50 / 100);
        if (a < RIM_FADE_FROM)
        {
            int f = a <= RIM_FADE_TO ? 256 : (RIM_FADE_FROM - a) * 256 / (RIM_FADE_FROM - RIM_FADE_TO);
            f = f * f / 256 * (768 - 2 * f) / 256;     // smooth at both ends
            v_edge[a] = gfx_mix(c_vinyl, v_edge[a], f * RIM_FADE_PCT / 100);
        }
    }
    for (int d2 = 1; d2 <= 64; d2++)
        v_body_keep[d2] = keep_of(c_vinyl, v_keep[d2]);
}

static void vinyl_tables(void)
{
    if (v_dist)
        return;
    v_dist = malloc(VD * VD);
    v_angle = malloc(VD * VD * sizeof(uint16_t));
    if (!v_dist || !v_angle)
        return;
    shade_table();
    vinyl_glare();
    for (int j = 0; j < VD; j++)
    {
        for (int i = 0; i < VD; i++)
        {
            float dx = i - VR, dy = j - VR;
            float d = sqrtf(dx * dx + dy * dy);
            v_dist[j * VD + i] = d > 250 ? 250 : (uint8_t)(d + 0.5f);
            float a = atan2f(dy, dx) * (180.0f / 3.14159265f);
            v_angle[j * VD + i] = (uint16_t)((int)(a + 360.5f) % 360);
        }
        // (on a row the distance grows away from the middle: one span)
        int i = 0;
        while (i < VD && v_dist[j * VD + i] > VR)
            i++;
        v_span[j][0] = (uint8_t)i;
        while (i < VD && v_dist[j * VD + i] <= VR)
            i++;
        v_span[j][1] = (uint8_t)i;
    }
}

typedef struct { uint8_t r; uint16_t a, len; } Mark;
static const Mark marks[5] = { { 55, 5, 28 }, { 39, 62, 22 }, { 50, 156, 30 }, { 34, 213, 24 }, { 45, 296, 26 } };

// Draw the part of the record between clip_x0 and clip_x1, rows y0 to y1,
// its cover's shadow on it (the cover's left edge at cover_x).
static HOT void vinyl_pixels(uint16_t *px, int cx, int cy, int y0, int y1, int clip_x0, int clip_x1, int rot,
                             int cover_x, const uint8_t *dist, const uint16_t *angle)
{
    const uint16_t c_vinyl = pal[P_VINYL], c_mark = pal[P_MARK];
    // which light mark sits on each radius (-1: none)
    int8_t mark_at[VR + 1];
    for (int r = 0; r <= VR; r++)
        mark_at[r] = -1;
    for (int m = 0; m < 5; m++)
        mark_at[marks[m].r] = m;
    // (i, j: in the record's tables; left, top: its corner on the screen)
    int left = cx - VR, top = cy - VR;
    int j0 = y0 - top > 0 ? y0 - top : 0, j1 = y1 - top < VD ? y1 - top : VD;
    int i0 = clip_x0 - left > 0 ? clip_x0 - left : 0, i1 = clip_x1 - left;
    if (i1 > VD) i1 = VD;
    if (i1 > SCREEN_W - left) i1 = SCREEN_W - left;
    for (int j = j0; j < j1 && i0 < i1; j++)
    {
        int y = top + j;
        uint16_t *line = px + y * SCREEN_W + left;
        const uint8_t *drow = dist + j * VD;
        const uint16_t *arow = angle + j * VD;
        // the cover's shadow on this row: below the cover all of it, else its last 8 px left of it
        int is = y >= COVER_Y1 ? i0 : cover_x - 8 - left;
        int a0 = i0 > v_span[j][0] ? i0 : v_span[j][0], a1 = i1 < v_span[j][1] ? i1 : v_span[j][1];
        for (int i = a0; i < a1; i++)
        {
            int d = drow[i];
            uint16_t col = c_vinyl;
            if (d == VR)
                col = v_edge[arow[i]];
            else if (d <= V_LABEL)
                col = C_ACC_DIM;
            else if (V_GROOVE(d))
                col = v_groove[arow[i]];
            int m = mark_at[d];
            if (m >= 0)
            {
                int a = arow[i] - marks[m].a - rot;
                while (a < 0) a += 360;
                if (a <= marks[m].len)
                    col = c_mark;
            }
            line[i] = i >= is ? shaded(col, left + i, y, cover_x) : col;
        }
    }
}

// The record's pixels on the marks' radii, the only ones that change while it
// turns: where, the angle, which mark, a groove under it.
typedef struct { uint8_t i, j, m, groove; uint16_t angle; } RingPx;
static RingPx *v_ring;
static int v_ring_n;

static void vinyl_ring_make(void)
{
    if (v_ring || !v_dist)
        return;
    int8_t mark_at[VR + 1];
    memset(mark_at, -1, sizeof(mark_at));
    for (int m = 0; m < 5; m++)
        mark_at[marks[m].r] = (int8_t)m;
    int n = 0;
    for (int k = 0; k < VD * VD; k++)
        if (v_dist[k] <= VR && mark_at[v_dist[k]] >= 0)
            n++;
    v_ring = malloc((size_t)n * sizeof(RingPx));
    if (!v_ring)
        return;
    for (int j = 0; j < VD; j++)
        for (int i = 0; i < VD; i++)
        {
            int d = v_dist[j * VD + i];
            if (d > VR || mark_at[d] < 0)
                continue;
            v_ring[v_ring_n++] = (RingPx){ (uint8_t)i, (uint8_t)j, (uint8_t)mark_at[d], (uint8_t)V_GROOVE(d),
                                           v_angle[j * VD + i] };
        }
}

// The record turned: only its marks again, in place (the colors as vinyl_pixels'
// own, the cover's shadow too).
static HOT void vinyl_marks(uint16_t *px, int cx, int cy, int x0, int y0, int x1, int y1, int rot, int cover_x,
                            const RingPx *ring, int n)
{
    const uint16_t c_vinyl = pal[P_VINYL], c_mark = pal[P_MARK];
    for (int k = 0; k < n; k++)
    {
        const RingPx *p = &ring[k];
        int x = cx - VR + p->i, y = cy - VR + p->j;
        if (x < x0 || x >= x1 || y < y0 || y >= y1)
            continue;
        uint16_t col = p->groove ? v_groove[p->angle] : c_vinyl;
        int a = p->angle - marks[p->m].a - rot;
        while (a < 0)
            a += 360;
        if (a <= marks[p->m].len)
            col = c_mark;
        px[y * SCREEN_W + x] = x >= cover_x - 8 || y >= COVER_Y1 ? shaded(col, x, y, cover_x) : col;
    }
}

// Where the record was last drawn whole, settled in the player (its part: rec_part).
static int rec_cx, rec_cy, rec_clip_x1;
static UiRect rec_part;

// The record at (cx, cy), its cover in front of it at cover_x (drawn after
// it): only what shows of it, left of the cover and below it.
static void draw_vinyl(int cx, int cy, int cover_x, int rot)
{
    vinyl_tables();
    if (!v_dist)
        return;
    vinyl_ring_make();
    static uint32_t glare_for;
    if (glare_for != palette_version())
    {
        vinyl_glare();              // the theme changed
        glare_for = palette_version();
    }
    int c1 = cover_x + 128;
    vinyl_pixels(T->px, cx, cy, T->cy0, T->cy1, T->cx0, cover_x < T->cx1 ? cover_x : T->cx1, rot, cover_x, v_dist,
                 v_angle);
    vinyl_pixels(T->px, cx, cy, T->cy0 > COVER_Y1 ? T->cy0 : COVER_Y1, T->cy1, T->cx0 > cover_x ? T->cx0 : cover_x,
                 c1 < T->cx1 ? c1 : T->cx1, rot, cover_x, v_dist, v_angle);
    T->dirty = true;
}

// The record turns in the settled player: its part, drawn its own way
// (ui_draw_top). Only left of the cover: below it shows only the record's
// outer 8 px, where no marks are (they stay within 55 px of its centre).
static void record_part(void)
{
    if (!v_ring)
        return;
    int x0 = rec_cx - VR, x1 = rec_clip_x1;
    moving_put(SCREEN_TOP, x0, rec_cy - VR, x1, rec_cy + VR + 1, true);
    // as moving_put keeps it (even x)
    x0 = x0 < 0 ? 0 : x0 & ~1;
    x1 = x1 > SCREEN_W ? SCREEN_W : (x1 + 1) & ~1;
    rec_part = (UiRect){ (int16_t)x0, (int16_t)(rec_cy - VR), (int16_t)x1, (int16_t)(rec_cy + VR + 1) };
}

// The visualizer's bars, left of the record. They are measured every other
// 1/30 s (15 times a second is enough for bars), falling when quiet.
#define VIZ_X1 24
#define VIZ_Y  28
static bool viz_falling;
static uint32_t viz_frame;
static uint32_t viz_drawn = UINT32_MAX;     // the measuring the bars on screen show
// Their part in the settled player (only they move there): drawn its own way.
static UiRect viz_part;

static void draw_background(int p2);

static void viz_tick(bool playing, int p2)
{
    if ((SA_PLAYER(app.sa_kind) || p2 > 0) && app.frame / 2 != viz_frame / 2)
    {
        int steps = app.frame - viz_frame > 30 ? 30 : (int)(app.frame - viz_frame);
        viz_falling = viz_update(playing, steps);
        viz_frame = app.frame;
    }
}

static void draw_viz(int p2)
{
    for (int i = 0; i < VIZ_BANDS; i++)
    {
        int v = viz_level(i);
        int len = VIZ_X1 * v / 256 * p2 / 256;
        int y = VIZ_Y + i * 6;
        gfx_fill(T, 0, y, len, 4, gfx_mix(C_ACC, C_BG, 115 + 102 * v / 256));
    }
    // all of them drawn (not just some, cut to a part): they show this measuring
    bool all = T->cx0 <= 0 && T->cx1 >= VIZ_X1 && T->cy0 <= VIZ_Y && T->cy1 >= VIZ_Y + VIZ_BANDS * 6;
    viz_drawn = p2 >= 256 && all ? viz_frame : UINT32_MAX;
}

// Only the bars moved in their part: the background under them and them,
// only when they were measured again (nothing else is drawn there).
static void viz_in_place(void)
{
    bool playing = player_state() == PLAYER_PLAYING;
    viz_tick(playing, 256);
    if (viz_drawn != viz_frame)
    {
        gfx_unclip(T);
        draw_background(256);
        draw_viz(256);
    }
    if (playing || viz_falling)
    {
        moving_put(SCREEN_TOP, viz_part.x0, viz_part.y0, viz_part.x1, viz_part.y1, true);
    }
    else
        viz_part = (UiRect){ 0, 0, 0, 0 };
}

static bool top_next_column(int x, uint32_t t)
{
    if (x >= SCREEN_W)
        return false;
    int w = 48 < SCREEN_W - x ? 48 : SCREEN_W - x;
    // everything centred in the 48 px column, so "Next" lines up with the picture
    font_draw_ex(T, x + (48 - font_text_width(txt(S_NEXT))) / 2, 24, x, SCREEN_W, txt(S_NEXT), C_DIM, 0, 1);
    int np = queue_next_pos(true);
    if (np < 0 || !lib_loaded())
    {
        font_draw_ex(T, x + 20, 80, x, x + w, "–", C_DIM, 0, 1);
        return false;
    }
    uint32_t nt = queue_track(np);
    bool own = app.has_thumb && app.thumb_track == nt;
    gfx_blit(T, x + 8, 44, 32, 32, own ? app.thumb : default_thumb);
    char title[200], artists[200];
    track_title(nt, title, sizeof(title));
    artists_of(nt, artists, sizeof(artists));
    bool anim = marquee1(T, x, 80, w, title, C_TEXT, t, true);
    anim |= marquee1(T, x, 96, w, artists, C_DIM, t, true);
    return anim;
}

// ---- song change

static int clamp256(int v) { return v < 0 ? 0 : (v > 256 ? 256 : v); }
static int ease_in(int q) { return q * q / 256; }
static int ease_out(int q) { return 256 - (256 - q) * (256 - q) / 256; }

static const uint16_t *live_cover(void)
{
    const uint16_t *c = player_cover();
    return c ? c : default_cover;
}

// Cover of the song that leaves (b = false) or arrives (b = true). Backwards
// the roles swap: the song that was playing is the one going to "Next".
static const uint16_t *role_cover(bool b)
{
    bool saved = app.sa_kind == SA_BACK ? b : !b;
    return saved ? app.sa_cover : live_cover();
}

static const uint16_t *thumb_of(uint32_t track, bool saved)
{
    if (saved)
        return app.sa_has_thumb ? app.sa_thumb : default_thumb;
    return app.has_thumb && app.thumb_track == track ? app.thumb : default_thumb;
}

static void next_texts(int x, uint32_t track, uint32_t t, int alpha)
{
    if (alpha <= 0)
        return;
    if (track == LIB_NONE)
    {
        font_set_alpha(alpha);
        font_draw_ex(T, x + 20, 80, x, SCREEN_W, "\u2013", C_DIM, 0, 1);
        font_set_alpha(256);
        return;
    }
    char title[200], artists[200];
    track_title(track, title, sizeof(title));
    artists_of(track, artists, sizeof(artists));
    font_set_alpha(alpha);
    marquee1(T, x, 80, 48, title, C_TEXT, t, true);
    marquee1(T, x, 96, 48, artists, C_DIM, t, true);
    font_set_alpha(256);
}

// "Album · year" under the cover in player mode.
static void album_line(uint32_t track, uint32_t t, int alpha)
{
    if (alpha <= 0 || track == LIB_NONE)
        return;
    const LibTrack *tr = lib_track(track);
    if (tr->album == LIB_NONE)
        return;
    char line[260];
    const char *name = lib_value(lib_album(tr->album)->name);
    if (tr->year)
        snprintf(line, sizeof(line), "%s \u00b7 %d", name, tr->year);
    else
        snprintf(line, sizeof(line), "%s", name);
    font_set_alpha(alpha);
    marquee1(T, 8, 164, 240, line, C_DIM, t, true);
    font_set_alpha(256);
}

// Where the song change is on its forward timeline (backwards runs it from the end).
static int sa_u(void)
{
    int pre = app.sa_kind == SA_JUMP ? SA_PRE_TICKS : 0;
    return app.sa_kind == SA_BACK ? SA_TICKS - app.sa_t : app.sa_t - pre;
}

// Its stages, each with its own moving parts: 0 a jump's chosen song slides
// over Next, 1 the old cover leaves, 2 the new one grows into the middle, 3
// its record rolls out; 4 browse mode's stack. -1: none.
int ui_song_change_phase(void)
{
    if (SA_STACK(app.sa_kind))
        return 4;
    if (!SA_PLAYER(app.sa_kind))
        return -1;
    int u = sa_u();
    return u < 0 ? 0 : (u < SA_FLY_START ? 1 : (u < SA_FLY_START + SA_FLY_TICKS ? 2 : 3));
}

// What moves in each stage, drawn again each frame: only that, the rest
// stays (each stage's first drawing is whole, main.c). Drawn whole every
// frame, the top screen took 15 to 30 ms. (Not the same box as a line of
// scrolling text: that one's drawn its own way, mq_in_place.)
static void song_change_parts(void)
{
    switch (ui_song_change_phase())
    {
    // (the record's parts apart: one with the others, they'd take in the cover)
    case 0:
    case 3:
        moving_apart(SCREEN_TOP, 0, 24, 64, REC_Y + VR + 1);        // the bars, the record left of the cover
        moving_add(SCREEN_TOP, 0, COVER_Y1, 256, 182);  // the record below the cover, the album line
        moving_add(SCREEN_TOP, 200, 24, 256, 112);      // Next: "Next" fading in, the picture, the names
        break;
    case 1:
        moving_apart(SCREEN_TOP, 0, 24, 192, REC_Y + VR + 1);       // the cover leaving over its record, the bars
        moving_add(SCREEN_TOP, 200, 24, 256, 112);      // "Next" and its names fading out
        moving_add(SCREEN_TOP, 0, 162, 256, 182);       // the album line fading out
        break;
    case 2:
        moving_apart(SCREEN_TOP, 0, 24, 240, REC_Y + VR + 1);       // the old cover gone (its record too), the new one growing
        break;
    case 4:
        moving_add(SCREEN_TOP, 0, 24, 136, 152);        // the covers
        moving_add(SCREEN_TOP, 144, 24, 248, 100);      // their texts fading
        break;
    }
}

// Where the song change has its two covers now: the one leaving (x, while
// a < 256) and the one growing out of Next (x, y, size; u >= 0).
typedef struct { int a, ax, gx, gy, gs; } ScCovers;

static void sc_covers(ScCovers *c)
{
    int u = sa_u();
    c->a = clamp256(u * 256 / SA_OUT_TICKS);
    c->ax = 64 - 200 * ease_in(c->a) / 256;
    int f = ease_out(clamp256((u - SA_FLY_START) * 256 / SA_FLY_TICKS));
    c->gx = 208 + (64 - 208) * f / 256;
    c->gy = 44 + (24 - 44) * f / 256;
    c->gs = 32 + 96 * f / 256;
}

static void draw_song_change(uint32_t t)
{
    int u = sa_u();
    ScCovers sc;
    sc_covers(&sc);
    int a = sc.a;                                                                // old cover out
    int b = clamp256((u - SA_FLY_START - SA_FLY_TICKS) * 256 / SA_B_TICKS);      // record out
    int rot = app.vinyl_rot / 3;
    bool back = app.sa_kind == SA_BACK;
    // the name in Next fades out before its cover sets off (nq), the next
    // one's in with the record (b); "Next" with them, out of the cover's way
    int nq = clamp256((u - SA_FLY_START / 2) * 256 / (SA_FLY_START - SA_FLY_START / 2));
    font_set_alpha(u < 0 ? 256 : (b > 0 ? b : 256 - nq));
    font_draw_ex(T, 200 + (48 - font_text_width(txt(S_NEXT))) / 2, 24, 200, SCREEN_W, txt(S_NEXT), C_DIM, 0, 1);
    font_set_alpha(256);

    // the song leaving: its cover slides off to the left, over its record
    // (below the cover, the record shows only where the cover still is)
    if (a < 256)
    {
        int ax = sc.ax, cx, cy;
        rec_at(64, 0, 256, &cx, &cy);
        draw_vinyl(cx, cy, ax < 64 ? ax : 64, rot);
        gfx_blit(T, ax, 24, 128, 128, role_cover(false));
    }
    // the arriving song's record rolls out from behind its cover, dropping into place
    if (b > 0)
    {
        int travel = 40 * (256 - ease_out(b)) / 256, cx, cy;
        rec_at(64, travel, ease_out(b), &cx, &cy);
        draw_vinyl(cx, cy, 64, rot + travel * 955 / 1000);
    }

    const uint16_t *bc = role_cover(true);
    if (u < 0)
    {
        // jump: the chosen song slides in over the old Next first
        int q = ease_out(clamp256(app.sa_t * 256 / SA_PRE_TICKS));
        int bx = 256 + (208 - 256) * q / 256;
        gfx_blit(T, 208, 44, 32, 32, thumb_of(app.sa_n, true));
        gfx_blit_scaled(T, bx, 44, 32, bc);
        // the old Next name fades out, the chosen song's fades in
        int k = app.sa_t * 512 / SA_PRE_TICKS;    // 0..512: out, then in
        if (k < 256)
            next_texts(200, app.sa_n, t, 256 - k);
        else
            next_texts(200, app.sa_b, t, clamp256(k - 256));
        album_line(app.sa_a, t, 256);
        return;
    }
    // ... waits in the Next spot until the old cover is out of the way, then
    // grows into the middle
    gfx_blit_scaled(T, sc.gx, sc.gy, sc.gs, bc);

    // its name fades out of the Next column before it sets off
    next_texts(200, app.sa_b, t, 256 - nq);
    // and the song after it comes in: picture slides, name fades in
    if (b > 0)
    {
        int off = 64 * (256 - ease_out(b)) / 256;
        if (app.sa_c != LIB_NONE)
            gfx_blit(T, 208 + off, 44, 32, 32, thumb_of(app.sa_c, back));
        next_texts(200, app.sa_c, t, b);
    }
    // the album line under the cover: out with the old song, in with the new
    int out = 256 - clamp256(u * 512 / SA_OUT_TICKS);
    if (out > 0)
        album_line(app.sa_a, t, out);
    else
        album_line(app.sa_b, t, b);
}

// ---- player mode background: the cover, blurred and darkened

static uint16_t *bg_cur, *bg_new;       // shown; being made / faded in
static uint32_t bg_track = 0xFFFFFFFEu; // the song bg_cur belongs to (this value: none yet)
static uint32_t bg_job = LIB_NONE;      // the song bg_new is made for
static int bg_rows;                     // rows of bg_new done
static bool bg_fading;
static uint32_t bg_fade_from;           // frame (30 fps) the cross-fade began
static int16_t bg_grid[13][17][3];

// Another music folder: its songs' numbers mean other songs.
void ui_library_changed(void)
{
    bg_track = 0xFFFFFFFEu;
    bg_job = LIB_NONE;
    bg_fading = false;
}

#define BG_SLICE 32                     // rows made per drawn frame (~2 ms)
#define BG_FADE  12                     // frames of the cross-fade, 0.4 s

// On the DS screen everything darker than BG_FLOOR (of 255) looks black, so
// brightness counts from there. A cover and its background keep BG_APART of it
// between them.
#define BG_FLOOR 24
#define BG_APART 12

static int luma8(int r, int g, int b)
{
    return (2 * r + 5 * g + b) / 8;
}

// How bright the cover's outer 4 px are (where it meets the background), 0..255.
static int cover_edge_luma(const uint16_t *cover)
{
    int sum = 0, n = 0;
    for (int y = 0; y < 128; y++)
    {
        bool rim = y < 4 || y >= 124;
        for (int x = 0; x < 128; x += rim ? 1 : 124)
        {
            uint16_t p = cover[y * 128 + x];
            sum += luma8((p & 31) * 8, ((p >> 5) & 31) * 8, ((p >> 10) & 31) * 8);
            n++;
            if (!rim && x == 0)
            {
                // the 4 px on each side
                for (int k = 1; k < 4; k++)
                {
                    uint16_t q = cover[y * 128 + k], e = cover[y * 128 + 127 - k];
                    sum += luma8((q & 31) * 8, ((q >> 5) & 31) * 8, ((q >> 10) & 31) * 8);
                    sum += luma8((e & 31) * 8, ((e >> 5) & 31) * 8, ((e >> 10) & 31) * 8);
                    n += 2;
                }
            }
        }
    }
    return sum / n;
}

static int grid_luma(void)
{
    int sum = 0;
    for (int gy = 0; gy < 13; gy++)
        for (int gx = 0; gx < 17; gx++)
            sum += luma8(bg_grid[gy][gx][0], bg_grid[gy][gx][1], bg_grid[gy][gx][2]);
    return sum / (13 * 17);
}

static int above_floor(int luma)
{
    return luma > BG_FLOOR ? luma - BG_FLOOR : 0;
}

// A very dark cover on its dark background would melt into it (both look
// black): then the background gets lighter. Covers that stand out stay as they are.
static void bg_keep_apart(const uint16_t *cover)
{
    int edge = above_floor(cover_edge_luma(cover)), avg = grid_luma();
    int d = above_floor(avg) - edge;
    if (d >= BG_APART || d <= -BG_APART)
        return;
    int lift = BG_FLOOR + edge + BG_APART - avg;
    for (int gy = 0; gy < 13; gy++)
        for (int gx = 0; gx < 17; gx++)
            for (int k = 0; k < 3; k++)
            {
                int v = bg_grid[gy][gx][k] + lift;
                bg_grid[gy][gx][k] = (int16_t)(v > 240 ? 240 : v);
            }
}

static void bg_grid_from(const uint16_t *cover);

// For the tests: how far apart a cover's edge and its background end up
// (counted above the floor).
int ui_cover_bg_contrast(const uint16_t *cover)
{
    bg_grid_from(cover);
    int d = above_floor(grid_luma()) - above_floor(cover_edge_luma(cover));
    return d < 0 ? -d : d;
}

// 17 x 13 colors (one every 16 px) from 8x8 blocks of the cover, made dark.
static void bg_grid_from(const uint16_t *cover)
{
    int bgc[3];                                 // the background in 8 bit
    for (int k = 0; k < 3; k++)
    {
        int v = (C_BG >> (5 * k)) & 31;
        bgc[k] = (v << 3) | (v >> 2);
    }
    for (int gy = 0; gy < 13; gy++)
    {
        for (int gx = 0; gx < 17; gx++)
        {
            int cx = gx * 8 - 4, cy = gy * 128 / 12 - 4;
            if (cx < 0) cx = 0;
            if (cx > 120) cx = 120;
            if (cy < 0) cy = 0;
            if (cy > 120) cy = 120;
            int r = 0, g = 0, b = 0;
            for (int j = 0; j < 8; j++)
            {
                const uint16_t *p = cover + (cy + j) * 128 + cx;
                for (int i = 0; i < 8; i++)
                {
                    r += p[i] & 31;
                    g += (p[i] >> 5) & 31;
                    b += (p[i] >> 10) & 31;
                }
            }
            // average (x 8 for 8 bit), then 30 % of it on top of half the theme color
            int v[3] = { r / 8, g / 8, b / 8 };
            for (int k = 0; k < 3; k++)
                bg_grid[gy][gx][k] = (int16_t)(v[k] * 3 / 10 + bgc[k] / 2);
        }
    }
    bg_keep_apart(cover);
}

// Rows y0..y1 of the grid stretched smoothly over the screen, with a little
// dithering: down the columns first, then along the row by adding a step.
// (At most 90 in 8 bit, so no clamping.)
static HOT void bg_rows_make(uint16_t *out, int y0, int y1)
{
    static const uint8_t bayer[4][4] = { { 0, 8, 2, 10 }, { 12, 4, 14, 6 }, { 3, 11, 1, 9 }, { 15, 7, 13, 5 } };
    for (int y = y0; y < y1; y++)
    {
        int gy = y >> 4, fy = y & 15;
        int col[17][3];
        for (int gx = 0; gx < 17; gx++)
            for (int k = 0; k < 3; k++)
                col[gx][k] = bg_grid[gy][gx][k] * (16 - fy) + bg_grid[gy + 1][gx][k] * fy;
        const uint8_t *d4 = bayer[y & 3];
        uint16_t *o = out + y * SCREEN_W;
        for (int gx = 0; gx < 16; gx++)
        {
            int r = col[gx][0] * 16, g = col[gx][1] * 16, b = col[gx][2] * 16;
            int dr = col[gx + 1][0] - col[gx][0], dg = col[gx + 1][1] - col[gx][1], db = col[gx + 1][2] - col[gx][2];
            for (int fx = 0; fx < 16; fx++)
            {
                int d = d4[fx & 3] >> 1;
                *o++ = (uint16_t)((((r >> 8) + d) >> 3) | ((((g >> 8) + d) >> 3) << 5)
                                  | ((((b >> 8) + d) >> 3) << 10) | 0x8000);
                r += dr;
                g += dg;
                b += db;
            }
        }
    }
}

// The average of two color pairs, rounded down per channel (equal colors stay equal).
#define AVG(x, y) (((x) & (y)) + ((((x) ^ (y)) & 0x7BDE7BDE) >> 1))

// dst = a with k quarters of b (b = NULL: the color pair bc), two pixels at a time
// (each k, and b or bc, its own loop: no choosing per pixel)
#define QUARTERS_LOOP(expr)                                     \
    do                                                          \
    {                                                           \
        if (b)                                                  \
            for (int i = 0; i < words; i++)                     \
            {                                                   \
                uint32_t x = a[i], y = b[i];                    \
                (void)x, (void)y;                               \
                dst[i] = (expr) | 0x80008000;                   \
            }                                                   \
        else                                                    \
            for (int i = 0; i < words; i++)                     \
            {                                                   \
                uint32_t x = a[i], y = bc;                      \
                (void)x, (void)y;                               \
                dst[i] = (expr) | 0x80008000;                   \
            }                                                   \
    } while (0)
static HOT void quarters(uint32_t *dst, const uint32_t *a, const uint32_t *b, uint32_t bc, int k, int words)
{
    if (k <= 0)
        QUARTERS_LOOP(x);
    else if (k == 1)
        QUARTERS_LOOP(AVG(x, AVG(x, y)));
    else if (k == 2)
        QUARTERS_LOOP(AVG(x, y));
    else if (k == 3)
        QUARTERS_LOOP(AVG(y, AVG(x, y)));
    else
        QUARTERS_LOOP(y);
}
#undef QUARTERS_LOOP

static void bg_swap(void)
{
    uint16_t *t = bg_cur;
    bg_cur = bg_new;
    bg_new = t;
    bg_track = bg_job;
    bg_job = LIB_NONE;
    bg_fading = false;
}

// How far the player layout is in, for the background and what's in the
// Next column (0 = browsing .. 256 = the player).
static int player_p2(void)
{
    return smooth256((app_slide_p256() - 102) * 256 / 154);
}

static bool bg_on(void)
{
    return !app.set.plain_bg && player_path() != NULL;
}

static int bg_fade_k(void)
{
    return bg_fading ? 1 + (int)(app.frame - bg_fade_from) * 3 / BG_FADE : 0;
}

// The background's work, every frame (not only when the top screen is drawn
// whole: that each frame while a new one was made and faded in cost as much as
// the rest of the screen): a new song's made a slice a frame, faded in once
// the covers have settled, in three steps. True: what it shows changed (a
// step of the fade, the new one in place), the top screen must be drawn whole.
static uint32_t bg_pal;                 // the theme it was made for
static int bg_drawn_k;                  // the fade's step last asked to be drawn (and drawn with)

bool ui_top_tick(void)
{
    if (!bg_on() || !bg_cur || !bg_new || bg_track == 0xFFFFFFFEu)
        return false;               // (none yet: made at once when drawn)
    if (bg_pal != palette_version())
    {
        // the theme changed: start over (made at once when drawn)
        bg_pal = palette_version();
        bg_track = 0xFFFFFFFEu;
        bg_job = LIB_NONE;
        bg_fading = false;
        return true;
    }
    int p2 = player_p2();
    uint32_t track = app_current_track();
    if (track == bg_track)
    {
        bg_job = LIB_NONE;          // back to the song it shows
        bg_fading = false;
    }
    else if (track != bg_job)
    {
        if (bg_fading)
            bg_swap();              // a fade still going: finish it at once
        bg_grid_from(live_cover());
        bg_job = track;
        bg_rows = 0;
    }
    else if (bg_rows < SCREEN_H)
    {
        int y1 = bg_rows + BG_SLICE > SCREEN_H ? SCREEN_H : bg_rows + BG_SLICE;
        bg_rows_make(bg_new, bg_rows, y1);
        bg_rows = y1;
    }
    else if (!bg_fading)
    {
        if (p2 <= 0)
            bg_swap();              // not on screen: no need to fade
        else if (!SA_PLAYER(app.sa_kind))
        {
            bg_fading = true;
            bg_fade_from = app.frame;
        }
    }
    else if (p2 <= 0 || bg_fade_k() >= 4)
        bg_swap();
    // (against the step last drawn, not the one at this tick's start: the step
    // moves on with the frames, between ticks; only its first and the new
    // background were drawn whole, the steps between only where the record
    // and the bars were drawn)
    int k = bg_fade_k();
    bool step = p2 > 0 && k != bg_drawn_k;
    bg_drawn_k = k;
    return step;
}

// Where an opaque cover is drawn over the background in this drawing: the
// background needn't be drawn there first (a third of the screen in the
// player; in its fade, each step's mixing). Set by ui_draw_top_screen.
static UiRect bg_hole;
bool ui_bg_hole_off;                    // (the tests: drawn without it, the same)
static void draw_background_bands(const uint16_t *from, int r0, int r1, int c0, int c1, bool hole, int hx0, int hx1,
                                  int hy0, int hy1, int k, int k2);

// The background for `words` words (two pixels each) from word `off` on.
static void bg_span(const uint16_t *from, int off, int words, int k, int k2)
{
    if (words <= 0)
        return;
    uint32_t *dst = (uint32_t *)(void *)T->px + off;
    const uint32_t *src = (const uint32_t *)(const void *)from + off;
    if (k > 0)
    {
        quarters(dst, src, (const uint32_t *)(const void *)bg_new + off, 0, k, words);
        src = dst;
    }
    if (k2 < 4)
        quarters(dst, src, NULL, C_BG | ((uint32_t)C_BG << 16), 4 - k2, words);
    else if (src != dst)
        memcpy(dst, src, (size_t)words * 4);
}

// Rows y0..y1, x c0..c1 (even): in one go if they're whole rows.
static void bg_band(const uint16_t *from, int y0, int y1, int c0, int c1, int k, int k2)
{
    if (c0 == 0 && c1 == SCREEN_W)
        bg_span(from, y0 * SCREEN_W / 2, (y1 - y0) * SCREEN_W / 2, k, k2);
    else
        for (int y = y0; y < y1; y++)
            bg_span(from, (y * SCREEN_W + c0) / 2, (c1 - c0) / 2, k, k2);
}

// The background of the top screen, as ui_top_tick has it. p2: how far the
// player layout is in (0..256).
static void draw_background(int p2)
{
    bool on = bg_on();
    if (on && !bg_cur)
    {
        bg_cur = malloc(SCREEN_W * SCREEN_H * 2);
        bg_new = malloc(SCREEN_W * SCREEN_H * 2);
    }
    // the hole, inside the cover (even x: drawn two pixels at a time)
    UiRect h = ui_bg_hole_off ? (UiRect){ 0, 0, 0, 0 } : bg_hole;
    int hx0 = (h.x0 + 1) & ~1, hx1 = h.x1 & ~1, hy0 = h.y0, hy1 = h.y1;
    hx0 = hx0 < 0 ? 0 : hx0;
    hx1 = hx1 > SCREEN_W ? SCREEN_W : hx1;
    hy0 = hy0 < 0 ? 0 : hy0;
    hy1 = hy1 > SCREEN_H ? SCREEN_H : hy1;
    bool hole = hx1 > hx0 && hy1 > hy0;
    // (the first quarter of the player sliding in: still the plain color)
    if (!on || !bg_cur || !bg_new || p2 * 4 < 256)
    {
        if (!hole)
            gfx_fill(T, 0, 0, SCREEN_W, SCREEN_H, C_BG);
        else
        {
            gfx_fill(T, 0, 0, SCREEN_W, hy0, C_BG);
            gfx_fill(T, 0, hy1, SCREEN_W, SCREEN_H - hy1, C_BG);
            gfx_fill(T, 0, hy0, hx0, hy1 - hy0, C_BG);
            gfx_fill(T, hx1, hy0, SCREEN_W - hx1, hy1 - hy0, C_BG);
        }
        return;
    }
    if (bg_track == 0xFFFFFFFEu)
    {
        // the first one (or the theme changed): made at once
        bg_grid_from(live_cover());
        bg_rows_make(bg_cur, 0, SCREEN_H);
        bg_track = app_current_track();
        bg_job = LIB_NONE;
        bg_fading = false;
        bg_pal = palette_version();
    }
    // only the part being drawn (gfx_limit: even x), whole rows in one go
    int r0 = T->cy0, r1 = T->cy1, c0 = T->cx0 & ~1, c1 = (T->cx1 + 1) & ~1;
    if (r1 <= r0 || c1 <= c0)
        return;
    // the fade's step the screen was last drawn whole with (ui_top_tick), not
    // the one the clock has now: a part drawn before the next whole drawing
    // (the bars) would show a step ahead of the rest
    int k = bg_fading ? bg_drawn_k : 0;
    // sliding in from the browser: from the plain color, in quarters
    int k2 = p2 >= 256 ? 4 : p2 * 4 / 256;
    draw_background_bands(bg_cur, r0, r1, c0, c1, hole, hx0, hx1, hy0, hy1, k, k2);
    T->dirty = true;
}

// draw_background's rows r0..r1, x c0..c1 from `from`, but for the hole.
static void draw_background_bands(const uint16_t *from, int r0, int r1, int c0, int c1, bool hole, int hx0, int hx1,
                                  int hy0, int hy1, int k, int k2)
{
    // the hole where it meets this part
    int y0 = hy0 > r0 ? hy0 : r0, y1 = hy1 < r1 ? hy1 : r1;
    int x0 = hx0 > c0 ? hx0 : c0, x1 = hx1 < c1 ? hx1 : c1;
    if (!hole || y1 <= y0 || x1 <= x0)
        bg_band(from, r0, r1, c0, c1, k, k2);
    else
    {
        bg_band(from, r0, y0, c0, c1, k, k2);
        bg_band(from, y0, y1, c0, x0, k, k2);
        bg_band(from, y0, y1, x1, c1, k, k2);
        bg_band(from, y1, r1, c0, c1, k, k2);
    }
}

static bool sheet_on_top(int *sy);
static bool draw_sheet_top(int sy);
static bool ui_draw_top_screen(void);

static bool draw_top(void);

bool ui_draw_top(void)
{
    T = gfx_canvas(SCREEN_TOP);
    moving_clear(SCREEN_TOP);
    if (app.debug_at == DEBUG_TOP)
    {
        debug_draw(T);
        return true;
    }
    mq_begin(SCREEN_TOP, T);
    bool anim = draw_top();
    mq_end(SCREEN_TOP, T);
    return anim;
}

static bool draw_top(void)
{
    if (T->limited && mq_in_place(SCREEN_TOP, T))
        return false;               // only scrolling text moved there
    if (T->limited && rec_part.x1 > rec_part.x0 && T->lx0 == rec_part.x0 && T->ly0 == rec_part.y0
        && T->lx1 == rec_part.x1 && T->ly1 == rec_part.y1)
    {
        // only the record turned there: its marks again, in place (nothing else moves in its part)
        gfx_unclip(T);
        vinyl_marks(T->px, rec_cx, rec_cy, T->cx0, T->cy0, rec_clip_x1 < T->cx1 ? rec_clip_x1 : T->cx1, T->cy1,
                    app.vinyl_rot / 3, rec_clip_x1, v_ring, v_ring_n);
        T->dirty = true;
        if (app.vinyl_speed > 0)
            record_part();
        return false;
    }
    if (T->limited && viz_part.x1 > viz_part.x0 && T->lx0 == viz_part.x0 && T->ly0 == viz_part.y0
        && T->lx1 == viz_part.x1 && T->ly1 == viz_part.y1)
    {
        viz_in_place();
        return false;
    }
    if (!T->limited)
    {
        // drawn whole: they say again if the record turns, the bars move
        rec_part = (UiRect){ 0, 0, 0, 0 };
        viz_part = (UiRect){ 0, 0, 0, 0 };
    }
    gfx_unclip(T);
    int sy;
    bool sheet = sheet_on_top(&sy);
    if (sheet && sy <= SHEET_Y)
    {
        // typing: the results cover the top screen
        header();
        return draw_sheet_top(sy);
    }
    bool anim = ui_draw_top_screen();
    if (sheet)
        anim |= draw_sheet_top(sy);
    return anim;
}

static bool ui_draw_top_screen(void)
{
    uint32_t t = app.frame - app.text_t0;      // the song's texts start scrolling from their start
    int p = app_slide_p256();
    int p1 = smooth256(p * 256 / 154);
    int p2 = player_p2();
    int cover_x = 8 + 56 * p1 / 256;
    // the opaque cover over the background: the biggest one of a song change,
    // the one underneath on the browser's stack, else the one in its place
    if (SA_PLAYER(app.sa_kind) && p2 >= 256)
    {
        ScCovers sc;
        sc_covers(&sc);
        int lw = (sc.ax + 128 < SCREEN_W ? sc.ax + 128 : SCREEN_W) - (sc.ax > 0 ? sc.ax : 0);
        int gw = (sc.gx + sc.gs < SCREEN_W ? sc.gx + sc.gs : SCREEN_W) - (sc.gx > 0 ? sc.gx : 0);
        int la = sc.a < 256 && lw > 0 ? lw * 128 : 0;           // as much of each as is on the screen
        int ga = sa_u() >= 0 && gw > 0 ? gw * sc.gs : 0;
        if (la > 0 && la >= ga)
            bg_hole = (UiRect){ (int16_t)sc.ax, 24, (int16_t)(sc.ax + 128), 152 };
        else if (ga > 0)
            bg_hole = (UiRect){ (int16_t)sc.gx, (int16_t)sc.gy, (int16_t)(sc.gx + sc.gs), (int16_t)(sc.gy + sc.gs) };
        else
            bg_hole = (UiRect){ 0, 0, 0, 0 };
    }
    else if (SA_STACK(app.sa_kind) && p == 0)
        bg_hole = (UiRect){ 8, 24, 136, 152 };
    else
        bg_hole = (UiRect){ (int16_t)cover_x, 24, (int16_t)(cover_x + 128), 152 };
    draw_background(p2);
    bg_hole = (UiRect){ 0, 0, 0, 0 };
    header();
    bool playing = player_state() == PLAYER_PLAYING;
    // the record and the visualizer move while playing; the rest only if text scrolls
    bool anim = app.slide > 0 && app.slide < SLIDE_TICKS;

    SongText st;
    song_text(app_current_track(), &st);
    const uint16_t *cover = player_cover();
    int text_alpha = 256;

    viz_tick(playing, p2);
    if (SA_PLAYER(app.sa_kind) && p2 >= 256)
    {
        draw_viz(256);
        draw_song_change(t);
        song_change_parts();
        return false;
    }
    if (p2 > 0)
    {
        // paused or stopped: the bars fall back down
        draw_viz(p2);
        // rolls out (turning with the distance) when the player slides in
        int travel = 40 * (256 - p2) / 256, vcx, vcy;
        rec_at(cover_x, travel, p2, &vcx, &vcy);
        draw_vinyl(vcx, vcy, cover_x, app.vinyl_rot / 3 + travel * 955 / 1000);
        if (p2 < 256 && (playing || app.vinyl_speed > 0 || viz_falling))
            anim = true;
        else if (p2 >= 256)
        {
            // only they move: the bars their part, in place; the record turning, its marks in place
            if (playing || viz_falling)
            {
                if (!T->limited)
                    viz_part = (UiRect){ 0, VIZ_Y, VIZ_X1, VIZ_Y + VIZ_BANDS * 6 };
                if (viz_part.x1 > viz_part.x0)
                    moving_put(SCREEN_TOP, viz_part.x0, viz_part.y0, viz_part.x1, viz_part.y1, true);
                else
                    moving_add(SCREEN_TOP, 0, VIZ_Y, VIZ_X1, VIZ_Y + VIZ_BANDS * 6);
            }
            rec_cx = vcx;
            rec_cy = vcy;
            rec_clip_x1 = cover_x;
            if (app.vinyl_speed > 0)
                record_part();
        }
    }
    if (SA_STACK(app.sa_kind) && p == 0)
    {
        // browse mode: covers on a stack, one put on or lifted off to the left
        int q = clamp256(app.sa_t * 256 / SA_STACK_TICKS);
        bool put = app.sa_kind == SA_PUT;
        const uint16_t *under = put ? app.sa_cover : live_cover();
        const uint16_t *moving = put ? live_cover() : app.sa_cover;
        int mx = put ? -128 + 136 * ease_out(q) / 256 : 8 - 136 * ease_in(q) / 256;
        gfx_blit(T, 8, 24, 128, 128, under);
        gfx_blit(T, mx, 24, 128, 128, moving);
        // the old text fades out, the new one fades in
        if (q < 128)
        {
            if (app.sa_a != LIB_NONE)
                song_text(app.sa_a, &st);
            else
                memset(&st, 0, sizeof(st));
            text_alpha = 256 - 2 * q;
        }
        else
            text_alpha = 2 * q - 256;
        song_change_parts();
    }
    else
        gfx_blit(T, cover_x, 24, 128, 128, cover ? cover : default_cover);

    anim |= top_text_column(144 + 112 * p1 / 256, &st, t, text_alpha);
    if (p2 > 0)
        anim |= top_next_column(200 + 64 * (256 - p2) / 256, t);
    top_progress(162 + 40 * p1 / 256);
    if (p2 > 0 && player_path() != NULL)
    {
        char line[260];
        if (st.album[0] && lib_loaded() && app_current_track() != LIB_NONE && lib_track(app_current_track())->year)
            snprintf(line, sizeof(line), "%s · %d", st.album, lib_track(app_current_track())->year);
        else
            snprintf(line, sizeof(line), "%s", st.album);
        anim |= marquee1(T, 8, 164 + 32 * (256 - p2) / 256, 240, line, C_DIM, t, true);
    }
    return anim;
}

// ------------------------------------------------------------ bottom: browser panel

static int tab_progress(void);

// Their pink when the browser is oy down: in the player the tabs just wait,
// their pink fades to gray as it slides down.
static uint16_t tabs_accent(int oy)
{
    // in 8 steps: the strip drawn again only then while the browser slides
    int k = (clamp256(oy * 256 / PANEL_DOWN) + 16) & ~31;
    return gfx_mix(C_DIM, C_ACC, k > 256 ? 256 : k);
}

// The tabs at y, colored as with the browser fade_oy down.
static void draw_tabs_at(int oy, int fade_oy)
{
    gfx_fill(B, 0, oy, SCREEN_W, TAB_H, C_PANEL);
    static const uint8_t names[TAB_COUNT] = { S_TAB_ARTIST, S_TAB_ALBUM, S_TAB_TITLE, S_NONE, S_NONE };
    uint16_t acc = tabs_accent(fade_oy);
    // the highlight glides from the old tab to the new one
    int hx = tab_x[app.tab], hw = tab_x[app.tab + 1] - hx;
    if (app.tab_anim > 0 && app.tab_prev != app.tab)
    {
        int q = tab_progress();
        int px = tab_x[app.tab_prev], pw = tab_x[app.tab_prev + 1] - px;
        hx = px + (hx - px) * q / 256;
        hw = pw + (hw - pw) * q / 256;
    }
    gfx_fill(B, hx, oy, hw, TAB_H, C_BG);
    gfx_fill(B, hx, oy, hw, 2, acc);
    for (int i = 0; i < TAB_COUNT; i++)
    {
        int x = tab_x[i], w = tab_x[i + 1] - x;
        bool act = (int)app.tab == i;
        if (i)
            gfx_fill(B, x, oy + 3, 1, 14, C_LINE);
        char label[200];
        label[0] = 0;
        if (i == TAB_ARTIST && app.artist >= 0)
        {
            Item it = { ITEM_ARTIST, (uint32_t)app.artist };
            ui_item_label(&it, label, sizeof(label));
        }
        if (i == TAB_ALBUM && app.album != LIB_NONE)
            snprintf(label, sizeof(label), "%s", lib_value(lib_album(app.album)->name));
        if (label[0])
        {
            // the tab shows the choice; the small × clears it
            font_draw(B, x + 4, oy + 2, w - 18, label, act ? C_TEXT : acc);
            text(B, x + w - 12, oy + 2, "×", C_DIM);
        }
        else if (i == TAB_FOLDER)
            icon(B, x + (w - 16) / 2, oy + 2, 0x1F5C0, act ? C_TEXT : C_DIM);
        else if (i == TAB_SEARCH)
            icon(B, x + (w - 16) / 2, oy + 2, 0x1F50D, act ? C_TEXT : C_DIM);
        else
        {
            const char *name = txt(names[i]);
            text(B, x + (w - font_text_width(name)) / 2, oy + 2, name, act ? C_TEXT : C_DIM);
        }
    }
}

static void draw_tabs(int oy)
{
    draw_tabs_at(oy, oy);
}

static void scrollbar(int y0, int rows, int first, int total, bool active)
{
    gfx_fill(B, SCROLL_X, y0, SCREEN_W - SCROLL_X, rows * ROW_H, C_PANEL);
    if (total <= 0)
        return;
    int h = rows * ROW_H;
    int th = total > rows ? h * rows / total : h;
    if (th < 12)
        th = 12;
    int ty = y0 + (total > rows ? (h - th) * first / (total - rows) : 0);
    gfx_fill(B, SCROLL_X + 3, ty, 6, th, active ? C_ACC : C_ACC_DIM);
}

static bool track_marked(uint32_t t)
{
    return app.added && (app.added[t >> 3] & (1 << (t & 7)));
}

static bool item_playing(const Item *it)
{
    uint32_t cur = app_current_track();
    if (cur == LIB_NONE)
        return false;
    switch (it->kind)
    {
    case ITEM_TRACK: return it->id == cur;
    case ITEM_ALBUM: return lib_track(cur)->album == it->id;
    case ITEM_ARTIST: return lib_track_in_group(cur, (int)it->id);
    default: return false;
    }
}

static void centered(Canvas *c, int y, const char *s, uint16_t color)
{
    int w = font_text_width(s);
    text(c, (SCREEN_W - w) / 2, y, s, color);
}

static bool draw_search_page(int oy);

static bool draw_list(int oy)
{
    bool anim = false;
    int y0 = oy + LIST_Y;
    if (!lib_loaded())
    {
        gfx_fill(B, 0, y0, SCREEN_W, ROWS * ROW_H, C_BG);
        static const uint8_t why[] = { S_LIB_MISSING, S_LIB_MISSING, S_LIB_DAMAGED, S_LIB_TOO_BIG, S_LIB_VERSION,
                                       S_LIB_NO_FOLDER };
        int e = app.lib_error >= 0 && app.lib_error < (int)sizeof(why) ? app.lib_error : 0;
        centered(B, y0 + 16, txt(why[e]), C_TEXT);
        // how to get music onto the card, or where else it is
        centered(B, y0 + 48, txt(S_RUN_DSCONV), C_DIM);
        centered(B, y0 + 64, "alya-bangers-dsconv.", C_DIM);
        centered(B, y0 + 96, txt(S_PICK_MUSIC_HINT), C_DIM);
        centered(B, y0 + 112, txt(S_PICK_MUSIC_WHERE), C_DIM);
        return false;
    }
    if (app.tab == TAB_SEARCH)
        return draw_search_page(oy);
    bool numbers = app.tab == TAB_TITLE && (app.album != LIB_NONE || app.add_mode);
    // a playlist's song held and moved: the others close up, a gap where it lands
    bool dragging = app.pl_drag_from >= 0 && app.pl_drag_to != app.pl_drag_from;
    for (int r = 0; r < ROWS; r++)
    {
        int i = app.scroll + r;
        int y = y0 + r * ROW_H;
        if (r == 0)
        {
            // all row backgrounds first (the stripes go with the rows when the
            // list scrolls), then the highlight gliding to the selection
            for (int k = 0; k < ROWS; k++)
                gfx_fill(B, 0, y0 + k * ROW_H, SCROLL_X, ROW_H, (app.scroll + k) % 2 ? C_ZEBRA : C_BG);
            if (app.sel >= 0 && app.sel < app.n_items && !dragging)
                highlight(0, y0 + app.sel_vis, SCROLL_X, ROW_H, y0, y0 + ROWS * ROW_H, C_SEL);
        }
        if (dragging)
        {
            if (i == app.pl_drag_to)
                continue;
            int k = i > app.pl_drag_to ? i - 1 : i;
            i = k >= app.pl_drag_from ? k + 1 : k;
        }
        bool sel = i == app.sel && i < app.n_items && !dragging;
        if (i >= app.n_items || !gfx_rows_seen(B, y, y + ROW_H))
            continue;               // (only some rows drawn again: the others stay)
        const Item *it = &app.items[i];
        char label[256], meta[16];
        ui_item_label(it, label, sizeof(label));
        item_meta(it, meta, sizeof(meta));
        bool playing = item_playing(it);
        int x = 4;
        if (numbers)
        {
            if (it->kind == ITEM_TRACK && track_marked(it->id))
                text(B, 8, y, "+", C_ACC);
            else if (app.album != LIB_NONE)
            {
                const LibTrack *tr = lib_track(it->id);
                row_number(y, tr->track ? tr->track : i + 1, C_DIM);
            }
            x = 28;
        }
        if (it->kind == ITEM_FOLDER || it->kind == ITEM_UP || it->kind == ITEM_PLAYLISTS || it->kind == ITEM_PLAYLIST
            || it->kind == ITEM_SMART)
        {
            uint32_t ic = it->kind == ITEM_FOLDER ? 0x1F5C0 : (it->kind == ITEM_UP ? 0x2B9D : 0x1F3B5);   // 🗀 ⮝ 🎵
            if (it->kind == ITEM_SMART)
                ic = smart_icon(it->id);        // ★ 🔥 🕒 💤 ✨ 📅
            icon(B, x - 2, y, ic, it->kind == ITEM_SMART ? C_ACC : C_DIM);
            x += 18;
        }
        int mw = 0;
        if (meta[0])
        {
            mw = font_text_width(meta);
            text_r(B, 240, y, meta, playing ? C_ACC : C_DIM);
        }
        int w = 240 - x - (meta[0] ? mw + 8 : 0);
        uint16_t col = playing ? C_ACC : (it->kind == ITEM_UP ? C_DIM : C_TEXT);
        if (sel || app.set.scroll_all)
        {
            uint32_t t = sel ? app.frame - app.sel_frame : app.frame;
            anim |= marquee1(B, x, y, w, label, col, t, false);
        }
        else
            font_draw(B, x, y, w, label, col);
    }
    scrollbar(y0, ROWS, app.scroll, app.n_items, app.scroll_drag);
    if (app.pl_drag_from >= 0 && app.pl_drag_to >= app.scroll && app.pl_drag_to < app.scroll + ROWS)
    {
        // the song held, lifted, where it would land
        int y = y0 + (app.pl_drag_to - app.scroll) * ROW_H - 1;
        uint32_t t = app.items[app.pl_drag_from].id;
        char title[200], dur[16];
        gfx_fill(B, 2, y, SCROLL_X - 4, 18, C_PANEL);
        gfx_rect(B, 2, y, SCROLL_X - 4, 18, C_ACC);
        icon(B, 4, y + 1, 0x21C5, C_ACC);       // ⇅
        track_title(t, title, sizeof(title));
        mmss(dur, sizeof(dur), lib_track(t)->duration_ms);
        text_r(B, 238, y + 1, dur, C_DIM);
        font_draw(B, 24, y + 1, 238 - 24 - font_text_width(dur) - 8, title, C_TEXT);
    }

    if (app.scroll_drag && app.n_items > 0)
    {
        // big first letter of the top row next to the stylus
        char label[256], first[8];
        ui_item_label(&app.items[app.scroll], label, sizeof(label));
        const char *p = label;
        uint32_t cp = utf8_next(&p);
        if (cp >= 'a' && cp <= 'z')
            cp -= 32;
        utf8_put(first, cp ? cp : ' ');
        int h = ROWS * ROW_H;
        int th = app.n_items > ROWS ? h * ROWS / app.n_items : h;
        if (th < 12) th = 12;
        int ty = y0 + (app.n_items > ROWS ? (h - th) * app.scroll / (app.n_items - ROWS) : 0);
        int by = ty + th / 2 - 20;
        if (by < oy + 22) by = oy + 22;
        if (by > oy + 120) by = oy + 120;
        gfx_fill(B, LETTER_X, by, 48, 40, C_PANEL);
        gfx_rect(B, LETTER_X, by, 48, 40, C_ACC);
        int lw = font_text_width(first) * 2;
        font_draw_ex(B, LETTER_X + 24 - lw / 2, by + 4, 0, SCREEN_W, first, C_TEXT, -1, 2);
    }
    return anim;
}

// ---- sideways slide between lists

#define LIST_PX (SCREEN_W * ROWS * ROW_H)
static uint16_t old_list[LIST_PX];
static uint16_t new_list[LIST_PX];

static bool hs_tabs_on(void);
static void compose_lists(uint16_t *area);

void ui_capture_list(void)
{
    Canvas *c = gfx_canvas(SCREEN_BOTTOM);
    if (hs_tabs_on())
        compose_lists(c->px + LIST_Y * SCREEN_W);   // what shows: the hardware slides them (not drawn on the canvas)
    memcpy(old_list, c->px + LIST_Y * SCREEN_W, sizeof(old_list));
}

static int tab_progress(void)
{
    // ease out: fast at first, settling at the end
    int p = (TAB_TICKS - app.tab_anim) * 256 / TAB_TICKS;
    return 256 - (256 - p) * (256 - p) / 256;
}

// The new list (new_list) and the old one where the slide has them, into area.
static void compose_lists(uint16_t *area)
{
    int off = app.tab_dir * (SCREEN_W - SCREEN_W * tab_progress() / 256);  // new list's x
    int old_off = off - app.tab_dir * SCREEN_W;
    // new list at x = off, old list at x = old_off; each is one piece per row
    int nx0 = off < 0 ? 0 : off, nx1 = off < 0 ? SCREEN_W + off : SCREEN_W;
    int ox0 = old_off < 0 ? 0 : old_off, ox1 = old_off < 0 ? SCREEN_W + old_off : SCREEN_W;
    for (int y = 0; y < ROWS * ROW_H; y++)
    {
        uint16_t *d = area + y * SCREEN_W;
        const uint16_t *n = new_list + y * SCREEN_W, *o = old_list + y * SCREEN_W;
        if (nx1 > nx0)
            memcpy(d + nx0, n + (nx0 - off), (nx1 - nx0) * 2);
        if (ox1 > ox0)
            memcpy(d + ox0, o + (ox0 - old_off), (ox1 - ox0) * 2);
    }
}

// The list area holds the new list; shift it in and the old one out.
static void slide_lists(int oy)
{
    if (app.tab_anim <= 0 || oy != 0)
        return;
    uint16_t *area = B->px + LIST_Y * SCREEN_W;
    memcpy(new_list, area, sizeof(new_list));
    compose_lists(area);
    B->dirty = true;
}

static void pill(int cx, int y, uint32_t cp, bool lit)
{
    gfx_round_fill(B, cx - 20, y + 4, 40, 20, 6, lit ? C_DIM : C_LINE);
    icon(B, cx - 8, y + 6, cp, C_TEXT);
}

// A button lit up by the stylus (and shortly after the tap).
static bool lit(int id)
{
    return app.press_id == id && (app.press_down || app.frame < app.press_until);
}

// Where each button's light goes, as last drawn on the bottom screen itself
// (not into a slide drawn elsewhere first): its light going out, only that is
// drawn again.
static UiRect btn_box[BTN_COUNT];

static void lit_box(int cx, int cy, int w, int h, int id)
{
    if (B == gfx_canvas(SCREEN_BOTTOM) && id > BTN_NONE && id < BTN_COUNT)
        btn_box[id] = (UiRect){ (int16_t)(cx - w / 2), (int16_t)(cy - h / 2), (int16_t)(cx - w / 2 + w),
                                (int16_t)(cy - h / 2 + h) };
    if (lit(id))
        gfx_round_fill(B, cx - w / 2, cy - h / 2, w, h, 6, C_LINE);
}

bool ui_button_box(int id, UiRect *r)
{
    if (id <= BTN_NONE || id >= BTN_COUNT || btn_box[id].x1 <= btn_box[id].x0)
        return false;
    *r = btn_box[id];
    return true;
}

typedef struct { int x, y; } Pt;

static Pt lerp_pt(Pt a, Pt b, int t)
{
    return (Pt){ a.x + (b.x - a.x) * t / 256, a.y + (b.y - a.y) * t / 256 };
}

static void quad(Pt a, Pt b, Pt c, Pt d, uint16_t col)
{
    gfx_triangle(B, a.x, a.y, b.x, b.y, c.x, c.y, col);
    gfx_triangle(B, a.x, a.y, c.x, c.y, d.x, d.y, col);
}

// Play triangle (t = 0) turning into the pause bars (t = 256): each bar comes
// from one half of the triangle. Pause: bars x l0..l1 and r0..r1, half height
// h. Play: from pl to the tip pt, half height ph.
static void play_pause(int cy, int l0, int l1, int r0, int r1, int h, int pl, int pt, int ph, int t, uint16_t col)
{
    if (t >= 256)
    {
        gfx_fill(B, l0, cy - h, l1 - l0 + 1, 2 * h + 1, col);
        gfx_fill(B, r0, cy - h, r1 - r0 + 1, 2 * h + 1, col);
        return;
    }
    if (t <= 0)
    {
        gfx_arrow(B, pl, cy, ph, pt - pl, 1, col);
        return;
    }
    int xs = (pl + pt) / 2, hs = ph / 2;
    quad(lerp_pt((Pt){ pl, cy - ph }, (Pt){ l0, cy - h }, t), lerp_pt((Pt){ xs, cy - hs }, (Pt){ l1, cy - h }, t),
         lerp_pt((Pt){ xs, cy + hs }, (Pt){ l1, cy + h }, t), lerp_pt((Pt){ pl, cy + ph }, (Pt){ l0, cy + h }, t), col);
    quad(lerp_pt((Pt){ xs, cy - hs }, (Pt){ r0, cy - h }, t), lerp_pt((Pt){ pt, cy }, (Pt){ r1, cy - h }, t),
         lerp_pt((Pt){ pt, cy }, (Pt){ r1, cy + h }, t), lerp_pt((Pt){ xs, cy + hs }, (Pt){ r0, cy + h }, t), col);
}

static int pp_shape(void)
{
    return smooth256(app.pp_t * 256 / PP_TICKS);
}

// A colour's brightness as the eye sees it, 0 .. 1000.
static int luminance(uint16_t c)
{
    static const uint16_t lin[32] = {   // (i / 31) ^ 2.2, in thousandths
        0, 1, 2, 6, 11, 18, 27, 38, 51, 66, 83, 102, 124, 148, 174, 202,
        233, 267, 302, 341, 381, 425, 470, 519, 569, 623, 679, 738, 799, 864, 930, 1000 };
    return (2126 * lin[c & 31] + 7152 * lin[(c >> 5) & 31] + 722 * lin[(c >> 10) & 31]) / 10000;
}

// Contrast of two colours, x 100 (100: none .. 2100: black and white).
static int contrast(uint16_t a, uint16_t b)
{
    int la = luminance(a), lb = luminance(b);
    return la > lb ? (la + 50) * 100 / (lb + 50) : (lb + 50) * 100 / (la + 50);
}

// The player's play / pause button. On the accent colour the symbol is cut
// out of it: the background colour, unless that's too close to the accent
// (under 3 : 1), then the text colour, then black or white. On a pride flag
// (Settings › Theme › Pride) it's white with a dark edge, which shows on
// every stripe.
static uint16_t pride_px[49 * 49];
static int pride_cached = -1;

static void play_button(int cy)
{
    if (B == gfx_canvas(SCREEN_BOTTOM))
        btn_box[BTN_PPLAY] = (UiRect){ 128 - 25, (int16_t)(cy - 25), 128 + 26, (int16_t)(cy + 26) };   // (the morph: main.c)
    bool pressed = lit(BTN_PPLAY);
    int flag = app.set.pride;
    if (flag != PRIDE_NONE)
    {
        if (pride_cached != flag)
        {
            // the disc once, from the flag; 0 outside it
            for (int y = 0; y < 49; y++)
                for (int x = 0; x < 49; x++)
                {
                    int dx = x - 24, dy = y - 24;
                    pride_px[y * 49 + x] = dx * dx + dy * dy <= 24 * 24 + 24 ? pride_color(flag, x, y, 49, 49) : 0;
                }
            pride_cached = flag;
        }
        for (int y = 0; y < 49; y++)
        {
            int yy = cy - 24 + y;
            if (yy < B->cy0 || yy >= B->cy1)
                continue;
            uint16_t *row = B->px + yy * SCREEN_W;
            for (int x = 0; x < 49; x++)
            {
                uint16_t p = pride_px[y * 49 + x];
                int xx = 128 - 24 + x;
                if (p && xx >= B->cx0 && xx < B->cx1)
                    row[xx] = pressed ? gfx_mix(p, COLOR(31, 31, 31) | 0x8000, 90) : p;
            }
        }
        B->dirty = true;
    }
    else
        gfx_disc(B, 128, cy, 24, pressed ? gfx_mix(C_ACC, C_TEXT, 160) : C_ACC);
    const uint16_t white = COLOR(31, 31, 31) | 0x8000;
    int t = pp_shape();
    if (flag == PRIDE_NONE)
    {
        uint16_t ink = contrast(C_BG, C_ACC) >= 300 ? C_BG
                       : contrast(C_TEXT, C_ACC) >= 300 ? C_TEXT
                       : luminance(C_ACC) > 180 ? (COLOR(1, 1, 2) | 0x8000) : white;
        play_pause(cy, 120, 125, 131, 136, 9, 122, 138, 10, t, ink);
        return;
    }
    {
        uint16_t e = luminance(C_BG) < 120 ? C_BG : COLOR(1, 1, 2) | 0x8000;     // dark, whatever the theme
        static const int8_t off[8][2] = { { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 }, { -1, -1 }, { 1, -1 }, { -1, 1 }, { 1, 1 } };
        for (int k = 0; k < 8; k++)
        {
            int ox = off[k][0];
            play_pause(cy + off[k][1], 120 + ox, 125 + ox, 131 + ox, 136 + ox, 9, 122 + ox, 138 + ox, 10, t, e);
        }
    }
    play_pause(cy, 120, 125, 131, 136, 9, 122, 138, 10, t, white);
}

static void draw_bar(int oy)
{
    int y = oy + BAR_Y;
    gfx_fill(B, 0, y, SCREEN_W, 28, C_PANEL);
    gfx_fill(B, 0, y, SCREEN_W, 1, C_LINE);
    lit_box(16, y + 14, 28, 20, BTN_PLAY);
    play_pause(y + 14, 13, 14, 17, 18, 5, 12, 20, 5, pp_shape(), C_TEXT);
    if (app_can_next())
        lit_box(48, y + 14, 28, 20, BTN_NEXT);
    icon(B, 40, y + 5, 0x23ED, app_can_next() ? C_TEXT : C_FAINT);     // its glyph sits 1 px low
    if (app.add_mode)
        gfx_round_fill(B, 66, y + 4, 28, 20, 6, lit(BTN_ADD) ? gfx_mix(C_ACC, C_TEXT, 160) : C_ACC);
    else
        lit_box(80, y + 14, 28, 20, BTN_ADD);
    icon(B, 72, y + 6, 0xE000, app.add_mode ? C_BG : C_TEXT);
    pill(128, y, 0x2B9F, lit(BTN_DOWN));
    bool sort_open = app.overlay == OV_SORT;
    if (sort_open)
        gfx_fill(B, 160, y + 1, 32, 27, C_BG);
    lit_box(176, y + 14, 28, 20, BTN_SORT);
    icon(B, 168, y + 6, 0x21C5, sort_open ? C_ACC : C_TEXT);
    // the sun shows the level: circle, sun, half full, full (DS Lite levels 2..5)
    int level = app.set.brightness < 2 ? 2 : (app.set.brightness > 5 ? 5 : app.set.brightness);
    lit_box(208, y + 14, 28, 20, BTN_BRIGHT);
    icon(B, 200, y + 6, 0xE001 + (level - 2), C_TEXT);
    lit_box(240, y + 14, 28, 20, BTN_SETTINGS);
    icon(B, 232, y + 6, 0x22EE, C_TEXT);
}

// ---- menus slide up when they open and down when they close: a menu is drawn
// into a scratch screen, then its rows are copied onto the real one, moved down

static uint16_t scratch_px[SCREEN_W * SCREEN_H] __attribute__((aligned(4)));
static Canvas scratch = { .px = scratch_px, .dirty = true, .cx1 = SCREEN_W, .cy1 = SCREEN_H };

static int ov_progress(void)
{
    return ease_out(clamp256(app.ov_t * 256 / OV_TICKS));
}

static bool shifted(bool (*fn)(int), int arg, int x0, int y0, int x1, int y1, int dy, int clip_y1)
{
    Canvas *real = B;
    B = &scratch;
    gfx_unclip(B);
    bool a = fn(arg);
    B = real;
    if (x0 < 0) x0 = 0;
    if (x1 > SCREEN_W) x1 = SCREEN_W;
    for (int y = y0 < 0 ? 0 : y0; y < y1 && y < SCREEN_H; y++)
    {
        int ty = y + dy;
        if (ty < real->cy0 || ty >= clip_y1 || ty >= real->cy1)
            continue;
        memcpy(real->px + ty * SCREEN_W + x0, scratch_px + y * SCREEN_W + x0, (x1 - x0) * 2);
    }
    real->dirty = true;
    return a;
}

// ------------------------------------------------------------ dropdowns

static bool theme_is(const Theme *a, const Theme *b);

// The sleep timer's choices: Off, 15 min … 90 min, End of this song.
static void sleep_choice_name(int i, char *buf, int size)
{
    if (i == 0)
        snprintf(buf, size, "%s", txt(S_OFF));
    else if (i == SLEEP_SONG)
        snprintf(buf, size, "%s", txt(S_SLEEP_SONG));
    else
        snprintf(buf, size, txt(S_MINUTES), sleep_minutes[i]);
}
static const uint8_t sort_titles[SORT_SLOTS + 1] = { S_SORT_ARTISTS, S_SORT_ALBUMS, S_SORT_SONGS, S_SORT_SONGS,
                                                     S_SORT_FOLDERS, S_SORT_SONGS };

// Under a row, else over it, else (no room either way) at the bottom.
static int dd_under(int row_y, int row_h, int h, int bottom)
{
    if (row_y + row_h + h <= bottom)
        return row_y + row_h;
    return row_y - h >= 0 ? row_y - h : bottom - h;
}

// The settings row a setting's choices hang from, and how wide they are.
static void choice_box(Dropdown *d)
{
    const SetItem *it = ui_set_item(app.set_page, app.choice_row);
    int w = font_text_width(txt(it->label)) + 16;
    for (int i = 0; i < d->n; i++)
    {
        int ow = 24 + font_text_width(ui_choice_name(it->id, i)) + 8;
        w = ow > w ? ow : w;
    }
    d->x1 = 248;
    d->x0 = d->x1 - w < 8 ? 8 : d->x1 - w;
    int row_y = ui_set_row_y(app.set_page, app.choice_row) - ui_set_scroll(app.set_page);
    d->y0 = dd_under(row_y, ui_set_row_h(app.set_page, app.choice_row), DD_H(d->rows), SCREEN_H);
}

bool ui_dropdown(DdKind kind, Dropdown *d)
{
    *d = (Dropdown){ .kind = kind, .from = BAR_Y };
    switch (kind)
    {
    case DD_SORT:           // rises from behind the bar
        d->n = d->rows = ui_sort_option_count(ui_sort_slot());
        d->x0 = 96, d->x1 = 248, d->y0 = BAR_Y - DD_H(d->rows);
        return true;
    case DD_ROWMENU:            // a row's: at the row
        if (app.menu_item < 0 || app.menu_item >= app.n_items)
            return false;
        d->n = d->rows = app_row_count(app.menu_item);
        d->x0 = 88, d->x1 = 240;
        d->y0 = ui_rowmenu_y(list_y() + (app.menu_item - app.scroll) * ROW_H);
        return true;
    case DD_PL_ADD:         // New playlist, then the playlists
        d->n = 1 + pl_count(), d->rows = PLADD_ROWS;
        d->x0 = PLADD_X0, d->x1 = PLADD_X1, d->y0 = BAR_Y - PLADD_H;
        d->scroll = &app.pl_scroll;
        return true;
    case DD_IM:             // the keyboard's input: rises from the screen's bottom
        d->n = d->rows = IM_COUNT;
        d->x0 = 4, d->x1 = 180, d->y0 = ui_im_menu_y(), d->from = SCREEN_H;
        return true;
    case DD_PRESETS:        // out of their button
        d->n = d->rows = THEME_PRESETS;
        d->x0 = PRESET_X0, d->x1 = PRESET_X1, d->y0 = PRESET_Y, d->from = THEME_PRESETS_Y - 4;
        d->fixed = true;
        return true;
    case DD_PRIDE:
        d->n = PRIDE_COUNT, d->rows = PRIDE_ROWS;
        d->x0 = PRIDE_X0, d->x1 = PRIDE_X1, d->y0 = PRIDE_Y, d->from = THEME_PRIDE_Y - 4;
        d->scroll = &app.pride_scroll;
        d->fixed = true;
        return true;
    case DD_SLEEP:          // the sleep timer: over the player, rising from behind the tabs
    {
        d->n = d->rows = SLEEP_CHOICES;
        int w = font_text_width(txt(S_SLEEP)) + 16;
        for (int i = 0; i < SLEEP_CHOICES; i++)
        {
            char nm[48];
            sleep_choice_name(i, nm, sizeof(nm));
            int ow = 24 + font_text_width(nm) + 8;
            w = ow > w ? ow : w;
        }
        d->x1 = HOLD_X1;
        d->x0 = d->x1 - w < 8 ? 8 : d->x1 - w;
        d->y0 = PANEL_DOWN - DD_H(d->rows);
        d->from = PANEL_DOWN;
        return true;
    }
    case DD_CHOICE:         // a setting's: at its row
        if (app.choice_row < 0 || app.choice_row >= ui_set_count(app.set_page))
            return false;
        d->n = d->rows = ui_choice_count(ui_set_item(app.set_page, app.choice_row)->id);
        if (d->n <= 0)
            return false;
        d->from = SCREEN_H;
        choice_box(d);
        return true;
    default: return false;
    }
}

int ui_dd_at(const Dropdown *d, int x, int y)
{
    int r0 = d->y0 + 20;
    if (x < d->x0 || x >= d->x1 || y < d->y0 || y >= d->y0 + DD_H(d->rows))
        return DD_AT_OUT;
    if (d->n > d->rows && x >= d->x1 - DD_BAR_W && y >= r0 && y < r0 + DD_ROW * d->rows)
        return DD_AT_BAR;
    if (y < r0 || y >= r0 + DD_ROW * d->rows)
        return DD_AT_BOX;
    int i = (d->scroll ? *d->scroll : 0) + (y - r0) / DD_ROW;
    return i < d->n ? i : DD_AT_BOX;
}

static void dd_title(const Dropdown *d, char *buf, int size)
{
    switch (d->kind)
    {
    case DD_SORT: snprintf(buf, size, "%s", txt(sort_titles[ui_sort_slot()])); break;
    case DD_ROWMENU: ui_item_label(&app.items[app.menu_item], buf, size); break;
    case DD_PL_ADD: snprintf(buf, size, "%s", txt(S_ADD_TO_PL)); break;
    case DD_IM: snprintf(buf, size, "%s", txt(S_INPUT)); break;
    case DD_PRESETS: snprintf(buf, size, "%s", txt(S_PRESETS)); break;
    case DD_PRIDE: snprintf(buf, size, "%s", txt(S_PRIDE_WHERE)); break;
    case DD_CHOICE: snprintf(buf, size, "%s", txt(ui_set_item(app.set_page, app.choice_row)->label)); break;
    case DD_SLEEP: snprintf(buf, size, "%s", txt(S_SLEEP)); break;
    default: buf[0] = 0; break;
    }
}

// One of the choices, the one in use marked: ● and ○.
static void dd_choice_row(int x0, int y, const char *name, bool cur)
{
    icon(B, x0 + 4, y, cur ? 0x25CF : 0x25CB, cur ? C_ACC : C_DIM);
    text(B, x0 + 24, y, name, C_TEXT);
}

// Option i at y; the row ends at x1 (the scroll bar's left, if it has one).
static void dd_row(const Dropdown *d, int i, int x0, int y, int x1)
{
    switch (d->kind)
    {
    case DD_SORT:
        dd_choice_row(x0, y, ui_sort_option(ui_sort_slot(), i), *app_sort_of(ui_sort_slot()) == i);
        break;
    case DD_CHOICE:
    {
        int id = ui_set_item(app.set_page, app.choice_row)->id;
        dd_choice_row(x0, y, ui_choice_name(id, i), ui_choice_cur(id) == i);
        break;
    }
    case DD_SLEEP:
    {
        char nm[48];
        sleep_choice_name(i, nm, sizeof(nm));
        dd_choice_row(x0, y, nm, app.sleep == i);
        break;
    }
    case DD_ROWMENU:
    {
        // play, next, to the queue; then to a playlist, out of the playlist, renaming or deleting it
        static const uint32_t icons[3] = { 0x25B6, 0x21B3, '+' };
        static const uint16_t names[3] = { S_PLAY_NOW, S_PLAY_NEXT, S_ADD_QUEUE };
        uint32_t ic = i < 3 ? icons[i] : 0;
        uint16_t nm = i < 3 ? names[i] : S_NONE;
        if (i >= 3)
        {
            int a = app_row_action(app.menu_item, i);
            ic = a == ROWX_ADD ? 0x1F3B5 : (a == ROWX_RENAME ? 0x1F589 : 0xD7);   // 🎵 🖉 ×
            nm = a == ROWX_ADD ? S_ADD_TO_PL : (a == ROWX_REMOVE ? S_PL_REMOVE : (a == ROWX_RENAME ? S_PL_RENAME : S_EQ_DELETE));
        }
        icon(B, x0 + 4, y, ic, C_ACC);
        text(B, x0 + 24, y, txt(nm), C_TEXT);
        break;
    }
    case DD_PL_ADD:
    {
        if (i == 0)
        {
            icon(B, x0 + 4, y, '+', C_ACC);
            text(B, x0 + 24, y, txt(S_PL_NEW), C_ACC);
            break;
        }
        char c[12];
        snprintf(c, sizeof(c), "%d", pl_size(i - 1));
        int cw = font_text_width(c);
        text_r(B, x1 - 6, y, c, C_DIM);
        icon(B, x0 + 4, y, 0x1F3B5, C_DIM);
        font_draw(B, x0 + 24, y, x1 - x0 - 36 - cw, pl_name(i - 1), C_TEXT);
        break;
    }
    case DD_IM:
    {
        bool cur = i == app.im;
        font_draw_ex(B, x0 + 8, y, 0, SCREEN_W, kb_im_label(i), cur ? C_ACC : C_TEXT, i == IM_KANA, 1);
        text(B, x0 + 48, y, txt(S_IM_LATIN + i), cur ? C_TEXT : C_DIM);
        break;
    }
    case DD_PRESETS:
    {
        // its three colours, its name
        const Theme *t = &theme_presets[i].theme;
        const uint16_t sw[3] = { t->bg, t->text, t->acc };
        for (int k = 0; k < 3; k++)
        {
            gfx_fill(B, x0 + 8 + k * 11, y + 3, 10, 10, COLOR(16, 16, 18));
            gfx_fill(B, x0 + 9 + k * 11, y + 4, 8, 8, sw[k] | 0x8000);
        }
        text(B, x0 + 46, y, txt(theme_presets[i].name), COLOR(31, 31, 31));
        if (theme_is(t, &app.theme))
            text_r(B, x1 - 6, y, "•", COLOR(31, 31, 31));
        break;
    }
    case DD_PRIDE:
        // a small flag, its name (none: the accent colour)
        if (i == PRIDE_NONE)
            gfx_fill(B, x0 + 8, y + 3, 18, 11, C_ACC);
        else
            for (int yy = 0; yy < 11; yy++)
                for (int xx = 0; xx < 18; xx++)
                    gfx_fill(B, x0 + 8 + xx, y + 3 + yy, 1, 1, pride_color(i, xx, yy, 18, 11));
        text(B, x0 + 32, y, txt(i == PRIDE_NONE ? S_PRIDE_NONE : S_FLAG_RAINBOW + i - 1), COLOR(31, 31, 31));
        if (i == app.set.pride)
            text_r(B, x1 - 6, y, "•", COLOR(31, 31, 31));
        break;
    default: break;
    }
}

// A dropdown, moved right by dx and down by oy; p: how far it has risen (0 .. 256).
static bool hs_dd_on(DdKind k);

static void dd_draw(const Dropdown *d, int dx, int oy, int p)
{
    if (hs_dd_on(d->kind))
        return;                 // it's in the layer over the screen: the hardware moves it
    const int c0 = B->cx0, c1 = B->cy0, c2 = B->cx1, c3 = B->cy1;
    int x0 = d->x0 + dx, x1 = d->x1 + dx, h = DD_H(d->rows), from = oy + d->from;
    int y0 = oy + d->y0 + (d->from - d->y0) * (256 - p) / 256;
    bool bar = d->n > d->rows;
    int rx1 = bar ? x1 - DD_BAR_W : x1;
    int r0 = y0 + 20, r1 = r0 + DD_ROW * d->rows;
    uint16_t panel = d->fixed ? COLOR(5, 5, 6) : C_PANEL, edge = d->fixed ? COLOR(20, 20, 22) : C_ACC;
    uint16_t dim = d->fixed ? COLOR(18, 18, 20) : C_DIM, sel = d->fixed ? COLOR(11, 11, 13) : C_SEL;
#define DD_CLIP(a, b, c, e) gfx_clip(B, (a) > c0 ? (a) : c0, (b) > c1 ? (b) : c1, (c) < c2 ? (c) : c2, (e) < c3 ? (e) : c3)
    DD_CLIP(x0, y0, x1, from);          // cut where it rises from
    gfx_fill(B, x0, y0, x1 - x0, h, panel);
    gfx_rect(B, x0, y0, x1 - x0, h, edge);
    char title[256];
    dd_title(d, title, sizeof(title));
    font_draw(B, x0 + 8, y0 + 2, x1 - x0 - 16, title, dim);
    int first = d->scroll ? *d->scroll : 0;
    DD_CLIP(x0 + 1, r0, rx1, r1 < from ? r1 : from);
    if (app.menu_sel >= 0)
        gfx_fill(B, x0 + 1, r0 + app.menu_vis, rx1 - x0 - (bar ? 1 : 2), DD_ROW, sel);
    for (int r = 0; r < d->rows && first + r < d->n; r++)
        dd_row(d, first + r, x0, r0 + r * DD_ROW, rx1);
    if (bar)
    {
        // the scroll bar of the lists
        DD_CLIP(rx1, r0, x1, from);
        int th = DD_ROW * d->rows, kh = th * d->rows / d->n, max = d->n - d->rows;
        gfx_fill(B, rx1, r0, DD_BAR_W - 1, th, d->fixed ? COLOR(9, 9, 10) : C_BG);
        uint16_t knob = app.dd_bar_drag ? (d->fixed ? COLOR(31, 31, 31) : C_ACC) : (d->fixed ? dim : C_ACC_DIM);
        gfx_fill(B, rx1 + 3, r0 + (th - kh) * first / max, 6, kh, knob);
    }
#undef DD_CLIP
    gfx_clip(B, c0, c1, c2, c3);
}

// The menu that's an overlay of the browser (sort, a row's, Add to playlist, the input).
static bool dd_overlay(int oy)
{
    static const DdKind of[] = { [OV_SORT] = DD_SORT, [OV_ROWMENU] = DD_ROWMENU, [OV_PL_ADD] = DD_PL_ADD,
                                 [OV_IM] = DD_IM };
    Dropdown d;
    if ((int)app.ov_vis >= (int)(sizeof(of) / sizeof(of[0])) || of[app.ov_vis] == DD_NONE
        || !ui_dropdown(of[app.ov_vis], &d))
        return false;
    int p = ov_progress();
    dd_draw(&d, 0, oy, p);
    return p < 256 && !hs_dd_on(d.kind);
}

// One that rises in the settings (Presets, Pride, a setting's choices): t of OV_TICKS.
static void dd_rising(DdKind kind, int dx, int t)
{
    Dropdown d;
    if (t > 0 && ui_dropdown(kind, &d))
        dd_draw(&d, dx, 0, ease_out(clamp256(t * 256 / OV_TICKS)));
}

int ui_rowmenu_y(int row_y)
{
    return dd_under(row_y, ROW_H, DD_H(app_row_count(app.menu_item)), BAR_Y);
}

#define SETTINGS_TOAST  168     // over the settings: at the bottom of the screen
#define LIST_TOAST      140     // over the lists: its bottom 4 px above the bar
// over the player: over the tabs under it (not the song's title), as far from
// the screen's bottom as the lists' is from the bar
#define PLAYER_TOAST    (SCREEN_H - (BAR_Y - (LIST_TOAST + 20)) - 20)

// The toast, its top edge at y. Over a list it leaves the scroll bar free,
// over the player it's in the middle.
static bool hs_drawing;         // drawing into the layer over the bottom screen: no toasts there

static bool draw_toast_at(int x, int y)
{
    if (app.frame >= app.toast_until || !app.toast[0] || hs_drawing)
        return false;
    gfx_fill(B, x, y, 228, 20, C_PANEL);
    gfx_rect(B, x, y, 228, 20, C_ACC);
    marquee1(B, x + 8, y + 2, TOAST_W, app.toast, C_TEXT, app.frame - app.toast_from, false);
    return true;
}

static bool draw_toast(int y) { return draw_toast_at(8, y); }

// "Delete …?" for a playlist, like the equalizer's.
static void draw_pl_ask(int oy)
{
    int x = PLASK_X, y = oy + PLASK_Y, w = PLASK_W, h = 20 + 2 * ROW_H + 4;
    gfx_fill(B, x, y, w, h, C_ACC);
    gfx_fill(B, x + 1, y + 1, w - 2, h - 2, C_PANEL);
    char q[96];
    snprintf(q, sizeof(q), txt(S_EQ_ASK), pl_name((int)app.pl_item.id));
    font_draw(B, x + 6, y + 2, w - 12, q, C_DIM);
    for (int i = 0; i < 2; i++)
    {
        int ry = y + 20 + i * ROW_H;
        bool hi = app.eq_ask_sel == i;
        if (hi)
            gfx_fill(B, x + 1, ry, w - 2, ROW_H, C_SEL);
        char a[48];
        snprintf(a, sizeof(a), "%s %s", i ? "‹" : "×", txt(i ? S_EQ_KEEP : S_EQ_DELETE));
        text(B, x + 6, ry, a, hi ? C_ACC : C_TEXT);
    }
}

// ------------------------------------------------------------ search (🔍)

static int ease_io(int q)
{
    q = clamp256(q);
    return q * q * (768 - 2 * q) / 65536;
}

static uint16_t key_fill(bool fn)
{
    return gfx_mix(C_TEXT, C_BG, fn ? 28 : 50);
}

// A rounded box with an outline.
static void round_box(Canvas *c, int x, int y, int w, int h, int r, uint16_t fill, uint16_t line)
{
    gfx_round_fill(c, x, y, w, h, r, line);
    gfx_round_fill(c, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 1, fill);
}

// Where the results' top edge is, in one tall picture of both screens (the
// bottom screen starts at SCREEN_H + HINGE): on the top screen while typing,
// in the list under the filters otherwise, moving with the keyboard.
static int sheet_y(void)
{
    int kp = app.tab == TAB_SEARCH ? ease_io(app.kb_t * 256 / KB_TICKS) : 256;
    int up = SCREEN_H - (SCREEN_H - SHEET_Y) * ease_io(app.sheet_t * 256 / SHEET_TICKS) / 256;
    int down = SCREEN_H + HINGE + SEARCH_LIST_Y;
    return down + (up - down) * kp / 256;
}

static void draw_field(int oy)
{
    int y = oy + FIELD_Y;
    bool typing = app.tab == TAB_SEARCH && app.kb_up;
    round_box(B, 4, y, 248, 20, 4, C_ZEBRA, typing ? C_ACC : C_LINE);
    int right = app.query[0] ? 228 : 246;
    int tw = font_text_width(app.query);
    int x = 10 + (tw > right - 16 ? right - 16 - tw : 0);     // long: its end shows
    gfx_clip(B, 6, y, right, y + 20);
    if (app.query[0])
        text(B, x, y + 2, app.query, C_TEXT);
    else
        text(B, 14, y + 2, txt(S_SEARCH_HINT), C_FAINT);     // after the cursor
    if (typing && (app.frame / 15) % 2 == 0)
        gfx_fill(B, (app.query[0] ? x + tw : 10) + 1, y + 3, 2, 14, C_ACC);
    gfx_clip(B, 0, oy, SCREEN_W, SCREEN_H);
    if (app.query[0])
        text(B, 236, y + 2, "×", C_DIM);
}

int ui_chip_full_w(int kind)
{
    char label[96];
    search_chip_label(&app.sf, kind, label, sizeof(label));
    int tw = font_text_width(label);
    return (tw > 96 ? 96 : tw) + 28;
}

static int plus_chip_w(int x)
{
    int w = font_text_width(txt(S_FILTER)) + 12;
    return x + w <= 252 ? w : 20;       // no room: just "+"
}

int ui_chip_at(int x, int y, bool *on_x)
{
    *on_x = false;
    if (y < CHIPS_Y - 2 || y >= CHIPS_Y + 20)
        return -1;
    int cx = 4;
    for (int k = 0; k < F_COUNT; k++)
    {
        int w = app.chip_w[k];
        if (w <= 0)
            continue;
        if (x >= cx && x < cx + w + 2)
        {
            *on_x = x >= cx + w - 20;
            return k;
        }
        cx += w + 4;
    }
    return x >= cx - 2 && x < cx + plus_chip_w(cx) + 4 ? F_COUNT : -1;
}

static void draw_chips(int oy)
{
    int y = oy + CHIPS_Y, x = 4;
    for (int k = 0; k < F_COUNT; k++)
    {
        int w = app.chip_w[k];
        if (w <= 0)
            continue;
        gfx_round_fill(B, x, y, w, 18, 8, C_SEL);
        if (search_filter_on(&app.sf, k) && w >= ui_chip_full_w(k) - 1)
        {
            char label[96];
            search_chip_label(&app.sf, k, label, sizeof(label));
            font_draw(B, x + 7, y + 1, w - 28, label, C_TEXT);
            text(B, x + w - 15, y + 1, "×", C_DIM);
        }
        x += w + 4;
    }
    int w = plus_chip_w(x);
    bool open = app.overlay == OV_FILTER;
    const char *s = w > 20 ? txt(S_FILTER) : "+";
    if (open)
        gfx_round_fill(B, x, y, w, 18, 8, C_ACC);
    else
        round_box(B, x, y, w, 18, 8, C_BG, C_LINE);
    text(B, x + 6, y + 1, s, open ? C_BG : C_DIM);
}

// ---- result rows (on either screen)

static void search_meta(const Item *it, char *buf, int size)
{
    buf[0] = 0;
    if (it->kind == ITEM_ARTIST)
        snprintf(buf, size, "%d", lib_group_size((int)it->id));
    else if (it->kind == ITEM_ALBUM)
        snprintf(buf, size, "%s", lib_value(lib_album(it->id)->artist));
    else if (it->kind == ITEM_TRACK)
        artists_of(it->id, buf, size);
}

// Byte offset of the n-th character.
static int char_at(const char *s, int n)
{
    const char *p = s;
    for (int i = 0; i < n && *p; i++)
        utf8_next(&p);
    return (int)(p - s);
}

// Pieces of text in w pixels, cut with "…" if they don't fit.
static void pieces_fit(Canvas *c, int x, int y, int w, const char *const *s, const uint16_t *col, int n)
{
    char all[600];
    all[0] = 0;
    for (int i = 0; i < n; i++)
        strncat(all, s[i], sizeof(all) - strlen(all) - 1);
    int jp = font_has_kana(all);
    if (font_text_width(all) <= w)
    {
        int pen = x;
        for (int i = 0; i < n; i++)
            pen += font_draw_ex(c, pen, y, x, x + w, s[i], col[i], jp, 1);
        return;
    }
    // the whole in the first colour with "…", then the other pieces over it up to the "…"
    int drawn = font_draw(c, x, y, w, all, col[0]);
    int cut = x + drawn - font_text_width("…");
    int pen = x;
    for (int i = 0; i < n; i++)
    {
        if (i > 0 && col[i] != col[0])
            font_draw_ex(c, pen, y, x, cut, s[i], col[i], jp, 1);
        pen += font_text_width(s[i]);
    }
}

static bool result_row(Canvas *c, int y, int i, int right, bool sel)
{
    const Item *it = &app.items[i];
    const SearchMark *m = &app.marks[i];
    if (it->kind == ITEM_HEADER)
    {
        static const uint8_t names[3] = { S_SEC_ARTISTS, S_SEC_ALBUMS, S_SEC_SONGS };
        char n[12], name[64];
        snprintf(n, sizeof(n), "%u", (unsigned)m->count);
        if (it->id >= SEC_TAG)
            search_tag_name((int)(it->id - SEC_TAG), name, sizeof(name));
        else
            snprintf(name, sizeof(name), "%s", txt(names[it->id < 3 ? it->id : 2]));
        text(c, 4, y, name, C_DIM);
        text_r(c, right, y, n, C_DIM);
        gfx_fill(c, 4, y + 15, right - 4, 1, C_LINE);
        return false;
    }
    static char name[256], meta[200];
    ui_item_label(it, name, sizeof(name));
    if (it->kind == ITEM_TAG)
        snprintf(meta, sizeof(meta), "%u", (unsigned)m->count);     // its songs
    else
        search_meta(it, meta, sizeof(meta));
    bool playing = item_playing(it);
    int mw = 0;
    if (meta[0])
    {
        mw = font_text_width(meta);
        if (mw > 104)
            mw = 104;
        font_draw(c, right - mw, y, mw, meta, playing ? C_ACC : C_DIM);
    }
    int w = right - 4 - (meta[0] ? mw + 8 : 0);
    // the name (then the reading it was found by, dim), the match in the accent colour
    uint16_t base = playing ? C_ACC : C_TEXT;
    const char *reading = search_reading(it, m->via);
    const char *where = reading ? reading : name;
    uint16_t rest_col = reading ? C_DIM : base;
    int a = char_at(where, m->start), b = char_at(where, m->start + m->len);
    static char p0[300], p1[256], p2[256], p3[256];
    const char *pieces[4];
    uint16_t cols[4];
    int n = 0;
    if (reading)
    {
        snprintf(p0, sizeof(p0), "%s  ", name);
        pieces[n] = p0, cols[n++] = base;
    }
    snprintf(p1, sizeof(p1), "%.*s", a, where);
    pieces[n] = p1, cols[n++] = rest_col;
    snprintf(p2, sizeof(p2), "%.*s", b - a, where + a);
    pieces[n] = p2, cols[n++] = m->len ? C_ACC : rest_col;
    snprintf(p3, sizeof(p3), "%s", where + b);
    pieces[n] = p3, cols[n++] = rest_col;
    if (sel || app.set.scroll_all)
        return marquee(c, 4, y, w, pieces, cols, n, sel ? app.frame - app.sel_frame : app.frame, false);
    pieces_fit(c, 4, y, w, pieces, cols, n);
    return false;
}

// The results as a sheet with its top at y: rows from app.scroll, drawn
// only between clip0 and clip1. hl: the selection highlight shows.
static bool draw_sheet(Canvas *c, int y, int clip0, int clip1, int right, bool hl)
{
    int bottom = y + (SCREEN_H - SHEET_Y);
    if (bottom > clip1) bottom = clip1;
    int top = y > clip0 ? y : clip0;
    if (top >= bottom)
        return false;
    gfx_clip(c, 0, top, SCREEN_W, bottom);
    gfx_fill(c, 0, top, SCREEN_W, bottom - top, C_BG);
    bool anim = false;
    int rows = (bottom - y + ROW_H - 1) / ROW_H;
    int w = right == 240 ? SCROLL_X : SCREEN_W;
    for (int k = 0; k < rows; k++)
    {
        int i = app.scroll + k;
        if (i < app.n_items && app.items[i].kind != ITEM_HEADER)
            gfx_fill(c, 0, y + k * ROW_H, w, ROW_H, i % 2 ? C_ZEBRA : C_BG);
    }
    if (hl && app.sel >= 0 && app.sel < app.n_items)
        gfx_fill(c, 0, y + app.sel_vis, w, ROW_H, C_SEL);
    for (int k = 0; k < rows; k++)
    {
        int i = app.scroll + k;
        if (i >= app.n_items)
            break;
        anim |= result_row(c, y + k * ROW_H, i, right, hl && i == app.sel);
    }
    if (app.n_items == 0 && (app.query[0] || search_songs_filtered(&app.sf)))
    {
        const char *s = txt(S_NO_RESULTS);
        font_draw_ex(c, (SCREEN_W - font_text_width(s)) / 2, y + 24, 0, SCREEN_W, s, C_DIM, -1, 1);
    }
    gfx_unclip(c);
    return anim;
}

// Top screen: the results while typing (or on their way down).
static bool draw_sheet_top(int sy)
{
    return draw_sheet(T, sy, SHEET_Y, SCREEN_H, 252, app.sel_on || !app.kb_up);
}

static bool sheet_on_top(int *sy)
{
    if (app.player_mode || app.slide > 0 || (app.tab != TAB_SEARCH && app.sheet_t == 0))
        return false;
    *sy = sheet_y();
    return *sy < SCREEN_H;
}

// The search page under the tabs: the query, the filters, and (keyboard
// down) the results.
static bool draw_search_page(int oy)
{
    gfx_fill(B, 0, oy + TAB_H, SCREEN_W, BAR_Y - TAB_H, C_BG);
    draw_field(oy);
    draw_chips(oy);
    if (app.kb_t > 0)
        return false;
    int y0 = oy + SEARCH_LIST_Y;
    bool anim = draw_sheet(B, y0, y0, y0 + SEARCH_ROWS * ROW_H, 240, true);
    gfx_clip(B, 0, oy, SCREEN_W, SCREEN_H);
    scrollbar(y0, SEARCH_ROWS, app.scroll, app.n_items, app.scroll_drag);
    return anim;
}

// ---- keyboards

static void key_label(const Key *k, int im, char *buf)
{
    static const char *const kana[3] = { "゛", "゜", "小" };
    switch (k->kind)
    {
    case K_CHAR: buf[utf8_put(buf, k->cp)] = 0; break;
    case K_SPACE: strcpy(buf, txt(S_SPACE)); break;
    case K_IM: strcpy(buf, kb_im_label(im)); break;
    case K_NUM: strcpy(buf, "123"); break;
    case K_KANA: strcpy(buf, kana[k->cp < 3 ? k->cp : 0]); break;
    default: buf[0] = 0; break;
    }
}

static void draw_key(int x, int y, const Key *k, bool lit, int im)
{
    if (k->kind == K_DONE && app.ov_vis == OV_EQ_NAME)
    {
        // naming a profile: OK saves it (once it has a name)
        bool ok = app.eq_name[0] != 0;
        gfx_round_fill(B, x, y, k->w, k->h, 3, ok ? (lit ? gfx_mix(C_ACC, C_TEXT, 160) : C_ACC) : key_fill(true));
        const char *l = txt(S_EQ_OK);
        text(B, x + (k->w - font_text_width(l)) / 2, y + (k->h - 16) / 2, l, ok ? C_BG : C_FAINT);
        return;
    }
    gfx_round_fill(B, x, y, k->w, k->h, 3, lit ? C_ACC : key_fill(k->fn));
    uint16_t col = lit ? C_BG : (k->fn ? C_DIM : C_TEXT);
    uint32_t sym = k->kind == K_SHIFT ? 0x21E7 : (k->kind == K_BACK ? 0x232B : (k->kind == K_DONE ? 0x2B9F : 0));
    if (sym)
    {
        icon(B, x + (k->w - 16) / 2, y + (k->h - 16) / 2, sym, col);
        return;
    }
    char label[48];
    key_label(k, im, label);
    int jp = im == IM_KANA ? 1 : -1;
    int tw = font_text_width(label);
    font_draw_ex(B, x + (k->w - tw) / 2, y + (k->h - 16) / 2, x, x + k->w, label, col, jp, 1);
}

static void draw_layout(int dx, int y0, int im, bool current)
{
    Key keys[KB_MAX_KEYS];
    bool num = current && app.kb_num;
    int n = kb_layout(im, num, app.set.keyboard, current && app.shift && !num, keys);
    for (int i = 0; i < n; i++)
    {
        const Key *k = &keys[i];
        int x = dx + k->x;
        if (x + k->w <= 0 || x >= SCREEN_W)
            continue;
        bool lit = current && (i == app.key_down || i == app.acc_key
                               || (i == app.key_flash && app.frame < app.key_flash_until)
                               || (k->kind == K_SHIFT && app.shift) || (k->kind == K_NUM && app.kb_num));
        draw_key(x, y0 + k->y, k, lit, im);
    }
}

// A held letter: its other forms in a row above it.
static void draw_forms(int y0)
{
    Key keys[KB_MAX_KEYS];
    int n = kb_layout(app.im, app.kb_num, app.set.keyboard, app.shift && !app.kb_num, keys);
    if (app.acc_key < 0 || app.acc_key >= n)
        return;
    const Key *k = &keys[app.acc_key];
    const char *f = letter_forms(cp_lower(k->cp));
    if (f == NULL)
        return;
    uint32_t forms[12];
    int nf = 0;
    while (nf < 12 && (forms[nf] = utf8_next(&f)) != 0)
    {
        if (app.shift)
            forms[nf] = cp_upper(forms[nf]);
        nf++;
    }
    int bx, by, bw;
    kb_forms_box(k, nf, &bx, &by, &bw);
    int g = ease_out(clamp256(app.acc_t * 256 / ACC_TICKS));
    int w = k->w + (bw - k->w) * g / 256;
    int x0 = k->x + k->w / 2 - w / 2;
    if (x0 > SCREEN_W - 2 - w) x0 = SCREEN_W - 2 - w;
    if (x0 < 2) x0 = 2;
    gfx_unclip(B);
    round_box(B, x0, y0 + by, w, 32, 4, C_PANEL, C_ACC);
    if (g < 256)
        return;
    for (int i = 0; i < nf; i++)
        gfx_round_fill(B, bx + 2 + i * 25, y0 + by + 2, 23, 27, 3, key_fill(false));
    int hi = -1;
    if (app.acc_sel >= 0)
    {
        gfx_round_fill(B, app.acc_vis, y0 + by + 2, 23, 27, 3, C_ACC);
        hi = (app.acc_vis - bx - 2 + 12) / 25;
    }
    for (int i = 0; i < nf; i++)
    {
        char s[8];
        s[utf8_put(s, forms[i])] = 0;
        int tw = font_text_width(s);
        text(B, bx + 2 + i * 25 + (23 - tw) / 2, y0 + by + 7, s, i == hi ? C_BG : C_TEXT);
    }
}

static bool draw_keys(int kb_y, bool settled);
static bool hs_kb_on(void);

// Over the page and the bar: the results moving between the screens, the keyboard.
static bool search_layers(int oy)
{
    if (app.kb_t <= 0 || oy != 0 || hs_kb_on())
        return false;               // (the keys moved by the hardware: in its layer)
    int kb_y = SCREEN_H - (SCREEN_H - KB_Y) * ease_io(app.kb_t * 256 / KB_TICKS) / 256;
    bool anim = false;
    if (app.kb_t < KB_TICKS && app.n_items > 0)
    {
        // results on their way between the screens: over the query and the
        // filters, under the tabs (they stay put), the bar and the keyboard
        int sy = sheet_y() - (SCREEN_H + HINGE);
        draw_sheet(B, sy, TAB_H, kb_y < BAR_Y ? kb_y : BAR_Y, 240, !app.kb_up || app.sel_on);
    }
    if (app.kb_t < KB_TICKS)
        anim = true;
    return draw_keys(kb_y, app.kb_t == KB_TICKS) || anim;
}

// The keys at kb_y: the layout (pushed out by another while switching) and,
// once in place, a held letter's other forms.
static bool draw_keys(int kb_y, bool settled)
{
    bool anim = false;
    gfx_clip(B, 0, kb_y, SCREEN_W, SCREEN_H);
    gfx_fill(B, 0, kb_y, SCREEN_W, SCREEN_H - kb_y, C_BG);
    if (app.im_t > 0)
    {
        // another input method: the new keys push the old ones out to the left
        int p = ease_io((IM_TICKS - app.im_t) * 256 / IM_TICKS);
        int off = SCREEN_W * p / 256;
        draw_layout(-off, kb_y, app.im_from, false);
        draw_layout(SCREEN_W - off, kb_y, app.im, true);
        anim = true;
    }
    else
        draw_layout(0, kb_y, app.im, true);
    gfx_unclip(B);
    if (app.acc_key >= 0 && settled)
    {
        draw_forms(kb_y);
        anim |= app.acc_t < ACC_TICKS;
    }
    return anim;
}

// ---- menus: input methods, filters

int ui_im_menu_y(void)
{
    return 161 - (20 + 16 * IM_COUNT + 4) - 2;
}

static const uint8_t filter_names[FM_COUNT] = { S_SEARCH_IN, S_TAGS, S_INFO_RATING, S_INFO_YEAR, S_PLAYED, S_FOLDER };

// The filters (kind -1), the tags (F_TAGS) or a filter's choices, with the left edge at dx.
static void filter_page(int kind, int dx, int oy)
{
    int y0 = oy + FMENU_Y;
    int x0 = dx < 0 ? 0 : dx, x1 = dx + SCREEN_W > SCREEN_W ? SCREEN_W : dx + SCREEN_W;
    if (x1 <= x0)
        return;
    gfx_clip(B, x0, y0, x1, SCREEN_H);
    gfx_fill(B, dx, y0, SCREEN_W, SCREEN_H - FMENU_Y, C_PANEL);
    gfx_rect(B, dx, y0, SCREEN_W, SCREEN_H - FMENU_Y, C_ACC);
    bool active = kind == app.fpage;
    int r0 = y0 + 20;
    if (kind < 0)
    {
        text(B, dx + 8, y0 + 2, txt(S_ADD_FILTER), C_DIM);
        if (active && app.menu_sel >= 0)
            highlight(dx + 1, r0 + app.menu_vis, SCREEN_W - 2, 16, r0, r0 + 16 * FMENU_ROWS, C_SEL);
        for (int r = 0; r < FM_COUNT; r++)
        {
            int y = r0 + r * 16, k = search_menu_kind(r);
            text(B, dx + 8, y, txt(filter_names[r]), C_TEXT);
            if (k == F_IN || search_filter_on(&app.sf, k))
            {
                char v[96];
                search_chip_label(&app.sf, k, v, sizeof(v));
                int vw = font_text_width(v);
                if (vw > 120) vw = 120;
                font_draw(B, dx + SCREEN_W - 8 - vw, y, vw, v, C_ACC);
            }
            else
                text_r(B, dx + SCREEN_W - 8, y, "›", C_DIM);
        }
    }
    else
    {
        // "‹ Tags", "‹ Genre", "‹ Rating", ...
        char title[96], name[64];
        if (F_IS_TAG(kind))
            search_tag_name(app.fkey, name, sizeof(name));
        else
            snprintf(name, sizeof(name), "%s", txt(filter_names[search_menu_row(kind)]));
        snprintf(title, sizeof(title), "‹ %s", name);
        text(B, dx + 8, y0 + 2, title, C_DIM);
        if (active && app.menu_sel >= 0)
            highlight(dx + 1, r0 + app.menu_vis, SCREEN_W - 2, 16, r0, r0 + 16 * FMENU_ROWS, C_SEL);
        const SearchOpt *opts = kind == F_TAGS ? app.tkeys : app.fopts;
        int n = kind == F_TAGS ? app.n_tkeys : app.n_fopts;
        int scroll = kind == F_TAGS ? app.tscroll : app.fscroll;
        for (int r = 0; r < FMENU_ROWS; r++)
        {
            int i = scroll + r;
            if (i >= n)
                break;
            int y = r0 + r * 16;
            char label[96], count[12];
            search_option_label(kind, opts[i].value, label, sizeof(label));
            snprintf(count, sizeof(count), "%d", opts[i].count);
            int cw = font_text_width(count);
            text_r(B, dx + SCREEN_W - 12, y, count, C_DIM);
            bool on = search_option_on(&app.sf, kind, app.fkey, opts[i].value);
            font_draw(B, dx + 8, y, SCREEN_W - 28 - cw, label, on ? C_ACC : C_TEXT);
        }
        if (n > FMENU_ROWS)
        {
            // where in the choices this is
            int h = 16 * FMENU_ROWS, th = h * FMENU_ROWS / n;
            int ty = r0 + (h - th) * scroll / (n - FMENU_ROWS);
            gfx_fill(B, dx + SCREEN_W - 5, ty, 2, th, C_ACC_DIM);
        }
        if (n == 0)
            text(B, dx + 8, r0, "–", C_DIM);
    }
    gfx_clip(B, 0, oy, SCREEN_W, SCREEN_H);
}

static bool draw_filter_menu(int oy)
{
    // a filter's choices push the list out to the left (and back)
    int q = ease_out(clamp256(app.fpage_t * 256 / TAB_TICKS));
    int dx = SCREEN_W - SCREEN_W * q / 256;
    if (dx > 0)
        filter_page(app.fbase, dx - SCREEN_W, oy);
    if (dx < SCREEN_W && app.fkind >= 0)
        filter_page(app.fkind, dx, oy);
    return app.fpage_t > 0 && app.fpage_t < TAB_TICKS;
}

static bool w_filter(int oy) { return draw_filter_menu(oy); }

static bool filter_menu_moving(int oy)
{
    int p = ov_progress();
    if (p >= 256)
        return draw_filter_menu(oy);
    shifted(w_filter, oy, 0, oy + FMENU_Y, SCREEN_W, oy + SCREEN_H, (SCREEN_H - FMENU_Y) * (256 - p) / 256, SCREEN_H);
    return true;
}

static bool draw_panel(int oy)
{
    gfx_clip(B, 0, oy, SCREEN_W, SCREEN_H);
    if (gfx_rows_seen(B, oy, oy + TAB_H))
        draw_tabs(oy);
    bool anim = false;
    if (oy < SCREEN_H - TAB_H)
    {
        if (!hs_tabs_on())
        {
            anim |= draw_list(oy);
            slide_lists(oy);
            anim |= app.tab_anim > 0;
        }
        draw_bar(oy);
        if (app.tab == TAB_SEARCH)
            anim |= search_layers(oy);
        anim |= dd_overlay(oy);         // sort, a row's, Add to playlist, the input
        if (app.ov_vis == OV_PL_ASK)
            draw_pl_ask(oy);
        if (app.ov_vis == OV_FILTER)
            anim |= filter_menu_moving(oy);
        if (oy < PANEL_DOWN / 2)
            anim |= draw_toast(oy + LIST_TOAST);    // over the browser, above its bar (the player: ui_draw_bottom)
    }
    gfx_unclip(B);
    return anim;
}

// ------------------------------------------------------------ bottom: player area

static void big_next(int cx, int cy, uint16_t c, bool flip)
{
    int s = flip ? -1 : 1;
    gfx_arrow(B, cx - 10 * s, cy, 9, 9, s, c);
    gfx_arrow(B, cx - 1 * s, cy, 9, 9, s, c);
    int bx = cx + 8 * s;
    gfx_fill(B, s > 0 ? bx : bx - 2, cy - 9, 3, 19, c);
}

// Which of the artists' names in the player's top line is at (x, y), where
// it is drawn right now (the line scrolls)? -1: none. Same layout as
// draw_player_area; the names are the artist tag's values in order.
int ui_player_artist_at(int x, int y)
{
    if (y < 2 || y >= 28 || player_path() == NULL)
        return -1;
    uint32_t cur = app_current_track();
    SongText st;
    song_text(cur, &st);
    if (!st.artist[0])
        return -1;
    const char *segs[3] = { st.artist, " – ", st.title };
    char all[600];
    snprintf(all, sizeof(all), "%s%s%s", segs[0], segs[1], segs[2]);
    int jp = font_has_kana(all), aw = 0, tw = 0;
    for (int i = 0; i < 3; i++)
    {
        int w = font_draw_ex(B, SCREEN_W, -100, 0, 0, segs[i], 0, jp, 1);   // measure only
        if (i == 0)
            aw = w;
        tw += w;
    }
    // where each name starts and ends inside the artists' part
    uint32_t ids[16];
    int n_names = cur != LIB_NONE ? lib_tag_ids(cur, "artist", ids, 16) : 0;
    int from[16], to[16];
    if (n_names <= 1)
    {
        n_names = 1;
        from[0] = 0;
        to[0] = aw;
    }
    else
    {
        int sep = font_draw_ex(B, SCREEN_W, -100, 0, 0, ARTIST_SEP, 0, jp, 1), p = 0;
        for (int i = 0; i < n_names; i++)
        {
            from[i] = p;
            p += font_draw_ex(B, SCREEN_W, -100, 0, 0, lib_value(ids[i]), 0, jp, 1);
            to[i] = p;
            p += sep;
        }
    }
    const int lx = 8, lw = 240;
    int starts[2], n = 0;
    if (tw <= lw)
        starts[n++] = lx + (lw - tw) / 2;
    else
    {
        int period = tw + GAP;
        uint32_t tt = app.frame % (HOLD_FRAMES + period);
        int off = tt < HOLD_FRAMES ? 0 : (int)(tt - HOLD_FRAMES);
        starts[n++] = lx - off;
        starts[n++] = lx - off + period;
    }
    if (x < lx || x >= lx + lw)
        return -1;
    for (int i = 0; i < n; i++)
    {
        if (x < starts[i] - 4 || x >= starts[i] + aw + 4)
            continue;
        // the nearest name (a tap on ", " goes to the closer one)
        int best = 0, bd = 1 << 30;
        for (int k = 0; k < n_names; k++)
        {
            int a = starts[i] + from[k], b = starts[i] + to[k];
            int d = x < a ? a - x : (x >= b ? x - b + 1 : 0);
            if (d < bd)
            {
                bd = d;
                best = k;
            }
        }
        return best;
    }
    return -1;
}

// The player's progress bar at y, the time and the time left (or the length).
// A song change on the bottom screen: the old title (and its time on the
// right) fade out, then the new ones in, the new title from its start. None
// before: just in. old: the old one shows; alpha: how much.
static int title_fade(bool *old)
{
    uint32_t u = app.frame - app.text_t0, cur = app_current_track();
    bool change = app.title_from != cur;
    int out = change && app.title_from != LIB_NONE ? TITLE_FADE : 0;
    *old = u < (uint32_t)out;
    return !change ? 256 : (*old ? 256 - (int)u * 256 / TITLE_FADE : clamp256(((int)u - out) * 256 / TITLE_FADE));
}

static void player_progress(int y)
{
    uint32_t dur = player_duration_ms();
    uint32_t pos = app.seek_drag ? app.seek_preview_ms : player_position_smooth_ms();
    bar_y[SCREEN_BOTTOM] = y;
    gfx_fill(B, 16, y, 224, 4, C_LINE);
    int kx = 16 + bar_px(224, app.bar_f);
    gfx_fill(B, 16, y, kx - 16, 4, C_ACC);
    if (player_path() != NULL)
        gfx_disc(B, kx, y + 2, 5 + 2 * app.knob_t / KNOB_TICKS, C_TEXT);   // grows while dragged
    // the times (how far in, the length or what's left) fade with the title
    // on a song change: the old song's as it was then, the new one's
    bool old = false;
    int alpha = player_path() != NULL ? title_fade(&old) : 256;
    char s[16];
    mmss(s, sizeof(s), old && !app.seek_drag ? app.time_from_pos : pos);
    font_set_alpha(alpha);
    text(B, 16, y + 12, s, C_TEXT);
    if (old)
        right_time(s, sizeof(s), app.time_from_pos, app.time_from_dur);
    else
        right_time(s, sizeof(s), pos, dur);
    text_r(B, 240, y + 12, s, C_DIM);
    font_set_alpha(256);
    if (alpha < 256)
    {
        moving_add(SCREEN_BOTTOM, 8, y + 8, 80, y + 28);
        moving_add(SCREEN_BOTTOM, 176, y + 8, 248, y + 28);
    }
}

// Shuffle, back, play, next, repeat around row cy.
static void player_controls(int cy)
{
    int sh = queue_shuffle_shown();
    lit_box(28, cy + 1, 32, 30, BTN_SHUFFLE);
    icon(B, 20, cy - 8, sh == SHUFFLE_ALBUMS ? ICON_SHUFFLE_ALBUMS : 0x1F500, sh ? C_ACC : C_DIM);
    // nothing before the first song or after the last: faint
    bool prev = app_can_prev(), next = app_can_next();
    if (prev)
        lit_box(78, cy, 36, 32, BTN_PREV);
    big_next(78, cy, prev ? C_TEXT : C_FAINT, true);
    play_button(cy);
    if (next)
        lit_box(178, cy, 36, 32, BTN_PNEXT);
    big_next(178, cy, next ? C_TEXT : C_FAINT, false);
    int rep = queue_repeat();
    lit_box(228, cy + 1, 32, 30, BTN_REPEAT);
    icon(B, 220, cy - 8, rep == REPEAT_ONE ? 0x1F502 : 0x1F501, rep ? C_ACC : C_DIM);
}

// Info, equalizer, the arrow up, sleep timer, Hold, queue.
static void player_buttons(void)
{
    lit_box(20, 148, 28, 24, BTN_INFO);
    icon(B, 12, 140, 0x24D8, C_TEXT);
    lit_box(48, 148, 28, 24, BTN_EQ);
    icon(B, 40, 140, ICON_EQ, eq_bands_active() ? C_ACC : C_TEXT);   // lit while it changes the sound
    // the sleep timer: the crescent, lit while it runs
    lit_box((SLEEP_X0 + SLEEP_X1) / 2, 148, 28, 24, BTN_SLEEP);
    icon(B, (SLEEP_X0 + SLEEP_X1) / 2 - 8, 140, ICON_SLEEP, app.sleep ? C_ACC : C_DIM);
    // Hold: L/R locked while the lid is closed (lit when it is)
    bool hold = !app.set.lr_skip_lid;
    lit_box((HOLD_X0 + HOLD_X1) / 2, 148, 28, 24, BTN_HOLD);
    icon(B, (HOLD_X0 + HOLD_X1) / 2 - 8, 140, hold ? ICON_HOLD_ON : ICON_HOLD_OFF, hold ? C_ACC : C_DIM);
    lit_box(236, 148, 28, 24, BTN_QUEUE);
    icon(B, 228, 140, 0x2630, C_TEXT);
    pill(128, 140, 0x2B9D, lit(BTN_UP));
}

static bool draw_player_area(void)
{
    gfx_fill(B, 0, 0, SCREEN_W, PANEL_DOWN, C_BG);
    bool anim = false;
    if (player_path() != NULL)
    {
        // a song change: the old title fades out, the new one in, from its start
        bool old;
        int alpha = title_fade(&old);
        SongText st;
        song_text(old ? app.title_from : app_current_track(), &st);
        const char *segs[3] = { st.artist, st.artist[0] ? " – " : "", st.title };
        const uint16_t cols[3] = { C_ACC, C_DIM, C_TEXT };
        font_set_alpha(alpha);
        anim |= marquee(B, 8, 8, 240, segs, cols, 3, app.frame - (old ? app.title_t0 : app.text_t0), true);
        font_set_alpha(256);
        if (alpha < 256)
            moving_add(SCREEN_BOTTOM, 0, 4, SCREEN_W, 28);  // (not the title's own box: that's drawn in place)
    }
    else
        centered(B, 8, txt(S_NOTHING_PLAYING), C_DIM);
    // each part only if its rows show (only some rows drawn again: the rest stays)
    if (gfx_rows_seen(B, 32, 68))
        player_progress(40);
    if (gfx_rows_seen(B, 74, 126))
        player_controls(100);
    if (gfx_rows_seen(B, 134, 172))
        player_buttons();
    return anim;
}

// Song info: where the values (and the stars) start, after the longest label.
int ui_info_value_x(void)
{
    int w = 0;
    for (int i = 0; i < 9; i++)
    {
        int lw = font_text_width(txt(S_INFO_TITLE + i));
        if (lw > w)
            w = lw;
    }
    return 8 + w + 8 > INFO_STARS_X ? 8 + w + 8 : INFO_STARS_X;
}

static bool draw_info(void)
{
    gfx_fill(B, 0, 0, SCREEN_W, PANEL_DOWN, C_BG);
    gfx_fill(B, 0, 0, SCREEN_W, 20, C_PANEL);
    text(B, 8, 2, txt(S_SONG_INFO), C_TEXT);
    text(B, 236, 2, "×", C_TEXT);
    uint32_t t = app_current_track();
    if (t == LIB_NONE)
    {
        centered(B, 72, txt(S_NOTHING_PLAYING), C_DIM);
        return false;
    }
    const LibTrack *tr = lib_track(t);
    SongText st;
    song_text(t, &st);
    char track[24] = "–", year[8] = "–", plays[16], format[64];
    if (tr->track && tr->album != LIB_NONE)
        snprintf(track, sizeof(track), "%d / %d", tr->track, lib_album(tr->album)->count);
    else if (tr->track)
        snprintf(track, sizeof(track), "%d", tr->track);
    if (tr->year)
        snprintf(year, sizeof(year), "%d", tr->year);
    snprintf(plays, sizeof(plays), "%lu", (unsigned long)app_song_plays(t));
    char genre[160];
    lib_tag_joined(t, "genre", ", ", genre, sizeof(genre));
    const char *codec = lib_tag(t, "~codec");
    const DsaHeader *h = player_header();
    unsigned rate = h ? h->sound_clock_hz / h->timer_divider : 32728;
    snprintf(format, sizeof(format), "%s%sDSA %u.%u kHz", codec ? codec : "", codec ? " → " : "",
             rate / 1000, (rate % 1000) / 100);
    const char *vals[9] = { st.title, st.artist[0] ? st.artist : "–", st.album[0] ? st.album : "–",
                            track, year, genre[0] ? genre : "–", "", plays, format };
    bool anim = false;
    int vx = ui_info_value_x();
    for (int i = 0; i < 9; i++)
    {
        int y = INFO_Y + i * 16;
        text(B, 8, y, txt(S_INFO_TITLE + i), C_DIM);
        if (i != INFO_RATING_ROW)
            anim |= marquee1(B, vx, y, 248 - vx, vals[i], C_TEXT, app.frame, false);
    }
    // the stars can be tapped (Left / Right change them too)
    int stars = app_song_rating(t);
    for (int i = 0; i < 5; i++)
        icon(B, vx + i * INFO_STAR_W, INFO_Y + INFO_RATING_ROW * 16, i < stars ? 0x2605 : 0x2606,
             i < stars ? C_ACC : C_DIM);
    return anim;
}

static bool draw_queue(void)
{
    gfx_fill(B, 0, 0, SCREEN_W, PANEL_DOWN, C_BG);
    int n = queue_count();
    if (gfx_rows_seen(B, 0, 20))
    {
        gfx_fill(B, 0, 0, SCREEN_W, 20, C_PANEL);
        char head[48];
        snprintf(head, sizeof(head), txt(n == 1 ? S_QUEUE_ONE : S_QUEUE_N), n);
        font_draw(B, 8, 2, Q_SAVE_X - 14, head, C_TEXT);
        if (n)
            icon(B, Q_SAVE_X, 2, 0x1F4BE, C_ACC);      // 💾: the queue as a playlist
        text(B, 236, 2, "×", C_TEXT);
    }
    bool anim = false;
    bool dragging = app.q_drag_from >= 0;
    for (int r = 0; r < ROWS; r++)
        gfx_fill(B, 0, 20 + r * ROW_H, SCROLL_X, ROW_H, (app.q_scroll + r) % 2 ? C_ZEBRA : C_BG);
    if (!dragging && app.q_sel >= 0 && app.q_sel < n)
        highlight(0, 20 + app.q_vis, SCROLL_X, ROW_H, 20, 20 + ROWS * ROW_H, C_LINE);
    for (int r = 0; r < ROWS; r++)
    {
        int slot = app.q_scroll + r;
        int y = 20 + r * ROW_H;
        // while dragging, the other rows close up and a gap opens where it lands
        int i = slot;
        if (dragging)
        {
            if (slot == app.q_drag_to)
            {
                gfx_fill(B, 0, y, SCROLL_X, ROW_H, C_BG);
                continue;
            }
            int k = slot > app.q_drag_to ? slot - 1 : slot;
            i = k >= app.q_drag_from ? k + 1 : k;
        }
        bool cur = i == queue_pos();
        if (cur)
            gfx_fill(B, 0, y, SCROLL_X, ROW_H, C_SEL);
        if (i >= n || !gfx_rows_seen(B, y, y + ROW_H))
            continue;               // (only some rows drawn again: the others stay)
        uint32_t t = queue_track(i);
        char title[200], dur[16];
        row_number(y, slot + 1, C_DIM);
        track_title(t, title, sizeof(title));
        mmss(dur, sizeof(dur), lib_track(t)->duration_ms);
        text_r(B, 216, y, dur, cur ? C_ACC : C_DIM);
        if (cur)
            anim |= marquee1(B, 28, y, 148, title, C_ACC, app.frame, false);
        else
        {
            font_draw(B, 28, y, 148, title, C_TEXT);
            text(B, 226, y, "×", C_DIM);
        }
    }
    scrollbar(20, ROWS, app.q_scroll, n, false);
    if (dragging && app.q_drag_to >= app.q_scroll && app.q_drag_to < app.q_scroll + ROWS)
    {
        int y = 20 + (app.q_drag_to - app.q_scroll) * ROW_H - 1;
        uint32_t t = queue_track(app.q_drag_from);
        char title[200], dur[16];
        gfx_fill(B, 4, y, 238, 18, C_PANEL);
        gfx_rect(B, 4, y, 238, 18, C_ACC);
        icon(B, 6, y + 1, 0x21C5, C_ACC);
        track_title(t, title, sizeof(title));
        font_draw(B, 28, y + 1, 148, title, C_TEXT);
        mmss(dur, sizeof(dur), lib_track(t)->duration_ms);
        text_r(B, 216, y + 1, dur, C_DIM);
    }
    return anim;
}

// ---- equalizer

static const int8_t eq_flat[EQ_BANDS];

const int8_t *app_eq_profile_gain(int p)
{
    const EqProfile *pr = p > 0 ? eqp_get(p - 1) : NULL;
    return pr ? pr->gain : eq_flat;
}

bool app_eq_edited(void)
{
    return memcmp(app.set.eq_gain, app_eq_profile_gain(app.set.eq_profile), EQ_BANDS) != 0;
}

// +6, 0, −3
static void db_label(char *buf, int size, int db)
{
    if (db > 0)
        snprintf(buf, size, "+%d", db);
    else if (db < 0)
        snprintf(buf, size, "−%d", -db);
    else
        snprintf(buf, size, "0");
}

void ui_eq_buttons(int *save_x, int *save_w, int *del_x, int *del_w)
{
    *save_x = 4;
    *save_w = font_text_width(txt(S_EQ_SAVE)) + 12;
    *del_x = *save_x + *save_w + 6;
    *del_w = font_text_width(txt(S_EQ_DELETE)) + 12;
}

static void eq_button(int x, int w, const char *label, bool on, bool primary, int id)
{
    bool l = on && lit(id);
    if (on && primary)
    {
        gfx_round_fill(B, x, EQ_BTN_Y, w, EQ_BTN_H, 4, l ? gfx_mix(C_ACC, C_TEXT, 160) : C_ACC);
        text(B, x + 6, EQ_BTN_Y + 1, label, C_BG);
    }
    else
    {
        round_box(B, x, EQ_BTN_Y, w, EQ_BTN_H, 4, l ? C_LINE : C_BG, C_LINE);
        text(B, x + 6, EQ_BTN_Y + 1, label, on ? C_TEXT : C_FAINT);
    }
}

static void eq_row(int y, const char *name, bool chosen)
{
    if (chosen)
        gfx_fill(B, 0, y, EQ_LIST_W, ROW_H, C_SEL);
    font_draw(B, 6, y, EQ_LIST_W - 10, name, chosen ? C_ACC : C_TEXT);
}

// "Delete …?" over the panel, like the row menu.
static void eq_ask_box(void)
{
    const EqProfile *pr = eqp_get(app.set.eq_profile - 1);
    if (pr == NULL)
        return;
    int x = EQ_ASK_X, y = EQ_ASK_Y, w = EQ_ASK_W, h = 20 + 2 * ROW_H + 4;
    gfx_fill(B, x, y, w, h, C_ACC);
    gfx_fill(B, x + 1, y + 1, w - 2, h - 2, C_PANEL);
    char q[96];
    snprintf(q, sizeof(q), txt(S_EQ_ASK), pr->name);
    font_draw(B, x + 6, y + 2, w - 12, q, C_DIM);
    for (int i = 0; i < 2; i++)
    {
        int ry = y + 20 + i * ROW_H;
        bool hi = app.eq_ask_sel == i;
        if (hi)
            gfx_fill(B, x + 1, ry, w - 2, ROW_H, C_SEL);
        char a[48];
        snprintf(a, sizeof(a), "%s %s", i ? "‹" : "×", txt(i ? S_EQ_KEEP : S_EQ_DELETE));
        text(B, x + 6, ry, a, hi ? C_ACC : C_TEXT);
    }
}

static bool draw_eq(void)
{
    gfx_fill(B, 0, 0, SCREEN_W, PANEL_DOWN, C_BG);
    gfx_fill(B, 0, 0, SCREEN_W, 20, C_PANEL);
    text(B, 8, 2, txt(S_EQ), C_TEXT);
    if (app_eq_edited())
    {
        char e[48];
        snprintf(e, sizeof(e), " · %s", txt(S_EQ_EDITED));
        text(B, 8 + font_text_width(txt(S_EQ)), 2, e, C_DIM);
    }
    text(B, 236, 2, "×", C_TEXT);

    // the profiles: Flat, a line, the saved ones; one being moved floats
    // where it would land, the others close up around it
    int n = eqp_count();
    for (int r = 0; r < EQP_MAX; r++)
        gfx_fill(B, 0, EQ_OWN_Y + r * ROW_H, EQ_LIST_W, ROW_H, r % 2 ? C_ZEBRA : C_BG);
    eq_row(20, txt(S_EQ_FLAT), app.set.eq_profile == 0);
    gfx_fill(B, 4, EQ_OWN_Y - 1, EQ_LIST_W - 8, 1, C_LINE);
    bool dragging = app.eq_drag_from >= 0;
    for (int r = 0; r < n; r++)
    {
        int i = r;
        if (dragging)
        {
            if (r == app.eq_drag_to)
                continue;
            int k = r > app.eq_drag_to ? r - 1 : r;
            i = k >= app.eq_drag_from ? k + 1 : k;
        }
        eq_row(EQ_OWN_Y + r * ROW_H, eqp_get(i)->name, app.set.eq_profile == i + 1);
    }
    if (dragging)
    {
        int y = EQ_OWN_Y + app.eq_drag_to * ROW_H - 1;
        gfx_fill(B, 2, y, EQ_LIST_W - 4, 18, C_PANEL);
        gfx_rect(B, 2, y, EQ_LIST_W - 4, 18, C_ACC);
        font_draw(B, 6, y + 1, EQ_LIST_W - 12, eqp_get(app.eq_drag_from)->name, C_TEXT);
    }
    gfx_fill(B, EQ_LIST_W, 20, 1, EQ_LINE_Y - 20, C_PANEL);

    // the sliders: the value over, the band under; the one dragged or
    // moved with the D-pad in the accent
    for (int b = 0; b < EQ_BANDS; b++)
    {
        int cx = EQ_BAND_X(b), v = app.set.eq_gain[b];
        bool on = app.eq_drag_band == b || (app.eq_sliders && app.eq_band == b);
        char s[8];
        db_label(s, sizeof(s), v);
        text(B, cx - font_text_width(s) / 2, 21, s, on ? C_ACC : C_TEXT);
        gfx_fill(B, cx - 1, EQ_ZERO_Y + EQ_MIN * EQ_DB_PX, 2, (EQ_MAX - EQ_MIN) * EQ_DB_PX + 1, C_LINE);
        for (int db = EQ_MIN; db <= EQ_MAX; db += 6)
            if (db)
                gfx_fill(B, cx - 3, EQ_ZERO_Y - db * EQ_DB_PX, 7, 1, C_LINE);
        gfx_fill(B, cx - 6, EQ_ZERO_Y, 13, 1, C_DIM);
        int ky = EQ_ZERO_Y - v * EQ_DB_PX;
        if (v)
            gfx_fill(B, cx - 1, v > 0 ? ky : EQ_ZERO_Y, 2, (v > 0 ? v : -v) * EQ_DB_PX + 1, C_ACC);
        gfx_round_fill(B, cx - 8, ky - 3, 17, 7, 2, on ? C_ACC : C_TEXT);
        gfx_fill(B, cx - 4, ky, 9, 1, on ? C_SEL : C_LINE);
        const char *lab = txt(S_EQ_BASS + b);
        text(B, cx - font_text_width(lab) / 2, EQ_ZERO_Y + EQ_MAX * EQ_DB_PX + 2, lab, on ? C_ACC : C_DIM);
    }

    gfx_fill(B, 0, EQ_LINE_Y, SCREEN_W, 1, C_PANEL);
    int sx, sw, dx, dw;
    ui_eq_buttons(&sx, &sw, &dx, &dw);
    eq_button(sx, sw, txt(S_EQ_SAVE), app_eq_edited(), true, BTN_EQ_SAVE);
    eq_button(dx, dw, txt(S_EQ_DELETE), app.set.eq_profile > 0, false, BTN_EQ_DELETE);
    if (app.eq_ask)
        eq_ask_box();
    return false;
}

// Saving a new profile: its name on the search keyboard (the whole bottom screen).
static bool draw_eq_name(void)
{
    gfx_fill(B, 0, 0, SCREEN_W, SCREEN_H, C_BG);
    gfx_fill(B, 0, 0, SCREEN_W, 20, C_PANEL);
    bool eq = app.name_for == NAME_EQ;
    text(B, 8, 2, txt(eq ? S_EQ_NEW : (app.name_for == NAME_PL_QUEUE ? S_PL_SAVE_QUEUE
                                       : (app.name_for == NAME_PL_RENAME ? S_PL_RENAME : S_PL_NEW))), C_TEXT);
    text(B, 236, 2, "×", C_TEXT);
    const char *nm = app.eq_name;
    int y = FIELD_Y;
    round_box(B, 4, y, 248, 20, 4, C_ZEBRA, C_ACC);
    int right = nm[0] ? 228 : 246;
    int tw = font_text_width(nm);
    int x = 10 + (tw > right - 16 ? right - 16 - tw : 0);     // long: its end shows
    gfx_clip(B, 6, y, right, y + 20);
    if (nm[0])
        text(B, x, y + 2, nm, C_TEXT);
    else
        text(B, 14, y + 2, txt(S_EQ_NAME), C_FAINT);
    if ((app.frame / 15) % 2 == 0)
        gfx_fill(B, (nm[0] ? x + tw : 10) + 1, y + 3, 2, 14, C_ACC);
    gfx_unclip(B);
    if (nm[0])
        text(B, 236, y + 2, "×", C_DIM);
    // what gets saved: the equalizer's gains, the songs for the playlist
    char sum[300] = "", v[8];
    if (eq)
        for (int b = 0; b < EQ_BANDS; b++)
        {
            db_label(v, sizeof(v), app.set.eq_gain[b]);
            snprintf(sum + strlen(sum), sizeof(sum) - strlen(sum), "%s%s %s", b ? "  " : "", txt(S_EQ_BASS + b), v);
        }
    else if (app.name_for == NAME_PL_QUEUE)
        snprintf(sum, sizeof(sum), txt(queue_count() == 1 ? S_QUEUE_ONE : S_QUEUE_N), queue_count());
    else
    {
        icon(B, 6, CHIPS_Y + 1, 0x1F3B5, C_DIM);
        ui_item_label(&app.pl_item, sum, sizeof(sum));
    }
    font_draw(B, eq || app.name_for == NAME_PL_QUEUE ? 8 : 26, CHIPS_Y + 1, 230, sum, C_DIM);
    return draw_keys(KB_Y, true);   // (the cursor's blink: only its box, app_tick)
}

static void toggle(int x, int y, bool on)
{
    gfx_round_fill(B, x, y, 28, 14, 7, on ? C_ACC : C_LINE);
    gfx_disc(B, on ? x + 20 : x + 7, y + 7, 5, on ? C_TEXT : C_DIM);
}

static const SetItem items_top[] = {
    { S_PLAYBACK, SI_PAGE, PAGE_PLAYBACK, ICON_PLAYBACK },
    { S_SOUND, SI_PAGE, PAGE_SOUND, ICON_SOUND },
    { S_BROWSING, SI_PAGE, PAGE_BROWSING, ICON_BROWSING },
    { S_PLAYER, SI_PAGE, PAGE_PLAYER, ICON_PLAYER },
    { S_THEME, SI_PAGE, PAGE_THEME, ICON_THEME },
    { S_REGIONAL, SI_PAGE, PAGE_REGIONAL, ICON_REGIONAL },
    { S_ABOUT, SI_PAGE, PAGE_ABOUT, ICON_ABOUT },
    { S_MISC, SI_PAGE, PAGE_MISC, ICON_MISC },
};
static const SetItem items_playback[] = {
    { S_REPLAYGAIN, SI_VALUE, SET_RG, 0 },
    { S_PLAY_AT_START, SI_TOGGLE, SET_AUTOPLAY, 0 },
    { S_PAUSE_LID, SI_TOGGLE, SET_PAUSE_LID, 0 },
    { S_BATT_SOUND, SI_TOGGLE, SET_BATT, 0 },
};
static const SetItem items_sound[] = {
    { S_HIGHCUT, SI_SLIDER, SET_HIGHCUT, 0 },
    { S_DITHER, SI_TOGGLE, SET_DITHER, 0 },
};
static const SetItem items_browsing[] = {
    { S_CASE, SI_TOGGLE, SET_CASE, 0 },
    { S_SCROLL_ALL, SI_TOGGLE, SET_SCROLL_ALL, 0 },
    { S_MUSIC_FOLDER, SI_VALUE, SET_MUSIC_DIR, 0 },
};
static const SetItem items_misc[] = {
    { S_LAUNCHER, SI_PAGE, PAGE_LAUNCHER, ICON_LAUNCH },
    { S_DEBUG_SCREEN, SI_TOGGLE, SET_DEBUG, 0 },
    { S_MOCKUP, SI_TOGGLE, SET_MOCKUP, 0 },
};
static const SetItem items_launcher[] = {
    { S_LAUNCHER_NDS, SI_VALUE, SET_LAUNCHER, ICON_LAUNCH },
    { S_LAUNCH_BUTTON, SI_TOGGLE, SET_LAUNCH_BUTTON, 0 },
    { S_LAUNCH_HOLD, SI_TOGGLE, SET_LAUNCH_HOLD, 0 },
};
static const SetItem items_player[] = {
    { S_TIME_RIGHT, SI_VALUE, SET_TIME_RIGHT, 0 },
    { S_COVER_BG, SI_TOGGLE, SET_COVER_BG, 0 },
    { S_SHUFFLE_W, SI_TOGGLE, SET_SHUFFLE_W, 0 },
};
static const SetItem items_regional[] = {
    { S_LANGUAGE, SI_VALUE, SET_LANG, ICON_REGIONAL },
    { S_KEYBOARD, SI_VALUE, SET_KEYBOARD, ICON_KEYBOARD },
    { S_CLOCK, SI_VALUE, SET_CLOCK, ICON_CLOCK },
    { S_DATE, SI_VALUE, SET_DATE, ICON_DATE },
};
#define N_ITEMS(a) ((int)(sizeof(a) / sizeof((a)[0])))
static const struct {
    uint16_t title;
    const SetItem *items;
    int n;
    uint16_t later;         // not there yet: what it will hold (S_NONE: it's there)
} pages[PAGE_COUNT] = {
    [PAGE_TOP] = { S_SETTINGS, items_top, N_ITEMS(items_top), S_NONE },
    [PAGE_PLAYBACK] = { S_PLAYBACK, items_playback, N_ITEMS(items_playback), S_NONE },
    [PAGE_SOUND] = { S_SOUND, items_sound, N_ITEMS(items_sound), S_NONE },
    [PAGE_BROWSING] = { S_BROWSING, items_browsing, N_ITEMS(items_browsing), S_NONE },
    [PAGE_PLAYER] = { S_PLAYER, items_player, N_ITEMS(items_player), S_NONE },
    [PAGE_THEME] = { S_THEME, NULL, 0, S_NONE },
    [PAGE_REGIONAL] = { S_REGIONAL, items_regional, N_ITEMS(items_regional), S_NONE },
    [PAGE_ABOUT] = { S_ABOUT, NULL, 0, S_NONE },
    [PAGE_MISC] = { S_MISC, items_misc, N_ITEMS(items_misc), S_NONE },
    [PAGE_LAUNCHER] = { S_LAUNCHER, items_launcher, N_ITEMS(items_launcher), S_NONE },
};

int ui_page_parent(int page)
{
    return page == PAGE_LAUNCHER ? PAGE_MISC : PAGE_TOP;
}

int ui_page_depth(int page)
{
    return page == PAGE_TOP ? 0 : 1 + ui_page_depth(ui_page_parent(page));
}

int ui_set_scroll(int page)
{
    return app.set_scroll[ui_page_depth(page)];
}

int ui_set_max_scroll(int page)
{
    int h = ui_set_row_y(page, ui_set_count(page)) - SET_Y, room = SCREEN_H - SET_Y;
    return h > room ? h - room : 0;
}

int ui_set_count(int page)
{
    return page >= 0 && page < PAGE_COUNT ? pages[page].n : 0;
}

const SetItem *ui_set_item(int page, int i)
{
    return &pages[page].items[i];
}

int ui_set_row_h(int page, int i)
{
    return pages[page].items[i].kind == SI_SLIDER ? SET_SLIDER_H : SET_H;
}

int ui_set_row_y(int page, int i)
{
    int y = SET_Y;
    for (int k = 0; k < i && k < ui_set_count(page); k++)
        y += ui_set_row_h(page, k);
    return y;
}

int ui_set_row_at(int page, int y)
{
    if (y < 20)
        return -1;                      // the header
    y += ui_set_scroll(page);
    for (int i = 0, ry = SET_Y; i < ui_set_count(page); i++)
    {
        int h = ui_set_row_h(page, i);
        if (y >= ry && y < ry + h)
            return i;
        ry += h;
    }
    return -1;
}

// The high cut's slider: its steps left to right (12.0 .. 15.5 kHz), Off at
// the right end, which leaves the most.
static void highcut_row(int dx, int y)
{
    int k = app.set.highcut;
    int pos = k ? k - 1 : EQ_HIGHCUT_STEPS;
    char v[64], f[16];
    if (k)
    {
        int e = eq_highcut_edge10(k);
        snprintf(v, sizeof(v), "%d.%d kHz", e / 10, e % 10);
    }
    else
        snprintf(v, sizeof(v), "%s", txt(S_OFF));
    text(B, dx + 8, y + 4, txt(S_HIGHCUT), C_TEXT);
    text_r(B, dx + 244, y + 4, v, C_ACC);
    int ly = y + SLIDER_DY, step = (SLIDER_X1 - SLIDER_X0) / EQ_HIGHCUT_STEPS;
    int kx = dx + SLIDER_X0 + pos * step;
    gfx_fill(B, dx + SLIDER_X0, ly - 1, SLIDER_X1 - SLIDER_X0, 2, C_LINE);
    gfx_fill(B, kx, ly - 1, dx + SLIDER_X1 - kx, 2, C_ACC);    // what's cut: from the right end (off) to the knob
    for (int i = 0; i <= EQ_HIGHCUT_STEPS; i++)
        gfx_fill(B, dx + SLIDER_X0 + i * step, ly - 4, 1, 8, i >= pos ? C_ACC : C_LINE);
    gfx_disc(B, kx, ly, 6, C_ACC);
    gfx_disc(B, kx, ly, 2, C_BG);
    if (k)
    {
        int c = eq_highcut_clean10(k);
        snprintf(f, sizeof(f), "%d.%d", c / 10, c % 10);
        snprintf(v, sizeof(v), txt(S_HIGHCUT_CLEAN), f);
    }
    else
        snprintf(v, sizeof(v), "%s", txt(S_HIGHCUT_OFF));
    font_draw(B, dx + 8, y + 44, 240, v, C_DIM);
}

// A page shows the icon of its row on the top page.
static uint32_t page_icon(int page)
{
    const struct { const SetItem *items; int n; } in[] = { { items_top, N_ITEMS(items_top) },
                                                           { items_misc, N_ITEMS(items_misc) } };
    for (int k = 0; k < 2; k++)
        for (int i = 0; i < in[k].n; i++)
            if (in[k].items[i].kind == SI_PAGE && in[k].items[i].id == page)
                return in[k].items[i].icon;
    return 0;
}

static bool set_on(int id)
{
    switch (id)
    {
    case SET_SCROLL_ALL: return app.set.scroll_all;
    case SET_CASE: return app.set.case_sensitive;
    case SET_PAUSE_LID: return app.set.pause_on_lid;
    case SET_COVER_BG: return !app.set.plain_bg;
    case SET_SHUFFLE_W: return app.set.shuffle_weighted;
    case SET_AUTOPLAY: return app.set.play_at_start;
    case SET_BATT: return !app.set.batt_sound_off;
    case SET_LAUNCH_BUTTON: return app.set.launch_button;
    case SET_LAUNCH_HOLD: return app.set.launch_hold;
    case SET_DEBUG: return app.set.debug_screen;
    case SET_MOCKUP: return app.mockup;
    case SET_DITHER: return app.set.dither;
    default: return false;
    }
}

static const char *const kb_names[KB_LAYOUTS] = { "QWERTY", "QWERTZ", "AZERTY" };

int ui_choice_count(int id)
{
    switch (id)
    {
    case SET_RG: return RG_MODES;
    case SET_TIME_RIGHT: return 2;
    case SET_KEYBOARD: return KB_LAYOUTS;
    case SET_CLOCK: return 2;
    case SET_DATE: return DATE_FORMATS;
    default: return 0;      // a toggle, a page, the picker
    }
}

const char *ui_choice_name(int id, int i)
{
    static const uint8_t rg[RG_MODES] = { S_OFF, S_RG_TRACK, S_RG_ALBUM, S_AUTO };
    switch (id)
    {
    case SET_RG: return txt(rg[i]);
    case SET_TIME_RIGHT: return txt(i ? S_LEFT : S_LENGTH);
    case SET_KEYBOARD: return kb_names[i];
    case SET_CLOCK: return i ? "12 h" : "24 h";
    case SET_DATE:
    {
        // today, the way it would be shown
        static char d[40];
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        ui_date_as(&tmv, i, d, sizeof(d));
        return d;
    }
    default: return "";
    }
}

int ui_choice_cur(int id)
{
    switch (id)
    {
    case SET_RG: return app.set.rg_mode;
    case SET_TIME_RIGHT: return app.set.show_remaining;
    case SET_KEYBOARD: return app.set.keyboard < KB_LAYOUTS ? app.set.keyboard : 0;
    case SET_CLOCK: return app.set.clock_12h;
    case SET_DATE: return app.set.date_fmt;
    default: return -1;
    }
}

static const char *set_value(int id)
{
    switch (id)
    {
    case SET_RG:
    case SET_TIME_RIGHT:
    case SET_KEYBOARD:
    case SET_CLOCK:
    case SET_DATE:
        return ui_choice_name(id, ui_choice_cur(id));
    case SET_MUSIC_DIR:
    case SET_LAUNCHER:
    {
        // the file's or folder's name, short
        static char v[40];
        const char *p = id == SET_LAUNCHER ? app.paths.launcher : app_music_root();
        const char *base = strrchr(p, '/');
        base = base && base[1] ? base + 1 : p;
        if (!p[0])
            return "–";
        size_t l = strlen(base);
        l = l < sizeof(v) - 4 ? l : sizeof(v) - 4;      // room for "…"
        memcpy(v, base, l);
        v[l] = 0;
        utf8_trim_partial(v);
        if (font_text_width(v) > 112)
        {
            while (v[0] && font_text_width(v) > 104)
            {
                size_t l = strlen(v);
                do
                    l--;
                while (l > 0 && ((uint8_t)v[l] & 0xC0) == 0x80);   // whole characters
                v[l] = 0;
            }
            strcat(v, "…");
        }
        return v;
    }
    case SET_LANG: return lang_short(app.set.lang);     // "Deutsch (CH)": room for "Language"
    default: return "";
    }
}

static void centered_at(int cx, int y, const char *s, uint16_t color, int scale)
{
    font_draw_ex(B, cx - font_text_width(s) * scale / 2, y, 0, SCREEN_W, s, color, -1, scale);
}

static void about_body(int dx)
{
    int cx = dx + SCREEN_W / 2;
    centered_at(cx, 26, APP_NAME, C_ACC, 2);
    char version[48];
    snprintf(version, sizeof(version), "Version %s · %s", APP_VERSION, txt(S_EDITION));
    centered_at(cx, 60, version, C_DIM, 1);
    centered_at(cx, 84, txt(S_TAGLINE), C_TEXT, 1);
    centered_at(cx, 100, "© 2026 Alya (alya-can-eat)", C_TEXT, 1);
    centered_at(cx, 122, txt(S_LICENCE), C_TEXT, 1);
    centered_at(cx, 138, txt(S_FREE), C_DIM, 1);
    centered_at(cx, 158, APP_URL, C_ACC, 1);
    centered_at(cx, 174, txt(S_GLYPHS), C_DIM, 1);
}

// Black or white, whichever reads on c.
static uint16_t ink_on(uint16_t c)
{
    int y = (c & 31) * 3 + ((c >> 5) & 31) * 6 + ((c >> 10) & 31);     // brightness x 10
    return y > 160 ? COLOR(1, 1, 2) : COLOR(31, 31, 31);
}

// The colours to choose, Reset, and the colour triangle.
static bool theme_is(const Theme *a, const Theme *b)
{
    return ((a->bg ^ b->bg) & 0x7FFF) == 0 && ((a->text ^ b->text) & 0x7FFF) == 0 && ((a->acc ^ b->acc) & 0x7FFF) == 0;
}

// A small disc: the flag, or (none) the accent colour.
static void pride_dot(int cx, int cy, int r, int flag)
{
    if (flag == PRIDE_NONE)
    {
        gfx_disc(B, cx, cy, r, C_ACC);
        return;
    }
    for (int dy = -r; dy <= r; dy++)
    {
        int dx = 0;
        while ((dx + 1) * (dx + 1) + dy * dy <= r * r + r)
            dx++;
        for (int x = -dx; x <= dx; x++)
            gfx_fill(B, cx + x, cy + dy, 1, 1, pride_color(flag, x + r, dy + r, 2 * r + 1, 2 * r + 1));
    }
}

static void theme_body(int dx)
{
    static const uint8_t names[3] = { S_ACCENT, S_BACKGROUND, S_TEXT };
    const uint16_t cols[3] = { app.theme.acc, app.theme.bg, app.theme.text };
    for (int i = 0; i < 3; i++)
    {
        int x = dx + THEME_CHIP_X, y = THEME_CHIP_Y + i * THEME_CHIP_PITCH;
        uint16_t c = cols[i] | 0x8000;
        if (i == app.theme_sel)
        {
            // a frame that shows on any colour
            gfx_rect(B, x - 2, y - 2, THEME_CHIP_W + 4, THEME_CHIP_H + 4, COLOR(31, 31, 31));
            gfx_rect(B, x - 1, y - 1, THEME_CHIP_W + 2, THEME_CHIP_H + 2, COLOR(0, 0, 0));
        }
        else
            gfx_rect(B, x - 1, y - 1, THEME_CHIP_W + 2, THEME_CHIP_H + 2, COLOR(14, 14, 16));   // even on its own colour
        gfx_fill(B, x, y, THEME_CHIP_W, THEME_CHIP_H, c);
        const char *s = txt(names[i]);
        text(B, x + (THEME_CHIP_W - font_text_width(s)) / 2, y + 3, s, ink_on(c));
    }
    // Presets in fixed colours: findable whatever the theme, the way back
    // from one that went wrong
    int x = dx + THEME_CHIP_X;
    bool open = app.presets_open;
    if (app.theme_sel == THEME_SEL_PRESETS)
    {
        gfx_rect(B, x - 2, THEME_PRESETS_Y - 2, THEME_CHIP_W + 4, THEME_CHIP_H + 4, COLOR(31, 31, 31));
        gfx_rect(B, x - 1, THEME_PRESETS_Y - 1, THEME_CHIP_W + 2, THEME_CHIP_H + 2, COLOR(0, 0, 0));
    }
    gfx_round_fill(B, x, THEME_PRESETS_Y, THEME_CHIP_W, THEME_CHIP_H, 4, open ? COLOR(31, 31, 31) : COLOR(9, 9, 10));
    const char *ps = txt(S_PRESETS);
    text(B, x + (THEME_CHIP_W - font_text_width(ps)) / 2, THEME_PRESETS_Y + 3, ps,
         open ? COLOR(4, 4, 5) : COLOR(31, 31, 31));
    // Pride: the play button's flag (Presets' fixed colours, a disc of the flag in use)
    bool popen = app.pride_open;
    if (app.theme_sel == THEME_SEL_PRIDE)
    {
        gfx_rect(B, x - 2, THEME_PRIDE_Y - 2, THEME_CHIP_W + 4, THEME_CHIP_H + 4, COLOR(31, 31, 31));
        gfx_rect(B, x - 1, THEME_PRIDE_Y - 1, THEME_CHIP_W + 2, THEME_CHIP_H + 2, COLOR(0, 0, 0));
    }
    gfx_round_fill(B, x, THEME_PRIDE_Y, THEME_CHIP_W, THEME_CHIP_H, 4, popen ? COLOR(31, 31, 31) : COLOR(9, 9, 10));
    pride_dot(x + 14, THEME_PRIDE_Y + 11, 8, app.set.pride);
    text(B, x + 28, THEME_PRIDE_Y + 3, txt(S_PRIDE), popen ? COLOR(4, 4, 5) : COLOR(31, 31, 31));
    cp_draw(B, dx, app.theme_hsv);
    dd_rising(DD_PRESETS, dx, app.presets_t);
    dd_rising(DD_PRIDE, dx, app.pride_t);
}

// A settings page with its left edge at dx (pages slide in from the right).
// lit: the D-pad highlight is on this page.
// A settings page longer than the screen: the scroll bar of the lists, right
// of the rows (they end at SCROLL_X), under the header.
static void set_scrollbar(int dx, int scroll, int max)
{
    if (max <= 0)
        return;
    int y0 = 20, h = SCREEN_H - y0;
    gfx_fill(B, dx + SCROLL_X, y0, SCREEN_W - SCROLL_X, h, C_PANEL);
    int th = h * h / (h + max);
    if (th < 12)
        th = 12;
    gfx_fill(B, dx + SCROLL_X + 3, y0 + (h - th) * scroll / max, 6, th, app.set_bar_drag ? C_ACC : C_ACC_DIM);
}

static void settings_header(int page, int dx)
{
    gfx_fill(B, dx, 0, SCREEN_W, 20, C_PANEL);
    if (page == PAGE_TOP)
        text(B, dx + 8, 2, txt(pages[page].title), C_TEXT);
    else
    {
        text(B, dx + 6, 2, "‹", C_TEXT);
        icon(B, dx + 18, 2, page_icon(page), C_ACC);
        text(B, dx + 38, 2, txt(pages[page].title), C_TEXT);
    }
    if (app.set.launch_button && app.paths.launcher[0])
        icon(B, dx + LAUNCH_X, 2, ICON_LAUNCH, C_ACC);      // 🚀: start the launcher
    text(B, dx + 236, 2, "×", C_TEXT);
}

static bool settings_page(int page, int dx, bool lit)
{
    gfx_clip(B, dx, 0, SCREEN_W, SCREEN_H);
    gfx_fill(B, dx, 0, SCREEN_W, SCREEN_H, C_BG);
    bool anim = false;
    int sc = ui_set_scroll(page);
    gfx_clip(B, dx, 20, SCREEN_W, SCREEN_H);        // the rows scroll under the header
    if (page == PAGE_ABOUT)
        about_body(dx);
    else if (page == PAGE_THEME)
        theme_body(dx);
    else if (pages[page].later)
    {
        centered_at(dx + SCREEN_W / 2, 76, txt(pages[page].later), C_TEXT, 1);
        centered_at(dx + SCREEN_W / 2, 96, txt(S_LATER_PAGE), C_DIM, 1);
    }
    else
    {
        int n = pages[page].n;
        for (int i = 0; i < n - 1; i++)
            gfx_fill(B, dx + 8, ui_set_row_y(page, i + 1) - 1 - sc, 240, 1, C_ZEBRA);
        if (lit && app.menu_sel >= 0 && app.menu_sel < n)
            highlight(dx, SET_Y + app.menu_vis - sc, SCREEN_W, ui_set_row_h(page, app.menu_sel) - 1, 20,
                      ui_set_row_y(page, n) - sc, C_SEL);
        const int ty = (SET_H - 1 - 16) / 2, gy = (SET_H - 1 - 14) / 2;     // text, switch in the row
        for (int i = 0; i < n; i++)
        {
            const SetItem *it = &pages[page].items[i];
            int y = ui_set_row_y(page, i) - sc;
            if (y >= SCREEN_H || y + ui_set_row_h(page, i) <= 20)
                continue;
            if (it->kind == SI_SLIDER)
            {
                highcut_row(dx, y);
                continue;
            }
            const char *value = it->kind == SI_VALUE ? set_value(it->id) : NULL;
            int lx = 8;
            if (it->icon)
            {
                icon(B, dx + 8, y + ty, it->icon, C_ACC);
                lx = 30;
            }
            int w = (value ? 232 - font_text_width(value) - 8 : 204) - lx;
            anim |= marquee1(B, dx + lx, y + ty, w, txt(it->label), C_TEXT, app.frame, false);
            if (it->kind == SI_TOGGLE)
                toggle(dx + 216, y + gy, set_on(it->id));
            else if (value)
                text_r(B, dx + 244, y + ty, value, C_ACC);
            else
            {
                text_r(B, dx + 244, y + ty, "›", C_DIM);
                if (it->kind == SI_PAGE && pages[it->id].later)
                    text_r(B, dx + 232, y + ty, txt(S_LATER), C_FAINT);
            }
        }
        set_scrollbar(dx, sc, ui_set_max_scroll(page));
    }
    gfx_clip(B, dx, 0, SCREEN_W, SCREEN_H);
    settings_header(page, dx);
    gfx_unclip(B);
    return anim;
}

// ---- the file and folder picker: a page past the one it's for

int ui_pick_first(void)
{
    // music: Use this folder; the launcher, once there is one: No launcher
    return app.pick_for == PICK_MUSIC || app.paths.launcher[0] ? 1 : 0;
}

int ui_pick_rows(void)
{
    return ui_pick_first() + app.pick_n;
}

int ui_pick_max_scroll(void)
{
    int h = ui_pick_rows() * SET_H, room = SCREEN_H - SET_Y;
    return h > room ? h - room : 0;
}

static bool pick_is_top(const char *p)
{
    const char *c = strchr(p, ':');
    return strcmp(p, "/") == 0 || (c && strcmp(c, ":/") == 0);
}

static void pick_page(int dx, bool lit)
{
    gfx_clip(B, dx, 0, SCREEN_W, SCREEN_H);
    gfx_fill(B, dx, 0, SCREEN_W, SCREEN_H, C_BG);
    int sc = app.pick_scroll, n = ui_pick_rows(), first = ui_pick_first();
    const int ty = (SET_H - 1 - 16) / 2;
    gfx_clip(B, dx, 20, SCREEN_W, SCREEN_H);
    for (int i = 0; i < n - 1; i++)
        gfx_fill(B, dx + 8, SET_Y + (i + 1) * SET_H - 1 - sc, 240, 1, C_ZEBRA);
    if (lit && app.menu_sel >= 0 && app.menu_sel < n)
        highlight(dx, SET_Y + app.menu_vis - sc, SCREEN_W, SET_H - 1, 20, SET_Y + n * SET_H - sc, C_SEL);
    for (int i = 0; i < n; i++)
    {
        int y = SET_Y + i * SET_H - sc;
        if (y >= SCREEN_H || y + SET_H <= 20)
            continue;
        if (i < first)
        {
            if (app.pick_for == PICK_MUSIC)
            {
                // lit where there is converted music
                uint16_t c = app.pick_has_lib ? C_TEXT : C_FAINT;
                icon(B, dx + 8, y + ty, ICON_CHECK, app.pick_has_lib ? C_ACC : C_FAINT);
                font_draw(B, dx + 30, y + ty, 214, txt(S_PICK_USE), c);
            }
            else
            {
                icon(B, dx + 8, y + ty, ICON_LAUNCH, C_FAINT);
                font_draw(B, dx + 30, y + ty, 214, txt(S_PICK_CLEAR), C_TEXT);
            }
            continue;
        }
        const PickEntry *e = &app.pick[i - first];
        const char *name = app.pick_names + e->name;
        icon(B, dx + 8, y + ty, e->dir ? ICON_FOLDER : ICON_GAME, C_ACC);
        font_draw(B, dx + 30, y + ty, e->dir ? 196 : 214, name, C_TEXT);
        if (e->dir)
            text_r(B, dx + 244, y + ty, "›", C_DIM);
    }
    if (app.pick_n == 0)
        centered_at(dx + SCREEN_W / 2, SET_Y + first * SET_H + 24,
                    txt(app.pick_for == PICK_MUSIC ? S_PICK_NO_DIRS : S_PICK_NONE), C_DIM, 1);
    set_scrollbar(dx, sc, ui_pick_max_scroll());

    // the header: ‹ (up a folder), the folder (the end of its path, if long), ×
    gfx_clip(B, dx, 0, SCREEN_W, SCREEN_H);
    gfx_fill(B, dx, 0, SCREEN_W, 20, C_PANEL);
    text(B, dx + 6, 2, "‹", C_TEXT);
    icon(B, dx + 18, 2, ICON_FOLDER, C_ACC);
    const char *s = pick_is_top(app.pick_dir) ? txt(S_PICK_TOP) : app.pick_dir;
    const int room = 236 - 38 - 6;
    if (font_text_width(s) > room)
    {
        int ell = font_text_width("…");
        while (*s && font_text_width(s) + ell > room)
        {
            s++;
            while (((uint8_t)*s & 0xC0) == 0x80)
                s++;        // whole characters
        }
        int x = dx + 38;
        text(B, x, 2, "…", C_TEXT);
        text(B, x + ell, 2, s, C_TEXT);
    }
    else
        text(B, dx + 38, 2, s, C_TEXT);
    text(B, dx + 236, 2, "×", C_TEXT);
    gfx_unclip(B);
}

static void push_left(int dx)
{
    // what's drawn moves left, to make room for the page coming in at dx
    for (int y = 0; y < SCREEN_H; y++)
        memmove(B->px + y * SCREEN_W, B->px + y * SCREEN_W + (SCREEN_W - dx), dx * 2);
}

static void lang_page(int dx, bool settings);

// The page coming in at dx and the one it was opened from (pushed out to the left).
static bool settings_pages(int dx)
{
    bool anim = false;
    if (dx > 0)
    {
        // the page it was opened from (the top page, or Misc for Launcher)
        int parent = ui_page_parent(app.set_shown);
        anim = settings_page(parent, 0, app.set_page == parent);
        if (dx < SCREEN_W)
            push_left(dx);
    }
    if (dx < SCREEN_W)
    {
        anim |= settings_page(app.set_shown, dx,
                              app.set_page == app.set_shown && !app.picking && !app.choice_open && !app.lang_open);
        if (app.set_shown == app.set_page)
            dd_rising(DD_CHOICE, dx, app.choice_t);     // a setting's choices, under its row
        anim |= app.choice_t > 0 && app.choice_t < OV_TICKS && !hs_dd_on(DD_CHOICE);
    }
    return anim;
}

static bool draw_settings(void)
{
    // a page pushes the top page out to the left (and back), the picker that page
    int q = ease_out(clamp256(app.page_t * 256 / TAB_TICKS));
    int dx = SCREEN_W - SCREEN_W * q / 256;
    int qp = ease_out(clamp256(app.pick_t * 256 / TAB_TICKS));
    int px = SCREEN_W - SCREEN_W * qp / 256;
    int ql = ease_out(clamp256(app.lang_t * 256 / TAB_TICKS));
    int lx = SCREEN_W - SCREEN_W * ql / 256;
    if (px == 0)
    {
        pick_page(0, true);
        return draw_toast(SETTINGS_TOAST);
    }
    if (lx == 0)
    {
        lang_page(0, true);             // Language: the first start's page
        return draw_toast(SETTINGS_TOAST);
    }
    bool anim = settings_pages(dx);
    if (px < SCREEN_W)
    {
        push_left(px);
        pick_page(px, app.picking);
        anim = true;
    }
    if (lx < SCREEN_W)
    {
        push_left(lx);
        lang_page(lx, true);
        anim = true;
    }
    anim |= draw_toast(SETTINGS_TOAST);     // what a setting has to say (no music there, …)
    return anim || (app.page_t > 0 && app.page_t < TAB_TICKS);
}

// The first start: which language. Each in its own language; the header and
// the hint are in the highlighted one, so it reads as it will be.
// From the settings (Regional › Language) the same page, sliding in at dx like
// the others: ‹ and × in its header, no hint.
static void lang_page(int dx, bool settings)
{
    gfx_clip(B, dx < 0 ? 0 : dx, 0, SCREEN_W, SCREEN_H);
    gfx_fill(B, dx, 0, SCREEN_W, SCREEN_H, C_BG);
    gfx_fill(B, dx, 0, SCREEN_W, 20, C_PANEL);
    int hx = settings ? 18 : 8;
    if (settings)
    {
        text(B, dx + 6, 2, "‹", C_TEXT);
        text(B, dx + 236, 2, "×", C_TEXT);
    }
    icon(B, dx + hx, 2, ICON_REGIONAL, C_ACC);
    text(B, dx + hx + 20, 2, txt(S_LANGUAGE), C_TEXT);
    const int ty = (LANG_ROW_H - 1 - 16) / 2;
    for (int i = 0; i < LANG_COUNT - 1; i++)
        gfx_fill(B, dx + 8, SET_Y + (i + 1) * LANG_ROW_H - 1, 240, 1, C_ZEBRA);
    if (app.menu_sel >= 0 && app.menu_sel < LANG_COUNT)
        highlight(dx, SET_Y + app.menu_vis, SCREEN_W, LANG_ROW_H - 1, SET_Y, SET_Y + LANG_COUNT * LANG_ROW_H, C_SEL);
    for (int i = 0; i < LANG_COUNT; i++)
    {
        int y = SET_Y + i * LANG_ROW_H + ty;
        text(B, dx + 30, y, lang_name(lang_order(i)), C_TEXT);
        if (settings && lang_order(i) == app.set.lang)
            icon(B, dx + 8, y, 0x25CF, C_ACC);     // ● the one in use
    }
    if (!settings)
    {
        // where it can be changed later
        char where[96];
        snprintf(where, sizeof(where), "%s › %s", txt(S_SETTINGS), txt(S_REGIONAL));
        centered(B, 152, txt(S_LANG_LATER), C_DIM);     // (only at dx 0)
        centered(B, 168, where, C_DIM);
    }
    gfx_unclip(B);
}

static bool draw_lang(void)
{
    gfx_unclip(B);
    lang_page(0, false);
    return false;
}

static bool w_lang(int arg) { (void)arg; return draw_lang(); }
static bool w_settings(int arg) { (void)arg; return draw_settings(); }
static bool w_info(int arg) { (void)arg; return draw_info(); }
static bool w_queue(int arg) { (void)arg; return draw_queue(); }
static bool w_eq(int arg) { (void)arg; return draw_eq(); }
static bool w_eq_name(int arg) { (void)arg; return draw_eq_name(); }

// The panel over the player area: song info, the queue or the equalizer.
static bool (*panel_fn(Overlay ov))(int)
{
    return ov == OV_INFO ? w_info : (ov == OV_QUEUE ? w_queue : (ov == OV_EQ ? w_eq : NULL));
}

// ------------------------------------------------------------ slides by the hardware
//
// What slides over the bottom screen is drawn once into the layer over it
// (gfx_over_...) and the hardware moves it there, vblank by vblank; the
// screen's own drawing leaves it out meanwhile: only what's under it (and
// what changes there) is drawn. Something coming in is drawn when it
// starts; something going out is the screen as it showed then (a dropdown:
// drawn, it's not all the screen's width). At its end
// the screen is drawn whole the usual way and the layer goes. When anything
// else moves on the bottom screen too (or a toast shows), it's all drawn
// the usual way.

typedef enum { HS_NONE, HS_PANEL, HS_MENU, HS_FULL, HS_TABS, HS_DD, HS_PAGE, HS_KB } HsKind;

typedef struct {
    // the browser going up or down (the panel), a menu in the player, one
    // over all, lists sideways, a dropdown, settings pages pushing others out,
    // the search's keyboard (no results moving with it)
    HsKind kind;
    int key;            // which one: another is another slide
    bool in;            // coming in, else going out
    int clock;          // its clock: one going back is another slide
    int sub;            // the dropdown's kind (HS_DD); the picker (1) or the languages (2) coming in (HS_PAGE)
    int rise, from;     // a dropdown: how far it rises, from where (the rows it's seen in: above)
} Hs;

static Hs hs;
static uint16_t hs_acc;         // the tabs' pink last drawn into the layer (the panel)
bool ui_hw_slides_off;

static bool hs_on(HsKind k)
{
    return hs.kind == k && !ui_hw_slides_off;
}

static bool hs_tabs_on(void)
{
    return hs_on(HS_TABS);
}

static bool hs_kb_on(void)
{
    return hs_on(HS_KB) && !hs_drawing;
}

static bool hs_dd_on(DdKind k)
{
    return hs_on(HS_DD) && hs.sub == (int)k && !hs_drawing;
}

static bool between(int t, int max)
{
    return t > 0 && t < max;
}

static bool full_overlay(Overlay ov)
{
    return ov == OV_SETTINGS || ov == OV_LANG || ov == OV_EQ_NAME;
}

static bool (*full_fn(Overlay ov))(int)
{
    return ov == OV_SETTINGS ? w_settings : (ov == OV_LANG ? w_lang : w_eq_name);
}

// The clocks of what moves on the bottom screen.
enum { CK_SLIDE, CK_TAB, CK_OV, CK_PAGE, CK_PICK, CK_LANG, CK_CHOICE, CK_PRIDE, CK_PRESETS, CK_KB, CK_COUNT };

// Something else than what the clock ck moves, moving on the bottom screen.
static bool moving_else(int ck)
{
    const bool on[CK_COUNT] = {
        [CK_SLIDE] = between(app.slide, SLIDE_TICKS), [CK_TAB] = app.tab_anim > 0,
        [CK_OV] = between(app.ov_t, OV_TICKS),        [CK_PAGE] = between(app.page_t, TAB_TICKS),
        [CK_PICK] = between(app.pick_t, TAB_TICKS),    [CK_LANG] = between(app.lang_t, TAB_TICKS),
        [CK_CHOICE] = between(app.choice_t, OV_TICKS), [CK_PRIDE] = between(app.pride_t, OV_TICKS),
        [CK_PRESETS] = between(app.presets_t, OV_TICKS), [CK_KB] = between(app.kb_t, KB_TICKS),
    };
    for (int i = 0; i < CK_COUNT; i++)
        if (on[i] && i != ck)
            return true;
    return between(app.fpage_t, TAB_TICKS) || between(app.sheet_t, SHEET_TICKS)
           || app.im_t > 0 || (app.acc_key >= 0 && app.acc_t < ACC_TICKS);
}

// A dropdown moving now: its kind, clock, whether it opens, which clock.
static DdKind dd_moving(int *t, bool *open, int *ck)
{
    static const DdKind of[] = { [OV_SORT] = DD_SORT, [OV_ROWMENU] = DD_ROWMENU, [OV_PL_ADD] = DD_PL_ADD,
                                 [OV_IM] = DD_IM, [OV_SLEEP] = DD_SLEEP };
    DdKind k = (int)app.ov_vis < (int)(sizeof(of) / sizeof(of[0])) ? of[app.ov_vis] : DD_NONE;
    if (k != DD_NONE && between(app.ov_t, OV_TICKS)
        && (k == DD_SLEEP ? app.player_mode && app.slide == SLIDE_TICKS : !app.player_mode && app.slide == 0))
    {
        *t = app.ov_t, *open = app.overlay != OV_NONE, *ck = CK_OV;
        return k;
    }
    // the settings' (their page in place)
    if (app.ov_vis != OV_SETTINGS || app.ov_t != OV_TICKS || app.page_t != TAB_TICKS || app.pick_t || app.lang_t)
        return DD_NONE;
    if (between(app.choice_t, OV_TICKS) && app.set_shown == app.set_page)
        *t = app.choice_t, *open = app.choice_open, *ck = CK_CHOICE, k = DD_CHOICE;
    else if (between(app.pride_t, OV_TICKS) && app.set_shown == PAGE_THEME)
        *t = app.pride_t, *open = app.pride_open, *ck = CK_PRIDE, k = DD_PRIDE;
    else if (between(app.presets_t, OV_TICKS) && app.set_shown == PAGE_THEME)
        *t = app.presets_t, *open = app.presets_open, *ck = CK_PRESETS, k = DD_PRESETS;
    return k;
}

// What slides on the bottom screen now, if the hardware can move it.
static bool hs_now(Hs *h)
{
    *h = (Hs){ .kind = HS_NONE };
    if (ui_hw_slides_off || app.debug_at == DEBUG_BOTTOM || (app.frame < app.toast_until && app.toast[0]))
        return false;
    bool opening = app.overlay != OV_NONE, open;
    int t, ck;
    DdKind dd;
    Dropdown d;
    if (between(app.slide, SLIDE_TICKS) && !full_overlay(app.ov_vis) && app.ov_vis != OV_SLEEP
        && !moving_else(CK_SLIDE))
        *h = (Hs){ HS_PANEL, app.player_mode, !app.player_mode, app.slide, 0, 0, 0 };
    else if (panel_fn(app.ov_vis) && between(app.ov_t, OV_TICKS) && app.player_mode && app.slide == SLIDE_TICKS
             && !moving_else(CK_OV))
        *h = (Hs){ HS_MENU, (int)app.ov_vis * 2 + opening, opening, app.ov_t, 0, 0, 0 };
    else if (full_overlay(app.ov_vis) && between(app.ov_t, OV_TICKS) && !moving_else(CK_OV))
        *h = (Hs){ HS_FULL, (int)app.ov_vis * 2 + opening, opening, app.ov_t, 0, 0, 0 };
    else if (app.tab_anim > 0 && !app.player_mode && app.slide == 0 && app.ov_vis == OV_NONE
             && app.tab != TAB_SEARCH && app.tab_prev != TAB_SEARCH && !moving_else(CK_TAB))
        *h = (Hs){ HS_TABS, (int)app.tab * 4 + app.tab_dir + 1, true, app.tab_anim, 0, 0, 0 };
    else if (between(app.kb_t, KB_TICKS) && app.tab == TAB_SEARCH && !app.player_mode && app.slide == 0
             && app.ov_vis == OV_NONE && app.n_items == 0 && app.sheet_t == 0 && !moving_else(CK_KB))
        *h = (Hs){ HS_KB, app.kb_up, app.kb_up, app.kb_t, 0, 0, 0 };
    else if ((dd = dd_moving(&t, &open, &ck)) != DD_NONE && !moving_else(ck) && ui_dropdown(dd, &d))
        *h = (Hs){ HS_DD, (int)dd * 2 + open, open, t, (int)dd, d.from - d.y0, d.from };
    else if (app.ov_vis == OV_SETTINGS && app.ov_t == OV_TICKS)
    {
        // a page pushing another one out: its page, the picker or the languages
        int sub = between(app.page_t, TAB_TICKS) ? 0 : (between(app.pick_t, TAB_TICKS) ? 1 : 2);
        const int clocks[3] = { app.page_t, app.pick_t, app.lang_t }, cks[3] = { CK_PAGE, CK_PICK, CK_LANG };
        bool in[3] = { app.set_page != PAGE_TOP && app.set_page == app.set_shown, app.picking, app.lang_open };
        // (the others in place, out of sight)
        if (between(clocks[sub], TAB_TICKS) && !moving_else(cks[sub]) && (sub == 1 || !app.pick_t)
            && (sub == 2 || !app.lang_t))
            *h = (Hs){ HS_PAGE, (app.set_shown * 3 + sub) * 2 + in[sub], in[sub], clocks[sub], sub, 0, 0 };
    }
    return h->kind != HS_NONE;
}

// Its clock's way (+1 up, -1 down).
static int hs_dir(const Hs *h)
{
    if (h->kind == HS_TABS)
        return -1;
    if (h->kind == HS_PANEL)
        return h->key ? 1 : -1;
    return h->in ? 1 : -1;
}

static int hs_max(const Hs *h)
{
    return h->kind == HS_PANEL ? SLIDE_TICKS
           : h->kind == HS_KB  ? KB_TICKS
           : (h->kind == HS_TABS || h->kind == HS_PAGE ? TAB_TICKS : OV_TICKS);
}

// Where the layer's (0, 0) is with its clock at t (as the usual drawing has it).
static void hs_pos(const Hs *h, int t, int16_t *x, int16_t *y)
{
    *x = *y = 0;
    int p = ease_out(clamp256(t * 256 / OV_TICKS));
    switch (h->kind)
    {
    case HS_PANEL: *y = (int16_t)(PANEL_DOWN * smooth256(t * 256 / SLIDE_TICKS) / 256); break;
    case HS_MENU: *y = (int16_t)(PANEL_DOWN * (256 - p) / 256); break;
    case HS_FULL: *y = (int16_t)(SCREEN_H * (256 - p) / 256); break;
    case HS_DD: *y = (int16_t)(h->rise * (256 - p) / 256); break;
    case HS_KB: *y = (int16_t)(SCREEN_H - (SCREEN_H - KB_Y) * ease_io(t * 256 / KB_TICKS) / 256 - KB_Y); break;   // (as search_layers)
    case HS_TABS:
    {
        int q = (TAB_TICKS - t) * 256 / TAB_TICKS;
        q = 256 - (256 - q) * (256 - q) / 256;
        int off = app.tab_dir * (SCREEN_W - SCREEN_W * q / 256);   // the new list's x
        *x = (int16_t)(app.tab_dir > 0 ? off - SCREEN_W : off);     // [old | new], or [new | old]
        break;
    }
    case HS_PAGE:
    {
        int q = ease_out(clamp256(t * 256 / TAB_TICKS));
        *x = (int16_t)(-SCREEN_W * q / 256);        // [the page | the one coming in at 256 - 256 * q / 256]
        break;
    }
    default: break;
    }
}

static bool w_panel(int oy) { return draw_panel(oy); }
static bool w_list(int oy) { return draw_list(oy); }
static bool w_tabs(int fade_oy)
{
    draw_tabs_at(0, fade_oy);
    return false;
}
static bool w_dd(int kind)
{
    Dropdown d;
    if (ui_dropdown((DdKind)kind, &d))
        dd_draw(&d, 0, 0, 256);
    return false;
}
// The settings' pages as they are (not moving), without the picker or the languages.
static bool w_pages(int dx) { return settings_pages(dx); }
static bool w_picker(int arg)
{
    pick_page(0, app.picking);
    return (void)arg, false;
}
static bool w_languages(int arg)
{
    lang_page(0, true);
    return (void)arg, false;
}
static bool w_keys(int arg)
{
    draw_keys(KB_Y, false);
    return (void)arg, false;
}
static bool w_none(int arg) { return (void)arg, false; }

// What fn draws (on a see-through picture: what it leaves out shows what's
// under), its rows y0..y1 - 1, into the layer at x = half * 256: now, or (a
// strip) at the next gfx_present.
static void hs_draw(bool (*fn)(int), int arg, int half, int y0, int y1, bool strip)
{
    // what drawing notes for the screen's own drawing (its moving parts, its
    // scrolling text) stays as it was
    static UiRect mvs[UI_MOVING_MAX];
    static bool mva[UI_MOVING_MAX], mvp[UI_MOVING_MAX];
    int mvn = mv_n[SCREEN_BOTTOM], mqn = mq_n[SCREEN_BOTTOM];
    uint32_t mqu = mq_used[SCREEN_BOTTOM];
    memcpy(mvs, mv[SCREEN_BOTTOM], sizeof(mvs));
    memcpy(mva, mv_alone[SCREEN_BOTTOM], sizeof(mva));
    memcpy(mvp, mv_apart[SCREEN_BOTTOM], sizeof(mvp));
    Canvas *real = B;
    B = &scratch;
    gfx_unlimit(B);
    gfx_fill(B, 0, y0, SCREEN_W, y1 - y0, 0);
    hs_drawing = true;
    fn(arg);
    hs_drawing = false;
    gfx_unclip(B);
    B = real;
    memcpy(mv[SCREEN_BOTTOM], mvs, sizeof(mvs));
    memcpy(mv_alone[SCREEN_BOTTOM], mva, sizeof(mva));
    memcpy(mv_apart[SCREEN_BOTTOM], mvp, sizeof(mvp));
    mv_n[SCREEN_BOTTOM] = mvn;
    mq_n[SCREEN_BOTTOM] = mqn;
    mq_used[SCREEN_BOTTOM] = mqu;
    if (strip)
        gfx_over_strip(scratch_px + y0 * SCREEN_W, half, y0, y1);
    else
        gfx_over_load(scratch_px + y0 * SCREEN_W, half, y0, y1);
}

// The layer gets what slides.
static void hs_start(const Hs *h)
{
    int ly0 = LIST_Y, ly1 = LIST_Y + ROWS * ROW_H;
    switch (h->kind)
    {
    case HS_PANEL:
        if (h->in)
            hs_draw(w_panel, 0, 0, 0, SCREEN_H, false);
        else
            gfx_over_take(0, 0, SCREEN_H);
        gfx_over_show(0, SCREEN_H);
        hs_acc = tabs_accent(0);
        break;
    case HS_MENU:
        if (h->in)
            hs_draw(panel_fn(app.ov_vis), 0, 0, 0, PANEL_DOWN, false);
        else
            gfx_over_take(0, 0, PANEL_DOWN);
        gfx_over_show(0, PANEL_DOWN);      // it rises from behind the tabs
        break;
    case HS_FULL:
        if (h->in)
            hs_draw(full_fn(app.ov_vis), 0, 0, 0, SCREEN_H, false);
        else
            gfx_over_take(0, 0, SCREEN_H);
        gfx_over_show(0, SCREEN_H);
        break;
    case HS_TABS:
        // the old list on the left of the new one (it comes in from the right), or on its right
        gfx_over_load(old_list, app.tab_dir > 0 ? 0 : 1, ly0, ly1);
        hs_draw(w_list, 0, app.tab_dir > 0 ? 1 : 0, ly0, ly1, false);
        memcpy(new_list, scratch_px + ly0 * SCREEN_W, sizeof(new_list));
        gfx_over_show(ly0, ly1);
        break;
    case HS_DD:
        // risen (on a see-through picture), seen above where it rises from
        hs_draw(w_dd, h->sub, 0, 0, h->from, false);
        gfx_over_show(0, h->from);
        break;
    case HS_KB:
        // the keys where they settle: drawn, or (going down) as the screen
        // shows them; see-through above them (it shows as it moves down)
        if (h->in)
            hs_draw(w_keys, 0, 0, 0, SCREEN_H, false);
        else
        {
            hs_draw(w_none, 0, 0, 0, KB_Y, false);
            gfx_over_take(0, KB_Y, SCREEN_H);
        }
        gfx_over_show(KB_Y, SCREEN_H);
        break;
    case HS_PAGE:
        // [the page it was opened from | the one coming in]: the one the screen
        // shows (the first coming in, the second going out) taken from it
        if (h->in)
            gfx_over_take(0, 0, SCREEN_H);
        else if (h->sub == 0)
            hs_draw(w_pages, SCREEN_W, 0, 0, SCREEN_H, false);
        else
        {
            int q = ease_out(clamp256(app.page_t * 256 / TAB_TICKS));
            hs_draw(w_pages, SCREEN_W - SCREEN_W * q / 256, 0, 0, SCREEN_H, false);
        }
        if (!h->in)
            gfx_over_take(1, 0, SCREEN_H);
        else if (h->sub == 0)
            hs_draw(w_pages, 0, 1, 0, SCREEN_H, false);
        else
            hs_draw(h->sub == 1 ? w_picker : w_languages, 0, 1, 0, SCREEN_H, false);
        gfx_over_show(0, SCREEN_H);
        break;
    default:
        break;
    }
}

// Where it is from the next vblank on (and the tabs' color in it, while the browser slides).
static void hs_track(uint32_t vbl)
{
    int16_t xs[OVER_PATH], ys[OVER_PATH];
    int dir = hs_dir(&hs), max = hs_max(&hs);
    int n = 0, t = hs.clock;
    while (n < OVER_PATH)
    {
        hs_pos(&hs, t, &xs[n], &ys[n]);
        n++;
        if (t <= 0 || t >= max)
            break;
        t += dir;
    }
    gfx_over_track(vbl + 1, xs, ys, n);
    if (hs.kind == HS_PANEL)
    {
        int oy = ys[0];
        if (tabs_accent(oy) != hs_acc)
        {
            hs_acc = tabs_accent(oy);
            hs_draw(w_tabs, oy, 0, 0, TAB_H, true);
        }
    }
}

void ui_slides_stop(void)
{
    hs.kind = HS_NONE;
    gfx_over_hide();
}

int ui_bottom_tick(uint32_t vbl, UiRect *part)
{
    *part = (UiRect){ 0, 0, 0, 0 };
    Hs want;
    bool hw = hs_now(&want);
    int r = HW_ON;
    if (hs.kind != HS_NONE)
    {
        if (!hw || want.kind != hs.kind || want.key != hs.key || (want.clock - hs.clock) * hs_dir(&hs) < 0)
        {
            // at its end, or something else moves now: drawn whole the usual way, the layer goes
            ui_slides_stop();
            return HW_DRAW;
        }
        hs.clock = want.clock;
    }
    else if (hw && !gfx_over_shown())
    {
        hs_start(&want);
        hs = want;
        // what's under it: drawn whole without it. Coming in, the screen shows
        // that already (but rarely: one menu for another): a frame later is
        // soon enough, this one has drawn what comes in. Settings pages: all
        // of the screen in the layer.
        r |= HW_DRAW;
        if ((want.in && want.kind != HS_TABS) || want.kind == HS_PAGE)
            r |= HW_LATER;
    }
    else
        return 0;
    hs_track(vbl);
    if (hs.kind == HS_TABS)
        *part = (UiRect){ 0, 0, SCREEN_W, TAB_H };     // the tabs' highlight glides
    return r;
}

#ifndef __NDS__
// (tests) The bottom screen drawn whole the usual way (no slide by the
// hardware) into out; nothing else changes.
void ui_bottom_usual(uint16_t *out)
{
    static Canvas c0;
    static uint16_t px[SCREEN_W * SCREEN_H];
    static UiRect mvs[UI_MOVING_MAX];
    static bool mva[UI_MOVING_MAX], mvp[UI_MOVING_MAX];
    static Mq mqs[MQ_MAX];
    static uint16_t wide[MQ_WIDE][MQ_W * ROW_H], narrow[MQ_MAX - MQ_WIDE][MQ_NARROW_W * ROW_H];
    Canvas *c = gfx_canvas(SCREEN_BOTTOM);
    c0 = *c;
    memcpy(px, c->px, sizeof(px));
    memcpy(mvs, mv[SCREEN_BOTTOM], sizeof(mvs));
    memcpy(mva, mv_alone[SCREEN_BOTTOM], sizeof(mva));
    memcpy(mvp, mv_apart[SCREEN_BOTTOM], sizeof(mvp));
    memcpy(mqs, mq[SCREEN_BOTTOM], sizeof(mqs));
    memcpy(wide, mq_wide[SCREEN_BOTTOM], sizeof(wide));
    memcpy(narrow, mq_narrow[SCREEN_BOTTOM], sizeof(narrow));
    int mvn = mv_n[SCREEN_BOTTOM], mqn = mq_n[SCREEN_BOTTOM];
    uint32_t mqu = mq_used[SCREEN_BOTTOM];
    static UiRect boxes[BTN_COUNT];
    memcpy(boxes, btn_box, sizeof(boxes));
    bool again = ui_again;
    ui_again = false;
    gfx_unlimit(c);
    ui_hw_slides_off = true;
    ui_draw_bottom();
    ui_hw_slides_off = false;
    ui_again = again;
    memcpy(out, c->px, sizeof(px));
    *c = c0;
    memcpy(c->px, px, sizeof(px));
    memcpy(mv[SCREEN_BOTTOM], mvs, sizeof(mvs));
    memcpy(mv_alone[SCREEN_BOTTOM], mva, sizeof(mva));
    memcpy(mv_apart[SCREEN_BOTTOM], mvp, sizeof(mvp));
    memcpy(mq[SCREEN_BOTTOM], mqs, sizeof(mqs));
    memcpy(mq_wide[SCREEN_BOTTOM], wide, sizeof(wide));
    memcpy(mq_narrow[SCREEN_BOTTOM], narrow, sizeof(narrow));
    mv_n[SCREEN_BOTTOM] = mvn;
    mq_n[SCREEN_BOTTOM] = mqn;
    mq_used[SCREEN_BOTTOM] = mqu;
    memcpy(btn_box, boxes, sizeof(boxes));
}
#endif

static bool draw_bottom(void);

bool ui_draw_bottom(void)
{
    B = gfx_canvas(SCREEN_BOTTOM);
    moving_clear(SCREEN_BOTTOM);
    if (app.debug_at == DEBUG_BOTTOM)
    {
        debug_draw(B);
        return true;
    }
    mq_begin(SCREEN_BOTTOM, B);
    bool anim = draw_bottom();
    mq_end(SCREEN_BOTTOM, B);
    return anim;
}

static bool draw_bottom(void)
{
    if (B->limited && mq_in_place(SCREEN_BOTTOM, B))
        return false;               // only scrolling text moved there
    gfx_unclip(B);
    int p = ov_progress();
    // what slides by the hardware is left out here (it's in the layer over the screen)
    bool hw_full = hs_on(HS_FULL), hw_menu = hs_on(HS_MENU), hw_panel = hs_on(HS_PANEL);
    if (app.ov_vis == OV_SETTINGS && p >= 256 && !hw_full)
        return hs_on(HS_PAGE) ? false : draw_settings();    // (the layer has all of it)
    if (app.ov_vis == OV_EQ_NAME && p >= 256 && !hw_full)
        return draw_eq_name();
    if (app.ov_vis == OV_LANG && p >= 256 && !hw_full)
        return draw_lang();

    int oy = app_panel_offset();
    // (a lit button: drawn again when it goes out, main.c)
    // (the play / pause morph, the knob growing: only their places, main.c)
    bool anim = app.slide > 0 && app.slide < SLIDE_TICKS && !hw_panel;
    if (oy > 0 || hw_panel)
    {
        bool (*panel)(int) = panel_fn(app.ov_vis);
        if (panel && p >= 256 && !hw_menu)
            anim |= panel(0);
        else
        {
            anim |= draw_player_area();
            if (panel && !hw_menu)
            {
                // rises from behind the tabs
                shifted(panel, 0, 0, 0, SCREEN_W, PANEL_DOWN, PANEL_DOWN * (256 - p) / 256, PANEL_DOWN);
                anim = true;
            }
        }
    }
    if (!hw_panel)
        anim |= draw_panel(oy);
    if (app.ov_vis == OV_SLEEP)
    {
        Dropdown d;
        if (ui_dropdown(DD_SLEEP, &d))
        {
            dd_draw(&d, 0, 0, p);
            anim |= p < 256 && !hs_dd_on(DD_SLEEP);
        }
    }
    if (oy >= PANEL_DOWN / 2)
        anim |= draw_toast_at((SCREEN_W - 228) / 2, PLAYER_TOAST);   // the player's (Hold, a song that can't play)
    if (full_overlay(app.ov_vis) && !hw_full)
    {
        shifted(full_fn(app.ov_vis), 0, 0, 0, SCREEN_W, SCREEN_H, SCREEN_H * (256 - p) / 256, SCREEN_H);
        anim = true;
    }
    return anim;
}
