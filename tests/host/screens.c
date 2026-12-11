// SPDX-License-Identifier: GPL-3.0-or-later
//
// Runs the real app (main.c) on the PC: taps, holds and drags through the
// UI like a person would, and writes screenshots of both screens.
//
//   ./screens /path/to/card/music out_dir

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#define DSPLAYER_NO_MAIN
#include "../../arm9/source/main.c"
#include "../../arm9/source/viz.h"

#include "hostsim.h"

static const char *out_dir;
static int16_t blk_l[4096], blk_r[4096];
static uint32_t play_clock;     // vblanks since the last simulated block
static int failures;
static int toast_warnings;     // toasts that scroll even with a short name in them
static bool film_on;        // ./screens card out frames: also write every frame of the song changes

// A vblank, as on the DS: the interrupt, then what was drawn to the screens.
static void vblank(void)
{
    vblank_count++;
    gfx_vblank(vblank_count);
    gfx_present();
}

// One vblank. The simulated ARM7 finishes a 4096-frame block every 7.5 vblanks.
static void tick(uint32_t held)
{
    vblank();
    sim_set_keys(0, held);
    app_tick();
    play_clock += 2;
    if (play_clock >= 15)
    {
        play_clock -= 15;
        sim_play_block(blk_l, blk_r);
    }
}

// One vblank with a key going down (pressed in this frame).
static void tick_down(uint32_t key)
{
    vblank();
    sim_set_keys(key, key);
    app_tick();
    play_clock += 2;
    if (play_clock >= 15)
    {
        play_clock -= 15;
        sim_play_block(blk_l, blk_r);
    }
}

static void run(int n)
{
    for (int i = 0; i < n; i++)
        tick(0);
}

static void press(uint32_t key)
{
    vblank();
    sim_set_keys(key, key);
    app_tick();
    run(2);
}

// (the stylus going down shows in the keys pressed, as on the DS)
static void tap(int x, int y)
{
    sim_set_touch(x, y);
    tick_down(KEY_TOUCH);
    tick(KEY_TOUCH);
    run(2);
}

static void hold(int x, int y, int ticks)
{
    sim_set_touch(x, y);
    for (int i = 0; i < ticks; i++)
        if (i == 0)
            tick_down(KEY_TOUCH);
        else
            tick(KEY_TOUCH);
}

static void drag_to(int x, int y, int steps)
{
    int x0 = tp.x, y0 = tp.y;
    for (int i = 1; i <= steps; i++)
    {
        sim_set_touch(x0 + (x - x0) * i / steps, y0 + (y - y0) * i / steps);
        tick(KEY_TOUCH);
    }
}

static void release(void)
{
    run(2);
}

static void shot(const char *name)
{
    // draw now, whatever the frame timing
    redraw = true;
    ui_draw_top();
    ui_draw_bottom();
    char path[512];
    snprintf(path, sizeof(path), "%s/%s.ppm", out_dir, name);
    FILE *f = fopen(path, "wb");
    fprintf(f, "P6\n256 400\n255\n");
    static uint16_t seen[SCREEN_W * SCREEN_H];
    gfx_bottom_seen(seen, vblank_count + 1);        // (with what slides over it)
    const uint16_t *s[2] = { gfx_canvas(SCREEN_TOP)->px, seen };
    for (int y = 0; y < 400; y++)
    {
        for (int x = 0; x < 256; x++)
        {
            uint16_t p = 0;
            if (y < 192) p = s[0][y * 256 + x];
            else if (y >= 208) p = s[1][(y - 208) * 256 + x];
            int r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
            if (y >= 192 && y < 208) r = g = b = 3;
            fputc((r << 3) | (r >> 2), f);
            fputc((g << 3) | (g >> 2), f);
            fputc((b << 3) | (b >> 2), f);
        }
    }
    fclose(f);
}

// Run n vblanks; with filming on, save the top (or bottom) screen of every one.
static void film_screen(const char *prefix, int n, Screen which)
{
    for (int i = 0; i < n; i++)
    {
        tick(0);
        if (!film_on)
            continue;
        if (which == SCREEN_TOP)
            ui_draw_top();
        else
            ui_draw_bottom();
        char path[512];
        snprintf(path, sizeof(path), "%s/%s_%03d.ppm", out_dir, prefix, i);
        FILE *f = fopen(path, "wb");
        fprintf(f, "P6\n256 192\n255\n");
        static uint16_t seen[SCREEN_W * SCREEN_H];
        gfx_bottom_seen(seen, vblank_count + 1);
        const uint16_t *s = which == SCREEN_TOP ? gfx_canvas(which)->px : seen;
        for (int k = 0; k < 256 * 192; k++)
        {
            int r = s[k] & 31, g = (s[k] >> 5) & 31, b = (s[k] >> 10) & 31;
            fputc((r << 3) | (r >> 2), f);
            fputc((g << 3) | (g >> 2), f);
            fputc((b << 3) | (b >> 2), f);
        }
        fclose(f);
    }
}

// Run n vblanks; with filming on, save both screens every second one (on the
// DS each screen is drawn every second frame: 30 per second).
static int film_n;
static void film_both(const char *prefix, int n)
{
    for (int i = 0; i < n; i++)
    {
        tick(0);
        if (!film_on || (i & 1))
            continue;
        char name[64];
        snprintf(name, sizeof(name), "%s_%03d", prefix, film_n++);
        shot(name);
    }
}

// A tap, filmed.
static void film_tap(const char *prefix, int x, int y, int after)
{
    sim_set_touch(x, y);
    tick(KEY_TOUCH);
    tick(KEY_TOUCH);
    film_both(prefix, after);
}

static void film(const char *prefix, int n)
{
    film_screen(prefix, n, SCREEN_TOP);
}

// Written the Swiss way: «…» (French in France: « … »), "?" without a space
// before it in French, ss in German (other than in words with ss everywhere).
static bool swiss_only(const char *t, bool french)
{
    if (french)
    {
        const char *q = strstr(t, "«");
        return (q && q[strlen("«")] != ' ') || (strchr(t, '?') && !strstr(t, " ?"));
    }
    if (strstr(t, "«"))
        return true;
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", t);
    static const char *const everywhere[] = { "Aussetzer", "Bass", "lässt", "Progress" };
    for (size_t i = 0; i < sizeof(everywhere) / sizeof(everywhere[0]); i++)
        for (char *p; (p = strstr(buf, everywhere[i])) != NULL;)
            memset(p, '_', strlen(everywhere[i]));
    return strstr(buf, "ss") != NULL;
}

static void check(bool ok, const char *what)
{
    if (!ok)
    {
        printf("FAIL: %s\n", what);
        failures++;
    }
    else
        printf("ok:   %s\n", what);
}

// Settings › Regional (showing) › Language: the first start's page; a language on it.
static void lang_pick(int lang)
{
    tap(100, SET_Y + 0 * SET_H + 10);
    run(TAB_TICKS + 2);
    tap(100, SET_Y + lang_index(lang) * LANG_ROW_H + 10);
    run(TAB_TICKS + 2);
}

// A setting with choices: its row tapped, they open under it; then one of them.
static void set_choose(int row, int option)
{
    tap(100, ui_set_row_y(app.set_page, row) - ui_set_scroll(app.set_page) + 10);
    run(OV_TICKS);
    Dropdown d;
    if (!app.choice_open || !ui_dropdown(DD_CHOICE, &d))
    {
        check(false, "a setting's choices open");
        return;
    }
    tap((d.x0 + d.x1) / 2, d.y0 + 20 + option * DD_ROW + 8);
    run(OV_TICKS);
}

// What the app's own frames left on a screen equals a whole drawing of it now
// (nothing left stale by drawing only parts).
// Just after the whole drawing every 10 s: a test of what's drawn in parts
// won't meet it.
static void after_full_redraw(void)
{
    for (int i = 0; i < 700 && app.frame % 300 != 2; i++)
        run(1);
    run(12);                            // (both screens drawn by then)
}

static bool screen_like_whole(Screen s)
{
    static uint16_t was[SCREEN_W * SCREEN_H];
    memcpy(was, gfx_canvas(s)->px, sizeof(was));
    gfx_canvas(s)->rows_only = false;   // (drawn whole here: the screen gets all of it)
    redraw = true;
    if (s == SCREEN_TOP)
        ui_draw_top();
    else
        ui_draw_bottom();
    int diff = 0, x0 = SCREEN_W, y0 = SCREEN_H, x1 = -1, y1 = -1;
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
        if (was[i] != gfx_canvas(s)->px[i])
        {
            diff++;
            int x = i % SCREEN_W, y = i / SCREEN_W;
            x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1;
            y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
        }
    if (diff)
        printf("  (%d pixels differ, in x %d..%d, y %d..%d)\n", diff, x0, x1, y0, y1);
    return diff == 0;
}

// A redraw of only the rows where text scrolls equals a whole one, a moment
// later (the text has moved on).
static bool partial_like_whole(Screen s)
{
    static uint16_t part[SCREEN_W * SCREEN_H];
    bool (*draw)(void) = s == SCREEN_TOP ? ui_draw_top : ui_draw_bottom;
    gfx_canvas(s)->rows_only = false;   // (drawn whole here: the screen gets all of it)
    redraw = true;
    draw();
    UiRect parts[UI_MOVING_MAX];
    int n = ui_moving(s, parts, UI_MOVING_MAX);
    if (n == 0)
        return false;
    uint32_t frame = app.frame;
    app.frame += 37;
    app.vinyl_rot += 200;
    memcpy(part, gfx_canvas(s)->px, sizeof(part));
    draw_screen(s, n, parts);
    bool moved = memcmp(part, gfx_canvas(s)->px, sizeof(part)) != 0;
    memcpy(part, gfx_canvas(s)->px, sizeof(part));
    draw();
    bool same = memcmp(part, gfx_canvas(s)->px, sizeof(part)) == 0;
    app.frame = frame;
    return moved && same;
}

// The top screen drawn whole as it is now, with its background left out under
// the covers (they're drawn over it), equals it with the background drawn
// there too; it stays as drawn.
static bool top_hole_like_none(void)
{
    static uint16_t was[SCREEN_W * SCREEN_H], with[SCREEN_W * SCREEN_H];
    Canvas *c = gfx_canvas(SCREEN_TOP);
    memcpy(was, c->px, sizeof(was));
    // (what's left under the covers: something they must draw over)
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
        c->px[i] = 0xFC1F;
    c->rows_only = false;
    ui_draw_top();
    memcpy(with, c->px, sizeof(with));
    ui_bg_hole_off = true;
    ui_draw_top();
    ui_bg_hole_off = false;
    bool same = memcmp(with, c->px, sizeof(with)) == 0;
    if (!same)
    {
        int x0 = SCREEN_W, y0 = SCREEN_H, x1 = -1, y1 = -1;
        for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
            if (with[i] != c->px[i])
            {
                int x = i % SCREEN_W, y = i / SCREEN_W;
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1, y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
            }
        printf("  (left out under the cover, not drawn over: x %d..%d, y %d..%d)\n", x0, x1, y0, y1);
    }
    memcpy(c->px, was, sizeof(was));
    return same;
}


// A song change drawn in its stage's moving parts (each stage's first drawing
// whole, as main.c does) looks like it drawn whole, all the way; frames 1 to
// 3 vblanks apart. How much of the screen its parts were, on average: sc_part_pct.
static int sc_part_pct;
static bool song_change_like_whole(const char *what)
{
    static uint16_t part[SCREEN_W * SCREEN_H];
    Canvas *c = gfx_canvas(SCREEN_TOP);
    int total = SA_STACK(app.sa_kind) ? SA_STACK_TICKS : (app.sa_kind == SA_JUMP ? SA_PRE_TICKS : 0) + SA_TICKS;
    int ph = -2, n_parts = 0, bad = 0, wholes = 0;
    long px_parts = 0;
    for (int t = 0, k = 0; t < total; t += 1 + k++ % 3)
    {
        app.sa_t = t;
        app.frame++;
        app.vinyl_rot += 7;
        UiRect parts[UI_MOVING_MAX];
        int n = ui_moving(SCREEN_TOP, parts, UI_MOVING_MAX);
        if (ui_song_change_phase() != ph || n == 0)
        {
            ph = ui_song_change_phase();
            c->rows_only = false;
            ui_draw_top();
            wholes++;
            continue;
        }
        for (int i = 0; i < n; i++)
            px_parts += (parts[i].x1 - parts[i].x0) * (parts[i].y1 - parts[i].y0);
        draw_screen(SCREEN_TOP, n, parts);
        n_parts++;
        memcpy(part, c->px, sizeof(part));
        c->rows_only = false;
        ui_draw_top();
        int x0 = SCREEN_W, y0 = SCREEN_H, x1 = -1, y1 = -1, diff = 0;
        for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
            if (part[i] != c->px[i])
            {
                int x = i % SCREEN_W, y = i / SCREEN_W;
                diff++;
                x0 = x < x0 ? x : x0, x1 = x > x1 ? x : x1, y0 = y < y0 ? y : y0, y1 = y > y1 ? y : y1;
            }
        if (diff && bad++ < 3)
            printf("  (%s, t %d, stage %d: %d pixels differ, x %d..%d, y %d..%d)\n", what, t, ph, diff, x0, x1, y0,
                   y1);
        if (!top_hole_like_none() && bad++ < 3)
            printf("  (%s, t %d, stage %d: the background under the covers left out shows)\n", what, t, ph);
    }
    sc_part_pct = n_parts ? (int)(px_parts * 100 / n_parts / (SCREEN_W * SCREEN_H)) : 0;
    printf("%s: %d drawings in parts (%d%% of the screen each), %d whole, %d unlike whole\n", what, n_parts,
           sc_part_pct, wholes, bad);
    return n_parts > 0 && bad == 0;
}

// The top screen as drawn equals it drawn whole now; it stays as drawn (the
// drawing goes on from it).
static bool top_like_whole_keep(void)
{
    static uint16_t was[SCREEN_W * SCREEN_H];
    Canvas *c = gfx_canvas(SCREEN_TOP);
    memcpy(was, c->px, sizeof(was));
    c->rows_only = false;
    ui_draw_top();
    bool same = memcmp(was, c->px, sizeof(was)) == 0;
    memcpy(c->px, was, sizeof(was));
    return same;
}

// The bottom screen as drawn equals it drawn whole now; it stays as drawn.
static bool bottom_like_whole_keep(void)
{
    static uint16_t was[SCREEN_W * SCREEN_H];
    Canvas *c = gfx_canvas(SCREEN_BOTTOM);
    memcpy(was, c->px, sizeof(was));
    c->rows_only = false;
    ui_draw_bottom();
    bool same = memcmp(was, c->px, sizeof(was)) == 0;
    memcpy(c->px, was, sizeof(was));
    return same;
}

// How many times the top screen was drawn whole in the frames logged since `from`.
static int top_wholes_since(uint32_t from)
{
    int n = 0;
    for (uint32_t i = from; i < perf_logged; i++)
        n += perf_log[i % PERF_LOG].draw[0] == 255;
    return n;
}

static int bottom_wholes_since(uint32_t from)
{
    int n = 0;
    for (uint32_t i = from; i < perf_logged; i++)
        n += perf_log[i % PERF_LOG].draw[1] == 255;
    return n;
}

// ---- slides moved by the hardware (the layer over the bottom screen)

// The bottom screen as it shows next (the layer over the canvas) against its
// usual drawing now: how many pixels differ.
static int hw_unlike(void)
{
    static uint16_t seen[SCREEN_W * SCREEN_H], usual[SCREEN_W * SCREEN_H];
    gfx_bottom_seen(seen, vblank_count + 1);
    ui_bottom_usual(usual);
    int n = 0, x0 = 999, y0 = 999, x1 = -1, y1 = -1;
    for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
        if (seen[i] != usual[i])
        {
            n++;
            int x = i % SCREEN_W, y = i / SCREEN_W;
            x0 = x < x0 ? x : x0, y0 = y < y0 ? y : y0, x1 = x > x1 ? x : x1, y1 = y > y1 ? y : y1;
        }
    if (n && getenv("HW_DIFF"))
        printf("  unlike: %d pixels in %d,%d..%d,%d\n", n, x0, y0, x1, y1);
    if (n && getenv("HW_DIFF2"))
        for (int i = 0, k = 0; i < SCREEN_W * SCREEN_H && k < 6; i++)
            if (seen[i] != usual[i])
            {
                printf("    at %d,%d: seen %04x usual %04x\n", i % SCREEN_W, i / SCREEN_W, seen[i], usual[i]);
                k++;
            }
    return n;
}

// A slide just begun on the bottom screen, frame by frame: moved by the
// hardware, looking as drawn the usual way (but for scrolling text in what
// slides: it waits in the layer; at most max_unlike pixels), the bottom
// screen drawn whole only a few times. Then as drawn whole, the layer gone.
static bool hw_first_bare;      // (the last one) its first frame drew neither screen
static int hw_wholes;           // (the last one) the bottom screen drawn whole in its frames

static void hw_slide(const char *what, int frames, int max_wholes, int max_unlike)
{
    uint32_t from = perf_logged;
    int hw = 0, worst = 0, worst_at = -1, unlike_sum = 0, ahead_wrong = 0;
    for (int i = 0; i < frames; i++)
    {
        // where the hardware will have moved it a vblank later (the frame
        // after the next one, if this one took long): where the next frame has it
        bool was = gfx_over_shown();
        int ax, ay;
        gfx_over_where(vblank_count + 2, &ax, &ay);
        tick(0);
        int x, y;
        gfx_over_where(vblank_count + 1, &x, &y);
        ahead_wrong += was && gfx_over_shown() && (x != ax || y != ay);
        hw += gfx_over_shown();
        int u = hw_unlike();
        unlike_sum += u;
        if (u > worst)
            worst = u, worst_at = i;
    }
    int wholes = bottom_wholes_since(from);
    hw_first_bare = perf_log[from % PERF_LOG].draw[0] == 0 && perf_log[from % PERF_LOG].draw[1] == 0;
    hw_wholes = wholes;
    printf("%s: %d of %d frames by the hardware, the bottom drawn whole %d times; unlike the usual drawing: "
           "at most %d pixels (frame %d), %d in all\n", what, hw, frames, wholes, worst, worst_at, unlike_sum);
    char m[200];
    snprintf(m, sizeof(m), "%s: by the hardware, as drawn the usual way, drawn whole at most %d times", what, max_wholes);
    check(hw >= frames - 6 && worst <= max_unlike && wholes <= max_wholes, m);
    snprintf(m, sizeof(m), "%s: between frames the hardware moves it on to where the next frame has it", what);
    check(ahead_wrong == 0, m);
    run(4);
    snprintf(m, sizeof(m), "%s: then the layer gone, the screen as drawn whole", what);
    check(!gfx_over_shown() && bottom_like_whole_keep() && hw_unlike() == 0, m);
}

static int find_row(const char *label)
{
    for (int i = 0; i < app.n_items; i++)
    {
        char buf[256];
        ui_item_label(&app.items[i], buf, sizeof(buf));
        if (strcmp(buf, label) == 0)
            return i;
    }
    return -1;
}

// Tap the row with this label, scrolling it into view first.
static void tap_row(const char *label)
{
    int i = find_row(label);
    if (i < 0)
    {
        printf("FAIL: no row %s\n", label);
        failures++;
        return;
    }
    app.scroll = i - 2 < 0 ? 0 : i - 2;
    if (app.n_items > ROWS && app.scroll > app.n_items - ROWS)
        app.scroll = app.n_items - ROWS;
    tap(100, LIST_Y + (i - app.scroll) * ROW_H + 8);
}

// The bottom screen's rows y0..y1 as they are drawn right now.
static void bottom_rows(uint16_t *out, int y0, int y1)
{
    ui_draw_bottom();
    Canvas *c = gfx_canvas(SCREEN_BOTTOM);
    memcpy(out, c->px + y0 * SCREEN_W, (size_t)(y1 - y0) * SCREEN_W * 2);
}

// Tap a key of the search keyboard: a character, or a key kind (K_BACK, ...).
static bool key_pos(uint32_t cp, int kind, int *x, int *y)
{
    Key keys[KB_MAX_KEYS];
    int n = kb_layout(app.im, app.kb_num, app.set.keyboard, app.shift && !app.kb_num, keys);
    for (int i = 0; i < n; i++)
        if ((kind == K_CHAR && keys[i].kind == K_CHAR && keys[i].cp == cp) || (kind != K_CHAR && keys[i].kind == kind
            && (kind != K_KANA || keys[i].cp == cp)))
        {
            *x = keys[i].x + keys[i].w / 2;
            *y = KB_Y + keys[i].y + keys[i].h / 2;
            return true;
        }
    return false;
}

static void tap_key(uint32_t cp, int kind)
{
    int x, y;
    if (!key_pos(cp, kind, &x, &y))
    {
        printf("FAIL: no key U+%04X kind %d\n", (unsigned)cp, kind);
        failures++;
        return;
    }
    tap(x, y);
}

static void type_text(const char *s)
{
    while (*s)
        tap_key(utf8_next(&s), K_CHAR);
}

// The first result row of a section with this label, or -1.
static int result_row_named(const char *label)
{
    for (int i = 0; i < app.n_items; i++)
    {
        if (app.items[i].kind == ITEM_HEADER)
            continue;
        char buf[256];
        ui_item_label(&app.items[i], buf, sizeof(buf));
        if (strcmp(buf, label) == 0)
            return i;
    }
    return -1;
}

static int section_count(int sec)
{
    for (int i = 0; i < app.n_items; i++)
        if (app.items[i].kind == ITEM_HEADER && (int)app.items[i].id == sec)
            return app.marks[i].count;
    return 0;
}

// ---- README pictures, from the made-up library of tests/demo/make_demo_card.py
//      ./screens /tmp/demo/card/music shots demo

static uint32_t demo_track(const char *path)
{
    uint32_t t = lib_find_path(path);
    if (t == LIB_NONE)
    {
        printf("FAIL: demo card has no %s\n", path);
        failures++;
    }
    return t;
}

static void demo_tap_row(const char *prefix, const char *label, int after)
{
    int i = find_row(label);
    if (i < 0)
    {
        printf("FAIL: no row %s\n", label);
        failures++;
        return;
    }
    if (i >= app.scroll + list_rows())
        app.scroll = i - list_rows() + 2;
    film_tap(prefix, 100, list_y() + (i - app.scroll) * ROW_H + 8, after);
}

static void demo_im(int im)
{
    int x, y;
    key_pos(0, K_IM, &x, &y);
    hold(x, y, HOLD_TICKS + 2);
    release();
    run(OV_TICKS + 2);
    tap(60, ui_im_menu_y() + 20 + im * 16 + 8);
    run(IM_TICKS + 4);
}

static int demo(void)
{
    film_on = true;
    uint32_t first = demo_track("Bandcamp/Mira Kestrel/Coastline Tapes/01 Saltwater Radio.dsa");
    play_tracks(&first, 1, 0, false, SA_JUMP);
    run(120);

    // browsing: the artists, Nightglass's albums, a song, the player
    int k = find_row("Nightglass");
    select_index(k);
    run(20);
    shot("browse");
    film_n = 0;
    film_both("rd_browse", 16);
    film_tap("rd_browse", 100, LIST_Y + (k - app.scroll) * ROW_H + 8, 36);
    demo_tap_row("rd_browse", "Afterglow Arcade", 36);
    demo_tap_row("rd_browse", "Midnight Tram", 50);
    film_tap("rd_browse", 128, BAR_Y + 14, 60);

    // the player: covers of their own and the built-in one, next and back
    uint32_t q[4] = { demo_track("Bandcamp/Nightglass/Afterglow Arcade/03 Midnight Tram.dsa"),
                      demo_track("Bandcamp/Polar Moth/Frostbyte/01 Snowfield.dsa"),
                      demo_track("Bandcamp/Sölve/Orbit/01 Solstice.dsa"),
                      demo_track("Bandcamp/Mira Kestrel/Coastline Tapes/02 Harbor Lights.dsa") };
    play_tracks(q, 4, 0, false, SA_PUT);
    run(90);
    shot("player");
    app.set.pride = PRIDE_PROGRESS;     // the play button as a pride flag
    shot("pride");
    app.set.pride = PRIDE_NONE;
    film_n = 0;
    film_both("rd_player", 24);
    film_tap("rd_player", 178, 100, 70);
    film_tap("rd_player", 178, 100, 70);
    film_tap("rd_player", 78, 100, 70);
    run(30);
    rate_current(4);
    tap(20, 140);
    run(OV_TICKS + 6);
    shot("info");
    tap(240, 8);
    run(OV_TICKS + 4);
    tap(236, 146);
    run(OV_TICKS + 6);
    shot("queue");
    tap(240, 8);
    run(OV_TICKS + 4);
    // the equalizer: two saved profiles, one chosen, its Treble being dragged
    {
        const int8_t hp[EQ_BANDS] = { 4, 0, 2 }, nb[EQ_BANDS] = { -3, 1, -4 };
        eqp_add("Headphones", hp);
        eqp_add("Night bus", nb);
        tap(48, 148);
        run(OV_TICKS + 6);
        tap(40, EQ_OWN_Y + 8);
        hold(EQ_BAND_X(2), EQ_ZERO_Y - 2 * EQ_DB_PX, 2);
        drag_to(EQ_BAND_X(2), EQ_ZERO_Y - 5 * EQ_DB_PX, 4);
        run(4);
        shot("eq");
        release();
        eq_choose(0);
        tap(240, 8);
        run(OV_TICKS + 4);
    }
    uint32_t two = demo_track("Singles/Nightglass, Mira Kestrel - Two Lights.dsa");
    play_tracks(&two, 1, 0, false, SA_JUMP);
    run(90);
    shot("two_artists");

    // search: the 🔍 tab, typing "night", the D-pad, the keyboard down
    tap(128, 172);
    run(40);
    show_tab(TAB_ARTIST);
    run(30);
    film_n = 0;
    film_tap("rd_search", 240, 10, TAB_TICKS + KB_TICKS + 10);
    for (const char *c = "night"; *c; c++)
    {
        int kx, ky;
        key_pos((uint32_t)*c, K_CHAR, &kx, &ky);
        film_tap("rd_search", kx, ky, 12);
    }
    film_both("rd_search", 24);
    shot("search");
    sim_set_touch(0, 0);
    tick(KEY_DOWN);
    film_both("rd_search", 14);
    tick(KEY_DOWN);
    film_both("rd_search", 20);
    int dx, dy;
    key_pos(0, K_DONE, &dx, &dy);
    film_tap("rd_search", dx, dy, KB_TICKS + 30);
    tap(150, FIELD_Y + 10);
    run(KB_TICKS + 4);
    tap(240, FIELD_Y + 10);
    run(SHEET_TICKS + 4);

    // hold o: its other forms ("sö" finds Sölve)
    type_text("s");
    int ox, oy;
    key_pos('o', K_CHAR, &ox, &oy);
    hold(ox, oy, HOLD_TICKS + ACC_TICKS + 4);
    shot("search_accents");
    release();
    run(SHEET_TICKS + 4);
    tap(240, FIELD_Y + 10);
    run(SHEET_TICKS + 4);
    // かな: はな finds ハナビラ
    demo_im(IM_KANA);
    tap_key(0x306F, K_CHAR);
    tap_key(0x306A, K_CHAR);
    run(SHEET_TICKS + 4);
    shot("search_kana");
    tap(240, FIELD_Y + 10);
    // 拼音: lin finds 林星月
    demo_im(IM_PINYIN);
    type_text("lin");
    run(SHEET_TICKS + 4);
    shot("search_pinyin");
    tap(240, FIELD_Y + 10);
    // АБВ
    demo_im(IM_CYR);
    type_text("ви");
    run(SHEET_TICKS + 4);
    shot("search_cyrillic");
    tap(240, FIELD_Y + 10);
    demo_im(IM_ABC);
    run(SHEET_TICKS + 4);

    // + Filter: a genre, then the songs as a list
    bool on_x;
    int px = -1;
    for (int x = 4; x < 252 && px < 0; x++)
        if (ui_chip_at(x, CHIPS_Y + 8, &on_x) == F_COUNT)
            px = x;
    tap(px + 10, CHIPS_Y + 8);
    run(OV_TICKS + 4);
    tap(100, FMENU_Y + 20 + FM_TAGS * 16 + 8);
    run(TAB_TICKS + 4);
    shot("search_tags");
    tap(100, FMENU_Y + 20 + 8);         // Genre
    run(TAB_TICKS + 4);
    shot("search_filter");
    for (int i = 0; i < app.n_fopts; i++)
        if (strcmp(lib_value(app.fopts[i].value), "Synthwave") == 0)
            tap(100, FMENU_Y + 20 + (i - app.fscroll) * 16 + 8);
    run(OV_TICKS + SHEET_TICKS + 8);
    tap_key(0, K_DONE);
    run(KB_TICKS + 8);
    press(KEY_DOWN);
    run(10);
    shot("search_list");
    // the chip again: another genre, "or"
    tap(10, CHIPS_Y + 8);
    run(OV_TICKS + 4);
    press(KEY_DOWN);
    run(10);
    shot("search_or_pick");
    press(KEY_A);
    run(OV_TICKS + SHEET_TICKS + 30);
    shot("search_or");
    search_filter_clear(&app.sf);
    search_refresh();
    run(20);

    // settings, the theme: drag the accent round the ring, then the presets
    show_tab(TAB_ARTIST);
    run(40);
    tap(240, BAR_Y + 14);
    run(OV_TICKS + 10);
    shot("settings");
    // Sound: the high cut at 15.0 kHz, dither on
    tap(100, SET_Y + 1 * SET_H + 10);
    run(30);
    hold(SLIDER_X0 + 6 * ((SLIDER_X1 - SLIDER_X0) / EQ_HIGHCUT_STEPS), ui_set_row_y(PAGE_SOUND, 0) + SLIDER_DY, 3);
    release();
    tap(100, ui_set_row_y(PAGE_SOUND, 1) + 10);
    run(10);
    shot("sound");
    tap(100, ui_set_row_y(PAGE_SOUND, 1) + 10);
    tap(SLIDER_X1, ui_set_row_y(PAGE_SOUND, 0) + SLIDER_DY);
    press(KEY_B);
    run(30);
    tap(100, SET_Y + 4 * SET_H + 10);
    run(30);
    shot("theme");
    film_n = 0;
    film_both("rd_theme", 16);
    theme_select(0);
    {
        float a0 = (float)app.theme_hsv.h * 6.2831853f / CP_HUES;
        int rr = (CP_R_OUT + CP_R_IN) / 2;
        sim_set_touch(CP_CX + (int)(rr * cosf(a0)), CP_CY - (int)(rr * sinf(a0)));
        tick(KEY_TOUCH);
        for (int i = 0; i <= 90; i++)
        {
            float a = a0 + 6.2831853f * i / 90;
            sim_set_touch(CP_CX + (int)(rr * cosf(a)), CP_CY - (int)(rr * sinf(a)));
            tick(KEY_TOUCH);
            if (i % 2 == 0)
            {
                char name[64];
                snprintf(name, sizeof(name), "rd_theme_%03d", film_n++);
                shot(name);
            }
        }
        sim_set_touch(0, 0);
        tick(0);
    }
    tap(THEME_CHIP_X + 20, THEME_PRESETS_Y + 10);
    film_both("rd_theme", OV_TICKS + 20);
    shot("presets");
    film_tap("rd_theme", PRESET_X0 + 60, PRESET_Y + 20 + 1 * 16 + 8, 30);       // Midnight Rose
    film_tap("rd_theme", THEME_CHIP_X + 20, THEME_PRESETS_Y + 10, OV_TICKS + 16);
    film_tap("rd_theme", PRESET_X0 + 60, PRESET_Y + 20 + 8, 40);                // Ultraviolet
    tap(240, 8);
    run(30);

    // in German
    app.set.lang = i18n_lang = LANG_DE_CH;
    play_tracks(q, 4, 0, false, SA_JUMP);
    slide_to(true);
    run(90);
    shot("german");
    slide_to(false);
    run(40);
    tap(240, 10);
    run(TAB_TICKS + KB_TICKS + 6);
    type_text("night");
    run(SHEET_TICKS + 6);
    shot("german_search");
    app.set.lang = i18n_lang = LANG_EN;

    // playlists: two albums into "Night drive", then the folder tab
    app.artist = -1;
    app.album = LIB_NONE;
    show_tab(TAB_ALBUM);
    run(TAB_TICKS + 10);
    static const char *const albums[2] = { "Afterglow Arcade", "Coastline Tapes" };
    for (int k = 0; k < 2; k++)
    {
        int ai = find_row(albums[k]);
        app.scroll = ai > 2 ? ai - 2 : 0;
        int r = ai - app.scroll;
        hold(100, LIST_Y + r * ROW_H + 8, HOLD_TICKS + 2);
        release();
        run(OV_TICKS + 4);
        tap(150, ui_rowmenu_y(LIST_Y + r * ROW_H) + 20 + 3 * 16 + 8);
        run(OV_TICKS + 6);
        if (k == 0)
        {
            tap(150, BAR_Y - PLADD_H + 20 + 8);         // New playlist
            run(OV_TICKS + 6);
            tap_key(0, K_SHIFT);
            type_text("Night");
            tap_key(0, K_SPACE);
            type_text("drive");
            run(10);
            shot("playlist_name");
            tap_key(0, K_DONE);
            run(OV_TICKS + 40);
        }
        else
        {
            press(KEY_DOWN);
            run(10);
            shot("playlist_add");
            press(KEY_A);
            run(OV_TICKS + 40);
        }
    }
    app.folder[0] = 0;
    app.pl = PL_FOLDERS;
    show_tab(TAB_FOLDER);
    run(TAB_TICKS + 10);
    app.scroll = 0;
    select_index(0);
    run(240);       // the toast gone
    shot("playlist_folder");
    activate(0);
    run(TAB_TICKS + 4);
    activate(1);
    run(TAB_TICKS + 10);
    press(KEY_DOWN);
    run(10);
    shot("playlist_songs");

    printf("%s\n", failures ? "DEMO INCOMPLETE" : "demo pictures written");
    return failures != 0;
}

// Where the top screen's time goes (run under callgrind: ./screens card out profile):
// drawn whole 20 times in each state, each state its own function.
#define PROF __attribute__((noinline))
static void prof_draw(void)
{
    for (int i = 0; i < 20; i++)
    {
        gfx_canvas(SCREEN_TOP)->rows_only = false;
        ui_draw_top();
    }
}
PROF static void prof_player_still(void) { prof_draw(); }
PROF static void prof_skip_out(void) { prof_draw(); }
PROF static void prof_skip_fly(void) { prof_draw(); }
PROF static void prof_skip_roll(void) { prof_draw(); }
PROF static void prof_browse_still(void) { prof_draw(); }
PROF static void prof_browse_stack(void) { prof_draw(); }
PROF static void prof_skip_real(void) { next_song(false); run(120); }
// the browser sliding (the top screen drawn each frame): a quarter, half,
// three quarters of the way; and a real one, both ways
PROF static void prof_slide_a(void) { prof_draw(); }
PROF static void prof_slide_b(void) { prof_draw(); }
PROF static void prof_slide_c(void) { prof_draw(); }
PROF static void prof_slide_real(void) { tap(128, BAR_Y + 14); run(SLIDE_TICKS + 6); tap(128, BAR_Y + 14); run(SLIDE_TICKS + 6); }
PROF static void prof_browse_real(void) { next_song(false); run(60); }
PROF static void prof_slide_1(void) { prof_draw(); }
PROF static void prof_slide_2(void) { prof_draw(); }
PROF static void prof_slide_3(void) { prof_draw(); }
PROF static void prof_slide_4(void) { prof_draw(); }
static void (*const prof_slide_n[4])(void) = { prof_slide_1, prof_slide_2, prof_slide_3, prof_slide_4 };

static int profile(void)
{
    if (getenv("PROF_ANY"))
    {
        // (another card: its first songs, the first one with a cover)
        uint32_t q[6], n = 0;
        for (uint32_t t = 0; t < lib_track_count() && n < 6; t++)
            q[n++] = t;
        play_tracks(q, (int)n, 0, false, SA_PUT);
        run(60);
        for (uint32_t k = 0; k < n && player_cover() == NULL; k++)
        {
            next_song(false);
            run(60);
        }
        printf("cover %p\n", (void *)player_cover());
        slide_to(true);
        run(SLIDE_TICKS + 30);
        for (int i = 0; i < 4; i++)
        {
            app.slide = SLIDE_TICKS * (i + 1) / 5;
            prof_slide_n[i]();
        }
        app.slide = SLIDE_TICKS;
        run(10);
        prof_slide_real();
        return 0;
    }
    uint32_t q[6] = { demo_track("Bandcamp/Nightglass/Afterglow Arcade/03 Midnight Tram.dsa"),
                      demo_track("Bandcamp/Polar Moth/Frostbyte/01 Snowfield.dsa"),
                      demo_track("Bandcamp/Sölve/Orbit/01 Solstice.dsa"),
                      demo_track("Bandcamp/Mira Kestrel/Coastline Tapes/02 Harbor Lights.dsa"),
                      demo_track("Bandcamp/Polar Moth/Frostbyte/01 Snowfield.dsa"),
                      demo_track("Bandcamp/Sölve/Orbit/01 Solstice.dsa") };
    play_tracks(q, 6, 0, false, SA_PUT);
    run(90);
    tap(128, BAR_Y + 14);
    run(90);
    printf("player mode %d, cover %p, state %d, track %u (%u)\n", app.player_mode, (void *)player_cover(), player_state(),
           (unsigned)app_current_track(), (unsigned)q[0]);
    prof_player_still();
    next_song(false);
    run(120);
    int kind = SA_FORWARD;
    app.sa_kind = kind;
    app.sa_t = 8;
    prof_skip_out();
    app.sa_t = 22;
    prof_skip_fly();
    app.sa_t = 40;
    prof_skip_roll();
    app.sa_kind = SA_NONE;
    run(10);
    prof_skip_real();
    app.slide = SLIDE_TICKS * 3 / 4;
    prof_slide_a();
    app.slide = SLIDE_TICKS / 2;
    prof_slide_b();
    app.slide = SLIDE_TICKS / 4;
    prof_slide_c();
    app.slide = SLIDE_TICKS;
    run(10);
    prof_slide_real();
    printf("player mode %d after the real slides\n", app.player_mode);
    tap(128, BAR_Y + 14);
    run(90);
    printf("player mode %d\n", app.player_mode);
    prof_browse_still();
    app.sa_kind = SA_LIFT;
    app.sa_t = 9;
    prof_browse_stack();
    app.sa_kind = SA_NONE;
    run(10);
    prof_browse_real();
    return 0;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IOLBF, 0);   // a crash keeps the lines printed so far
    if (argc < 3)
    {
        fprintf(stderr, "usage: %s card/music out_dir\n", argv[0]);
        return 2;
    }
    out_dir = argv[2];
    film_on = argc > 3 && strcmp(argv[3], "frames") == 0;
    char state[600];
    snprintf(state, sizeof(state), "%s/state.bin", out_dir);
    remove(state);
    state_set_file(state);
    char paths_txt[600];
    snprintf(paths_txt, sizeof(paths_txt), "%s/paths.txt", out_dir);
    remove(paths_txt);                  // no launcher, the music folder found by looking
    char stats_file[600], stats_new[600];
    snprintf(stats_file, sizeof(stats_file), "%s/stats.bin", out_dir);
    snprintf(stats_new, sizeof(stats_new), "%s/stats.new", out_dir);
    remove(stats_file);
    remove(stats_new);
    stats_set_file(stats_file);
    char eq_file[600], eq_new[600];
    snprintf(eq_file, sizeof(eq_file), "%s/eq.bin", out_dir);
    snprintf(eq_new, sizeof(eq_new), "%s/eq.new", out_dir);
    remove(eq_file);
    remove(eq_new);
    eqp_set_file(eq_file);
    // playlists: the music folder's own, none at the start (not even the folder)
    static char pl_dir[600];
    snprintf(pl_dir, sizeof(pl_dir), "%s/.dsmusic/playlists", argv[1]);
    DIR *pd = opendir(pl_dir);
    for (struct dirent *e; pd && (e = readdir(pd)) != NULL;)
    {
        char f[1200];
        snprintf(f, sizeof(f), "%s/%s", pl_dir, e->d_name);
        if (e->d_name[0] != '.')
            remove(f);
    }
    if (pd)
        closedir(pd);
    rmdir(pl_dir);

    gfx_init();
    player_init();
    snprintf(music_root, sizeof(music_root), "%s", argv[1]);
    app_init();
    if (argc > 3 && strcmp(argv[3], "profile") == 0)
    {
        lang_choose(LANG_EN);
        run(30);
        return profile();
    }
    if (argc > 3 && strcmp(argv[3], "bench") == 0)
    {
        // the benchmark (bench.c) on this card, as on the DS: its file in
        // out/debug (on the host: the PC's times; under callgrind: where
        // the work goes)
        lang_choose(LANG_EN);
        run(30);
        if (queue_count() == 0 && lib_track_count() > 0)
        {
            uint32_t t = 0;
            play_tracks(&t, 1, 0, false, SA_NONE);
        }
        if (!getenv("BENCH_ONLY"))
        {
            // (the search over the names folded once finds what the long way finds, here too)
            static const char *qs[] = { "a", "e", "o", "n", "lo", "love", "ni", "gh", "st", "vol", "1", "night r",
                                        "夜", "あ", "らび", "ka", "pop", "the" };
            static const int ims[] = { IM_ABC, IM_KANA, IM_PINYIN };
            int cap = item_cap, same = 0, total = 0;
            Item *i2 = malloc(cap * sizeof(Item));
            SearchMark *m2 = malloc(cap * sizeof(SearchMark));
            for (unsigned k = 0; k < sizeof(qs) / sizeof(qs[0]); k++)
                for (int im = 0; im < 3; im++)
                {
                    int a1 = search_run(qs[k], ims[im], &app.sf, app.items, app.marks, cap);
                    search_long_way(true);
                    int a2 = search_run(qs[k], ims[im], &app.sf, i2, m2, cap);
                    search_long_way(false);
                    bool ok = a1 == a2;
                    for (int r = 0; ok && r < a1; r++)
                        ok = app.items[r].kind == i2[r].kind && app.items[r].id == i2[r].id
                             && app.marks[r].start == m2[r].start && app.marks[r].len == m2[r].len
                             && app.marks[r].via == m2[r].via && app.marks[r].count == m2[r].count;
                    if (!ok)
                        printf("  search \"%s\" (im %d): %d rows, the long way %d\n", qs[k], ims[im], a1, a2);
                    same += ok;
                    total++;
                }
            printf("search: %d of %d searches the same as the long way\n", same, total);
            free(i2);
            free(m2);
            app.n_items = 0;
            show_tab(TAB_ARTIST);
            run(30);
        }
        char dir[600];
        snprintf(dir, sizeof(dir), "%s/debug", out_dir);
        debug_set_dir(dir);
        app.set.debug_screen = 1;
        bench_start_now();
        int frames = 0;
        do
        {
            tick(0);
            frames++;
        } while (bench_on() && frames < 30000);
        printf("benchmark: %d frames, %s\n", frames, bench_file());
        return 0;
    }
    if (argc > 3 && strcmp(argv[3], "demo") == 0)
    {
        lang_choose(LANG_EN);
        run(30);
        return demo();
    }
    check(lib_loaded(), "library.idx loads");
    {
        // playlists are kept in the music folder; the ones of before (one
        // folder for the card) move there once, if it has none yet
        char old[700], f[800], moved[800];
        snprintf(old, sizeof(old), "%s/old_playlists", out_dir);
        mkdir(old, 0755);
        snprintf(f, sizeof(f), "%s/Old one.m3u", old);
        FILE *of = fopen(f, "wb");
        fputs("#EXTM3U\n#PLAYLIST:Old one\n", of);
        fclose(of);
        pl_move_old(old);
        snprintf(moved, sizeof(moved), "%s/Old one.m3u", pl_dir);
        struct stat st;
        check(stat(moved, &st) == 0 && stat(old, &st) != 0, "the old playlists folder moves into the music folder's");
        mkdir(old, 0755);
        of = fopen(f, "wb");
        fclose(of);
        pl_move_old(old);
        check(stat(f, &st) == 0, "but only once: the music folder has its own now");
        remove(f);
        rmdir(old);
        remove(moved);
        pl_load();
        check(pl_count() == 0, "(none left for the tests)");
    }
    check(sim_brightness == -16, "starting: the screens black");
    run(LID_IN / 2);
    check(sim_brightness > -16 && sim_brightness < 0, "then fading in");
    run(LID_IN / 2 + 1);
    check(sim_brightness == 0, "like opening the lid");
    check(sim_backlight == 5, "backlight set at start");

    // ---- the first start: the language first (no state.bin yet)
    check(app.overlay == OV_LANG && app.menu_sel == lang_index(LANG_EN), "first start: which language, the DS's own highlighted");
    run(OV_TICKS);
    shot("00_language");
    // listed: English, then German (Germany, Switzerland, Swiss German), then French
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_DE_DE && strcmp(txt(S_LANGUAGE), "Sprache") == 0 && app.overlay == OV_LANG,
          "Down: Deutsch (Deutschland), the page reads in German already");
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_DE_CH && i18n_lang == LANG_DE_CH, "Down: Deutsch (Schweiz)");
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_GSW && i18n_lang == LANG_GSW, "Down: Schwiizerdütsch");
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_FR_FR && strcmp(txt(S_LANGUAGE), "Langue") == 0, "Down: Français (France)");
    run(10);
    shot("00_language_fr");
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_FR_CH, "Down: Français (Suisse)");
    press(KEY_DOWN);
    check(lang_order(app.menu_sel) == LANG_FR_CH && app.menu_sel == LANG_COUNT - 1, "Down from the last: it stays");
    press(KEY_UP);
    check(lang_order(app.menu_sel) == LANG_FR_FR, "Up: the one before");
    press(KEY_B);
    check(app.overlay == OV_LANG, "B doesn't skip it");
    tap(100, SET_Y + lang_index(LANG_EN) * LANG_ROW_H + 10);
    check(app.overlay == OV_NONE && app.set.lang == LANG_EN && strcmp(txt(S_SETTINGS), "Settings") == 0,
          "tap English: chosen, the page goes");
    {
        Settings ls;
        Theme lt;
        Resume lr;
        state_defaults(&ls);
        check(state_load(&ls, &lt, &lr) && ls.lang == LANG_EN, "saved: it isn't asked again");
    }
    run(OV_TICKS + 2);

    // ---- Artist tab: KIVARA and Kivara are one artist by default
    check(app.tab == TAB_ARTIST, "starts on the Artist tab");
    // D-pad left/right switch tabs and stop at the ends
    press(KEY_LEFT);
    check(app.tab == TAB_ARTIST, "left on the first tab stays there");
    press(KEY_RIGHT);
    check(app.tab == TAB_ALBUM && app.tab_dir == 1, "right goes to the next tab, sliding in from the right");
    for (int i = 0; i < 6; i++)
        press(KEY_RIGHT);
    check(app.tab == TAB_SEARCH, "right on the last tab stays there");
    press(KEY_LEFT);
    check(app.tab == TAB_FOLDER && app.tab_dir == -1, "left goes back, sliding in from the left");
    for (int i = 0; i < 6; i++)
        press(KEY_LEFT);
    run(30);
    int k = find_row("Kivara");
    check(k >= 0 && find_row("KIVARA") < 0, "KIVARA and Kivara grouped");
    check(k >= 0 && lib_group_size(app.items[k].id) == 20, "Kivara has 13+3+4 songs");
    app.scroll = k - 4;
    select_index(k);
    run(4);
    shot("01_artist");

    tap_row("Kivara");
    check(app.tab == TAB_ALBUM && app.artist >= 0, "tap artist -> Album tab");
    check(app.tab_anim > 0 && app.tab_dir == 1, "the album list slides in from the right");
    shot("02a_album_sliding");
    run(20);
    check(app.tab_anim == 0, "the slide ends");
    shot("02_album");

    tap_row("Paper Archive vol.1");
    check(app.tab == TAB_TITLE && app.album != LIB_NONE, "tap album -> Title tab");
    check(app.n_items == 13, "album has 13 songs in track order");

    tap(100, LIST_Y + 8);   // track 1
    check(player_state() == PLAYER_PLAYING, "tap song plays it");
    check(queue_count() == 13 && queue_pos() == 0, "queue = the album");
    check(app.sa_kind == SA_PUT, "nothing was playing: the cover is put on from the left");
    run(30);
    check(app.sa_kind == SA_NONE, "the cover is in place");
    // the ARM7's reports arrive between frames: the position never goes back
    {
        uint32_t last = player_position_smooth_ms();
        bool back = false;
        for (int i = 0; i < 120; i++)
        {
            tick(0);
            uint32_t now = player_position_smooth_ms();
            back |= now < last;
            last = now;
        }
        check(!back, "the progress never moves backwards");
    }

    // covers as a stack in list order
    tap(100, LIST_Y + 3 * ROW_H + 8);
    check(app.sa_kind == SA_LIFT, "a song further down: the old cover is lifted off");
    run(30);
    tap(100, LIST_Y + 1 * ROW_H + 8);
    check(app.sa_kind == SA_PUT, "a song further up: the new cover is put on");
    run(30);
    press(KEY_R);
    check(app.sa_kind == SA_LIFT, "next song in browse mode lifts the cover off");
    run(30);
    press(KEY_L);
    check(app.sa_kind == SA_PUT, "previous song in browse mode puts it back on");
    run(30);
    {
        // drawn in its moving parts (the covers, the texts), like whole
        press(KEY_R);
        check(song_change_like_whole("the cover lifted off"), "the cover lifted off: in parts, like whole");
        app.sa_kind = SA_NONE;
        redraw = true;
        run(4);
        press(KEY_L);
        check(song_change_like_whole("the cover put on"), "the cover put on: in parts, like whole");
        app.sa_kind = SA_NONE;
        redraw = true;
        run(30);
        uint32_t from = perf_logged;
        press(KEY_R);
        run(60);
        int w = top_wholes_since(from);
        printf("next song in browse mode: the top screen drawn whole %d times\n", w);
        check(w <= 4, "next song in browse mode: the top screen drawn whole a few times only");
        press(KEY_L);
        run(30);
    }
    tap(100, LIST_Y + 8);   // back to track 1 for the rest
    run(30);
    check(queue_pos() == 0, "track 1 again");
    run(90);
    shot("03_title_playing");

    // ---- small things: lit buttons, play/pause morph, gliding highlight
    sim_set_touch(48, BAR_Y + 14);
    tick(KEY_TOUCH);
    check(app.press_id == BTN_NEXT && app.press_down, "a button lights up under the stylus");
    sim_set_touch(48, BAR_Y - 40);      // slid off: no tap
    tick(KEY_TOUCH);
    check(app.press_id == BTN_NONE, "sliding off a button cancels it");
    run(4);
    check(app.pp_t == PP_TICKS, "playing: the pause shape");
    press(KEY_START);
    run(4);
    check(app.pp_t > 0 && app.pp_t < PP_TICKS, "pausing: the shape is morphing");
    run(20);
    check(app.pp_t == 0, "paused: the play shape");
    press(KEY_START);
    select_index(0);
    run(20);
    select_index(3);
    tick(0);
    check(app.sel_vis > 0 && app.sel_vis < 3 * ROW_H, "the row highlight glides to the selection");
    run(20);
    check(app.sel_vis == 3 * ROW_H, "and arrives");
    select_index(0);
    run(20);

    // ---- lid: fade to black, then the light goes off; fade in when opened
    sim_set_keys(KEY_LID, KEY_LID);
    vblank();
    app_tick();
    for (int i = 0; i < LID_OUT + 2; i++)
        tick(KEY_LID);
    check(lid_closed && sim_brightness == -16, "lid closed: faded to black");
    bool all_black = true;
    for (int s = 0; s < 2; s++)
        for (int k = 0; k < 256 * 192; k++)
            all_black &= (gfx_canvas((Screen)s)->px[k] & 0x7FFF) == 0;
    check(all_black, "and both screens filled black");
    run(2);
    check(sim_brightness < 0, "lid opened: still dark at first");
    run(LID_IN + 2);
    check(sim_brightness == 0, "then faded in");
    check((gfx_canvas(SCREEN_TOP)->px[100 * 256 + 100] & 0x7FFF) != 0, "and drawn again");
    // the debug screen too: what stays on it (drawn once) is back, as before the lid
    {
        app.debug_at = DEBUG_TOP;
        debug_invalidate();
        run(40);
        static uint16_t before[SCREEN_W * SCREEN_H];
        memcpy(before, gfx_canvas(SCREEN_TOP)->px, sizeof(before));
        sim_set_keys(KEY_LID, KEY_LID);
        vblank();
        app_tick();
        for (int i = 0; i < LID_OUT + 2; i++)
            tick(KEY_LID);
        run(LID_IN + 60);
        // the names on the left, the title, the legend and the background (the
        // numbers and the graph change)
        int gone = 0;
        const uint16_t *after = gfx_canvas(SCREEN_TOP)->px;
        for (int y = 0; y < SCREEN_H; y++)
            for (int x = 0; x < 48; x++)
                gone += before[y * SCREEN_W + x] != after[y * SCREEN_W + x];
        check(gone == 0, "the debug screen after the lid: drawn whole again (its names, title, background)");
        app.debug_at = DEBUG_OFF;
        redraw = true;
        run(4);
    }

    // ---- slide down to the player
    tap(128, BAR_Y + 14);
    run(16);
    shot("04_slide_mid");
    run(30);
    check(app.slide == SLIDE_TICKS, "slid to the player");
    shot("05_player");
    run(9);
    shot("05_player_b");

    tap(20, 140);
    check(app.overlay == OV_INFO, "info opens");
    shot("06_info");
    tap(240, 8);
    check(app.overlay == OV_NONE, "info closes");

    tap(236, 146);
    check(app.overlay == OV_QUEUE, "queue opens");
    shot("07_queue");
    // the song playing chosen in it: it plays on, no song change
    {
        run(SA_STACK_TICKS + 4);
        int was = queue_pos();
        uint32_t at = player_position_ms();
        app.q_sel = was;
        press(KEY_A);
        check(queue_pos() == was && app.sa_kind == SA_NONE && player_state() == PLAYER_PLAYING
              && player_position_ms() >= at, "A on the song playing: it plays on, no animation");
        app.q_scroll = 0;
        if (was < ROWS)
        {
            tap(100, 20 + was * ROW_H + 8);
            check(queue_pos() == was && app.sa_kind == SA_NONE && player_position_ms() >= at,
                  "a tap on it: the same");
        }
        app.q_sel = -1;
    }
    // remove song 3, then drag song 2 to position 5
    tap(230, 20 + 2 * ROW_H + 8);
    check(queue_count() == 12, "x removes a song");
    hold(100, 20 + 1 * ROW_H + 8, 35);
    check(app.q_drag_from == 1, "hold lifts a queue row");
    drag_to(100, 20 + 4 * ROW_H + 8, 6);
    shot("08_queue_drag");
    release();
    char t[200];
    snprintf(t, sizeof(t), "%s", lib_value(lib_track(queue_track(4))->title));
    check(strcmp(t, "Dawnline") == 0, "drag moved Dawnline to 5");
    // the scroll bar: the queue stays where it's let go
    hold(250, 24, 2);
    drag_to(250, 20 + ROWS * ROW_H - 2, 4);
    release();
    run(10);
    check(app.q_scroll == queue_count() - ROWS, "queue scroll bar: stays where it's let go");
    press(KEY_DOWN);
    check(app.q_sel >= app.q_scroll && app.q_sel < app.q_scroll + ROWS, "then Down shows the selection again");
    tap(240, 8);

    // ---- the equalizer: its button next to ⓘ, profiles, sliders, saving, moving, deleting
    {
        tap(48, 148);
        check(app.overlay == OV_EQ, "the equalizer opens from the button next to ⓘ");
        run(OV_TICKS + 2);
        check(app.set.eq_profile == 0 && !eq_active() && !app_eq_edited(), "Flat at first, nothing changed");
        shot("06c_eq");
        hold(EQ_BAND_X(0), EQ_ZERO_Y, 2);
        drag_to(EQ_BAND_X(0), EQ_ZERO_Y - 6 * EQ_DB_PX, 4);
        check(app.set.eq_gain[0] == 6 && app.eq_drag_band == 0 && eq_active(), "dragging Bass to +6 dB, heard at once");
        shot("06d_eq_drag");
        release();
        check(app_eq_edited() && app.eq_drag_band < 0, "Flat changed: edited");
        tap(EQ_BAND_X(2), EQ_ZERO_Y - 2 * EQ_DB_PX);
        check(app.set.eq_gain[2] == 2, "a tap on a slider puts it there: Treble +2");
        check(eq_pregain() < 32768, "boosted: the input is turned down first");
        int sx, sw, dx, dw;
        ui_eq_buttons(&sx, &sw, &dx, &dw);
        tap(sx + sw / 2, EQ_BTN_Y + 8);
        check(app.overlay == OV_EQ_NAME, "Save on Flat: a name first");
        run(OV_TICKS + 2);
        tap_key(0, K_DONE);
        check(app.overlay == OV_EQ_NAME && eqp_count() == 0, "no name: OK does nothing");
        tap_key(0, K_SHIFT);
        type_text("Bus");
        tap_key(0, K_SPACE);
        type_text("ride");
        check(strcmp(app.eq_name, "Bus ride") == 0 && strcmp(app.query, "") == 0, "typing goes into the name, not the search");
        shot("06e_eq_name");
        app.set.lang = i18n_lang = LANG_DE_CH;
        shot("20_de_eq_name");
        app.set.lang = i18n_lang = LANG_EN;
        tap_key(0, K_DONE);
        check(app.overlay == OV_EQ && eqp_count() == 1 && app.set.eq_profile == 1 && !app_eq_edited()
              && strcmp(eqp_get(0)->name, "Bus ride") == 0, "OK: saved as a profile, and chosen");
        char eqf[600];
        snprintf(eqf, sizeof(eqf), "%s/eq.bin", out_dir);
        FILE *ef = fopen(eqf, "rb");
        check(ef != NULL, "eq.bin written");
        if (ef)
            fclose(ef);
        run(OV_TICKS + 2);

        // D-pad: Up to Flat, X to the sliders, a second profile
        press(KEY_UP);
        check(app.set.eq_profile == 0 && !eq_active(), "Up: Flat again, the sound plain");
        press(KEY_X);
        check(app.eq_sliders && app.eq_band == 0, "X: the sliders");
        for (int i = 0; i < 3; i++)
            press(KEY_DOWN);
        press(KEY_RIGHT);
        press(KEY_RIGHT);
        press(KEY_UP);
        check(app.set.eq_gain[0] == -3 && app.set.eq_gain[1] == 0 && app.set.eq_gain[2] == 1,
              "Down x3 on Bass, Right x2, Up: -3, 0, +1");
        press(KEY_A);
        check(app.overlay == OV_EQ_NAME, "A saves: a name first");
        run(OV_TICKS + 2);
        type_text("night");
        press(KEY_A);
        check(eqp_count() == 2 && app.set.eq_profile == 2 && strcmp(eqp_get(1)->name, "night") == 0,
              "A: the second profile");
        run(OV_TICKS + 2);
        check(!app.eq_sliders, "back on the profiles");

        // choose one, change it, Save writes over it
        tap(40, EQ_OWN_Y + 8);
        check(app.set.eq_profile == 1 && app.set.eq_gain[0] == 6 && app.set.eq_gain[2] == 2, "tap: Bus ride");
        tap(EQ_BAND_X(1), EQ_ZERO_Y - 3 * EQ_DB_PX);
        check(app_eq_edited(), "Mid +3: edited");
        shot("06f_eq_edited");
        tap(sx + sw / 2, EQ_BTN_Y + 8);
        check(app.overlay == OV_EQ && !app_eq_edited() && eqp_get(0)->gain[1] == 3, "Save: Bus ride now with Mid +3");

        // hold and drag: night above Bus ride; Flat stays where it is
        hold(40, EQ_OWN_Y + ROW_H + 8, HOLD_TICKS + 2);
        check(app.eq_drag_from == 1, "holding a profile lifts it");
        drag_to(40, 22, 4);
        check(app.eq_drag_to == 0, "it can't go above Flat");
        shot("06g_eq_move");
        release();
        check(strcmp(eqp_get(0)->name, "night") == 0 && strcmp(eqp_get(1)->name, "Bus ride") == 0
              && app.set.eq_profile == 2, "moved; Bus ride still chosen");
        hold(40, 28, HOLD_TICKS + 2);
        check(app.eq_drag_from < 0, "Flat can't be moved");
        release();
        check(app.set.eq_profile == 2, "holding Flat doesn't choose it");

        // Delete asks first
        tap(dx + dw / 2, EQ_BTN_Y + 8);
        check(app.eq_ask, "Delete asks first");
        shot("06h_eq_delete");
        app.set.lang = i18n_lang = LANG_DE_CH;
        shot("20_de_eq_delete");
        app.set.lang = i18n_lang = LANG_EN;
        tap(EQ_ASK_X + 40, EQ_ASK_Y + 20 + ROW_H + 8);
        check(!app.eq_ask && eqp_count() == 2, "Keep: still there");
        press(KEY_Y);
        check(app.eq_ask, "Y asks too");
        press(KEY_A);
        check(eqp_count() == 1 && app.set.eq_profile == 0 && !eq_active(), "A: deleted, back to Flat");
        tap(dx + dw / 2, EQ_BTN_Y + 8);
        check(!app.eq_ask, "Flat can't be deleted");

        // full: seven saved, an eighth isn't
        const int8_t g1[EQ_BANDS] = { 1, 1, 1 };
        while (eqp_count() < EQP_MAX)
            eqp_add("more", g1);
        tap(EQ_BAND_X(0), EQ_ZERO_Y - 4 * EQ_DB_PX);
        tap(sx + sw / 2, EQ_BTN_Y + 8);
        check(app.overlay == OV_EQ && strcmp(app.toast, txt(S_EQ_FULL)) == 0, "seven saved: no room for another");
        while (eqp_count() > 1)
            eqp_remove(1);
        eqp_save();

        // from the file again, and the choice in state.bin
        tap(40, EQ_OWN_Y + 8);
        eqp_load();
        check(eqp_count() == 1 && strcmp(eqp_get(0)->name, "night") == 0 && eqp_get(0)->gain[0] == -3,
              "eq.bin read back");
        save_now();
        {
            Settings se;
            Theme te;
            Resume re;
            state_defaults(&se);
            check(state_load(&se, &te, &re) && se.eq_profile == 1 && se.eq_gain[0] == -3 && se.eq_gain[2] == 1,
                  "the chosen profile is kept in state.bin");
        }
        app.set.lang = i18n_lang = LANG_DE_CH;
        shot("20_de_eq");
        app.set.lang = i18n_lang = LANG_EN;
        press(KEY_B);
        check(app.overlay == OV_NONE, "B closes the equalizer");
        run(OV_TICKS + 2);
        shot("06i_eq_button_lit");
        // the rest of the tests with the plain sound
        eq_choose(0);
        run(4);
    }

    // seek by dragging the bar
    hold(16 + 112, 42, 2);
    drag_to(16 + 168, 42, 3);
    release();
    check(player_position_ms() > 3500, "seek bar drag seeks");

    // ---- song changes on the top screen
    run(40);
    uint32_t before = app_current_track();
    tap(178, 100);      // next
    check(app.sa_kind == SA_FORWARD && app.sa_a == before && app.sa_b == app_current_track(),
          "next song: the cover leaves left, the next one grows in");
    film("anim_next", 70);
    check(app.sa_kind == SA_NONE, "the animation ends");
    check(app.vinyl_speed > 0, "the new record spins up after rolling out");
    uint32_t second = app_current_track();
    tap(78, 100);       // previous (the song just began, so it goes back)
    check(app.sa_kind == SA_BACK && app_current_track() == before && app.sa_b == second,
          "previous song: the same animation backwards");
    film("anim_prev", 70);
    tap(236, 146);      // queue
    tap(100, 20 + 5 * ROW_H + 8);
    check(app.sa_kind == SA_JUMP, "a song picked in the queue slides over Next first");
    tap(240, 8);
    film("anim_jump", 80);
    check(app.sa_kind == SA_NONE, "the jump animation ends");
    {
        // drawn in each stage's moving parts, like whole all the way
        tap(178, 100);      // next
        check(song_change_like_whole("next song"), "next song: in parts, like whole");
        // (the record's parts not one with the others: that took in the cover, 80 %)
        check(sc_part_pct <= 62, "next song: its parts under two thirds of the screen");
        // "Next" fades out before the cover sets off (out of its way), back in with the record
        {
            int lit[3];
            const int at[3] = { SA_FLY_START / 2 - 1, SA_FLY_START, SA_TICKS };
            for (int k = 0; k < 3; k++)
            {
                app.sa_t = at[k];
                gfx_canvas(SCREEN_TOP)->rows_only = false;
                ui_draw_top();
                lit[k] = 0;
                for (int y = 24; y < 40; y++)
                    for (int x = 200; x < 248; x++)
                    {
                        uint16_t c = gfx_canvas(SCREEN_TOP)->px[y * SCREEN_W + x];
                        int v = (c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31);
                        lit[k] = v > lit[k] ? v : lit[k];
                    }
            }
            printf("\"Next\" in a song change: %d, then %d as the cover sets off, %d at the end\n", lit[0], lit[1], lit[2]);
            check(lit[1] < lit[0] - 10 && lit[2] > lit[1] + 10, "\"Next\" fades out of the growing cover's way, then back in");
        }
        app.sa_kind = SA_NONE;
        redraw = true;
        run(4);
        tap(78, 100);       // previous
        check(app.sa_kind == SA_BACK && song_change_like_whole("previous song"), "previous song: in parts, like whole");
        app.sa_kind = SA_NONE;
        redraw = true;
        run(4);
        tap(236, 146);      // queue
        tap(100, 20 + 4 * ROW_H + 8);
        tap(240, 8);
        check(app.sa_kind == SA_JUMP && song_change_like_whole("a jump"), "a jump: in parts, like whole");
        app.sa_kind = SA_NONE;
        redraw = true;
        run(120);
        // and drawn whole: each stage's start, the background's fade in its
        // three steps (it was every frame: about 40 times)
        uint32_t from = perf_logged;
        tap(178, 100);
        run(120);
        int w = top_wholes_since(from);
        printf("next song in the player: the top screen drawn whole %d times\n", w);
        check(w <= 10, "next song in the player: the top screen drawn whole a few times only");
        // the title on the bottom screen: the old one fades out, the new one in
        // (the bottom drawn in parts meanwhile, like whole), from its start
        {
            uint32_t was_track = app_current_track();
            tap(78, 100);       // (back: the queue may be at its end)
            check(app.title_from == was_track && app.title_from != app_current_track(),
                  "another song: the old title fades out on the bottom screen");
            int parts = 0, unlike = 0, dimmest = 999, brightest = 0, l_dimmest = 999, l_brightest = 0;
            for (int i = 0; i < 40; i++)
            {
                tick(0);
                uint8_t d = perf_log[(perf_logged - 1) % PERF_LOG].draw[1];
                if (d && d != 255)
                {
                    parts++;
                    unlike += !bottom_like_whole_keep();
                }
                // the length on the right and how far in on the left (their
                // brightest pixels) fade with it
                int b = 0, lb = 0;
                for (int y = 52; y < 68; y++)
                    for (int x = 16; x < 240; x++)
                    {
                        if (x >= 72 && x < 180)
                            continue;
                        uint16_t c = gfx_canvas(SCREEN_BOTTOM)->px[y * SCREEN_W + x];
                        int v = (c & 31) + ((c >> 5) & 31) + ((c >> 10) & 31);
                        if (x >= 180)
                            b = v > b ? v : b;
                        else
                            lb = v > lb ? v : lb;
                    }
                dimmest = b < dimmest ? b : dimmest;
                brightest = b > brightest ? b : brightest;
                l_dimmest = lb < l_dimmest ? lb : l_dimmest;
                l_brightest = lb > l_brightest ? lb : l_brightest;
            }
            printf("the title fading on the bottom screen: %d drawings in parts, %d unlike whole; the time on the "
                   "right from %d to %d bright, on the left from %d to %d\n", parts, unlike, dimmest, brightest,
                   l_dimmest, l_brightest);
            check(parts >= TITLE_FADE && unlike == 0, "the title fades in parts, like whole");
            check(dimmest < brightest - 20, "the time on the right fades with it");
            check(l_dimmest < l_brightest - 20, "the time on the left fades with it");
            check(app.text_t0 > app.title_t0 && app.frame - app.text_t0 < 40, "its texts scroll from the song change on");
            run(60);
        }
        // then the new background fades in, in three steps, each drawn whole
        // (only its first and the new background were: the steps between
        // only where the record and the bars were drawn); back to the one
        // before (the rest goes on from there)
        tap(78, 100);
        check(app.sa_kind == SA_BACK, "(back to the song before)");
        int checked = 0, unlike = 0, wholes = 0;
        for (int i = 0; i < 150; i++)
        {
            tick(0);
            uint8_t d = perf_log[(perf_logged - 1) % PERF_LOG].draw[0];
            if (app.sa_kind == SA_NONE && d)
            {
                checked++;
                wholes += d == 255;
                unlike += !top_like_whole_keep();
                unlike += !top_hole_like_none();
            }
        }
        printf("after a song change, the background fading in: %d drawings (%d whole), %d unlike whole\n", checked,
               wholes, unlike);
        check(checked > 10 && unlike == 0 && wholes >= 4,
              "after a song change, the background fading in: each step drawn whole, like whole all the way");
        // to the browser and back: the cover moving, never anything left out
        // under it; drawn without the clock's strip, like whole
        {
            int bad = 0, n = 0, unlike = 0, wholes = 0;
            uint32_t from = perf_logged;
            slide_to(false);
            for (int i = 0; i < SLIDE_TICKS + 6; i++, n++)
            {
                tick(0);
                bad += !top_hole_like_none();
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[0])
                    unlike += !top_like_whole_keep();
            }
            slide_to(true);
            for (int i = 0; i < SLIDE_TICKS + 6; i++, n++)
            {
                tick(0);
                bad += !top_hole_like_none();
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[0])
                    unlike += !top_like_whole_keep();
            }
            wholes = top_wholes_since(from);
            printf("sliding to the browser and back: %d drawings, %d with something left out under the cover, "
                   "%d unlike whole, the top drawn whole %d times\n", n, bad, unlike, wholes);
            check(bad == 0 && unlike == 0 && wholes <= 6,
                  "sliding: the background left out under the cover never shows; but for the clock's strip, like whole");
        }
    }
    press(KEY_START);   // pause
    run(40);
    check(app.vinyl_speed == 0, "paused: the record spins down and stops");
    press(KEY_START);


    // ---- back up with a tab, then the folder tab
    tap(210, PANEL_DOWN + 10);
    run(40);
    check(app.tab == TAB_FOLDER && app.slide == 0, "tab tap slides back up");
    tap_row("Bandcamp");
    tap_row("Kivara");
    shot("09_folder");

    // ---- sort: an artist option saved by an older version ("Most songs") falls back to name
    check(ui_sort_option_count(SLOT_ARTIST) == 2, "artists sort by name only");
    {
        int tab = app.tab;
        app.set.sort[SLOT_ARTIST] = 2;
        show_tab(TAB_ARTIST);
        check(app.set.sort[SLOT_ARTIST] == 0, "a removed sort option falls back to name");
        show_tab(tab);
        run(20);
    }

    // ---- sort menu on the album list
    tap(36, 10);    // Artist tab label -> artist list
    tap_row("Kivara");
    tap(176, BAR_Y + 14);
    check(app.overlay == OV_SORT, "sort menu opens");
    shot("10_sort");
    int n = ui_sort_option_count(SLOT_ALBUM);
    int y0 = BAR_Y - (20 + 16 * n + 4);
    tap(150, y0 + 20 + 3 * 16 + 8);     // year new -> old
    char first[64];
    ui_item_label(&app.items[0], first, sizeof(first));
    check(strcmp(first, "Paper Archive vol.1") == 0, "newest album first");

    // ---- hold a row: menu
    tap(108, 10);   // Album tab
    tap_row("Paper Archive vol.1");
    hold(100, LIST_Y + 3 * ROW_H + 8, 35);
    release();
    check(app.overlay == OV_ROWMENU, "hold opens the row menu");
    shot("11_rowmenu");
    int ry = ui_rowmenu_y(LIST_Y + 3 * ROW_H);
    tap(150, ry + 20 + 2 * 16 + 8);
    check(queue_count() == 13, "add to queue appends");

    // ---- add mode
    tap(80, BAR_Y + 14);
    check(app.add_mode, "add mode on");
    tap(100, LIST_Y + 6 * ROW_H + 8);
    tap(100, LIST_Y + 4 * ROW_H + 8);
    check(queue_count() == 15, "tapping rows adds them");
    shot("12_addmode");
    tap(80, BAR_Y + 14);

    // ---- settings: a top page leading to pages
    tap(240, BAR_Y + 14);
    check(app.overlay == OV_SETTINGS && app.ov_vis == OV_SETTINGS && app.ov_t < OV_TICKS,
          "settings open, sliding up");
    run(20);
    check(app.ov_t == OV_TICKS && app.set_page == PAGE_TOP, "settings in place, on the top page");
    check(!app.set.show_remaining, "length on the right by default");
    shot("13_settings");
    // Player page: slides in from the right
    tap(100, SET_Y + 3 * SET_H + 10);
    check(app.set_page == PAGE_PLAYER && app.page_t > 0 && app.page_t < TAB_TICKS, "Player page sliding in");
    shot("13a_page_sliding");
    run(20);
    check(app.page_t == TAB_TICKS, "Player page in place");
    shot("13b_player_page");
    set_choose(0, 1);
    check(app.set.show_remaining && !app.choice_open, "time left can be chosen");
    set_choose(0, 0);
    check(!app.set.plain_bg, "cover background on by default");
    tap(100, SET_Y + 1 * SET_H + 10);
    check(app.set.plain_bg, "cover background can be turned off");
    tap(100, SET_Y + 1 * SET_H + 10);
    check(!app.set.shuffle_weighted, "shuffle by rating off by default");
    tap(100, SET_Y + 2 * SET_H + 10);
    check(app.set.shuffle_weighted, "shuffle by rating is on the Player page");
    tap(100, SET_Y + 2 * SET_H + 10);
    tap(20, 8);                             // ‹
    check(app.set_page == PAGE_TOP, "‹ goes back");
    run(20);
    check(app.page_t == 0, "the top page is back in place");
    // Sound: the high cut's slider (right end off, further left cuts lower) and dither
    tap(100, SET_Y + 1 * SET_H + 10);
    run(20);
    check(app.set_shown == PAGE_SOUND && ui_set_count(PAGE_SOUND) == 2
          && ui_set_item(PAGE_TOP, 1)->icon == ICON_SOUND, "Sound page: high cut and dither");
    check(app.set.highcut == 0 && !app.set.dither, "both off by default");
    check(ui_set_row_h(PAGE_SOUND, 0) == SET_SLIDER_H && ui_set_row_y(PAGE_SOUND, 1) == SET_Y + SET_SLIDER_H
          && ui_set_row_at(PAGE_SOUND, SET_Y + SET_SLIDER_H + 4) == 1, "the slider row is taller, Dither under it");
    shot("13i_sound");
    {
        int sy = ui_set_row_y(PAGE_SOUND, 0) + SLIDER_DY, step = (SLIDER_X1 - SLIDER_X0) / EQ_HIGHCUT_STEPS;
        bool bands = eq_bands_active();
        hold(SLIDER_X0 + 6 * step, sy, 3);
        check(app.set.highcut == 7 && eq_highcut_edge10(7) == 150 && eq_active(), "touch: 15.0 kHz");
        check(eq_bands_active() == bands, "the high cut doesn't light the EQ button");
        drag_to(SLIDER_X0 + 2 * step + 5, sy + 12, 4);
        check(app.set.highcut == 3 && app.overlay == OV_SETTINGS && app.set_page == PAGE_SOUND,
              "drag left: 13.0 kHz, also a bit off the line");
        shot("13j_sound_cut");
        drag_to(SLIDER_X1 + 12, sy, 4);
        check(app.set.highcut == 0, "drag past the right end: off");
        drag_to(SLIDER_X0 - 12, sy, 4);
        check(app.set.highcut == 1 && eq_highcut_edge10(1) == 120, "past the left end: the lowest, 12.0 kHz");
        release();
        check(!app.slider_drag, "let go");
        tap(SLIDER_X0 + 7 * step - 3, sy - 6);
        check(app.set.highcut == EQ_HIGHCUT_STEPS && eq_highcut_edge10(EQ_HIGHCUT_STEPS) == 155,
              "a tap jumps there: 15.5 kHz");
    }
    tap(100, ui_set_row_y(PAGE_SOUND, 1) + 10);
    check(app.set.dither && app.set.highcut == EQ_HIGHCUT_STEPS, "Dither on, the slider stays");
    save_now();
    {
        Settings ss;
        Theme ts;
        Resume rs;
        state_defaults(&ss);
        check(state_load(&ss, &ts, &rs) && ss.highcut == EQ_HIGHCUT_STEPS && ss.dither == 1, "both kept in state.bin");
    }
    shot("13k_sound_dither");
    tap(100, ui_set_row_y(PAGE_SOUND, 1) + 10);
    tap(SLIDER_X1, ui_set_row_y(PAGE_SOUND, 0) + SLIDER_DY);
    check(!app.set.dither && app.set.highcut == 0 && eq_active() == eq_bands_active(), "and both off again");
    press(KEY_B);
    run(20);
    // Browsing page: case-sensitive names
    tap(100, SET_Y + 2 * SET_H + 10);
    run(20);
    tap(100, SET_Y + 0 * SET_H + 10);
    check(app.set.case_sensitive, "case-sensitive on (Browsing page)");
    press(KEY_B);
    check(app.set_page == PAGE_TOP && app.overlay == OV_SETTINGS, "B goes back, settings stay open");
    run(20);
    // Theme: three colours and the colour triangle
    tap(100, SET_Y + 4 * SET_H + 10);
    run(20);
    check(app.set_shown == PAGE_THEME && app.theme_sel == 0, "Theme page, the accent chosen");
    shot("13f_theme");
    tap(THEME_CHIP_X + 20, THEME_CHIP_Y + THEME_CHIP_PITCH + 10);
    check(app.theme_sel == 1, "the Background chip");
    uint16_t bg0 = app.theme.bg;
    tap(CP_CX + (CP_R_IN + CP_R_OUT) / 2, CP_CY);           // the ring, at the right: red
    check(app.theme_hsv.h < 16 || app.theme_hsv.h > CP_HUES - 16, "the ring's right side is red");
    check(app.theme.bg != bg0 && C_BG == (app.theme.bg | 0x8000) && (app.theme.bg & 31) > ((app.theme.bg >> 10) & 31),
          "the background turns reddish, and the app with it");
    tap(THEME_CHIP_X + 20, THEME_CHIP_Y + 10);
    check(app.theme_sel == 0, "the Accent chip");
    {
        // drag from the middle of the triangle to its white corner (120° on from the hue)
        float a = (app.theme_hsv.h + 512) * 6.2831853f / CP_HUES;
        int wx = CP_CX + (int)(CP_R_TRI * cosf(a)), wy = CP_CY - (int)(CP_R_TRI * sinf(a));
        hold(CP_CX, CP_CY, 2);
        uint16_t mid = app.theme.acc;
        drag_to(wx, wy, 6);
        release();
        uint16_t w = app.theme.acc;
        check(mid != w && (w & 31) >= 29 && ((w >> 5) & 31) >= 29 && ((w >> 10) & 31) >= 29,
              "dragging to the white corner: a white accent");
    }
    shot("13g_theme_changed");
    // Presets: the list rises out of its button; Midnight Rose, then Ultraviolet by D-pad
    tap(THEME_CHIP_X + 20, THEME_PRESETS_Y + 10);
    check(app.presets_open && app.menu_sel == -1, "Presets: the list, nothing marked (a theme of my own)");
    run(OV_TICKS / 2);
    shot("13h_presets_rising");
    run(OV_TICKS);
    shot("13i_presets");
    tap(PRESET_X0 + 60, PRESET_Y + 20 + 1 * 16 + 8);
    check(!app.presets_open && app.theme.bg == theme_presets[1].theme.bg && app.theme.acc == theme_presets[1].theme.acc
          && C_ACC == theme_presets[1].theme.acc, "Midnight Rose: the first theme");
    run(OV_TICKS + 2);
    shot("13j_midnight_rose");
    press(KEY_A);
    check(!app.presets_open && !app.pride_open, "A on a colour: nothing opens");
    press(KEY_UP);
    check(app.theme_sel == 0, "Up from the accent: it stays (the first)");
    for (int i = 0; i < THEME_SEL_PRESETS; i++)
        press(KEY_DOWN);
    check(app.theme_sel == THEME_SEL_PRESETS, "Down past the colours and Pride: Presets");
    run(4);
    shot("13j_presets_dpad");
    press(KEY_A);
    check(app.presets_open && app.menu_sel == 1, "A: the presets, Midnight Rose highlighted");
    run(OV_TICKS + 2);
    press(KEY_UP);
    press(KEY_A);
    check(!app.presets_open && app.theme.bg == theme_default.bg && app.theme.acc == theme_default.acc
          && C_ACC == theme_default.acc, "Up, A: Ultraviolet, the default theme");
    run(OV_TICKS + 2);
    press(KEY_DOWN);
    check(app.theme_sel == THEME_SEL_PRESETS, "Down from Presets: it stays (the last)");
    for (int i = 0; i < THEME_SEL_PRESETS; i++)
        press(KEY_UP);
    check(app.theme_sel == 0, "Up all the way: the accent");
    press(KEY_DOWN);
    check(app.theme_sel == 1, "Down: the next colour");
    int h0 = app.theme_hsv.h;
    uint16_t bg_was = app.theme.bg;
    press(KEY_RIGHT);
    check(app.theme_hsv.h == h0 && app.theme.bg == bg_was && app.set_page == PAGE_THEME,
          "Right: nothing (the circle is for the stylus)");
    tap(THEME_CHIP_X + 20, THEME_PRESETS_Y + 10);
    run(OV_TICKS + 2);
    tap(PRESET_X0 + 60, PRESET_Y + 20 + 8);
    check(app.theme.acc == theme_default.acc, "back to Ultraviolet");

    // Pride: a flag for the player's play button, from a list rising out of its button
    check(app.set.pride == PRIDE_NONE, "the play button: the accent colour by default");
    tap(THEME_CHIP_X + 20, THEME_PRIDE_Y + 10);
    check(app.pride_open && !app.presets_open && app.menu_sel == -1 && app.pride_scroll == 0,
          "Pride: the flags rise out of the button, from the top");
    run(OV_TICKS + 2);
    shot("13k_pride_list");
    tap(PRIDE_X0 + 60, PRIDE_Y + 20 + 1 * 16 + 8);
    check(!app.pride_open && app.set.pride == PRIDE_RAINBOW, "tap Rainbow: chosen, the list goes");
    run(OV_TICKS + 2);
    shot("13l_pride_rainbow");
    tap(THEME_CHIP_X + 20, THEME_PRIDE_Y + 10);
    run(OV_TICKS + 2);
    hold(PRIDE_X1 - 6, PRIDE_Y + 22, 2);
    check(app.dd_bar_drag && app.pride_scroll == 0, "its scroll bar, like the lists'");
    drag_to(PRIDE_X1 - 6, THEME_PRIDE_Y - 10, 4);
    release();
    check(app.pride_open && !app.dd_bar_drag && app.pride_scroll == PRIDE_COUNT - PRIDE_ROWS, "dragged to the end");
    shot("13m_pride_end");
    tap(PRIDE_X0 + 60, PRIDE_Y + 20 + (PRIDE_ROWS - 1) * 16 + 8);
    check(app.set.pride == PRIDE_ALLY, "the last one: Ally");
    run(OV_TICKS + 2);
    // by D-pad: Pride after the three colours; A: the flags, the one in use highlighted
    theme_select(2);
    int hue = app.theme_hsv.h;
    press(KEY_DOWN);
    check(app.theme_sel == THEME_SEL_PRIDE, "Down past Text: Pride");
    press(KEY_RIGHT);
    check(app.theme_hsv.h == hue && app.theme.text == theme_default.text, "Right does nothing there");
    press(KEY_A);
    check(app.pride_open && app.menu_sel == PRIDE_ALLY && app.pride_scroll == PRIDE_COUNT - PRIDE_ROWS,
          "A: the flags, the one in use highlighted");
    for (int i = 0; i < PRIDE_ALLY - PRIDE_TRANS; i++)
        press(KEY_UP);
    check(app.menu_sel == PRIDE_TRANS && app.pride_scroll <= PRIDE_TRANS
          && app.pride_scroll + PRIDE_ROWS > PRIDE_TRANS, "Up to Trans: in sight");
    run(OV_TICKS + 2);
    shot("13n_pride_dpad");
    press(KEY_A);
    check(app.set.pride == PRIDE_TRANS && !app.pride_open, "A: Trans");
    {
        // A again: Trans highlighted; the scroll bar to the end, then Down: on from
        // what's shown (it jumped back up to Trans's place)
        press(KEY_A);
        run(OV_TICKS + 2);
        check(app.pride_open && app.menu_sel == PRIDE_TRANS, "A: the flags again, Trans highlighted");
        hold(PRIDE_X1 - 6, PRIDE_Y + 22, 2);
        drag_to(PRIDE_X1 - 6, THEME_PRIDE_Y - 10, 4);
        release();
        run(4);
        int sc = app.pride_scroll, sel = app.menu_sel;
        press(KEY_DOWN);
        printf("the flags' scroll bar, then Down: scroll %d -> %d, sel %d -> %d\n", sc, app.pride_scroll, sel,
               app.menu_sel);
        check(sc == PRIDE_COUNT - PRIDE_ROWS, "let go of the flags' scroll bar: they stay there (they went back to Trans)");
        check(app.pride_scroll == sc && app.menu_sel == sc, "then Down: the first one shown, the view stays");
        press(KEY_B);
        run(OV_TICKS + 2);
        check(!app.pride_open && app.set.pride == PRIDE_TRANS, "B: closed, still Trans");
    }
    press(KEY_DOWN);
    check(app.theme_sel == THEME_SEL_PRESETS, "Down on Pride: Presets");
    press(KEY_DOWN);
    check(app.theme_sel == THEME_SEL_PRESETS, "Down on Presets: it stays");
    {
        Settings ps;
        Theme pt;
        Resume pr;
        save_now();
        state_defaults(&ps);
        check(state_load(&ps, &pt, &pr) && ps.pride == PRIDE_TRANS, "kept in state.bin");
    }
    press(KEY_B);
    run(20);
    check(app.set_page == PAGE_TOP, "B leaves the Theme page");
    {
        // the player: the flag on the button, the symbol white with a dark edge
        tap(240, 8);
        run(20);
        slide_to(true);
        run(40);
        redraw = true;
        ui_draw_bottom();
        const uint16_t *px = gfx_canvas(SCREEN_BOTTOM)->px;
        uint16_t white = COLOR(31, 31, 31) | 0x8000;
        bool flag = px[(100 - 22) * SCREEN_W + 128] == pride_color(PRIDE_TRANS, 24, 2, 49, 49)
                    && px[(100 + 22) * SCREEN_W + 128] == pride_color(PRIDE_TRANS, 24, 46, 49, 49);
        bool sym = px[100 * SCREEN_W + 122] == white || px[100 * SCREEN_W + 126] == white;
        bool edge = px[100 * SCREEN_W + 119] == C_BG;     // left of the pause shape: the edge, on the white stripe
        check(flag && sym && edge, "the player: the trans flag, the symbol white with a dark edge");
        shot("13o_pride_player");
        app.set.pride = PRIDE_NONE;
        redraw = true;
        ui_draw_bottom();
        // the accent: the symbol cut out of it (the background colour), no edge
        bool plain = px[(100 - 22) * SCREEN_W + 128] == C_ACC;
        check(plain && px[100 * SCREEN_W + 122] == C_BG && px[100 * SCREEN_W + 119] == C_ACC,
              "the accent: the symbol in the background colour, no edge");
        Theme keep = app.theme;
        // a background too close to the accent: the text colour
        app.theme = (Theme){ COLOR(3, 3, 8), COLOR(28, 28, 31), COLOR(6, 8, 20) };
        palette_make(&app.theme);
        redraw = true;
        ui_draw_bottom();
        check(px[100 * SCREEN_W + 122] == C_TEXT && px[100 * SCREEN_W + 119] == C_ACC,
              "dark accent on a dark background: the text colour");
        shot("13p_ink_text");
        app.theme = keep;
        palette_make(&app.theme);
        slide_to(false);
        run(40);
        tap(240, BAR_Y + 14);
        run(20);
    }
    tap(100, SET_Y + 5 * SET_H + 10);
    run(20);
    check(app.set_shown == PAGE_REGIONAL && ui_set_count(PAGE_REGIONAL) == 4, "Regional: language, keyboard, time, date");
    check(app.set.lang == LANG_EN && app.set.keyboard == KB_QWERTY && !app.set.clock_12h && app.set.date_fmt == DATE_DMY,
          "English, QWERTY, 24 h and 27.11.2026 by default");
    {
        // findable without reading: every top row has an icon, the globe leads to Language
        bool all = true;
        for (int i = 0; i < ui_set_count(PAGE_TOP); i++)
            all &= ui_set_item(PAGE_TOP, i)->icon != 0;
        check(all, "every row of the top settings page has an icon");
        check(ui_set_item(PAGE_TOP, 5)->icon == 0x1F310 && ui_set_item(PAGE_REGIONAL, 0)->icon == 0x1F310
              && ui_set_item(PAGE_REGIONAL, 0)->id == SET_LANG, "the globe: Regional, then Language");
        // the icons are glyphs the player always has
        for (int i = 0; i < ui_set_count(PAGE_TOP) + ui_set_count(PAGE_REGIONAL); i++)
        {
            uint32_t cp = i < ui_set_count(PAGE_TOP) ? ui_set_item(PAGE_TOP, i)->icon
                          : ui_set_item(PAGE_REGIONAL, i - ui_set_count(PAGE_TOP))->icon;
            char u[8] = { 0 };
            if (cp < 0x10000)
                u[0] = 0xE0 | cp >> 12, u[1] = 0x80 | ((cp >> 6) & 63), u[2] = 0x80 | (cp & 63);
            else
                u[0] = 0xF0 | cp >> 18, u[1] = 0x80 | ((cp >> 12) & 63), u[2] = 0x80 | ((cp >> 6) & 63), u[3] = 0x80 | (cp & 63);
            all &= font_text_width(u) == 16;
        }
        check(all, "the icons are drawn 16 px wide");
    }
    // a setting with choices: they open under its row, the one it is marked
    tap(100, SET_Y + 1 * SET_H + 10);
    {
        Dropdown d;
        bool open = app.choice_open && ui_dropdown(DD_CHOICE, &d);
        check(open && app.menu_sel == -1 && d.n == KB_LAYOUTS && d.y0 == SET_Y + 2 * SET_H
              && ui_choice_cur(SET_KEYBOARD) == KB_QWERTY, "Keyboard: its choices under it, nothing highlighted by a tap");
        run(OV_TICKS / 2);
        shot("13h_choices_rising");
        run(OV_TICKS);
        shot("13h_choices");
        tap(20, 180);
        check(!app.choice_open && app.set.keyboard == KB_QWERTY && app.overlay == OV_SETTINGS,
              "a tap beside them: closed, nothing changed");
        run(OV_TICKS);
        // by D-pad: A on the row, the one it is highlighted, Down, A
        press(KEY_DOWN);
        press(KEY_DOWN);
        check(app.menu_sel == 1, "Down, Down: Keyboard");
        press(KEY_A);
        check(app.choice_open && app.menu_sel == KB_QWERTY, "A: the choices, the one it is highlighted");
        press(KEY_DOWN);
        press(KEY_B);
        check(!app.choice_open && app.set.keyboard == KB_QWERTY && app.menu_sel == 1, "B: closed, back on the row");
        press(KEY_A);
        press(KEY_DOWN);
        press(KEY_A);
        check(!app.choice_open && app.set.keyboard == KB_QWERTZ && app.menu_sel == 1, "Down, A: QWERTZ, back on the row");
        press(KEY_UP);
        run(OV_TICKS);
    }
    set_choose(1, KB_AZERTY);
    check(app.set.keyboard == KB_AZERTY, "tap, AZERTY");
    {
        // AZERTY: a z e … on top, q s … m in the middle, w x c v b n
        Key ks[KB_MAX_KEYS];
        int n = kb_layout(IM_ABC, false, KB_AZERTY, false, ks);
        bool az = n > 25 && ks[0].cp == 'a' && ks[1].cp == 'z' && ks[10].cp == 'q' && ks[19].cp == 'm'
                  && ks[21].cp == 'w' && ks[26].cp == 'n';
        for (int i = 0; i < n; i++)
            az &= ks[i].x >= 0 && ks[i].x + ks[i].w <= SCREEN_W;
        check(az, "the AZERTY keys, all on the screen");
    }
    set_choose(1, KB_QWERTY);
    check(app.set.keyboard == KB_QWERTY, "and QWERTY again");
    shot("13h_regional");
    set_choose(2, 1);
    check(app.set.clock_12h, "Time: 12 h");
    set_choose(3, DATE_YMD);
    check(app.set.date_fmt == DATE_YMD, "Date: 2026-11-27");
    tap(100, SET_Y + 3 * SET_H + 10);
    run(OV_TICKS);
    {
        Dropdown d;
        check(ui_dropdown(DD_CHOICE, &d) && d.y0 == SET_Y + 4 * SET_H && d.y0 + DD_H(d.rows) <= SCREEN_H,
              "the last row's choices: under it, on the screen");
    }
    shot("13i_date_choices");
    tap(20, 8);
    run(OV_TICKS);
    set_choose(3, DATE_MDY);
    check(app.set.date_fmt == DATE_MDY, "Date: 11/27/2026");
    run(4);
    shot("13i_regional_12h");
    set_choose(2, 0);
    set_choose(3, DATE_DMY);
    check(!app.set.clock_12h && app.set.date_fmt == DATE_DMY, "back to 24 h and 27.11.2026");
    press(KEY_B);
    run(20);
    // About
    tap(100, SET_Y + 6 * SET_H + 10);
    run(20);
    check(app.set_shown == PAGE_ABOUT && app.page_t == TAB_TICKS, "About in place");
    shot("13c_about");
    uint8_t lid_before = app.set.pause_on_lid;
    tap(100, SET_Y + 0 * SET_H + 10);
    check(app.set.pause_on_lid == lid_before, "About has no rows to tap");
    press(KEY_B);
    run(20);
    // D-pad: the highlight glides, A or Right opens a page, Left comes back to the same row
    press(KEY_DOWN);
    run(10);
    check(app.menu_sel == 0 && app.menu_vis == 0, "first D-pad press: highlight in place");
    press(KEY_DOWN);
    check(app.menu_vis > 0 && app.menu_vis < SET_H, "highlight gliding");
    run(10);
    check(app.menu_vis == SET_H, "highlight arrived");
    shot("13d_settings_sel");
    // Sound: on the slider row Left and Right move the slider, B goes back
    press(KEY_RIGHT);
    check(app.set_page == PAGE_SOUND && app.menu_sel == 0, "Right opens Sound, highlight on the slider");
    run(20);
    check(app.set.highcut == 0, "the high cut starts off");
    press(KEY_LEFT);
    check(app.set_page == PAGE_SOUND && app.set.highcut == EQ_HIGHCUT_STEPS && eq_active(),
          "Left on the slider: the highest edge, the page stays");
    press(KEY_LEFT);
    check(app.set.highcut == EQ_HIGHCUT_STEPS - 1, "Left again: a lower edge");
    press(KEY_RIGHT);
    press(KEY_RIGHT);
    check(app.set.highcut == 0 && !eq_active(), "Right to the end: off");
    press(KEY_RIGHT);
    check(app.set.highcut == 0 && app.set_page == PAGE_SOUND, "Right at the end does nothing");
    press(KEY_DOWN);
    run(10);
    check(app.menu_sel == 1, "Down to Dither");
    press(KEY_LEFT);
    check(app.set_page == PAGE_TOP && app.menu_sel == 1, "Left on Dither goes back, to the Sound row");
    run(20);
    press(KEY_DOWN);
    run(10);
    press(KEY_RIGHT);
    check(app.set_page == PAGE_BROWSING && app.menu_sel == 0, "Right opens Browsing, highlight on its first row");
    run(20);
    press(KEY_LEFT);
    check(app.set_page == PAGE_TOP && app.menu_sel == 2, "Left comes back to the Browsing row");
    run(20);
    press(KEY_A);
    run(20);
    shot("13e_browsing_page");
    press(KEY_B);
    run(20);
    press(KEY_B);
    check(app.overlay == OV_NONE, "B on the top page closes the settings");
    run(20);
    tap(36, 10);
    check(find_row("KIVARA") >= 0, "KIVARA separate when case-sensitive");
    tap(240, BAR_Y + 14);
    tap(100, SET_Y + 2 * SET_H + 10);       // Browsing
    run(20);
    tap(100, SET_Y + 0 * SET_H + 10);       // case-sensitive off again
    tap(240, 8);

    // ---- scroll bar drag with the letter bubble
    tap(36, 10);
    hold(250, LIST_Y + 60, 3);
    drag_to(250, LIST_Y + 90, 4);
    shot("14_scrolldrag");
    release();

    // ---- brightness: the DS's own at the start (set in its menu), the app's only if it can't say
    start_backlight(3);
    check(app.set.brightness == 3 && sim_backlight == 3, "starting: the brightness the DS was at");
    start_backlight(0);
    check(app.set.brightness == 3 && sim_backlight == 3, "the DS can't say (not a DS Lite): the one set last");
    start_backlight(5);
    // the launchers' own brightness: the one set here goes where they keep theirs, nothing else
    {
        char ls[1300], ak[1300], ini[1400];
        snprintf(ls, sizeof(ls), "%s/launcher_settings.json", out_dir);
        snprintf(ak, sizeof(ak), "%s/akmenunext", out_dir);
        snprintf(ini, sizeof(ini), "%s/backlight.ini", ak);
        mkdir(ak, 0777);
        remove(ini);
        static const char before[] = "{\n  \"theme\": \"material\",\n  \"backlightLevel\": 3,\n  \"x\": 12\n}\n";
        FILE *f = fopen(ls, "wb");
        fputs(before, f);
        fclose(f);
        ple_settings = ls;
        akmenu_dir = ak;
        cycle_brightness();                 // 5 -> 2: the launchers' 0
        save_now();
        char got[256] = { 0 };
        f = fopen(ls, "rb");
        size_t n = fread(got, 1, sizeof(got) - 1, f);
        fclose(f);
        char want[sizeof(before)];
        snprintf(want, sizeof(want), "%s", before);
        *strstr(want, "3,") = '0';
        check(n == strlen(before) && strcmp(got, want) == 0, "Pico Launcher Enhanced: backlightLevel 0, the rest as it was");
        struct stat ist;
        check(stat(ini, &ist) != 0, "akmenu-next without its backlight.ini: none made (another app's file)");
        static const char ak_before[] = "[other]\nbrightness = 2\n\n[brightness]\nbrightness = 1\n";
        f = fopen(ini, "wb");
        fputs(ak_before, f);
        fclose(f);
        static const char none[] = "{\"theme\":\"material\"}";
        f = fopen(ls, "wb");
        fputs(none, f);
        fclose(f);
        cycle_brightness();                 // 2 -> 3: the launchers' 1 ... and once more: 2
        cycle_brightness();
        save_now();
        f = fopen(ini, "rb");
        n = fread(got, 1, sizeof(got) - 1, f);
        got[n] = 0;
        fclose(f);
        check(strcmp(got, "[other]\nbrightness = 2\n\n[brightness]\nbrightness = 2\n") == 0,
              "akmenu-next: its [brightness] 2, the rest as it was");
        f = fopen(ls, "rb");
        n = fread(got, 1, sizeof(got) - 1, f);
        got[n] = 0;
        fclose(f);
        check(strcmp(got, none) == 0, "Pico Launcher Enhanced without a brightness of its own: nothing written");
        ple_settings = "/nonexistent/_pico/settings.json";
        akmenu_dir = "/nonexistent/_nds/akmenunext";
        app.set.brightness = 4;
        cycle_brightness();                 // back to 5 for what follows
        launcher_bl_pending = false;
    }
    // ---- brightness cycles 5 -> 2
    tap(208, BAR_Y + 14);
    check(sim_backlight == 2, "brightness cycles to the lowest level");

    // ---- rating and plays in the song info
    check(!app.player_mode, "browsing");
    press(KEY_B);
    check(app.player_mode, "B in the browser: to the player");
    run(30);
    if (player_state() != PLAYER_PLAYING)
        press(KEY_START);
    press(KEY_X);
    run(20);
    check(app.overlay == OV_INFO, "X opens the song info");
    {
        player_seek_ms(0);                  // the test songs are short: not over halfway through this
        run(2);
        uint32_t rated = app_current_track();
        int sx = ui_info_value_x(), sy = INFO_Y + INFO_RATING_ROW * 16;
        tap(sx + 3 * INFO_STAR_W + 8, sy + 8);
        check(app_song_rating(rated) == 4 && stats_rating(lib_path(rated)) == 4, "the 4th star: 4 stars");
        shot("06b_info_rated");
        tap(sx + 3 * INFO_STAR_W + 8, sy + 8);
        check(app_song_rating(rated) == 0 && stats_rating(lib_path(rated)) == 0, "the same star again: none");
        press(KEY_RIGHT);
        press(KEY_RIGHT);
        check(app_song_rating(rated) == 2, "Right: a star more");
        press(KEY_LEFT);
        check(app_song_rating(rated) == 1, "Left: a star less");

        // a play counts once, after half the song (or 4 minutes) of listening
        for (int i = 0; i < 10 && player_position_ms() <= 3500; i++)
            run(30);
        press(KEY_L);                       // back to the start: a new listen
        check(app_current_track() == rated && player_position_ms() < 1000, "L restarts the song");
        uint32_t dur = player_duration_ms(), need = dur / 2 < 240000 ? dur / 2 : 240000;
        uint32_t plays0 = app_song_plays(rated);
        run((int)(need * 60 / 1000) - 40);
        check(app_song_plays(rated) == plays0, "not counted before half the song");
        run(80);
        check(app_song_plays(rated) == plays0 + 1, "counted after half the song");
        run(120);
        check(app_song_plays(rated) == plays0 + 1, "only once per listen");
        check(!stats_dirty(), "saved a second later");

        stats_load();
        check(stats_rating(lib_path(rated)) == 1 && app_song_plays(rated) == plays0 + 1, "stats survive a restart");
        rename(stats_file, stats_new);      // as if the power went off between the two steps of a save
        stats_load();
        check(stats_rating(lib_path(rated)) == 1, "a save cut short: read from stats.new");
        rename(stats_new, stats_file);
    }
    press(KEY_B);
    check(app.overlay == OV_NONE && app.player_mode, "B closes the song info");
    // Previous and Next at the queue's ends: faint, and they do nothing
    {
        int rep_was = queue_repeat(), n = queue_count();
        queue_set_repeat(REPEAT_OFF);
        check(n >= 3, "a queue of a few songs");
        open_pos(0, 0, true, SA_NONE);
        run(20);
        uint32_t first = app_current_track(), at = player_position_ms();
        check(!app_can_prev() && app_can_next(), "the first song: nothing before it");
        press(KEY_L);
        tap(78, 100);
        check(app_current_track() == first && queue_pos() == 0 && app.sa_kind == SA_NONE
              && player_state() == PLAYER_PLAYING && player_position_ms() >= at,
              "L or Previous on the first song: nothing, not even the animation");
        run(4);
        shot("05e_player_first");

        // Hold (🔒), left of the queue: L/R locked while the lid is closed
        check(app.set.lr_skip_lid, "L/R change songs with the lid closed, by default");
        tap((HOLD_X0 + HOLD_X1) / 2, 148);
        check(!app.set.lr_skip_lid && strcmp(app.toast, txt(S_LR_HOLD)) == 0 && app.overlay == OV_NONE,
              "Hold: L/R locked with the lid closed, a toast says so");
        run(4);
        check((gfx_canvas(SCREEN_BOTTOM)->px[(SCREEN_H - 4 - 20) * SCREEN_W + 100] & 0x7FFF) == (C_ACC & 0x7FFF)
              && (gfx_canvas(SCREEN_BOTTOM)->px[(SCREEN_H - 2) * SCREEN_W + 100] & 0x7FFF) != (C_ACC & 0x7FFF),
              "the toast shows over the player, over the tabs, 4 px above the screen's bottom");
        shot("05g_player_hold");
        sim_set_keys(KEY_LID, KEY_LID);
        vblank();
        app_tick();
        for (int i = 0; i < LID_OUT + 2; i++)
            tick(KEY_LID);
        sim_set_keys(KEY_LID | KEY_R, KEY_LID | KEY_R);
        vblank();
        app_tick();
        tick(KEY_LID);
        check(lid_closed && queue_pos() == 0, "the lid closed, R: still the same song");
        run(LID_IN + 2);
        tap((HOLD_X0 + HOLD_X1) / 2, 148);
        check(app.set.lr_skip_lid && strcmp(app.toast, txt(S_LR_LID)) == 0, "Hold again: L/R change songs again");
        {
            bool row = false;
            for (int i = 0; i < ui_set_count(PAGE_PLAYBACK); i++)
                row |= ui_set_item(PAGE_PLAYBACK, i)->label == S_LR_LID;
            check(!row, "Hold is in the player only, not in Settings › Playback");
        }
        sim_set_keys(KEY_LID, KEY_LID);
        vblank();
        app_tick();
        for (int i = 0; i < LID_OUT + 2; i++)
            tick(KEY_LID);
        sim_set_keys(KEY_LID | KEY_R, KEY_LID | KEY_R);
        vblank();
        app_tick();
        tick(KEY_LID);
        check(lid_closed && queue_pos() == 1, "and R with the lid closed: the next song");
        run(LID_IN + 2);

        open_pos(n - 1, 0, true, SA_NONE);
        run(20);
        uint32_t last = app_current_track();
        at = player_position_ms();
        check(app_can_prev() && !app_can_next(), "the last song: nothing after it");
        press(KEY_R);
        tap(178, 100);
        check(app_current_track() == last && queue_pos() == n - 1 && player_state() == PLAYER_PLAYING
              && player_position_ms() >= at, "R or Next on the last song: it plays on, where it was");
        run(4);
        shot("05f_player_last");
        queue_set_repeat(REPEAT_ALL);
        check(app_can_prev() && app_can_next(), "repeating: both");
        press(KEY_R);
        check(queue_pos() == 0, "Next on the last song, repeating: the first");
        run(4);
        press(KEY_L);
        check(queue_pos() == n - 1, "Previous on the first, repeating: the last");
        queue_set_repeat(rep_was);
        run(SA_STACK_TICKS + 4);
    }
    // gapless: at a song's end the next one follows without a stop; the queue,
    // the title and the play count follow it
    {
        int rep_was = queue_repeat();
        queue_set_repeat(REPEAT_OFF);
        open_pos(0, 0, true, SA_NONE);
        run(10);
        uint32_t second = queue_track(1);
        uint32_t starts_was = song_starts;
        player_seek_ms(player_duration_ms() > 1500 ? player_duration_ms() - 1500 : 0);
        run(4);
        int hw_starts = sim_hw.starts;
        check(armed_pos == 1 && armed_track == second, "the next song waits in the player");
        for (int i = 0; i < 400 && queue_pos() == 0; i++)
            run(1);
        check(queue_pos() == 1 && app_current_track() == second && player_state() == PLAYER_PLAYING
              && sim_hw.starts == hw_starts && song_starts == starts_was + 1 && player_position_ms() < 300,
              "a song's end: the next one, without a stop (the queue and the title with it)");
        run(1);
        check(armed_pos == 2 || queue_count() < 3, "and the one after it waits");
        run(SA_STACK_TICKS + 4);
        shot("05h_gapless_next");
        queue_set_repeat(rep_was);
    }
    // skipping on and on (R, quickly; a start's work as slow as on the DS
    // here: a piece a frame): each song opened, none started but the last,
    // the one after it not opened meanwhile (half a second into a song)
    {
        int rep_was = queue_repeat();
        queue_set_repeat(REPEAT_ALL);
        run(60);
        player_start_slice(1);
        int hw0 = sim_hw.starts;
        uint32_t songs0 = song_starts;
        bool armed = false;
        for (int i = 0; i < 5; i++)
        {
            press(KEY_R);
            run(3);
            armed |= armed_pos != -2;
        }
        printf("skipping on: %u songs, %d started, starting %d, armed %d\n", (unsigned)(song_starts - songs0),
               sim_hw.starts - hw0, player_starting(), armed);
        check(song_starts == songs0 + 5 && sim_hw.starts == hw0 && player_starting() && !armed,
              "skipping on: 5 songs, none started yet, the one after them not opened");
        int frames = 0;
        for (; frames < 400 && player_starting(); frames++)
            run(1);
        printf("skipping on: the last one's start over %d frames\n", frames);
        check(sim_hw.starts == hw0 + 1 && player_state() == PLAYER_PLAYING && !player_starting(),
              "then the last one plays");
        run(40);
        check(armed_pos != -2 || queue_count() < 2, "half a second in: the one after it waits");
        player_start_slice(0);
        run(SA_STACK_TICKS + 4);
        queue_set_repeat(rep_was);
    }
    // the sleep timer (the crescent left of Hold): its choices rise over the player
    {
        int rep_was = queue_repeat();
        queue_set_repeat(REPEAT_OFF);
        check(app.sleep == 0 && app_sleep_left() == 0, "the sleep timer: off");
        open_pos(0, 0, true, SA_NONE);
        run(10);
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        check(app.overlay == OV_SLEEP && app.menu_sel == -1, "the crescent: its choices");
        run(OV_TICKS + 2);
        shot("05i_sleep_choices");
        Dropdown d;
        check(ui_dropdown(DD_SLEEP, &d) && d.y0 >= 20 && d.y0 + DD_H(d.rows) == PANEL_DOWN && d.n == SLEEP_CHOICES,
              "they fit over the player");
        tap(d.x0 + 30, d.y0 + 20 + 1 * DD_ROW + 8);
        check(app.overlay == OV_NONE && app.sleep == 1 && app_sleep_left() == 15 && strcmp(app.toast, "Stops in 15 min") == 0,
              "15 min: a toast says so");
        run(OV_TICKS + 2);
        shot("05j_sleep_15");
        // its last 30 s fade out, then it pauses
        app.sleep_until = ticks + SLEEP_FADE + 30;
        run(60);
        check(player_state() == PLAYER_PLAYING && sim_hw.volume < replaygain_volume(), "its last 30 s: fading out");
        run(SLEEP_FADE);
        check(player_state() == PLAYER_PAUSED && app.sleep == 0 && app_sleep_left() == 0, "then paused, the timer off");
        toggle_pause();
        run(10);
        check(player_state() == PLAYER_PLAYING && sim_hw.volume == replaygain_volume(), "played again: at its volume");
        // after this song: the next one isn't read on into, it waits paused
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        run(OV_TICKS + 2);
        ui_dropdown(DD_SLEEP, &d);
        tap(d.x0 + 30, d.y0 + 20 + SLEEP_SONG * DD_ROW + 8);
        run(2);
        check(app.sleep == SLEEP_SONG && app_sleep_left() == -1 && armed_track == LIB_NONE
              && strcmp(app.toast, txt(S_SLEEP_AFTER)) == 0, "End of this song: the next one isn't waiting");
        run(OV_TICKS + 2);
        shot("05k_sleep_song");
        int was = queue_pos();
        player_seek_ms(player_duration_ms() > 1500 ? player_duration_ms() - 1500 : 0);
        for (int i = 0; i < 400 && app.sleep; i++)
            run(1);
        check(app.sleep == 0 && queue_pos() == was + 1 && player_state() == PLAYER_PAUSED && player_position_ms() == 0,
              "the song's end: the next one, paused at its start");
        // Off, and B
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        run(OV_TICKS + 2);
        ui_dropdown(DD_SLEEP, &d);
        tap(d.x0 + 30, d.y0 + 20 + 3 * DD_ROW + 8);
        check(app.sleep == 3 && app_sleep_left() == 45, "45 min");
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        run(OV_TICKS + 2);
        press(KEY_B);
        check(app.overlay == OV_NONE && app.sleep == 3, "B: closed, still 45 min");
        run(OV_TICKS + 2);
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        run(OV_TICKS + 2);
        ui_dropdown(DD_SLEEP, &d);
        tap(d.x0 + 30, d.y0 + 20 + 0 * DD_ROW + 8);
        check(app.sleep == 0 && strcmp(app.toast, txt(S_SLEEP_OFF)) == 0, "Off: off, a toast says so");
        run(OV_TICKS + 2);
        queue_set_repeat(rep_was);
    }
    // the queue: one before the song playing chosen, the song change goes back; one after, forward
    {
        open_pos(2, 0, true, SA_NONE);
        run(SA_STACK_TICKS + 4);
        app.overlay = OV_QUEUE;
        run(OV_TICKS + 2);
        app.q_sel = 1;
        press(KEY_A);
        check(queue_pos() == 1 && app.sa_kind == SA_BACK, "A on one before it: back, the reverse animation");
        run(SA_TICKS + 4);
        app.q_sel = 2;
        press(KEY_A);
        check(queue_pos() == 2 && (app.sa_kind == SA_JUMP || app.sa_kind == SA_FORWARD), "A on one after it: forward");
        run(SA_PRE_TICKS + SA_TICKS + 4);
        app.q_sel = -1;
        press(KEY_B);
        run(OV_TICKS + 2);
    }
    // the artist's name in the player's top line: its albums in the browser
    {
        uint32_t cur = app_current_track();
        int ax = -1, tx = -1;
        for (int k = 0; k < 400 && ax < 0; k++)
        {
            for (int x = 8; x < 248 && ax < 0; x++)
                if (ui_player_artist_at(x, 12) >= 0 && ui_player_artist_at(x + 12, 12) >= 0)
                    ax = x;
            if (ax < 0)
                run(1);
        }
        for (int x = 247; x >= 8; x--)
            if (ui_player_artist_at(x, 12) < 0)
            {
                tx = x;
                break;
            }
        check(ax >= 0 && tx >= 0, "the artist's name is found in the player's top line");
        tap(tx, 12);
        check(app.player_mode, "a tap next to it does nothing");
        tap(ax + 6, 12);
        check(!app.player_mode && app.tab == TAB_ALBUM && app.artist == lib_track_group(cur),
              "tapping the artist: its albums in the browser");
        check(app.sel >= 0 && app.items[app.sel].id == lib_track(cur)->album, "with the playing song's album selected");
        run(30);
        shot("05c_artist_from_player");
        slide_to(true);
        run(30);
    }

    press(KEY_B);
    check(!app.player_mode, "B in the player: back to browsing");
    run(30);

    // ---- state survives a restart; launch loads the song paused at the same spot
    uint32_t saved_pos = player_position_ms();
    uint32_t saved_track = app_current_track();
    save_now();
    player_stop();
    queue_clear();
    restore();
    check(player_state() == PLAYER_PAUSED && app_current_track() == saved_track
          && (saved_pos > player_position_ms() ? saved_pos - player_position_ms() : player_position_ms() - saved_pos) <= 125,
          "launch resumes paused at the same song and position");
    app.set.play_at_start = 1;
    save_now();
    player_stop();
    queue_clear();
    restore();
    // (the start made ready first: the fade begins with the sound)
    for (int i = 0; i < 60 && player_starting(); i++)
        run(1);
    check(player_state() == PLAYER_PLAYING && !player_starting() && app_current_track() == saved_track
              && sim_hw.volume == 0,
          "Play on launch: launch goes on playing, from silence");
    run(START_FADE / 3);
    uint8_t v_third = sim_hw.volume;
    run(START_FADE / 3);
    uint8_t v_two = sim_hw.volume;
    run(START_FADE / 3 + 4);
    check(v_third > 0 && v_third < v_two && v_two < replaygain_volume() && sim_hw.volume == replaygain_volume(),
          "and fades in over 1.5 s, slowly at first, up to the song's volume");
    check(v_third < replaygain_volume() / 4, "(a third of the way: under a quarter)");
    player_toggle_pause();
    app.set.play_at_start = 0;
    save_now();
    Settings s2;
    Resume r2;
    queue_clear();
    Theme t2;
    check(state_load(&s2, &t2, &r2) && queue_count() == 15 && r2.path[0], "state saved and restored");
    // Only a setting changed: written in place (the header and the check at
    // the end), byte for byte what a whole write gives. Nothing changed:
    // nothing written. Another queue: written whole.
    {
        static uint8_t in_place[64 * 1024], whole[64 * 1024];
        size_t n_in = 0, n_whole = 0;
        app.set.clock_12h ^= 1;
        save_now();
        bool was_in_place = state_saved_in_place();
        FILE *f = fopen(state, "rb");
        n_in = f ? fread(in_place, 1, sizeof(in_place), f) : 0;
        if (f) fclose(f);
        state_set_file(state);          // (forgets what the file holds)
        save_now();
        bool now_whole = !state_saved_in_place();
        f = fopen(state, "rb");
        n_whole = f ? fread(whole, 1, sizeof(whole), f) : 0;
        if (f) fclose(f);
        check(was_in_place && now_whole && n_in > 600 && n_in == n_whole && memcmp(in_place, whole, n_in) == 0,
              "a setting changed: saved in place, the same as written whole");
        save_now();
        f = fopen(state, "rb");
        n_in = f ? fread(in_place, 1, sizeof(in_place), f) : 0;
        if (f) fclose(f);
        check(state_saved_in_place() && n_in == n_whole && memcmp(in_place, whole, n_in) == 0, "nothing changed: the same");
        uint32_t one = queue_entries()[0].track;
        queue_append(&one, 1);
        save_now();
        check(!state_saved_in_place() && state_load(&s2, &t2, &r2) && queue_count() == 16, "another queue: written whole");
        queue_remove(15);
        app.set.clock_12h ^= 1;
        save_now();
        check(state_load(&s2, &t2, &r2) && queue_count() == 15 && s2.clock_12h == app.set.clock_12h,
              "(and back)");
    }

    // shuffle by album: each album's songs together, in their order; the albums shuffled
    {
        int was_mode = queue_shuffle_mode();
        int nt = (int)lib_track_count();
        uint32_t *all = malloc(nt * sizeof(uint32_t));
        for (int i = 0; i < nt; i++)
            all[i] = (uint32_t)i;
        // a song in the middle of an album with several songs to start from
        int start = -1;
        for (int i = 0; i < nt && start < 0; i++)
        {
            const LibTrack *tr = lib_track(i);
            if (tr->album != LIB_NONE && lib_album(tr->album)->count >= 5 && tr->track == 3)
                start = i;
        }
        check(start >= 0, "an album with songs after its third");
        queue_set_shuffle_mode(SHUFFLE_ALBUMS);
        queue_set(all, nt, start);
        uint32_t album = lib_track(start)->album;
        // what comes first: the song, then the rest of its album, in order
        bool rest_ok = queue_pos() == 0 && queue_track(0) == (uint32_t)start;
        int k = 1;
        uint32_t last = track_order(start);
        while (k < queue_count() && lib_track(queue_track(k))->album == album)
        {
            rest_ok &= track_order(queue_track(k)) > last;
            last = track_order(queue_track(k));
            k++;
        }
        int after_start = 0;
        for (int i = 0; i < nt; i++)
            after_start += lib_track(i)->album == album && track_order(i) > track_order(start);
        check(rest_ok && k - 1 == after_start, "by album: the song, then the rest of its album in order");
        // every album together and in order, every song once
        bool together = true;
        char *seen = calloc(nt, 1), *done = calloc(lib_album_count() + 1, 1);
        for (int i = 0; i < queue_count(); i++)
        {
            uint32_t t = queue_track(i), al = lib_track(t)->album;
            together &= !seen[t];
            seen[t] = 1;
            if (al == LIB_NONE || al == album)
                continue;
            bool first = i == 0 || lib_track(queue_track(i - 1))->album != al;
            if (first)
            {
                together &= !done[al];          // not seen before: one block
                done[al] = 1;
            }
            else
                together &= track_order(queue_track(i - 1)) < track_order(t);
        }
        check(together && queue_count() == nt, "each album in one piece, in its order; every song once");
        // another start: another order of the albums (almost surely)
        uint32_t first_other[2];
        for (int r = 0; r < 2; r++)
        {
            queue_set(all, nt, start);
            first_other[r] = queue_track(k < queue_count() ? k : 0);
            int j = k;
            for (int tries = 0; tries < 20 && r == 1 && first_other[1] == first_other[0]; tries++)
            {
                queue_set(all, nt, start);
                first_other[1] = queue_track(j);
            }
        }
        check(first_other[0] != first_other[1], "the albums' order is drawn");
        // songs <-> albums: what's still to come changes, what was played stays
        queue_jump(4);
        uint32_t played[5];
        for (int i = 0; i < 5; i++)
            played[i] = queue_track(i);
        queue_set_shuffle_mode(SHUFFLE_SONGS);
        bool kept = queue_pos() == 4;
        for (int i = 0; i < 5; i++)
            kept &= queue_track(i) == played[i];
        check(kept && queue_shuffle_mode() == SHUFFLE_SONGS, "to songs: the ones played and the one playing stay");
        queue_set_shuffle_mode(SHUFFLE_OFF);
        bool in_order = true;
        for (int i = 0; i < queue_count(); i++)
            in_order &= queue_track(i) == (uint32_t)i;
        check(in_order && queue_track(queue_pos()) == played[4], "off: the list's own order again, on the same song");
        free(seen);
        free(done);

        // the button: off, songs, albums, round; a toast for each
        queue_set(all, nt, 0);
        free(all);
        open_pos(0, 0, true, SA_NONE);
        if (!app.player_mode)
        {
            slide_to(true);
            run(SLIDE_TICKS + 4);
        }
        app.overlay = OV_NONE;
        app.toast_until = 0;
        tap(28, 100);
        check(queue_shuffle_mode() == SHUFFLE_SONGS && app.frame >= app.toast_until, "shuffle: songs, no toast");
        tap(28, 100);
        check(queue_shuffle_mode() == SHUFFLE_ALBUMS && app.frame >= app.toast_until, "again: albums");
        run(4);
        shot("05l_shuffle_albums");
        save_now();
        Settings s4;
        Theme t4;
        Resume r4;
        queue_set_shuffle_mode(SHUFFLE_OFF);
        check(state_load(&s4, &t4, &r4) && queue_shuffle_mode() == SHUFFLE_ALBUMS, "by album: kept in state.bin");
        tap(28, 100);
        check(queue_shuffle_mode() == SHUFFLE_OFF, "again: off");
        // songs without an album, or alone in theirs: only off and songs
        {
            uint32_t singles[64];
            int ns = 0;
            char *had = calloc(lib_album_count() + 1, 1);
            for (uint32_t i = 0; i < lib_track_count() && ns < 64; i++)
            {
                uint32_t al = lib_track(i)->album;
                if (al == LIB_NONE || !had[al])
                {
                    singles[ns++] = i;
                    if (al != LIB_NONE)
                        had[al] = 1;
                }
            }
            free(had);
            queue_set(singles, ns, 0);
            check(ns > 2 && !queue_has_albums(), "a queue of singles: no album with two songs");
            open_pos(0, 0, true, SA_NONE);
            run(4);
            tap(28, 100);
            check(queue_shuffle_shown() == SHUFFLE_SONGS, "tap: songs");
            tap(28, 100);
            check(queue_shuffle_shown() == SHUFFLE_OFF && queue_shuffle_mode() == SHUFFLE_OFF, "tap again: off (no albums)");
            queue_set_shuffle_mode(SHUFFLE_ALBUMS);
            check(queue_shuffle_shown() == SHUFFLE_SONGS, "by album chosen before: shown and shuffled as songs");
            tap(28, 100);
            check(queue_shuffle_mode() == SHUFFLE_OFF, "and the next tap: off");
            int with = 0;
            while (with < ns && lib_track(singles[with])->album == LIB_NONE)
                with++;
            uint32_t again = singles[with < ns ? with : 0];
            queue_append(&again, 1);
            check(with < ns && queue_has_albums(), "a second song of an album: albums again");
        }
        queue_set_shuffle_mode(was_mode);
        slide_to(false);
        run(SLIDE_TICKS + 4);
    }

    // the theme is saved; a file from before themes still loads, with the default theme
    {
        Theme mine = { COLOR(3, 6, 2), COLOR(28, 30, 26), COLOR(10, 25, 31) }, kept = app.theme;
        app.theme = mine;
        save_now();
        Settings s3;
        Theme t3;
        Resume r3;
        check(state_load(&s3, &t3, &r3) && t3.bg == mine.bg && t3.text == mine.text && t3.acc == mine.acc,
              "the theme is saved");
        // older files from this one: version 2 has 16 bytes of settings, version 1 also no theme
        for (int version = 2; version >= 1; version--)
        {
            save_now();
            FILE *f = fopen(state, "rb");
            static uint8_t buf[1 << 20], out[1 << 20];
            size_t n = fread(buf, 1, sizeof(buf), f);
            fclose(f);
            uint16_t hs;
            memcpy(&hs, buf + 6, 2);
            size_t entries = n - hs - 4;
            size_t old = hs - 16 - (version == 1 ? 8 : 0);
            memcpy(out, buf, 8 + 16);                               // up to the old settings' end
            memcpy(out + 24, buf + 40, old - 24);                   // the rest after today's settings
            uint16_t v = (uint16_t)version, os = (uint16_t)old;
            memcpy(out + 4, &v, 2);
            memcpy(out + 6, &os, 2);
            memcpy(out + old, buf + hs, entries);
            uint32_t crc = crc32(out, old) ^ crc32(out + old, entries);
            memcpy(out + old + entries, &crc, 4);
            f = fopen(state, "wb");
            fwrite(out, 1, old + entries + 4, f);
            fclose(f);
            bool ok = state_load(&s3, &t3, &r3);
            if (version == 2)
                check(ok && t3.bg == mine.bg && s3.brightness == app.set.brightness && s3.lang == app.set.lang
                      && s3.play_at_start == 0 && r3.path[0], "a version 2 state file: settings, theme, position");
            else
                check(ok && t3.bg == theme_default.bg && t3.acc == theme_default.acc && s3.brightness == app.set.brightness
                      && r3.path[0], "a state file from before themes: everything loads, the default theme");
        }
        app.theme = kept;
        save_now();
    }

    // ---- a song with two artists (two values of its artist tag): under both, both shown, either can be tapped
    {
        uint32_t duet = lib_find_path("Bandcamp/Ken Aoba, Aethel - Duet.dsa");
        check(duet != LIB_NONE, "the two-artist song is in the library");
        uint32_t ids[4];
        int n = lib_tag_ids(duet, "artist", ids, 4);
        check(n == 2 && strcmp(lib_value(ids[0]), "Ken Aoba") == 0 && strcmp(lib_value(ids[1]), "Aethel") == 0,
              "both artist values are kept");
        int gk = lib_value_group(ids[0]), ga = lib_value_group(ids[1]);
        check(gk >= 0 && ga >= 0 && gk != ga && lib_track_in_group(duet, gk) && lib_track_in_group(duet, ga),
              "it's in both artists' groups");
        Item list[64];
        int nk = lib_list_tracks(list, ga, LIB_NONE, 0, false), found = 0;
        for (int i = 0; i < nk; i++)
            found |= list[i].id == duet;
        check(found && lib_group_size(ga) == 2, "Aethel's songs: Sunward and Duet");
        char joined[64];
        lib_tag_joined(duet, "artist", ", ", joined, sizeof(joined));
        check(strcmp(joined, "Ken Aoba, Aethel") == 0, "shown as \"Ken Aoba, Aethel\"");
        // play it, tap the second name in the player
        uint32_t one[1] = { duet };
        play_tracks(one, 1, 0, false, SA_JUMP);
        slide_to(true);
        run(40);
        int bx = -1;
        for (int k = 0; k < 400 && bx < 0; k++)
        {
            for (int x = 8; x < 248 && bx < 0; x++)
                if (ui_player_artist_at(x, 12) == 1 && ui_player_artist_at(x + 10, 12) == 1)
                    bx = x;
            if (bx < 0)
                run(1);
        }
        check(bx >= 0, "the second name is found in the player's top line");
        shot("05d_two_artists_player");
        tap(bx + 4, 12);
        check(!app.player_mode && app.artist == ga, "tapping \"Aethel\": Aethel in the browser");
        run(30);
    }

    // ---- shuffle by rating: a 5-star song comes next far more often among 1-star ones
    {
        const LibAlbum *al = NULL;
        for (uint32_t i = 0; i < lib_album_count(); i++)
            if (strcmp(lib_value(lib_album(i)->name), "Paper Archive vol.1") == 0)
                al = lib_album(i);
        uint32_t tr[13];
        int n = al->count < 13 ? al->count : 13;
        for (int i = 0; i < n; i++)
        {
            tr[i] = lib_album_track(al, i);
            stats_set_rating(lib_path(tr[i]), 1);
        }
        stats_set_rating(lib_path(tr[5]), 5);
        bool was = queue_shuffle();
        queue_set_shuffle(true);
        int hits[2] = { 0, 0 };
        bool whole = true;
        for (int pass = 0; pass < 2; pass++)
        {
            app.set.shuffle_weighted = (uint8_t)pass;
            apply_weighting();
            for (int k = 0; k < 300; k++)
            {
                queue_set(tr, n, 0);
                hits[pass] += queue_track(1) == tr[5];
                for (int i = 0; i < n; i++)
                {
                    int seen = 0;
                    for (int j = 0; j < queue_count(); j++)
                        seen += queue_track(j) == tr[i];
                    whole &= seen == 1 && queue_count() == n;
                }
            }
        }
        printf("      (5-star song next: %d / 300 plain, %d / 300 by rating)\n", hits[0], hits[1]);
        check(hits[0] < 60 && hits[1] > 120, "shuffle by rating: 5 stars come next far more often");
        check(whole, "weighted shuffle keeps every song exactly once");
        app.set.shuffle_weighted = 0;
        apply_weighting();
        queue_set_shuffle(was);
    }

    // ---- a cover and its background stay apart in brightness, even a black cover
    {
        static uint16_t cov[128 * 128];
        const int greys[] = { 0, 3, 6, 9, 31 };
        int worst = 255;
        for (unsigned g = 0; g < sizeof(greys) / sizeof(greys[0]); g++)
        {
            for (int i = 0; i < 128 * 128; i++)
                cov[i] = COLOR(greys[g], greys[g], greys[g]);
            int d = ui_cover_bg_contrast(cov);
            printf("      (grey %2d cover: %d apart)\n", greys[g], d);
            worst = d < worst ? d : worst;
        }
        check(worst >= 11, "dark covers keep their distance from the background (above what looks black)");
    }
    {
        // how it looks: the playing song's cover turned black (test only)
        uint16_t *c = (uint16_t *)player_cover();
        static uint16_t saved[128 * 128];
        if (c)
        {
            memcpy(saved, c, sizeof(saved));
            for (int i = 0; i < 128 * 128; i++)
                c[i] = COLOR(0, 0, 0);
            palette_make(&app.theme);       // the background is made again
            slide_to(true);
            run(40);
            shot("17_black_cover");
            memcpy(c, saved, sizeof(saved));
            palette_make(&app.theme);
            slide_to(false);
            run(30);
        }
    }

    // ---- another theme, all over the app
    {
        Theme kept = app.theme;
        app.theme = (Theme){ COLOR(1, 4, 4), COLOR(27, 31, 30), COLOR(6, 27, 23) };
        palette_make(&app.theme);
        run(30);
        shot("16_theme_teal_list");
        slide_to(true);
        run(40);
        shot("16b_theme_teal_player");
        slide_to(false);
        run(30);
        app.theme = kept;
        palette_make(&app.theme);
        run(10);
    }

    // ---- player: the bars fall after pausing; a new song's texts scroll from their start
    {
        slide_to(true);
        run(40);
        if (player_state() != PLAYER_PLAYING)
            player_toggle_pause();
        run(30);
        int top = 0;
        for (int b = 0; b < VIZ_BANDS; b++)
            top = viz_level(b) > top ? viz_level(b) : top;
        player_toggle_pause();
        run(4);
        int mid = 0;
        for (int b = 0; b < VIZ_BANDS; b++)
            mid = viz_level(b) > mid ? viz_level(b) : mid;
        run(80);
        int end = 0;
        for (int b = 0; b < VIZ_BANDS; b++)
            end = viz_level(b) > end ? viz_level(b) : end;
        check(top > 0 && mid > 0 && mid < top && end == 0, "paused: the equalizer bars fall back down");
        uint32_t f0 = app.frame;
        next_song(false);
        check(app.text_t0 >= f0, "a new song: its texts scroll from the start");
        run(40);
        slide_to(false);
        run(40);
    }

    // ---- search (🔍): the engine first, then typing with the stylus
    {
        slide_to(false);
        run(40);
        Item *it = app.items;
        SearchMark *mk = app.marks;
        SearchFilter f;
        search_filter_clear(&f);
        int n = search_run("go", IM_ABC, &f, it, mk, item_cap);
        bool golmo = false, golden = false;
        for (int i = 0; i < n; i++)
        {
            char b[256];
            ui_item_label(&it[i], b, sizeof(b));
            golmo |= strcmp(b, "Gölmo") == 0;
            golden |= strcmp(b, "Golden Hours") == 0;
        }
        check(golmo && golden, "\"go\" finds Gölmo and Golden Hours (accents don't matter)");
        n = search_run("gö", IM_ABC, &f, it, mk, item_cap);
        golmo = golden = false;
        for (int i = 0; i < n; i++)
        {
            char b[256];
            ui_item_label(&it[i], b, sizeof(b));
            golmo |= strcmp(b, "Gölmo") == 0;
            golden |= strcmp(b, "Golden Hours") == 0;
        }
        check(golmo && !golden, "\"gö\" means exactly ö: Gölmo, not Golden Hours");
        n = search_run("GOLMO", IM_ABC, &f, it, mk, item_cap);
        check(n == 2 && it[1].kind == ITEM_ARTIST, "\"GOLMO\" finds Gölmo too (case and accents)");
        n = search_run("らび", IM_KANA, &f, it, mk, item_cap);
        check(n == 2 && it[1].kind == ITEM_TRACK && strcmp(lib_value(lib_track(it[1].id)->title), "ラビットロード") == 0,
              "hiragana らび finds katakana ラビットロード");
        n = search_run("おわり", IM_KANA, &f, it, mk, item_cap);
        check(n == 2 && mk[1].via == VIA_KANA && strcmp(lib_value(lib_track(it[1].id)->title), "終ワリノ鐘") == 0,
              "おわり finds 終ワリノ鐘 by its reading");
        n = search_run("luo", IM_ABC, &f, it, mk, item_cap);
        check(n == 0, "with ABC, \"luo\" doesn't look at pinyin");
        n = search_run("luo", IM_PINYIN, &f, it, mk, item_cap);
        check(n >= 2 && it[0].kind == ITEM_HEADER && it[0].id == SEC_ARTISTS && it[1].kind == ITEM_ARTIST
              && mk[1].via == VIA_PINYIN && mk[1].start == 0 && mk[1].len == 3, "pinyin \"luo\" finds 洛星涵 (luò)");
        n = search_run("luoxinghan", IM_PINYIN, &f, it, mk, item_cap);
        check(n >= 2 && it[1].kind == ITEM_ARTIST && mk[1].len == 12, "\"luoxinghan\" too, spaces don't matter");
        n = search_run("ви", IM_CYR, &f, it, mk, item_cap);
        check(n == 3 && mk[0].count == 2, "\"ви\" finds Винил and Витор");
        {
            // the songs by title (by its digits, no comparing): each once, in
            // title order, the same titles in track order
            const uint32_t *to = lib_title_order();
            uint32_t nt = lib_track_count();
            bool sorted = to != NULL;
            uint8_t *seen = calloc(nt, 1);
            for (uint32_t i = 0; sorted && i < nt; i++)
            {
                sorted = to[i] < nt && !seen[to[i]];
                if (sorted)
                    seen[to[i]] = 1;
                if (sorted && i > 0)
                {
                    uint32_t a = lib_track(to[i - 1])->title_sort, b = lib_track(to[i])->title_sort;
                    sorted = a < b || (a == b && to[i - 1] < to[i]);
                }
            }
            free(seen);
            check(sorted, "the songs by title: each once, in order (the same titles in track order)");
        }
        {
            // the names folded once (the index) find just what folding them
            // at each search found: the same rows, the same marks
            static const struct { const char *q; int im; } qs[] = {
                { "a", IM_ABC }, { "e", IM_ABC }, { "go", IM_ABC }, { "GOLMO", IM_ABC }, { "or", IM_ABC },
                { "golden h", IM_ABC }, { "feat", IM_ABC }, { "らび", IM_KANA }, { "おわり", IM_KANA },
                { "ラ", IM_KANA }, { "luo", IM_PINYIN }, { "luoxinghan", IM_PINYIN }, { "xing", IM_PINYIN },
                { "ви", IM_CYR }, { "ива", IM_CYR }, { "1", IM_ABC }, { "vocal", IM_ABC }, { "rock", IM_ABC },
                { "またね", IM_KANA }, { "zz", IM_ABC }, { "gö", IM_ABC },
            };
            static Item it2[4096];
            static SearchMark mk2[4096];
            int cap = item_cap < 4096 ? item_cap : 4096, same = 0, total = 0;
            bool built = search_index_done();
            for (unsigned k = 0; k < sizeof(qs) / sizeof(qs[0]); k++)
                for (int in = IN_ALL; in < IN_COUNT; in++)
                {
                    SearchFilter g = f;
                    g.in = (uint8_t)in;
                    search_long_way(false);
                    int a1 = search_run(qs[k].q, qs[k].im, &g, it, mk, cap);
                    search_long_way(true);
                    int a2 = search_run(qs[k].q, qs[k].im, &g, it2, mk2, cap);
                    search_long_way(false);
                    bool ok = a1 == a2;
                    for (int r = 0; ok && r < a1; r++)
                        ok = it[r].kind == it2[r].kind && it[r].id == it2[r].id && mk[r].start == mk2[r].start
                             && mk[r].len == mk2[r].len && mk[r].via == mk2[r].via && mk[r].count == mk2[r].count;
                    if (!ok)
                        printf("  \"%s\" in %d: %d rows with the index, %d without\n", qs[k].q, in, a1, a2);
                    same += ok;
                    total++;
                }
            check(built && same == total, "the names folded once find what folding them each time found");

            // a letter typed after the last search only looks at its results
            // again: the same as searching it all ("lov" after "lo"; " x"
            // after " " (pinyin: no letters yet) looks at everything)
            static const struct { const char *q[7]; int im; } typed[] = {
                { { "l", "lo", "lov", "love" }, IM_ABC }, { { "g", "go", "gol", "golm", "golmo" }, IM_ABC },
                { { "l", "lo", "lov", "lo", "l", "lu", "lun" }, IM_ABC }, { { "go", "gol", "go", "gö", "göl" }, IM_ABC },
                { { "x", "xi", "x", "xin", "xi" }, IM_PINYIN }, { { " ", " x", " ", " x" }, IM_PINYIN },
                { { "g", "gö", "göl" }, IM_ABC }, { { "golden", "golden ", "golden h" }, IM_ABC },
                { { "a", "a ", "a b", "a be" }, IM_ABC }, { { "ら", "らび" }, IM_KANA },
                { { "l", "lu", "luo", "luox", "luoxinghan" }, IM_PINYIN }, { { " ", " x", " xi" }, IM_PINYIN },
                { { "x", "xi", "xin" }, IM_PINYIN }, { { "в", "ви", "вин" }, IM_CYR }, { { "e", "ev" }, IM_ABC },
            };
            int narrowed = search_narrowed(), steps = 0;
            same = total = 0;
            for (unsigned k = 0; k < sizeof(typed) / sizeof(typed[0]); k++)
                for (int in = IN_ALL; in <= IN_COUNT; in++)
                {
                    SearchFilter g = f;
                    if (in < IN_COUNT)
                        g.in = (uint8_t)in;
                    else
                        g.played = PLAYED_NEVER;    // (filters on the songs: the songs only)
                    search_forget();
                    for (int s = 0; s < 7 && typed[k].q[s]; s++)
                    {
                        int a1 = search_run(typed[k].q[s], typed[k].im, &g, it, mk, cap);
                        search_long_way(true);
                        int a2 = search_run(typed[k].q[s], typed[k].im, &g, it2, mk2, cap);
                        search_long_way(false);
                        bool ok = a1 == a2;
                        for (int r = 0; ok && r < a1; r++)
                            ok = it[r].kind == it2[r].kind && it[r].id == it2[r].id && mk[r].start == mk2[r].start
                                 && mk[r].len == mk2[r].len && mk[r].via == mk2[r].via && mk[r].count == mk2[r].count;
                        if (!ok)
                            printf("  typed \"%s\" in %d: %d rows, all searched %d\n", typed[k].q[s], in, a1, a2);
                        same += ok;
                        total++;
                        steps += s > 0;
                    }
                }
            narrowed = search_narrowed() - narrowed;
            {
                // the artists grouped again in between (case sensitive, in
                // the settings over the search): searched anew
                search_forget();
                search_run("kiv", IM_ABC, &f, it, mk, cap);
                lib_group_artists(!app.set.case_sensitive);     // (kensei umino and Kensei Umino: one more)
                int a1 = search_run("kiva", IM_ABC, &f, it, mk, cap);
                search_long_way(true);
                int a2 = search_run("kiva", IM_ABC, &f, it2, mk2, cap);
                search_long_way(false);
                bool ok = a1 == a2;
                for (int r = 0; ok && r < a1; r++)
                    ok = it[r].kind == it2[r].kind && it[r].id == it2[r].id;
                lib_group_artists(app.set.case_sensitive);
                same += ok;
                total++;
            }
            search_forget();
            printf("typed and deleted: %d of %d searches the same as all searched, %d of %d only again\n", same, total,
                   narrowed, steps);
            check(same == total && narrowed > steps * 3 / 4 && narrowed < steps,
                  "a letter typed or deleted: only the results before again, found the same (not after \" \" in pinyin)");
        }
        n = search_run("kiva", IM_ABC, &f, it, mk, item_cap);
        char first[256];
        ui_item_label(&it[1], first, sizeof(first));
        check(it[0].kind == ITEM_HEADER && strcmp(first, "Kivara") == 0, "\"kiva\": Kivara first (starts with it)");
        search_filter_set(&f, F_IN, IN_ALBUMS);
        n = search_run("e", IM_ABC, &f, it, mk, item_cap);
        bool albums_only = n > 0;
        for (int i = 0; i < n; i++)
            albums_only &= it[i].kind == ITEM_HEADER ? it[i].id == SEC_ALBUMS : it[i].kind == ITEM_ALBUM;
        check(albums_only, "search in: only albums");
        search_filter_clear(&f);
        SearchOpt opts[64];
        int gk = lib_key_id("genre"), ak = lib_key_id("albumartist");
        int no = search_options(F_TAGS, 0, opts, 64);
        check(no == 2 && (int)opts[0].value == gk && opts[0].count == 11 && (int)opts[1].value == ak
              && opts[1].count == 16, "tags: Genre 11, Album artist 16 (not title, date, ~codec ...)");
        char tn[64];
        search_tag_name(ak, tn, sizeof(tn));
        check(strcmp(tn, "Album artist") == 0, "albumartist is called Album artist");
        no = search_options(F_TAG, gk, opts, 64);
        int voc = -1, brk = -1;
        for (int i = 0; i < no; i++)
        {
            if (strcmp(lib_value(opts[i].value), "Vocal Synth") == 0)
                voc = i;
            if (strcmp(lib_value(opts[i].value), "Breakcore") == 0)
                brk = i;
        }
        check(no == 5 && voc >= 0 && opts[voc].count == 3, "genres with counts: Vocal Synth 3");
        search_tag_toggle(&f, gk, opts[voc].value);
        n = search_run("", IM_ABC, &f, it, mk, item_cap);
        check(n == 4 && it[0].id == SEC_SONGS && mk[0].count == 3, "genre Vocal Synth, nothing typed: its 3 songs");
        n = search_run("luo", IM_PINYIN, &f, it, mk, item_cap);
        check(n == 3, "with a filter, the query also looks at artists: 洛星涵's 2 Vocal Synth songs");
        search_tag_toggle(&f, gk, opts[brk].value);
        n = search_run("", IM_ABC, &f, it, mk, item_cap);
        char chip[96];
        search_chip_label(&f, F_TAG, chip, sizeof(chip));
        check(f.tag[0].n == 2 && mk[0].count == 6 && strcmp(chip, "2 genres") == 0,
              "Vocal Synth or Breakcore: 6 songs, one chip \"2 genres\"");
        uint32_t kv;
        int kc;
        check(lib_key_values(ak, &kv, &kc, 1) == 1 && strcmp(lib_value(kv), "Kivara") == 0 && kc == 16,
              "album artists: Kivara 16");
        search_tag_toggle(&f, ak, kv);
        n = search_run("", IM_ABC, &f, it, mk, item_cap);
        check(search_filter_on(&f, F_TAG + 1) && mk[0].count == 3, "and Album artist Kivara: 3 songs (2 chips)");
        search_tag_toggle(&f, gk, opts[voc].value);
        search_tag_toggle(&f, gk, opts[brk].value);
        check(!search_filter_on(&f, F_TAG) && search_filter_on(&f, F_TAG + 1), "a value that is on: off again");
        search_filter_clear(&f);
        n = search_run("vocal", IM_ABC, &f, it, mk, item_cap);
        int vt = -1;
        for (int i = 0; i < n; i++)
            if (it[i].kind == ITEM_TAG)
                vt = i;
        check(vt == 1 && it[0].kind == ITEM_HEADER && it[0].id == (uint32_t)(SEC_TAG + gk) && mk[1].count == 3
              && mk[1].len == 5, "typing \"vocal\": a Genre section, Vocal Synth 3");
        n = search_run("kiva", IM_ABC, &f, it, mk, item_cap);
        int sa = -1, sal = -1, sg = -1, ss = -1;
        for (int i = 0; i < n; i++)
            if (it[i].kind == ITEM_HEADER)
            {
                if (it[i].id == SEC_ARTISTS) sa = i;
                if (it[i].id == SEC_ALBUMS) sal = i;
                if (it[i].id == (uint32_t)(SEC_TAG + ak)) sg = i;
                if (it[i].id == SEC_SONGS) ss = i;
            }
        check(sa == 0 && sg > sa && sg > sal && (ss < 0 || ss > sg) && mk[sg + 1].count == 16,
              "\"kiva\": artists, then Album artist Kivara 16, before the songs");
        uint32_t tbuf[64];
        int tn2 = lib_item_tracks(&it[sg + 1], "", tbuf, 64);
        check(tn2 == 16, "Kivara as album artist: its 16 songs to play");
        search_filter_clear(&f);
        search_filter_set(&f, F_YEAR, 2020);
        n = search_run("", IM_ABC, &f, it, mk, item_cap);
        check(n == 19, "year: the 2020s (18 songs)");
        check(kana_mod(0x304B, KANA_DAKU) == 0x304C && kana_mod(0x306F, KANA_HANDAKU) == 0x3071
              && kana_mod(0x3064, KANA_SMALL) == 0x3063 && kana_mod(0x3063, KANA_SMALL) == 0x3064, "か゛ = が, は゜ = ぱ, つ 小 = っ");

        // the 🔍 tab: the search page slides in, then the keyboard comes up;
        // the tabs and the filters stay as they are meanwhile
        tap(240, 10);
        check(app.tab == TAB_SEARCH && app.kb_up && app.kb_t == 0, "🔍: search, the keyboard on its way");
        static uint16_t tabs_mid[TAB_H * SCREEN_W], tabs_end[TAB_H * SCREEN_W];
        static uint16_t chips_mid[18 * SCREEN_W], chips_end[18 * SCREEN_W];
        run(TAB_TICKS + 2 + KB_TICKS / 2);
        check(app.kb_t > 0 && app.kb_t < KB_TICKS, "halfway up");
        bottom_rows(tabs_mid, 0, TAB_H);
        bottom_rows(chips_mid, CHIPS_Y, CHIPS_Y + 18);
        run(KB_TICKS);
        check(app.kb_t == KB_TICKS, "keyboard up");
        bottom_rows(tabs_end, 0, TAB_H);
        bottom_rows(chips_end, CHIPS_Y, CHIPS_Y + 18);
        check(memcmp(tabs_mid, tabs_end, sizeof(tabs_mid)) == 0 && memcmp(chips_mid, chips_end, sizeof(chips_mid)) == 0,
              "while the keyboard comes up, the tabs and the filters don't flash");
        shot("30_search_open");
        type_text("k");
        int sh_a = app.sheet_t;
        run(SHEET_TICKS / 3);
        int sh_b = app.sheet_t;
        run(SHEET_TICKS / 3);
        int sh_c = app.sheet_t;
        check(sh_a < sh_b && sh_b < sh_c && sh_c < SHEET_TICKS, "the first letter: the results rise onto the top screen");
        type_text("iva");
        check(strcmp(app.query, "kiva") == 0, "typed \"kiva\" on the keys");
        run(SHEET_TICKS + 2);
        check(app.sheet_t == SHEET_TICKS && section_count(SEC_ARTISTS) >= 3, "the results are on the top screen");
        shot("31_search_typing");
        press(KEY_DOWN);
        check(app.sel_on && app.items[app.sel].kind == ITEM_ARTIST, "D-pad: the highlight comes on");
        press(KEY_DOWN);
        run(10);
        shot("31b_search_dpad");
        // ⌫ and the 123 keys
        tap_key(0, K_NUM);
        tap_key('2', K_CHAR);
        check(strcmp(app.query, "kiva2") == 0, "123: typed 2");
        tap_key(0, K_BACK);
        tap_key(0, K_NUM);
        check(strcmp(app.query, "kiva") == 0 && !app.kb_num, "⌫ deletes it, back to the letters");
        // ⮟: the keyboard goes down, the results onto the bottom screen
        tap_key(0, K_DONE);
        check(!app.kb_up, "⮟: keyboard down");
        run(KB_TICKS / 2);
        shot("32a_search_dropping");
        run(KB_TICKS);
        check(app.kb_t == 0, "the results are a list on the bottom screen");
        shot("32_search_results");
        {
            // hold a result: the row menu, next to the row
            int rr = result_row_named("Kivara feat. Ombo");
            hold(100, SEARCH_LIST_Y + (rr - app.scroll) * ROW_H + 8, HOLD_TICKS + 2);
            release();
            check(app.overlay == OV_ROWMENU && app.menu_item == rr, "holding a result: its row menu");
            run(OV_TICKS + 2);
            shot("32b_search_rowmenu");
            press(KEY_B);
            run(OV_TICKS + 2);
        }
        int r = result_row_named("Kivara");
        check(r >= 0 && r < app.scroll + SEARCH_ROWS, "Kivara in the list");
        tap(100, SEARCH_LIST_Y + (r - app.scroll) * ROW_H + 8);
        check(app.tab == TAB_ALBUM && app.artist >= 0 && strcmp(lib_value(lib_group_name(app.artist)), "Kivara") == 0,
              "tapping Kivara: Kivara's albums");
        run(40);
        // back: the query is kept, the keyboard comes up again
        tap(240, 10);
        run(TAB_TICKS + KB_TICKS + 4);
        check(strcmp(app.query, "kiva") == 0 && app.kb_t == KB_TICKS, "back in search: \"kiva\" kept, keyboard up");
        // the × clears it
        tap(240, FIELD_Y + 10);
        check(app.query[0] == 0 && app.n_items == 0, "× clears the query");
        run(SHEET_TICKS + 2);
        // many results: scrolling them, on the top screen while typing, then
        // under the filters (paused: a play counted draws everything again)
        bool search_playing = player_state() == PLAYER_PLAYING;
        if (search_playing)
            toggle_pause();
        type_text("e");
        run(SHEET_TICKS + 2);
        check(app.sheet_t == SHEET_TICKS && app.n_items > 30, "\"e\": many results");
        {
            // Up / Down in the results on the top screen: only their rows drawn
            // again, scrolled: moved; the bottom only for the cursor's box
            Canvas *t = gfx_canvas(SCREEN_TOP), *b = gfx_canvas(SCREEN_BOTTOM);
            press(KEY_DOWN);                // (the highlight comes on)
            after_full_redraw();
            int sel0 = app.sel, scroll0 = app.scroll, t_parts = 0, t_wholes = 0, b_wholes = 0;
            for (int k = 0; k < 14; k++)
                for (int f = 0; f < 6; f++)
                {
                    gfx_present();
                    if (f == 0)
                        tick_down(KEY_DOWN);
                    else
                        tick(0);
                    t_parts += t->dirty && t->rows_only;
                    t_wholes += t->dirty && !t->rows_only;
                    b_wholes += b->dirty && !b->rows_only;
                }
            printf("results on top (%d), down 14x: scrolled %d, top %d in parts, %d whole; bottom %d whole\n",
                   app.n_items, app.scroll - scroll0, t_parts, t_wholes, b_wholes);
            check(app.scroll > scroll0 && t_parts > 0 && t_wholes == 0 && b_wholes == 0,
                  "the results on the top screen: Up / Down draw their rows, scrolling moves them");
            run(20);
            check(screen_like_whole(SCREEN_TOP), "(as drawn whole)");
            after_full_redraw();
            t_wholes = 0;
            for (int k = 0; k < 14; k++)
                for (int f = 0; f < 6; f++)
                {
                    gfx_present();
                    if (f == 0)
                        tick_down(KEY_UP);
                    else
                        tick(0);
                    t_wholes += t->dirty && !t->rows_only;
                }
            run(20);
            check(t_wholes == 0 && screen_like_whole(SCREEN_TOP), "(and up again)");
            app.scroll = scroll0;
            select_index(sel0);
            redraw = true;
            run(4);
        }
        tap_key(0, K_DONE);
        run(KB_TICKS + SHEET_TICKS + 4);
        check(app.kb_t == 0 && app.sheet_t == 0, "(keyboard down)");
        {
            // as in the browser's list: rows drawn, moved; the top not at all
            Canvas *t = gfx_canvas(SCREEN_TOP), *b = gfx_canvas(SCREEN_BOTTOM);
            after_full_redraw();
            int sel0 = app.sel, scroll0 = app.scroll, b_parts = 0, b_wholes = 0, t_draws = 0;
            for (int k = 0; k < 10; k++)
                for (int f = 0; f < 6; f++)
                {
                    gfx_present();
                    if (f == 0)
                        tick_down(KEY_DOWN);
                    else
                        tick(0);
                    b_parts += b->dirty && b->rows_only;
                    b_wholes += b->dirty && !b->rows_only;
                    t_draws += t->dirty && !t->rows_only;
                }
            printf("results below, down 10x: scrolled %d, bottom %d in parts, %d whole; top %d whole\n",
                   app.scroll - scroll0, b_parts, b_wholes, t_draws);
            check(app.scroll > scroll0 && b_parts > 0 && b_wholes == 0 && t_draws == 0,
                  "the results on the bottom screen: Up / Down draw their rows, scrolling moves them");
            run(20);
            check(screen_like_whole(SCREEN_BOTTOM), "(as drawn whole)");
            app.scroll = scroll0;
            select_index(sel0);
            redraw = true;
            run(4);
        }
        tap(100, FIELD_Y + 10);
        run(KB_TICKS + 4);
        tap(240, FIELD_Y + 10);
        run(SHEET_TICKS + 2);
        check(app.kb_up && app.kb_t == KB_TICKS && app.query[0] == 0, "(keyboard up, the query cleared)");
        if (search_playing)
            toggle_pause();

        // hold o: its other forms, slide onto ö, let go
        type_text("g");
        int ox, oy2;
        key_pos('o', K_CHAR, &ox, &oy2);
        hold(ox, oy2, HOLD_TICKS + 2);
        check(app.acc_key >= 0, "holding o: its other forms");
        hold(ox, oy2, ACC_TICKS + 2);
        check(app.acc_sel == 0, "held still: the first form (ö) is chosen");
        shot("33_search_accents");
        if (app.acc_key >= 0)
        {
            int bx, by, bw;
            kb_forms_box(&kb_keys[app.acc_key], forms_count(&kb_keys[app.acc_key]), &bx, &by, &bw);
            int fy = KB_Y + by + 14;
            drag_to(bx + 2 + 3 * 25 + 12, fy, 6);     // over ô
            hold(bx + 2 + 3 * 25 + 12, fy, 10);
            check(app.acc_sel == 3 && app.acc_vis == bx + 2 + 3 * 25, "the highlight glides to ô");
            drag_to(bx + 2 + 12, fy, 6);              // back to ö
            hold(bx + 2 + 12, fy, 10);
        }
        release();
        check(strcmp(app.query, "gö") == 0 && app.acc_key < 0, "slid back to ö and let go: \"gö\"");
        run(10);
        check(result_row_named("Gölmo") >= 0 && result_row_named("Golden Hours") < 0, "gö: Gölmo only");
        shot("33b_search_go");
        tap(240, FIELD_Y + 10);

        app.set.keyboard = KB_QWERTZ;
        int zx, zy;
        check(key_pos('z', K_CHAR, &zx, &zy) && zy < KB_Y + 32, "QWERTZ (Settings › Regional): z in the top row");
        app.set.keyboard = KB_QWERTY;
        // the input key: かな pushes ABC out
        tap_key(0, K_IM);
        check(app.im == IM_KANA && app.im_t > 0, "input key: かな");
        run(IM_TICKS / 2);
        shot("34_search_im_push");
        run(IM_TICKS);
        tap_key(0x3089, K_CHAR);                    // ら
        tap_key(0x3072, K_CHAR);                    // ひ
        tap_key(KANA_DAKU, K_KANA);                 // ゛: び
        check(strcmp(app.query, "らび") == 0, "ら ひ ゛ typed らび");
        run(SHEET_TICKS + 2);
        check(result_row_named("ラビットロード") >= 0, "らび finds ラビットロード");
        shot("34b_search_kana");
        tap(240, FIELD_Y + 10);
        // hold the input key: the list; pinyin
        key_pos(0, K_IM, &ox, &oy2);
        hold(ox, oy2, HOLD_TICKS + 2);
        release();
        check(app.overlay == OV_IM, "holding the input key: the list of input methods");
        run(OV_TICKS + 2);
        shot("35_search_im_menu");
        tap(60, ui_im_menu_y() + 20 + IM_PINYIN * 16 + 8);
        run(IM_TICKS + 2);
        check(app.im == IM_PINYIN && app.overlay == OV_NONE, "pinyin chosen");
        type_text("luo");
        run(SHEET_TICKS + 2);
        check(app.n_items >= 2 && app.items[1].kind == ITEM_ARTIST, "pinyin \"luo\": 洛星涵");
        shot("35b_search_pinyin");
        tap(240, FIELD_Y + 10);
        key_pos(0, K_IM, &ox, &oy2);
        hold(ox, oy2, HOLD_TICKS + 2);
        release();
        run(OV_TICKS + 2);
        tap(60, ui_im_menu_y() + 20 + IM_CYR * 16 + 8);
        run(IM_TICKS + 2);
        type_text("ви");
        run(SHEET_TICKS + 2);
        check(app.im == IM_CYR && section_count(SEC_ARTISTS) == 2, "АБВ: \"ви\" finds two artists");
        shot("36_search_cyrillic");
        tap(240, FIELD_Y + 10);
        key_pos(0, K_IM, &ox, &oy2);
        hold(ox, oy2, HOLD_TICKS + 2);
        release();
        run(OV_TICKS + 2);
        tap(60, ui_im_menu_y() + 20 + IM_ABC * 16 + 8);
        run(IM_TICKS + 2);

        // + Filter: the menu, Tags, a genre, the chip
        bool on_x;
        int px = -1;
        for (int x = 4; x < 252 && px < 0; x++)
            if (ui_chip_at(x, CHIPS_Y + 8, &on_x) == F_COUNT)
                px = x;
        tap(px + 10, CHIPS_Y + 8);
        check(app.overlay == OV_FILTER && app.fpage < 0, "+ Filter: the filters");
        run(OV_TICKS + 2);
        shot("37_search_filter");
        tap(100, FMENU_Y + 20 + FM_TAGS * 16 + 8);
        check(app.fpage == F_TAGS && app.n_tkeys == 2, "Tags: the tags");
        run(TAB_TICKS / 2);
        shot("37a_search_tags_push");
        run(TAB_TICKS);
        shot("37b_search_tags");
        tap(100, FMENU_Y + 20 + 8);
        check(app.fpage == F_TAG && app.fkey == lib_key_id("genre") && app.fbase == F_TAGS && app.n_fopts == 5,
              "Genre: its values");
        run(TAB_TICKS / 2);
        check(app.fpage_t > 0 && app.fpage_t < TAB_TICKS, "Genre's values push the tags out");
        shot("37c_search_genre_push");
        run(TAB_TICKS);
        shot("37d_search_genre");
        int vi = -1, bi = -1;
        for (int i = 0; i < app.n_fopts; i++)
        {
            if (strcmp(lib_value(app.fopts[i].value), "Vocal Synth") == 0)
                vi = i;
            if (strcmp(lib_value(app.fopts[i].value), "Breakcore") == 0)
                bi = i;
        }
        tap(100, FMENU_Y + 20 + (vi - app.fscroll) * 16 + 8);
        check(app.overlay == OV_NONE && search_filter_on(&app.sf, F_TAG) && section_count(SEC_SONGS) == 3,
              "Vocal Synth: a chip, its 3 songs");
        run(4);
        check(app.chip_w[F_TAG] > 0 && app.chip_w[F_TAG] < ui_chip_full_w(F_TAG), "the chip grows in");
        run(OV_TICKS + SHEET_TICKS + 4);
        shot("37e_search_filtered");

        // the chip again: its values; another one is "or"
        tap(10, CHIPS_Y + 8);
        check(app.overlay == OV_FILTER && app.fpage == F_TAG && app.fbase == F_TAGS && app.menu_sel == vi,
              "the chip: its values, Vocal Synth highlighted");
        run(OV_TICKS + 2);
        shot("37f_search_chip_values");
        tap(100, FMENU_Y + 20 + (bi - app.fscroll) * 16 + 8);
        char chip2[96];
        search_chip_label(&app.sf, F_TAG, chip2, sizeof(chip2));
        check(app.overlay == OV_NONE && app.sf.tag[0].n == 2 && section_count(SEC_SONGS) == 6
              && strcmp(chip2, "2 genres") == 0, "and Breakcore: one chip \"2 genres\", 6 songs");
        run(OV_TICKS + SHEET_TICKS + 20);
        shot("37g_search_or");

        // back: a tag's values, the tags, the filters
        tap(10, CHIPS_Y + 8);
        run(OV_TICKS + 2);
        tap(100, FMENU_Y + 8);
        check(app.fpage == F_TAGS && app.menu_sel == 0, "‹ Genre: back to the tags, on Genre");
        run(TAB_TICKS / 2);
        check(app.fpage_t > 0 && app.fpage_t < TAB_TICKS, "the values slide out");
        run(TAB_TICKS);
        check(app.fpage_t == 0, "the tags");
        shot("37h_search_tags_back");
        press(KEY_RIGHT);
        check(app.fpage == F_TAG && app.fbase == F_TAGS, "D-pad right: into Genre again");
        run(TAB_TICKS + 2);
        press(KEY_B);
        run(TAB_TICKS + 2);
        tap(100, FMENU_Y + 8);
        check(app.fpage < 0 && app.fbase < 0 && app.menu_sel == FM_TAGS, "‹ Tags: the filters, on Tags");
        run(TAB_TICKS / 2);
        shot("37i_search_tags_out");
        run(TAB_TICKS);
        check(app.fpage_t == 0, "the filters");
        press(KEY_B);
        run(OV_TICKS + 2);
        check(app.overlay == OV_NONE, "B: closed");
        tap_key(0, K_DONE);
        run(KB_TICKS + 2);
        shot("37j_search_filtered_list");
        int gx = -1;
        for (int x = 4; x < 252 && gx < 0; x++)
            if (ui_chip_at(x, CHIPS_Y + 8, &on_x) == F_TAG && on_x)
                gx = x;
        tap(gx + 4, CHIPS_Y + 8);
        check(!search_filter_on(&app.sf, F_TAG) && app.n_items == 0, "× on the chip: the filter is off");
        run(4);
        check(app.chip_w[F_TAG] > 0, "the chip shrinks away");
        run(20);
        check(app.chip_w[F_TAG] == 0, "gone");

        // typing finds a tag value: picking it makes the chip
        tap(150, FIELD_Y + 10);
        run(KB_TICKS + 2);
        type_text("vocal");
        run(SHEET_TICKS + 4);
        int tr = -1;
        for (int i = 0; i < app.n_items; i++)
            if (app.items[i].kind == ITEM_TAG)
                tr = i;
        check(tr >= 0 && app.items[tr - 1].kind == ITEM_HEADER, "typing \"vocal\": a Genre section");
        shot("37k_search_tag_typed");
        for (int g = 0; g < 20 && !(app.sel_on && app.sel == tr); g++)
            press(KEY_DOWN);
        press(KEY_A);
        check(search_filter_on(&app.sf, F_TAG) && app.query[0] == 0 && section_count(SEC_SONGS) == 3,
              "A on it: a chip, the query cleared, its 3 songs");
        run(OV_TICKS + SHEET_TICKS + 20);
        shot("37l_search_tag_chip");
        search_filter_clear(&app.sf);
        search_refresh();
        run(20);

        // in German
        tap(150, FIELD_Y + 10);
        run(KB_TICKS + 2);
        app.set.lang = i18n_lang = LANG_DE_CH;
        tap(px + 10, CHIPS_Y + 8);
        run(OV_TICKS + 2);
        shot("38_search_de_filter");
        press(KEY_B);
        run(OV_TICKS + 2);
        type_text("go");
        run(SHEET_TICKS + 2);
        shot("38b_search_de");
        app.set.lang = i18n_lang = LANG_EN;
        tap(240, FIELD_Y + 10);
        press(KEY_B);
        run(KB_TICKS + 2);
        show_tab(TAB_ARTIST);
        run(30);
    }

    // ---- playlists: made on the DS, on top of the folder tab
    {
        tap(170, 10);   // Title tab
        run(TAB_TICKS + 4);
        int r = 2;
        uint32_t song = app.items[app.scroll + r].id;
        hold(100, LIST_Y + r * ROW_H + 8, 35);
        release();
        check(app.overlay == OV_ROWMENU && app_row_count(app.menu_item) == 4 && app_row_action(app.menu_item, 3) == ROWX_ADD,
              "hold a song: a fourth row, Add to playlist");
        run(OV_TICKS + 2);
        shot("50_pl_rowmenu");
        tap(150, ui_rowmenu_y(LIST_Y + r * ROW_H) + 20 + 3 * 16 + 8);
        check(app.overlay == OV_PL_ADD, "Add to playlist: New playlist, then the playlists");
        run(OV_TICKS + 2);
        shot("50a_pl_picker_empty");
        tap(150, BAR_Y - PLADD_H + 20 + 8);
        check(app.overlay == OV_EQ_NAME && app.name_for == NAME_PL, "New playlist: its name first");
        run(OV_TICKS + 2);
        tap_key(0, K_SHIFT);
        type_text("Bus");
        shot("50b_pl_name");
        tap_key(0, K_DONE);
        check(app.overlay == OV_NONE && pl_count() == 1 && strcmp(pl_name(0), "Bus") == 0 && pl_size(0) == 1
              && pl_tracks(0)[0] == song, "OK: playlist Bus with the song");
        run(OV_TICKS + 2);

        // an album to it: its songs, the one already in it once
        tap(108, 10);   // Album tab
        run(TAB_TICKS + 4);
        int ai = find_row("Paper Archive vol.1");
        app.scroll = ai;
        uint32_t album = app.items[ai].id;
        int in_album = 0;
        for (int k = 0; k < lib_album(album)->count; k++)
            in_album += lib_album_track(lib_album(album), k) != song;
        hold(100, LIST_Y + 8, 35);
        release();
        run(OV_TICKS + 2);
        tap(150, ui_rowmenu_y(LIST_Y) + 20 + 3 * 16 + 8);
        run(OV_TICKS + 2);
        shot("50c_pl_picker");
        tap(150, BAR_Y - PLADD_H + 20 + 16 + 8);
        check(app.overlay == OV_NONE && pl_size(0) == 1 + in_album, "an album to Bus: its songs, no song twice");
        hold(100, LIST_Y + 8, 35);
        release();
        run(OV_TICKS + 2);
        tap(150, ui_rowmenu_y(LIST_Y) + 20 + 3 * 16 + 8);
        run(OV_TICKS + 2);
        tap(150, BAR_Y - PLADD_H + 20 + 16 + 8);
        check(pl_size(0) == 1 + in_album, "again: already in it");
        run(10);
        shot("50d_pl_already");

        // the folder tab: Playlists on top (of the card's top folder), then Bus, then its songs
        app.folder[0] = 0;
        tap(208, 10);
        run(TAB_TICKS + 4);
        check(app.tab == TAB_FOLDER && app.items[0].kind == ITEM_PLAYLISTS, "folder tab: Playlists on top");
        app.scroll = 0;
        shot("51_pl_folder");
        tap(100, LIST_Y + 8);
        run(TAB_TICKS + 4);
        int ns = smart_count();
        check(app.pl == PL_LIST && app.n_items == 2 + ns && app.items[1 + ns].kind == ITEM_PLAYLIST
              && (ns == 0 || app.items[1].kind == ITEM_SMART), "Playlists: the smart ones, then Bus");
        shot("51a_pl_list");
        select_index(1 + ns);
        press(KEY_A);
        run(TAB_TICKS + 4);
        check(app.pl == 0 && app.n_items == 1 + pl_size(0) && app.items[1].id == song, "Bus: its songs in its order");
        app.scroll = 0;
        shot("51b_pl_songs");
        tap(100, LIST_Y + 2 * ROW_H + 8);
        run(10);
        check(queue_count() == pl_size(0) && queue_track(queue_pos()) == pl_tracks(0)[1],
              "tap a song: the playlist plays from it");
        hold(100, LIST_Y + ROW_H + 8, 35);
        release();
        check(app_row_action(app.menu_item, 3) == ROWX_REMOVE, "a song in a playlist: Remove");
        run(OV_TICKS + 2);
        shot("51c_pl_song_menu");
        int before = pl_size(0);
        tap(150, ui_rowmenu_y(LIST_Y + ROW_H) + 20 + 3 * 16 + 8);
        check(pl_size(0) == before - 1 && app.n_items == pl_size(0) + 1 && app.items[1].id != song,
              "Remove: out of the playlist");
        run(20);

        // hold and move: another place in the playlist
        uint32_t first = pl_tracks(0)[0], second = pl_tracks(0)[1];
        hold(100, LIST_Y + ROW_H + 8, 35);
        check(app.pl_drag_from == 1 && app.overlay == OV_NONE, "hold a song in a playlist: it's lifted");
        drag_to(100, LIST_Y + 3 * ROW_H + 8, 6);
        check(app.pl_drag_to == 3, "moved two rows down");
        shot("51d_pl_move");
        release();
        check(pl_tracks(0)[0] == second && pl_tracks(0)[2] == first && app.items[3].id == first
              && app.overlay == OV_NONE, "let go: in its new place, saved");
        hold(100, LIST_Y + 2 * ROW_H + 8, 35);
        release();
        check(app.overlay == OV_ROWMENU && app_row_action(app.menu_item, 3) == ROWX_REMOVE,
              "hold and let go without moving: its menu");
        press(KEY_B);
        run(OV_TICKS + 2);

        // sorted for showing: the playlist keeps its order, no moving then
        check(ui_sort_slot() == SLOT_PLAYLIST && ui_sort_option_count(SLOT_PLAYLIST) == 4, "a playlist has its own sort");
        uint32_t order[64];
        int on = pl_size(0);
        memcpy(order, pl_tracks(0), on * sizeof(uint32_t));
        choose_sort(1);
        run(TAB_TICKS + 4);
        bool az = true;
        for (int k = 2; k < app.n_items; k++)
            az &= lib_track(app.items[k - 1].id)->title_sort <= lib_track(app.items[k].id)->title_sort;
        check(az && app.set.pl_sort == 1 && memcmp(order, pl_tracks(0), on * sizeof(uint32_t)) == 0,
              "sorted A→Z: shown that way, the playlist's order stays");
        shot("51e_pl_sorted");
        hold(100, LIST_Y + 2 * ROW_H + 8, 35);
        check(app.pl_drag_from < 0 && app.overlay == OV_ROWMENU, "sorted: holding gives the menu, no moving");
        release();
        press(KEY_B);
        run(OV_TICKS + 2);
        choose_sort(0);
        run(TAB_TICKS + 4);
        check(app.items[1].id == pl_tracks(0)[0], "back to the playlist's order");
        app.scroll = 0;
        tap(100, LIST_Y + 8);       // ‹ Playlists
        run(TAB_TICKS + 4);
        check(app.pl == PL_LIST && app.sel == 1 + ns, "‹: the playlists, on Bus");
        app.scroll = 0;
        tap(100, LIST_Y + 8);       // ‹ the folders
        run(TAB_TICKS + 4);
        check(app.pl == PL_FOLDERS && app.items[app.sel].kind == ITEM_PLAYLISTS, "‹: the folders, on Playlists");

        // the queue as a playlist: 💾 on the queue panel
        slide_to(true);
        run(SLIDE_TICKS + 4);
        press(KEY_Y);
        run(OV_TICKS + 4);
        shot("52_pl_queue");
        tap(Q_SAVE_X + 8, 10);
        check(app.overlay == OV_EQ_NAME && app.name_for == NAME_PL_QUEUE, "💾: the queue as a playlist, its name");
        run(OV_TICKS + 2);
        type_text("all");
        shot("52a_pl_queue_name");
        {
            // the name's cursor blinking: only its box drawn again (paused: the
            // test's short songs move the progress bar under it all the time)
            bool was_playing = player_state() == PLAYER_PLAYING;
            if (was_playing)
                toggle_pause();
            after_full_redraw();
            Canvas *b = gfx_canvas(SCREEN_BOTTOM);
            int parts = 0, wholes = 0;
            for (int i = 0; i < 130; i++)       // (65 frames: the cursor blinks every 15)
            {
                gfx_present();
                tick(0);
                parts += b->dirty && b->rows_only;
                wholes += b->dirty && !b->rows_only;
            }
            printf("naming, 65 frames: bottom %d in parts, %d whole\n", parts, wholes);
            check(parts >= 3 && parts <= 6 && wholes == 0 && screen_like_whole(SCREEN_BOTTOM),
                  "typing a name: the cursor's blink draws only its box");
            if (was_playing)
                toggle_pause();
        }
        tap_key(0, K_DONE);
        int all = pl_find("all");
        check(app.overlay == OV_QUEUE && pl_count() == 2 && all == 0 && pl_size(all) == queue_count(),
              "OK: \"all\" with the queue's songs, back on the queue");
        press(KEY_B);
        run(OV_TICKS + 2);
        slide_to(false);
        run(SLIDE_TICKS + 4);

        // read again from the files
        int nb = pl_size(pl_find("Bus")), na = pl_size(pl_find("all"));
        pl_load();
        check(pl_count() == 2 && pl_size(pl_find("bus")) == nb && pl_size(pl_find("all")) == na
              && strcmp(pl_name(0), "all") == 0, "read again from the card: the same");

        // renaming: the keyboard with its name; a name another one has isn't taken
        app.pl = PL_LIST;
        show_tab(TAB_FOLDER);
        run(TAB_TICKS + 4);
        int bus = find_row("Bus");
        hold(100, LIST_Y + (bus - app.scroll) * ROW_H + 8, 35);
        release();
        check(app_row_count(app.menu_item) == 5 && app_row_action(app.menu_item, 3) == ROWX_RENAME
              && app_row_action(app.menu_item, 4) == ROWX_DELETE, "hold a playlist: Rename, Delete");
        int my = ui_rowmenu_y(LIST_Y + (bus - app.scroll) * ROW_H);
        check(my >= 0 && my + 20 + 5 * 16 + 4 <= BAR_Y, "its menu fits on the screen");
        run(OV_TICKS + 2);
        shot("54_pl_menu");
        tap(150, my + 20 + 3 * 16 + 8);
        check(app.overlay == OV_EQ_NAME && app.name_for == NAME_PL_RENAME && strcmp(app.eq_name, "Bus") == 0,
              "Rename: the keyboard, with its name");
        run(OV_TICKS + 2);
        tap(240, FIELD_Y + 10);     // × in the field: empty
        type_text("all");
        tap_key(0, K_DONE);
        check(app.overlay == OV_EQ_NAME && pl_find("Bus") >= 0, "\"all\" is taken: not renamed, the keyboard stays");
        tap(240, FIELD_Y + 10);
        tap_key(0, K_SHIFT);
        type_text("Night");
        tap_key(0, K_SPACE);
        type_text("bus");
        shot("54a_pl_rename");
        tap_key(0, K_DONE);
        char renamed[1300], old_file[1300];
        snprintf(renamed, sizeof(renamed), "%s/Night bus.m3u", pl_dir);
        snprintf(old_file, sizeof(old_file), "%s/Bus.m3u", pl_dir);
        FILE *rf = fopen(renamed, "rb"), *of = fopen(old_file, "rb");
        int nbus = pl_find("Night bus");
        check(app.overlay == OV_NONE && nbus >= 0 && pl_find("Bus") < 0 && pl_size(nbus) == nb && rf && !of
              && app.items[app.sel].kind == ITEM_PLAYLIST && app.items[app.sel].id == (uint32_t)nbus,
              "OK: \"Night bus\", its file too, still selected");
        if (rf) fclose(rf);
        if (of) fclose(of);
        run(OV_TICKS + 2);
        pl_load();
        check(pl_find("Night bus") >= 0 && pl_size(pl_find("Night bus")) == nb, "read again: the new name");

        // deleting asks first
        refresh_list();
        int ar = find_row("all");
        hold(100, LIST_Y + (ar - app.scroll) * ROW_H + 8, 35);
        release();
        check(app_row_action(app.menu_item, 4) == ROWX_DELETE, "hold a playlist: Delete");
        int dy = ui_rowmenu_y(LIST_Y + (ar - app.scroll) * ROW_H);
        tap(150, dy + 20 + 4 * 16 + 8);
        check(app.overlay == OV_PL_ASK, "Delete asks first");
        run(OV_TICKS + 2);
        shot("53_pl_delete_ask");
        tap(PLASK_X + 40, PLASK_Y + 20 + ROW_H + 8);
        check(app.overlay == OV_NONE && pl_count() == 2, "Keep: still there");
        hold(100, LIST_Y + (ar - app.scroll) * ROW_H + 8, 35);
        release();
        tap(150, dy + 20 + 4 * 16 + 8);
        tap(PLASK_X + 40, PLASK_Y + 20 + 8);
        char gone[1300];
        snprintf(gone, sizeof(gone), "%s/all.m3u", pl_dir);
        FILE *gf = fopen(gone, "rb");
        check(pl_count() == 1 && pl_find("all") < 0 && gf == NULL && app.n_items == 2 + smart_count(),
              "Delete: gone, its file too");
        if (gf)
            fclose(gf);
        app.pl = PL_FOLDERS;
        show_tab(TAB_ARTIST);
        run(30);
    }

    // ---- smart playlists: from the ratings and plays, on top of the playlists
    {
        uint32_t now = (uint32_t)time(NULL);
        uint32_t t[6];
        int k = 0;
        for (uint32_t i = 0; i < lib_track_count() && k < 6; i++)
            if (stats_plays(lib_path(i)) == 0 && stats_rating(lib_path(i)) == STATS_UNRATED)
                t[k++] = i;
        check(k == 6, "six songs not rated or played yet");
        stats_set_rating(lib_path(t[0]), 5);
        stats_set_rating(lib_path(t[1]), 4);
        stats_set_rating(lib_path(t[2]), 3);
        for (int i = 0; i < 40; i++)
            stats_count_play(lib_path(t[2]), now - 3600);
        stats_count_play(lib_path(t[1]), now + 60);                 // the last one played
        stats_count_play(lib_path(t[3]), now - 100 * 86400u);       // not since 100 days
        stats_count_play(lib_path(t[4]), 1717243200u);              // 2024-06-01
        uint32_t ids[SMART_MAX];
        int counts[SMART_MAX];
        int n = smart_lists(ids, counts, SMART_MAX);
        int years[4], ny = stats_years(years, 4);
        struct tm tmv;
        time_t tt = (time_t)now;
        localtime_r(&tt, &tmv);
        int this_year = tmv.tm_year + 1900;
        check(n == 5 && ids[0] == SMART_ID(SMART_TOP_RATED, 0) && ids[1] == SMART_ID(SMART_MOST_GROUP, 0)
              && ids[2] == SMART_ID(SMART_RECENT, 0) && ids[3] == SMART_ID(SMART_FORGOTTEN, 0)
              && ids[4] == SMART_ID(SMART_NEVER, 0) && ny >= 2 && years[0] == this_year,
              "on top: Top rated, Most played, Recently played, Not heard in a while, Never played (no years)");
        uint32_t kids[SMART_MAX];
        int nk = smart_children(ids[1], kids, SMART_MAX);
        check(nk >= 3 && kids[0] == SMART_ID(SMART_MOST_PLAYED, 0) && kids[1] == SMART_ID(SMART_YEAR, this_year)
              && kids[2] == SMART_ID(SMART_YEAR, 2024) && counts[1] == nk,
              "in Most played: all time, then the years, newest first");
        uint32_t got[400];
        int g = smart_tracks(ids[0], 0, got, 400);
        bool top_ok = g >= 2;
        for (int i = 0; i < g; i++)
            top_ok &= stats_rating(lib_path(got[i])) >= 4
                      && (i == 0 || stats_rating(lib_path(got[i - 1])) >= stats_rating(lib_path(got[i])));
        bool has0 = false, has1 = false, has2 = false;
        for (int i = 0; i < g; i++)
            has0 |= got[i] == t[0], has1 |= got[i] == t[1], has2 |= got[i] == t[2];
        check(top_ok && has0 && has1 && !has2 && counts[0] == g, "Top rated: 5 stars, then 4; 3 stars not");
        g = smart_tracks(ids[1], 0, got, 400);
        bool most_ok = g > 0 && g <= SMART_LIMIT && got[0] == t[2];
        for (int i = 1; i < g; i++)
            most_ok &= stats_plays(lib_path(got[i - 1])) >= stats_plays(lib_path(got[i]));
        check(most_ok, "Most played: the most plays first, 50 at most");
        g = smart_tracks(ids[2], 0, got, 400);
        check(g > 0 && got[0] == t[1], "Recently played: the last one first");
        g = smart_tracks(ids[3], 0, got, 400);
        bool forgot = false, fresh = false;
        for (int i = 0; i < g; i++)
            forgot |= got[i] == t[3], fresh |= got[i] == t[1];
        check(forgot && !fresh, "Not heard in a while: played 100 days ago, not today's");
        uint32_t a[SMART_LIMIT], b[SMART_LIMIT];
        int na = smart_tracks(ids[4], 1, a, SMART_LIMIT), nb = smart_tracks(ids[4], 2, b, SMART_LIMIT);
        bool never_ok = na > 1 && na == nb && na <= SMART_LIMIT;
        for (int i = 0; i < na; i++)
            never_ok &= stats_plays(lib_path(a[i])) == 0;
        check(never_ok && memcmp(a, b, na * sizeof(uint32_t)) != 0, "Never played: no plays, another order each time");
        g = smart_tracks(kids[2], 0, got, 400);
        check(g == 1 && got[0] == t[4], "2024: the song played then");
        char name[64], all[64];
        smart_short_name(kids[2], name, sizeof(name));
        smart_short_name(kids[0], all, sizeof(all));
        check(strcmp(name, "2024") == 0 && strcmp(all, "All time") == 0, "their names in it: All time, 2024");

        // in the folder tab: Playlists › the smart ones on top, with their icons
        app.folder[0] = 0;
        app.pl = PL_LIST;
        show_tab(TAB_FOLDER);
        run(TAB_TICKS + 4);
        check(app.items[1].kind == ITEM_SMART && app.items[1].id == ids[0] && app.items[2].id == ids[1],
              "Playlists: the smart ones first");
        app.scroll = 0;
        shot("55_smart_lists");
        select_index(2);
        press(KEY_A);
        run(TAB_TICKS + 4);
        char up[128], row[64];
        ui_item_label(&app.items[0], up, sizeof(up));
        ui_item_label(&app.items[1], row, sizeof(row));
        check(app.pl == PL_OF_SMART(ids[1]) && app.n_items == 1 + nk && app.items[1].kind == ITEM_SMART
              && app.items[1].id == kids[0] && strcmp(row, "All time") == 0 && strcmp(up, "Playlists › Most played") == 0,
              "Most played opened: All time, then the years");
        app.scroll = 0;
        shot("55a_smart_most");
        select_index(1);
        press(KEY_A);
        run(TAB_TICKS + 4);
        ui_item_label(&app.items[0], up, sizeof(up));
        check(app.pl == PL_OF_SMART(kids[0]) && app.items[1].kind == ITEM_TRACK && app.items[1].id == t[2]
              && strcmp(up, "Playlists › Most played › All time") == 0, "All time: its songs, the most played first");
        app.scroll = 0;
        shot("55b_smart_all_time");
        hold(100, LIST_Y + ROW_H + 8, 35);
        release();
        check(app.overlay == OV_ROWMENU && app_row_action(app.menu_item, 3) == ROWX_ADD && app_row_count(app.menu_item) == 4,
              "a song in it: Add to playlist, nothing to remove");
        app.overlay = OV_NONE;
        run(OV_TICKS + 2);
        tap(100, LIST_Y + 2 * ROW_H + 8);
        run(10);
        check(queue_count() == app.n_items - 1 && queue_track(queue_pos()) == app.items[2].id,
              "tap a song: the list plays from it");
        app.scroll = 0;
        tap(100, LIST_Y + 8);
        run(TAB_TICKS + 4);
        check(app.pl == PL_OF_SMART(ids[1]) && app.items[app.sel].id == kids[0], "‹: back in Most played, on All time");
        app.scroll = 0;
        tap(100, LIST_Y + 8);
        run(TAB_TICKS + 4);
        check(app.pl == PL_LIST && app.items[app.sel].kind == ITEM_SMART && app.items[app.sel].id == ids[1],
              "‹ again: the playlists, on Most played");
        app.pl = PL_FOLDERS;
        show_tab(TAB_ARTIST);
        run(30);

        // a stats.bin from before the years: its plays in the year each song was last played
        char v1[1300];
        snprintf(v1, sizeof(v1), "%s/stats_v1.bin", out_dir);
        FILE *f = fopen(v1, "wb");
        struct { char magic[4]; uint16_t version, header_size; uint32_t count, record_size; } h = { "ABST", 1, 16, 1, 24 };
        struct { uint64_t key; uint32_t plays, last; uint8_t rating, reserved[7]; } r = { stats_key("x/old.dsa"), 7, 1717243200u, 5, { 0 } };
        uint32_t crc = crc32(&h, sizeof(h)) ^ crc32(&r, sizeof(r));
        fwrite(&h, 1, sizeof(h), f);
        fwrite(&r, 1, sizeof(r), f);
        fwrite(&crc, 1, 4, f);
        fclose(f);
        stats_save();
        stats_set_file(v1);
        stats_load();
        check(stats_plays("x/old.dsa") == 7 && stats_rating("x/old.dsa") == 5 && stats_plays_in(stats_key("x/old.dsa"), 2024) == 7,
              "version 1 read: 7 plays, all in 2024 (when it was last played)");
        check(stats_save(), "saved as version 2");
        stats_load();
        check(stats_plays_in(stats_key("x/old.dsa"), 2024) == 7, "and read again");
        stats_set_file(stats_file);
        stats_load();
    }

    // ---- low battery: a chime over the music, a toast, 🪫 next to the date
    {
        check(app.set.batt_sound_off == 0 && !app.batt_low, "the low battery sound is on by default");
        if (player_state() != PLAYER_PLAYING)
            toggle_pause();
        run(10);
        int c0 = sim_hw.chimes;
        sim_battery = BATTERY_LEVEL_DS_LOW;
        run(BATT_EVERY + 2);
        check(app.batt_low && sim_hw.chimes == c0 + 1 && strcmp(app.toast, txt(S_BATT_LOW)) == 0,
              "low: the chime and a toast");
        const int16_t *ch = sim_hw.chime;
        int n = (int)(sim_hw.chime_bytes / 2), peak = 0;
        for (int i = 0; i < n; i++)
            peak = abs(ch[i]) > peak ? abs(ch[i]) : peak;
        check(n > 20000 && peak > 10000 && peak < 32000 && abs(ch[n - 1]) < 100 && abs(ch[0]) < 2000,
              "the chime: 0.7 s, loud but not clipping, ends in silence");
        run(10);
        shot("60_battery_low");
        run(3 * BATT_EVERY);
        check(sim_hw.chimes == c0 + 1, "not again right away");
        batt_warned -= BATT_AGAIN;              // 5 minutes later
        run(BATT_EVERY + 2);
        check(sim_hw.chimes == c0 + 2, "still low 5 minutes later: again");
        // paused: the toast now, the chime when it plays again
        toggle_pause();
        run(10);
        batt_warned -= BATT_AGAIN;
        run(BATT_EVERY + 2);
        check(sim_hw.chimes == c0 + 2 && batt_pending, "paused: no chime yet");
        toggle_pause();
        run(4);
        check(sim_hw.chimes == c0 + 3, "playing again: the chime");
        // charging: no warning
        sim_battery = BATTERY_LEVEL_DS_LOW | BATTERY_CHARGER_CONNECTED;
        run(BATT_EVERY + 2);
        check(!app.batt_low, "on the charger: not low");
        // the setting: off, then on again (it plays once to be heard)
        set_change(SET_BATT);
        check(app.set.batt_sound_off && sim_hw.chimes == c0 + 3, "Settings › Playback: the sound off");
        sim_battery = BATTERY_LEVEL_DS_LOW;
        run(BATT_EVERY + 2);
        check(app.batt_low && sim_hw.chimes == c0 + 3 && strcmp(app.toast, txt(S_BATT_LOW)) == 0,
              "off: only the toast");
        set_change(SET_BATT);
        check(!app.set.batt_sound_off && sim_hw.chimes == c0 + 4, "on again: it plays once, to be heard");
        sim_battery = BATTERY_LEVEL_DS_HIGH;
        run(BATT_EVERY + 2);
        check(!app.batt_low, "full again");
    }

    // ---- the German interface: every text there, every screen drawn, the texts fit
    {
        bool all = true;
        for (int lang = 0; lang < LANG_COUNT; lang++)
            if (i18n_missing(lang) != S_NONE)
            {
                printf("      (%s lacks text %d)\n", lang_name(lang), i18n_missing(lang));
                all = false;
            }
        check(all, "every text in every language");
        // Germany's German and France's French write what the Swiss write
        // differently in their own way: ß for ss, „…“ and « … » for «…», a
        // space before "?"
        {
            bool own = true;
            static const int native[] = { LANG_DE_DE, LANG_FR_FR };
            for (int n = 0; n < 2; n++)
            {
                i18n_lang = native[n];
                for (int id = 1; id < S_COUNT; id++)
                    if (swiss_only(txt(id), native[n] == LANG_FR_FR))
                    {
                        printf("      (%s: still Swiss: %s)\n", lang_name(native[n]), txt(id));
                        own = false;
                    }
            }
            i18n_lang = LANG_DE_DE;
            check(own && strcmp(txt(S_CASE), "Groß/klein beachten") == 0 && strcmp(txt(S_SETTINGS), "Einstellungen") == 0,
                  "Germany's German and France's French: their own spelling, the rest from the Swiss");
            i18n_lang = LANG_EN;
        }
        bool fit = true;
        // (what doesn't fit is named: the line of this file, the language)
#define FIT(c)                                                                                              \
    do                                                                                                      \
    {                                                                                                       \
        if (!(c))                                                                                           \
        {                                                                                                   \
            printf("      (doesn't fit: screens.c line %d, %s)\n", __LINE__, lang_name(lang));             \
            fit = false;                                                                                    \
        }                                                                                                   \
    } while (0)
        for (int lang = 0; lang < LANG_COUNT; lang++)
        {
            i18n_lang = lang;
            for (int id = 1; id < S_COUNT; id++)
                if ((id < S_CANT_PLAY || id > S_ERR_BLOCK) && font_text_width(txt(id)) > SCREEN_W - 8)   // toasts scroll
                {
                    printf("      (too wide: %s)\n", txt(id));
                    fit = false;
                }
            for (int i = 0; i < 3; i++)
                FIT(font_text_width(txt(S_TAB_ARTIST + i)) <= tab_x[i + 1] - tab_x[i] - 8);
            FIT(font_text_width(txt(S_ACCENT)) <= THEME_CHIP_W - 4 && font_text_width(txt(S_BACKGROUND)) <= THEME_CHIP_W - 4
                   && font_text_width(txt(S_TEXT)) <= THEME_CHIP_W - 4 && font_text_width(txt(S_PRESETS)) <= THEME_CHIP_W - 4
                   && font_text_width(txt(S_PRESET_MIDNIGHT_ROSE)) <= PRESET_X1 - PRESET_X0 - 46 - 16
                   && font_text_width(txt(S_PRESET_ULTRAVIOLET)) <= PRESET_X1 - PRESET_X0 - 46 - 16);
            for (int i = 0; i < 3; i++)
                FIT(font_text_width(txt(S_PLAY_NOW + i)) <= 240 - 88 - 24 - 4);       // the row menu
            FIT(font_text_width(txt(S_ADD_TO_PL)) <= 240 - 88 - 24 - 4 && font_text_width(txt(S_PL_REMOVE)) <= 240 - 88 - 24 - 4
                   && font_text_width(txt(S_PL_RENAME)) <= 240 - 88 - 24 - 4
                   && font_text_width(txt(S_PL_NEW)) <= PLADD_X1 - PLADD_X0 - 28
                   && font_text_width(txt(S_ADD_TO_PL)) <= PLADD_X1 - PLADD_X0 - 16);
            for (int i = S_SORT_ARTISTS; i <= S_SORT_FOLDERS; i++)
                FIT(font_text_width(txt(i)) <= 248 - 96 - 8);                        // sort menu title
            for (int i = S_SORT_NAME_UP; i <= S_SORT_TRACK; i++)
                FIT(font_text_width(txt(i)) <= 248 - 96 - 24 - 4);
            FIT(font_text_width(txt(S_NEXT)) <= 48 && 248 - ui_info_value_x() >= 150);
            FIT(font_text_width(txt(S_NO_SD)) <= 240 && font_text_width(txt(S_DLDI)) <= 240);
            for (int i = S_LIB_MISSING; i <= S_PICK_MUSIC_WHERE; i++)
                FIT(font_text_width(txt(i)) <= SCREEN_W - 16);
            // the language's name: in full on the first start's page, and short
            // beside "Language" in Settings › Regional
            FIT(font_text_width(lang_name(lang)) <= SCREEN_W - 30 - 8 && font_text_width(lang_short(lang)) <= LANG_VALUE_W
                && font_text_width(txt(S_LANGUAGE)) + 30 + 16 + font_text_width(lang_short(lang)) <= 244);
            // the sleep timer: its toast with 90 min, its choices over the player
            {
                char st[64];
                snprintf(st, sizeof(st), txt(S_SLEEP_IN), 90);
                Dropdown sd;
                FIT(font_text_width(st) <= TOAST_W && ui_dropdown(DD_SLEEP, &sd) && sd.x0 > 8);
            }
            // a setting's choices: room in their dropdown for its title and each of them
            for (int pg = 0; pg < PAGE_COUNT; pg++)
                for (int r = 0; r < ui_set_count(pg); r++)
                {
                    const SetItem *it = ui_set_item(pg, r);
                    for (int c = 0; c < ui_choice_count(it->id); c++)
                        FIT(24 + font_text_width(ui_choice_name(it->id, c)) + 8 <= 240
                            && font_text_width(txt(it->label)) + 16 <= 240);
                }
            // toasts: read at once, without scrolling. Without a name in them
            // they must fit; with one (a typical short name filled in) a warning
            // says which would scroll anyway
            static const int more[] = { S_EQ_FULL, S_LR_LID, S_LR_HOLD, S_SLEEP_AFTER, S_SLEEP_OFF,
                                        S_MOCKUP_ON, S_MOCKUP_OFF, S_MOCKUP_NONE, S_MOCKUP_NOT_NOW };
            for (int i = S_CANT_PLAY; i <= S_MUSIC_NOW + (int)(sizeof(more) / sizeof(more[0])); i++)
            {
                int id = i <= S_MUSIC_NOW ? i : more[i - S_MUSIC_NOW - 1];
                char filled[256] = "";
                bool named = false;
                for (const char *p = txt(id); *p; p++)
                {
                    if (p[0] == '%' && (p[1] == 's' || p[1] == 'd'))
                    {
                        strcat(filled, p[1] == 's' ? "Night bus" : "12");
                        named = true;
                        p++;
                    }
                    else
                        strncat(filled, p, 1);
                }
                int w = font_text_width(filled);
                if (w > TOAST_W && !named)
                {
                    printf("  too wide for a toast (%d px of %d): %s\n", w, TOAST_W, filled);
                    fit = false;
                }
                else if (w > TOAST_W && id != S_CANT_PLAY)     // that one: the file's name and why, it may scroll
                {
                    printf("  warning: this toast scrolls even with a short name (%d px of %d): %s\n", w, TOAST_W, filled);
                    toast_warnings++;
                }
            }
            // equalizer: the header with "· edited", the bands under their sliders,
            // Flat in the list, the buttons side by side, the question's answers, OK on its key
            FIT(8 + font_text_width(txt(S_EQ)) + font_text_width(" · ") + font_text_width(txt(S_EQ_EDITED)) <= 224
                   && font_text_width(txt(S_EQ_NEW)) <= 224 && font_text_width(txt(S_EQ_FLAT)) <= EQ_LIST_W - 10);
            for (int i = 0, right = EQ_LIST_W + 1; i < EQ_BANDS; i++)
            {
                int w = font_text_width(txt(S_EQ_BASS + i)), x0 = EQ_BAND_X(i) - w / 2;
                FIT(x0 >= right && x0 + w <= SCREEN_W);     // apart, inside the panel
                right = x0 + w + 2;
            }
            {
                int sx, sw, dx, dw;
                ui_eq_buttons(&sx, &sw, &dx, &dw);
                FIT(dx + dw <= SCREEN_W - 4);
            }
            FIT(font_text_width(txt(S_EQ_DELETE)) + 16 <= EQ_ASK_W - 12 && font_text_width(txt(S_EQ_KEEP)) + 16 <= EQ_ASK_W - 12
                   && font_text_width(txt(S_EQ_OK)) <= 46);
            // the high cut: its name beside the value, the line under the slider
            FIT(font_text_width(txt(S_HIGHCUT)) + 8 + font_text_width("15.5 kHz") <= 236
                   && font_text_width(txt(S_HIGHCUT)) + 8 + font_text_width(txt(S_OFF)) <= 236
                   && font_text_width(txt(S_HIGHCUT_OFF)) <= 236 && font_text_width(txt(S_DITHER)) <= 196);
            for (int k = 1; k <= EQ_HIGHCUT_STEPS; k++)
            {
                char f[16], v[64];
                snprintf(f, sizeof(f), "%d.%d", eq_highcut_clean10(k) / 10, eq_highcut_clean10(k) % 10);
                snprintf(v, sizeof(v), txt(S_HIGHCUT_CLEAN), f);
                FIT(font_text_width(v) <= 236);
            }
        }
        i18n_lang = app.set.lang;
        #undef FIT
        check(fit, "the texts fit their places, in every language");

        slide_to(false);
        run(40);
        tap(240, BAR_Y + 14);
        run(20);
        tap(100, SET_Y + 5 * SET_H + 10);
        run(20);
        // Language: the first start's page slides in, the one in use highlighted
        tap(100, SET_Y + 0 * SET_H + 10);
        check(app.lang_open && !app.choice_open && app.lang_t < TAB_TICKS && app.menu_sel == lang_index(LANG_EN),
              "Language: the page of languages slides in, English highlighted");
        run(TAB_TICKS / 2);
        shot("20_language_sliding");
        run(TAB_TICKS);
        shot("20_language_page");
        press(KEY_DOWN);
        check(app.set.lang == LANG_EN && i18n_lang == LANG_DE_DE && strcmp(txt(S_LANGUAGE), "Sprache") == 0,
              "Down: the page reads in German, nothing chosen yet");
        press(KEY_B);
        check(!app.lang_open && app.set.lang == LANG_EN && i18n_lang == LANG_EN && app.overlay == OV_SETTINGS
              && app.set_page == PAGE_REGIONAL, "B: back on Regional, still English");
        run(TAB_TICKS + 2);
        tap(100, SET_Y + 0 * SET_H + 10);
        run(TAB_TICKS + 2);
        tap(20, 8);
        check(!app.lang_open && app.set.lang == LANG_EN, "‹: back too");
        run(TAB_TICKS + 2);
        tap(100, SET_Y + 0 * SET_H + 10);
        run(TAB_TICKS + 2);
        tap(100, SET_Y + lang_index(LANG_DE_DE) * LANG_ROW_H + 10);
        check(!app.lang_open && app.overlay == OV_SETTINGS && app.set_page == PAGE_REGIONAL,
              "a tap on a language: chosen, back on Regional");
        run(TAB_TICKS + 2);
        // the languages in turn, as listed: German first as in Germany, then the Swiss
        check(app.set.lang == LANG_DE_DE && strcmp(txt(S_SETTINGS), "Einstellungen") == 0
              && strcmp(txt(S_CASE), "Groß/klein beachten") == 0, "tap Language: Deutsch (Deutschland)");
        run(4);
        shot("20_dede_regional");
        lang_pick(LANG_DE_CH);
        check(app.set.lang == LANG_DE_CH && strcmp(txt(S_CASE), "Gross/klein beachten") == 0, "Deutsch (Schweiz)");
        shot("20_de_regional");
        press(KEY_B);
        run(20);
        shot("20_de_settings");
        static const char *const names[] = { "20_de_playback", "20_de_sound", "20_de_browsing", "20_de_player",
                                             "20_de_theme" };
        for (int i = 0; i < 5; i++)
        {
            tap(100, SET_Y + i * SET_H + 10);
            run(20);
            shot(names[i]);
            press(KEY_B);
            run(20);
        }
        tap(100, SET_Y + 6 * SET_H + 10);
        run(20);
        shot("20_de_about");
        press(KEY_B);
        run(20);
        save_now();
        Settings sd;
        Theme td;
        Resume rd;
        check(state_load(&sd, &td, &rd) && sd.lang == LANG_DE_CH, "the language is saved");
        tap(240, 8);
        run(20);
        check(app.overlay == OV_NONE, "settings closed");

        show_tab(TAB_ARTIST);
        run(20);
        shot("21_de_artist");
        tap(176, BAR_Y + 14);
        run(20);
        shot("21_de_sort");
        press(KEY_B);
        run(20);
        app.artist = -1;
        app.album = LIB_NONE;
        show_tab(TAB_ALBUM);
        run(20);
        hold(100, LIST_Y + 1 * ROW_H + 8, 35);
        release();
        check(app.overlay == OV_ROWMENU, "German row menu");
        shot("21_de_rowmenu");
        tap(150, ui_rowmenu_y(LIST_Y + 1 * ROW_H) + 20 + 2 * 16 + 8);
        check(strcmp(app.toast, "Eingereiht") == 0 || strstr(app.toast, "Titel eingereiht") != NULL
              || strcmp(app.toast, txt(S_QUEUE_FULL)) == 0, "German toast");
        shot("21_de_toast");
        run(200);
        slide_to(true);
        run(40);
        shot("22_de_player");
        tap(20, 140);
        run(10);
        shot("22_de_info");
        tap(240, 8);
        tap(236, 146);
        run(10);
        shot("22_de_queue");
        tap(240, 8);
        run(10);
        slide_to(false);
        run(40);

        // on: Schwiizerdütsch
        tap(240, BAR_Y + 14);
        run(20);
        tap(100, SET_Y + 5 * SET_H + 10);
        run(20);
        lang_pick(LANG_GSW);
        check(app.set.lang == LANG_GSW && strcmp(txt(S_SETTINGS), "Iistellige") == 0, "Schwiizerdütsch");
        run(4);
        shot("20_gsw_regional");
        // a look at the Swiss German screens
        static const char *const gsw_names[] = { "20_gsw_playback", "20_gsw_sound", "20_gsw_browsing", "20_gsw_player" };
        press(KEY_B);
        run(20);
        shot("20_gsw_settings");
        for (int i = 0; i < 4; i++)
        {
            tap(100, SET_Y + i * SET_H + 10);
            run(20);
            shot(gsw_names[i]);
            press(KEY_B);
            run(20);
        }
        tap(240, 8);
        run(20);
        show_tab(TAB_ARTIST);
        run(20);
        shot("21_gsw_artist");
        // Français, as in France, then the Swiss
        tap(240, BAR_Y + 14);
        run(20);
        tap(100, SET_Y + 5 * SET_H + 10);
        run(20);
        lang_pick(LANG_FR_FR);
        check(app.set.lang == LANG_FR_FR && strcmp(txt(S_SETTINGS), "Réglages") == 0
              && strcmp(txt(S_DLDI), "Pilote DLDI correct ?") == 0, "Français (France)");
        run(4);
        shot("20_frfr_regional");
        lang_pick(LANG_FR_CH);
        check(app.set.lang == LANG_FR_CH && strcmp(txt(S_DLDI), "Pilote DLDI correct?") == 0, "Français (Suisse)");
        run(4);
        shot("20_fr_regional");
        // a look at the French screens
        static const char *const fr_names[] = { "20_fr_playback", "20_fr_sound", "20_fr_browsing", "20_fr_player" };
        press(KEY_B);
        run(20);
        shot("20_fr_settings");
        for (int i = 0; i < 4; i++)
        {
            tap(100, SET_Y + i * SET_H + 10);
            run(20);
            shot(fr_names[i]);
            press(KEY_B);
            run(20);
        }
        tap(240, 8);
        run(20);
        show_tab(TAB_ARTIST);
        run(20);
        shot("21_fr_artist");
        tap(240, BAR_Y + 14);
        run(20);
        tap(100, SET_Y + 5 * SET_H + 10);
        run(20);
        lang_pick(LANG_EN);
        check(app.set.lang == LANG_EN && strcmp(txt(S_SETTINGS), "Settings") == 0, "and back to English");
        press(KEY_B);
        run(20);
        tap(240, 8);
        run(20);
    }

    // ---- Settings › Misc: a launcher (.nds) to start, Browsing: the music
    // folder; both chosen in the picker. The top page is longer than the
    // screen now: it scrolls.
    {
        static char dir[700], sub[760], music2[700], card[300], f[800], chosen[800];
        snprintf(card, sizeof(card), "%s", music_root);
        snprintf(dir, sizeof(dir), "%s/launchers", out_dir);
        snprintf(sub, sizeof(sub), "%s/sub", dir);
        mkdir(dir, 0755);
        mkdir(sub, 0755);
        static const char *const files[] = { "TestMenu.nds", "b.NDS", "notes.txt", ".hidden.nds", "game0.nds",
                                             "game1.nds", "game2.nds", "game3.nds", "game4.nds", "game5.nds",
                                             "game6.nds", "game7.nds" };
        for (unsigned i = 0; i < sizeof(files) / sizeof(files[0]); i++)
        {
            snprintf(f, sizeof(f), "%s/%s", dir, files[i]);
            FILE *nf = fopen(f, "wb");
            fputs("nds", nf);
            fclose(nf);
        }
        snprintf(music2, sizeof(music2), "%s/music2", out_dir);
        unlink(music2);
        check(symlink(card, music2) == 0, "(a second music folder: the same card's)");

        tap(240, BAR_Y + 14);
        run(20);
        check(ui_set_count(PAGE_TOP) == 8 && ui_set_item(PAGE_TOP, 6)->id == PAGE_ABOUT
              && ui_set_item(PAGE_TOP, 7)->id == PAGE_MISC && ui_set_item(PAGE_TOP, 7)->icon == ICON_MISC,
              "Misc under About: 8 rows");
        check(app.set_scroll[0] == 0 && ui_set_max_scroll(PAGE_TOP) == SET_H, "one row more than fits: it scrolls by 24 px");
        {
            // the D-pad held stops at the last row and the first (it went round)
            for (int i = 0; i < 10; i++)
                press(KEY_DOWN);
            check(app.menu_sel == 7 && app.set_scroll[0] == SET_H, "Down past the last row: it stays there");
            for (int i = 0; i < 10; i++)
                press(KEY_UP);
            check(app.menu_sel == 0 && app.set_scroll[0] == 0, "Up past the first: it stays there");
            app.menu_sel = -1;          // (as before, for what follows)
            redraw = true;
            run(4);
        }
        hold(100, 150, 2);
        drag_to(100, 110, 5);
        release();
        check(app.set_scroll[0] == 0 && app.set_page == PAGE_TOP, "dragging the rows doesn't scroll (only the bar does)");
        hold(250, 40, 2);
        check(app.set_scroll[0] == 0 && app.set_bar_drag, "the scroll bar at the top: the page's start");
        drag_to(250, 180, 5);
        check(app.set_scroll[0] == SET_H, "dragged down the bar: Misc in sight");
        shot("13l_settings_scrolled");
        release();
        check(!app.set_bar_drag && app.set_page == PAGE_TOP, "let go: nothing opened");
        {
            // then Down: the first row wholly in sight, the page stays (it went
            // back up to the first row)
            int sel = app.menu_sel;
            press(KEY_DOWN);
            check(sel < 1 && app.set_scroll[0] == SET_H && app.menu_sel == 1,
                  "the page's scroll bar, then Down: the first row in sight, the page stays");
            app.menu_sel = sel;         // (as before, for what follows)
            redraw = true;
            run(4);
        }
        check(ui_set_row_at(PAGE_TOP, SET_Y + 6 * SET_H + 4) == 7 && ui_set_row_at(PAGE_TOP, 10) == -1,
              "taps find the scrolled rows, not under the header");
        tap(100, SET_Y + 6 * SET_H + 10);
        run(20);
        check(app.set_shown == PAGE_MISC && app.page_t == TAB_TICKS && ui_set_count(PAGE_MISC) == 3
              && ui_set_item(PAGE_MISC, 0)->kind == SI_PAGE && ui_set_item(PAGE_MISC, 0)->id == PAGE_LAUNCHER
              && ui_set_item(PAGE_MISC, 1)->id == SET_DEBUG && ui_set_item(PAGE_MISC, 2)->id == SET_MOCKUP,
              "Misc in place: Launcher ›, Debug screen, Mockup mode");
        shot("13m_misc");
        tap(100, SET_Y + 0 * SET_H + 10);
        check(app.set_page == PAGE_LAUNCHER && app.set_shown == PAGE_LAUNCHER && app.page_t < TAB_TICKS,
              "Launcher: its page slides in over Misc");
        run(4);
        shot("13m_launcher_sliding");
        run(20);
        check(app.page_t == TAB_TICKS && ui_set_count(PAGE_LAUNCHER) == 3 && ui_page_parent(PAGE_LAUNCHER) == PAGE_MISC,
              "in place: the .nds, 🚀 in Settings, Hold START");
        check(!app.set.launch_button && !app.set.launch_hold && !app.paths.launcher[0], "no launcher, both off by default");
        shot("13m_launcher");
        tap(100, SET_Y + 1 * SET_H + 10);
        check(app.set.launch_button && strcmp(app.toast, txt(S_PICK_LAUNCHER_FIRST)) == 0, "🚀 on without a launcher: which .nds");
        tap(214, 8);
        check(app.launch_t == 0, "no 🚀 in the header yet");

        // the picker: its folders and .nds files
        tap(100, SET_Y + 0 * SET_H + 10);
        check(app.picking && app.pick_for == PICK_LAUNCHER && app.pick_t < TAB_TICKS, "Launcher: the picker slides in");
        shot("13n_picker_sliding");
        run(20);
        check(app.pick_t == TAB_TICKS, "the picker in place");
        pick_load(dir);                     // (taps would go through the PC's own folders)
        check(app.pick_n == 11 && ui_pick_first() == 0, "the folder, the .nds files (also .NDS); no others, no hidden ones");
        check(app.pick[0].dir && strcmp(app.pick_names + app.pick[0].name, "sub") == 0
              && strcmp(app.pick_names + app.pick[1].name, "b.NDS") == 0
              && strcmp(app.pick_names + app.pick[10].name, "TestMenu.nds") == 0, "folders first, then by name");
        shot("13o_picker");
        check(ui_pick_max_scroll() == 11 * SET_H - (SCREEN_H - SET_Y), "longer than the screen");
        tap(100, SET_Y + 1 * SET_H + 10);
        snprintf(chosen, sizeof(chosen), "%s/b.NDS", dir);
        check(!app.picking && strcmp(app.paths.launcher, chosen) == 0, "tap an .nds: chosen, the picker goes");
        run(20);
        check(app.pick_t == 0 && app.pick == NULL && app.set_shown == PAGE_LAUNCHER, "back on Launcher (the list freed)");
        shot("13p_misc_launcher");
        // again: from the launcher's folder, No launcher on top; by D-pad
        tap(100, SET_Y + 0 * SET_H + 10);
        run(20);
        check(app.picking && strcmp(app.pick_dir, dir) == 0 && ui_pick_first() == 1,
              "it starts in the launcher's folder, No launcher first");
        press(KEY_DOWN);
        press(KEY_DOWN);
        check(app.menu_sel == 1, "Down, Down: the folder");
        press(KEY_RIGHT);
        check(strcmp(app.pick_dir, sub) == 0 && app.pick_n == 0 && app.menu_sel == 0, "Right opens it: nothing in it");
        run(10);
        shot("13q_picker_empty");
        press(KEY_B);
        check(strcmp(app.pick_dir, dir) == 0 && app.menu_sel == 1, "B: up again, the folder highlighted");
        tap(250, SCREEN_H - 4);
        check(app.pick_scroll == ui_pick_max_scroll() && app.picking, "the scroll bar's bottom: to the end");
        shot("13r_picker_scrolled");
        {
            int sc = app.pick_scroll, sel = app.menu_sel;
            press(KEY_DOWN);
            printf("the picker's scroll bar, then Down: scroll %d -> %d, sel %d -> %d\n", sc, app.pick_scroll, sel,
                   app.menu_sel);
            check(app.pick_scroll == sc && app.menu_sel * SET_H >= sc && (app.menu_sel + 1) * SET_H <= sc + SCREEN_H - SET_Y,
                  "the picker's scroll bar, then Down: in what's shown, the view stays");
            app.menu_sel = sel;
        }
        tap(100, SCREEN_H - 10);
        snprintf(chosen, sizeof(chosen), "%s/TestMenu.nds", dir);
        check(!app.picking && strcmp(app.paths.launcher, chosen) == 0, "the last one, tapped");
        run(20);
        {
            Paths pp;
            paths_load(&pp);
            check(strcmp(pp.launcher, chosen) == 0, "kept in paths.txt");
        }

        // 🚀 in the header: the music and the screens fade out, then Pico Loader
        if (player_state() != PLAYER_PLAYING)
            press(KEY_START);
        check(player_state() == PLAYER_PLAYING, "(a song plays)");
        run(30);
        uint8_t vol = sim_hw.volume;
        sim_pico = false;
        tap(214, 8);
        check(app.launch_t == 0 && strcmp(app.toast, txt(S_NO_PICO)) == 0, "no Pico Loader on the card: it says so");
        sim_pico = true;
        sim_booted[0] = 0;
        tap(214, 8);
        check(app.launch_t > 0 && strcmp(app.toast, txt(S_LAUNCHING)) == 0, "🚀: starting the launcher");
        {
            int over = font_text_width(app.toast) - TOAST_W;
            check(over <= 0 ? app.toast_until - app.toast_from == TOAST_FRAMES
                            : app.toast_until - app.toast_from == (uint32_t)(TOAST_FRAMES + over),
                  "a toast too long for its box stays until it has scrolled through");
        }
        run(LAUNCH_FADE / 2);
        check(sim_brightness < 0 && sim_brightness > -16 && sim_hw.volume < vol, "half way: darker, quieter");
        uint32_t taps_before = app.set.launch_hold;
        tap(100, SET_Y + 2 * SET_H + 10);
        check(app.set.launch_hold == taps_before, "no taps meanwhile");
        run(LAUNCH_FADE);
        check(strcmp(sim_booted, chosen) == 0, "then the .nds is started");
        check(app.launch_t == 0 && strcmp(app.toast, txt(S_BOOT_FAILED)) == 0 && player_state() == PLAYER_PAUSED,
              "(here it comes back: it says so, the song paused)");
        {
            Settings ss;
            Theme ts;
            Resume rs;
            state_defaults(&ss);
            check(state_load(&ss, &ts, &rs) && rs.path[0] && ss.launch_button, "saved before");
        }
        run(LID_IN + 1);
        check(sim_brightness == 0, "the screens fade back in");
        press(KEY_START);
        run(10);
        check(player_state() == PLAYER_PLAYING && sim_hw.volume == vol, "and the music plays as loud as before");

        // Hold START: a short press still pauses, a second starts the launcher
        tap(100, SET_Y + 2 * SET_H + 10);
        check(app.set.launch_hold, "Hold START on");
        sim_set_keys(KEY_START, KEY_START);
        vblank();
        app_tick();
        for (int i = 0; i < 10; i++)
            tick(KEY_START);
        check(player_state() == PLAYER_PLAYING, "START down: nothing yet");
        tick(0);
        check(player_state() == PLAYER_PAUSED, "let go soon: pause");
        press(KEY_START);
        check(player_state() == PLAYER_PLAYING, "a press again: plays");
        sim_booted[0] = 0;
        sim_set_keys(KEY_START, KEY_START);
        vblank();
        app_tick();
        for (int i = 0; i < HOLD_START / 2; i++)
            tick(KEY_START);
        check(strcmp(app.toast, txt(S_KEEP_HOLDING)) == 0 && app.launch_t == 0, "held a moment: keep holding");
        shot("13s_keep_holding");
        for (int i = 0; i < HOLD_START / 2 + 1; i++)
            tick(KEY_START);
        check(app.launch_t > 0, "held a second: it starts");
        tick(0);
        run(LAUNCH_FADE + 4);
        check(strcmp(sim_booted, chosen) == 0 && player_state() == PLAYER_PAUSED, "the launcher, not a pause on letting go");
        run(LID_IN + 1);
        tap(100, SET_Y + 2 * SET_H + 10);
        tap(100, SET_Y + 1 * SET_H + 10);
        check(!app.set.launch_hold && !app.set.launch_button, "both off again");
        // No launcher
        tap(100, SET_Y + 0 * SET_H + 10);
        run(20);
        tap(100, SET_Y + 0 * SET_H + 10);
        check(!app.picking && !app.paths.launcher[0], "No launcher: none");
        run(20);

        // ‹: Misc, then the top page
        tap(20, 8);
        check(app.set_page == PAGE_MISC && app.set_shown == PAGE_LAUNCHER && app.page_t < TAB_TICKS,
              "‹: Launcher slides back out");
        run(4);
        shot("13s_launcher_back");
        run(20);
        check(app.set_page == PAGE_MISC && app.set_shown == PAGE_MISC && app.page_t == TAB_TICKS, "Misc in place again");
        // the music folder: Settings › Browsing
        tap(20, 8);
        run(20);
        check(app.set_scroll[0] == SET_H, "the top page as it was left");
        tap(100, SET_Y + 1 * SET_H + 10);
        run(20);
        check(app.set_shown == PAGE_BROWSING && ui_set_item(PAGE_BROWSING, 2)->id == SET_MUSIC_DIR, "Browsing: the music folder");
        shot("13t_browsing_folder");
        tap(100, SET_Y + 2 * SET_H + 10);
        run(20);
        check(app.picking && app.pick_for == PICK_MUSIC && ui_pick_first() == 1, "the picker, Use this folder first");
        pick_load(dir);
        check(!app.pick_has_lib && app.pick_n == 1, "only folders; no converted music here");
        tap(100, SET_Y + 10);
        check(app.picking && strcmp(app.toast, txt(S_NO_LIBRARY_THERE)) == 0, "Use this folder: not this one");
        shot("13u_picker_no_music");
        pick_load(music2);
        check(app.pick_has_lib, "converted music here");
        shot("13u_picker_music");
        tap(100, SET_Y + 10);
        check(!app.picking && strcmp(music_root, music2) == 0 && strcmp(app.paths.music, music2) == 0
              && lib_loaded() && queue_count() == 0 && player_state() == PLAYER_IDLE, "chosen: loaded at once, the queue empty");
        check(strstr(app.toast, "music2") != NULL && app.tab == TAB_ARTIST && find_row("Kivara") >= 0
              && app.overlay == OV_NONE, "the settings close: the artists of the new library, a toast says so");
        {
            Paths pp;
            paths_load(&pp);
            music_root[0] = 0;
            check(strcmp(pp.music, music2) == 0 && find_music_root() && strcmp(music_root, music2) == 0,
                  "kept: the next start looks there first");
        }
        run(20);
        shot("13v_music_now");

        // no music folder at all: the app works, the list says what to do
        lib_unload();
        music_root[0] = 0;
        load_library();
        show_tab(TAB_ARTIST);
        app.toast_until = 0;
        run(30);
        check(!lib_loaded() && app.lib_error == LIB_ERR_NO_FOLDER && app.n_items == 0, "no music folder: an empty list");
        shot("13w_no_music");
        tap(240, BAR_Y + 14);
        run(20);
        check(app.overlay == OV_SETTINGS, "the settings open all the same");
        tap(100, SET_Y + 2 * SET_H + 10);       // Browsing
        run(20);
        tap(100, SET_Y + 2 * SET_H + 10);
        run(20);
        check(app.picking && strcmp(app.pick_dir, "/") == 0, "the picker from the card's top");
        shot("13x_picker_top");
        pick_load(card);
        tap(100, SET_Y + 10);
        check(lib_loaded() && strcmp(music_root, card) == 0 && find_row("Kivara") >= 0, "and back to the card's music");
        run(20);
        // by D-pad: the highlight stays in sight
        tap(240, BAR_Y + 14);
        run(20);
        for (int i = 0; i < 8; i++)
            press(KEY_DOWN);
        check(app.menu_sel == 7 && app.set_scroll[0] == SET_H, "Down to Misc: the page scrolls with it");
        for (int i = 0; i < 7; i++)
            press(KEY_UP);
        check(app.menu_sel == 0 && app.set_scroll[0] == 0, "Up to Playback: and back");
        press(KEY_B);
        run(20);

        // the debug screen (Settings › Misc): off, SELECT slides at once
        {
            uint32_t all[8];
            int n = lib_track_count() < 8 ? (int)lib_track_count() : 8;
            for (int i = 0; i < n; i++)
                all[i] = (uint32_t)i;
            queue_set(all, n, 0);
            open_pos(0, 0, true, SA_NONE);
            run(30);
        }
        check(app.overlay == OV_NONE && !app.player_mode && !app.set.debug_screen && app.debug_at == DEBUG_OFF,
              "(the list, a song playing; the debug screen off at first)");
        press(KEY_SELECT);
        run(SLIDE_TICKS + 4);
        check(app.player_mode, "SELECT: to the player at once");
        press(KEY_SELECT);
        run(SLIDE_TICKS + 4);
        check(!app.player_mode, "and back");
        tap(240, BAR_Y + 14);
        run(20);
        for (int i = 0; i < 8; i++)
            press(KEY_DOWN);
        press(KEY_A);
        run(20);
        check(app.set_shown == PAGE_MISC && app.menu_sel == 0, "Misc by D-pad: Launcher highlighted");
        press(KEY_A);
        run(20);
        check(app.set_shown == PAGE_LAUNCHER && app.page_t == TAB_TICKS && app.menu_sel == 0, "A: the Launcher page");
        press(KEY_B);
        run(20);
        check(app.set_shown == PAGE_MISC && app.page_t == TAB_TICKS && app.menu_sel == 0, "B: Misc, Launcher still highlighted");
        press(KEY_A);
        run(20);
        press(KEY_B);
        press(KEY_B);
        run(20);
        check(app.overlay == OV_SETTINGS && app.set_page == PAGE_TOP && app.page_t == 0 && app.menu_sel == 7,
              "from Launcher, B twice quickly: the top page, Misc highlighted");
        press(KEY_A);
        run(20);
        press(KEY_DOWN);
        check(app.set_shown == PAGE_MISC && app.menu_sel == 1 && ui_set_item(PAGE_MISC, 1)->id == SET_DEBUG,
              "Misc: Debug screen below");
        tap(100, SET_Y + 1 * SET_H + 10);
        check(app.set.debug_screen && strcmp(app.toast, txt(S_DEBUG_HINT)) == 0, "turned on: a toast says how");
        shot("13y_debug_setting");
        press(KEY_B);
        run(20);
        press(KEY_B);
        run(20);
        check(app.overlay == OV_NONE, "(back to the list)");
        // a short press: it slides when let go
        sim_set_keys(KEY_SELECT, KEY_SELECT);
        vblank();
        app_tick();
        for (int i = 0; i < 5; i++)
            tick(KEY_SELECT);
        check(!app.player_mode, "SELECT down: nothing yet");
        tick(0);
        run(SLIDE_TICKS + 4);
        check(app.player_mode && app.debug_at == DEBUG_OFF, "let go soon: to the player");
        // held: the debug screen on top, the player stays below
        sim_set_keys(KEY_SELECT, KEY_SELECT);
        vblank();
        app_tick();
        for (int i = 0; i < HOLD_SELECT; i++)
            tick(KEY_SELECT);
        check(app.debug_at == DEBUG_TOP && app.player_mode, "held: the debug screen on top; the player stays");
        tick(0);
        run(130);
        check(app.debug_at == DEBUG_TOP && app.player_mode, "let go: nothing more");
        check(perf.frames > 0 && perf.vblanks >= 60 && perf.part[PERF_TOP] > 0 && perf.sd_reads_total > 0
              && perf.open_last > 0 && perf.block_last > 0, "it measures: frames, drawing, the card");
        check(player_ring_ready() > 0 && player_ring_ready() <= player_ring_blocks(), "blocks ready ahead");
        uint32_t drawn = perf.draws[0];
        check(drawn >= 60 / DEBUG_EVERY - 2 && drawn <= 60 / DEBUG_EVERY + 2, "the page: 15 times a second");
        shot("13z_debug_screen");
        {
            // drawn bit by bit, it ends up as drawn at once; nothing new: nothing drawn
            Canvas *top = gfx_canvas(SCREEN_TOP);
            for (int i = 0; i < 40; i++)
            {
                tick(0);
                ui_draw_top();
            }
            static uint16_t step[SCREEN_W * SCREEN_H];
            memcpy(step, top->px, sizeof(step));
            debug_invalidate();
            ui_draw_top();
            bool same = true;
            for (int y = DEBUG_GRAPH_Y; y < DEBUG_GRAPH_Y + DEBUG_GRAPH_H; y++)
                same &= memcmp(step + y * SCREEN_W, top->px + y * SCREEN_W, SCREEN_W * 2) == 0;
            check(same, "the lagometer moved along frame by frame: as if drawn whole");
            top->dirty = false;
            ui_draw_top();
            check(!top->dirty, "nothing new: the top screen isn't drawn (nor copied)");
        }
        {
            // the lagometer with DS-like times (a PC is too fast to show any): saved, made up, put back
            static Perf real;
            real = perf;
            for (int i = 0; i < PERF_HIST; i++)
            {
                uint8_t *h = perf.hist[i];
                bool block = i % 30 == 7, spike = i == 150 || i == 151;
                h[PERF_SD] = block ? 45 : 0;
                h[PERF_EQ] = i % 8 == 0 ? 12 : 0;
                h[PERF_TOP] = i % 2 ? 0 : 38;
                h[PERF_BOTTOM] = i % 2 ? 52 : 0;
                h[PERF_COPY] = 9;
                h[PERF_REST] = spike ? 160 : 6 + i % 5;
                perf.hist_missed[i] = spike;
            }
            perf.frames = 59, perf.vblanks = 60, perf.missed = 1, perf.work = 59 * 61000, perf.work_max = 610000;
            debug_invalidate();
            shot("13z_debug_lagometer");
            perf = real;
            debug_invalidate();
        }
        // the D-pad and the stylus still work below it
        press(KEY_A);
        check(player_state() == PLAYER_PAUSED && app.debug_at == DEBUG_TOP, "A below it: pause");
        press(KEY_A);
        // held again: on the bottom screen, the top one as always
        sim_set_keys(KEY_SELECT, KEY_SELECT);
        vblank();
        app_tick();
        for (int i = 0; i < HOLD_SELECT; i++)
            tick(KEY_SELECT);
        tick(0);
        run(10);
        check(app.debug_at == DEBUG_BOTTOM && app.player_mode, "held again: on the bottom screen");
        run(130);       // a whole second of it measured
        check(perf.draws[1] >= 60 / DEBUG_EVERY - 2 && perf.draws[1] <= 60 / DEBUG_EVERY + 2,
              "the page there: 15 times a second");
        shot("13z_debug_bottom");
        check(gfx_canvas(SCREEN_BOTTOM)->px[2 * SCREEN_W + 2] == COLOR(1, 1, 2), "(the page's background below)");
        tap(128, 100);
        check(player_state() == PLAYER_PLAYING, "a tap where the play button would be: nothing");
        press(KEY_A);
        check(player_state() == PLAYER_PAUSED, "the buttons still work");
        press(KEY_A);
        sim_set_keys(KEY_SELECT, KEY_SELECT);
        vblank();
        app_tick();
        for (int i = 0; i < HOLD_SELECT; i++)
            tick(KEY_SELECT);
        tick(0);
        run(10);
        check(app.debug_at == DEBUG_OFF && app.player_mode, "a third time: gone");
        check(gfx_canvas(SCREEN_BOTTOM)->px[2 * SCREEN_W + 2] != COLOR(1, 1, 2), "(the player below again)");
        sim_set_keys(KEY_SELECT, KEY_SELECT);
        vblank();
        app_tick();
        for (int i = 0; i < HOLD_SELECT; i++)
            tick(KEY_SELECT);
        tick(0);
        check(app.debug_at == DEBUG_TOP, "and back on top");
        {
            // SELECT + A: the measurements and what's going on, to a file; SELECT
            // and A do nothing else
            char dir[600], path[900] = "";
            snprintf(dir, sizeof(dir), "%s/debug", out_dir);
            debug_set_dir(dir);
            PlayerState st0 = player_state();
            sim_set_keys(KEY_SELECT, KEY_SELECT);
            vblank();
            app_tick();
            tick(KEY_SELECT);
            sim_set_keys(KEY_A, KEY_SELECT | KEY_A);
            vblank();
            app_tick();
            uint32_t logged = perf_logged;
            tick(KEY_SELECT | KEY_A);
            tick(0);
            int took = 1;
            while (debug_saving() && took < 4000)
            {
                tick(0);
                took++;
            }
            printf("debug data saved in %d frames\n", took);
            check(player_state() == st0 && app.debug_at == DEBUG_TOP && app.player_mode
                  && strcmp(app.toast, txt(S_DEBUG_SAVED)) == 0, "SELECT + A: saved, nothing else happens");
            shot("13z_debug_saved");
            DIR *d = opendir(dir);
            struct dirent *e;
            char newest[256] = "";
            while (d && (e = readdir(d)) != NULL)
                if (strstr(e->d_name, ".txt") && strncmp(e->d_name, "bench-", 6) != 0 && strcmp(e->d_name, newest) > 0)
                    snprintf(newest, sizeof(newest), "%s", e->d_name);       // (named by the time)
            snprintf(path, sizeof(path), "%s/%s", dir, newest);
            if (d)
                closedir(d);
            FILE *f = path[0] ? fopen(path, "r") : NULL;
            char line[600];
            bool now = false, frames = false, header = false, fields_ok = true;
            int rows = 0;
            while (f && fgets(line, sizeof(line), f))
            {
                now |= strncmp(line, "== now", 6) == 0;
                frames |= strncmp(line, "== the frames", 13) == 0;
                if (header)
                {
                    int commas = 0;
                    for (char *c = line; *c; c++)
                        commas += *c == ',';
                    fields_ok &= commas == 18;
                    rows++;
                }
                header |= strncmp(line, "frame,time,", 11) == 0;
            }
            if (f)
                fclose(f);
            uint32_t want = logged - 1 < PERF_LOG ? logged - 1 : PERF_LOG;
            printf("debug file: %s, %d frames (%lu)\n", path, rows, (unsigned long)want);
            check(now && frames && header && fields_ok && rows == (int)want,
                  "the file: what's going on, then the last frames one by one");
            // with no time left at all: a line a step, and to the card (opening,
            // a chunk, closing) after waiting 30 steps for the time each
            int moving[2] = { 0, 0 }, own[2] = { 0, 0 };
            char name[64];
            sleep(1);                           // (another name: the next second)
            bool begun = debug_save_start(name, sizeof(name), moving, own);
            int steps = 0, r = 1;
            while (r == 1 && steps < 20000)
            {
                r = debug_save_step(perf_ticks());
                steps++;
            }
            uint32_t lines = perf_logged < PERF_LOG ? perf_logged : PERF_LOG;
            snprintf(path, sizeof(path), "%s/%s", dir, name);
            f = fopen(path, "r");
            int rows2 = 0;
            header = false;
            while (f && fgets(line, sizeof(line), f))
            {
                rows2 += header;
                header |= strncmp(line, "frame,time,", 11) == 0;
            }
            if (f)
                fclose(f);
            printf("saved in %d steps (%lu lines)\n", steps, (unsigned long)lines);
            check(begun && r == 0 && steps >= (int)lines && steps < (int)lines + 2000 && rows2 == (int)lines
                  && !debug_saving(), "saving: a line a step if need be, all of them");
            // and with the time: at once
            sleep(1);
            begun = debug_save_start(name, sizeof(name), moving, own);
            steps = 0;
            r = 1;
            while (r == 1 && steps < 1000)
            {
                r = debug_save_step(perf_ticks() + PERF_HZ);
                steps++;
            }
            printf("with the time: %d steps\n", steps);
            check(begun && r == 0 && steps <= 3 + (int)(lines * 300 / 4096) && !debug_saving(),
                  "saving with the time: a chunk a step");
        }
        {
            // SELECT + Y: the benchmark goes through the app by itself, scene
            // by scene, each written to a file; then everything is as it was
            char dir[600];
            snprintf(dir, sizeof(dir), "%s/debug", out_dir);
            debug_set_dir(dir);
            if (player_state() != PLAYER_PLAYING)
                toggle_pause();
            run(30);
            for (int round = 0; round < 2; round++)
            {
                bool stop = round == 1;     // the second time a key stops it
                if (stop)
                {
                    sleep(1);               // (another name: the next second)
                    toggle_pause();         // (paused before: paused after)
                    run(30);
                }
                Settings set0 = app.set;
                Theme th0 = app.theme;
                int qn0 = queue_count(), qpos0 = queue_pos(), sh0 = queue_shuffle_mode(), rp0 = queue_repeat();
                QueueEntry *q0 = malloc((qn0 + 1) * sizeof(QueueEntry));
                memcpy(q0, queue_entries(), qn0 * sizeof(QueueEntry));
                uint32_t track0 = app_current_track(), pos0 = player_position_ms();
                PlayerState st0 = player_state();
                bool pm0 = app.player_mode;
                Tab tab0 = app.tab;
                int sel0 = app.sel, scroll0 = app.scroll, dbg0 = app.debug_at;
                uint32_t stats0 = stats_changes();
                sim_set_keys(KEY_SELECT, KEY_SELECT);
                vblank();
                app_tick();
                tick(KEY_SELECT);
                sim_set_keys(KEY_Y, KEY_SELECT | KEY_Y);
                vblank();
                app_tick();
                tick(KEY_SELECT | KEY_Y);
                check(bench_on() && !saves_frozen && app.overlay == OV_NONE && app.debug_at == dbg0,
                      "SELECT + Y: the benchmark waits for the keys to be let go (Y does nothing else)");
                tick(0);
                check(bench_on() && saves_frozen && app.debug_at == DEBUG_OFF && !app.player_mode
                      && strcmp(app.toast, txt(S_BENCH_SOON)) == 0,
                      "let go: it begins (saved, the debug screen away, the list), a toast says to keep off");
                // what's saved, as it is now: nothing written while it runs
                FILE *sf = fopen(state, "rb");
                static uint8_t saved0[65536], saved1[65536];
                size_t n0 = sf ? fread(saved0, 1, sizeof(saved0), sf) : 0;
                if (sf)
                    fclose(sf);
                int frames = 0, loud = 0, written = 0, scenes_seen = 0, was_in = 0;
                while (bench_on() && frames < 20000)
                {
                    tick(0);
                    frames++;
                    loud += sim_hw.running && sim_hw.volume != 0;
                    written += (perf_log[(perf_logged - 1) % PERF_LOG].events & (PERF_EV_SAVE | PERF_EV_PLAY)) != 0;
                    uint32_t into;
                    int in = bench_scene(&into);
                    scenes_seen += in && in != was_in;
                    was_in = in;
                    if (stop && in == 6 && into == 20)
                    {
                        // a key in the 6th scene
                        sim_set_keys(KEY_B, KEY_B);
                        vblank();
                        app_tick();
                        tick(KEY_B);
                    }
                }
                printf("benchmark: %d frames (%d s), %d scenes\n", frames, (int)(frames / 60), scenes_seen);
                bool restored = memcmp(&app.set, &set0, sizeof(Settings)) == 0
                                && memcmp(&app.theme, &th0, sizeof(Theme)) == 0 && queue_count() == qn0
                                && memcmp(queue_entries(), q0, qn0 * sizeof(QueueEntry)) == 0 && queue_pos() == qpos0
                                && queue_shuffle_mode() == sh0 && queue_repeat() == rp0
                                && app_current_track() == track0 && app.tab == tab0 && app.sel == sel0
                                && app.scroll == scroll0 && app.debug_at == dbg0 && stats_changes() == stats0;
                uint32_t pos1 = player_position_ms();
                run(SLIDE_TICKS + 10);
                restored &= player_state() == st0 && app.player_mode == pm0 && app.slide == (pm0 ? SLIDE_TICKS : 0);
                printf("at %lu ms, was at %lu\n", (unsigned long)pos1, (unsigned long)pos0);
                sf = fopen(state, "rb");
                size_t n1 = sf ? fread(saved1, 1, sizeof(saved1), sf) : 0;
                if (sf)
                    fclose(sf);
                // the file: a block a scene with its frames, then the table
                FILE *f = fopen(bench_file(), "r");
                char line[1200];
                int blocks = 0, rows = 0, bad_rows = 0, table = 0, in_rows = 0;
                bool now = false, summary = false, end_ok = false, stopped_scene = false;
                while (f && fgets(line, sizeof(line), f))
                {
                    if (strncmp(line, "== scene ", 9) == 0)
                    {
                        blocks++;
                        stopped_scene |= strstr(line, "(stopped there)") != NULL;
                        in_rows = 0;
                    }
                    now |= strncmp(line, "== now", 6) == 0;
                    if (strncmp(line, "== summary", 10) == 0)
                    {
                        summary = true;
                        in_rows = 0;
                    }
                    if (in_rows == 1 && line[0] != '\n')
                    {
                        int commas = 0;
                        for (char *c = line; *c; c++)
                            commas += *c == ',';
                        rows++;
                        bad_rows += commas != 18;
                    }
                    else if (in_rows == 2 && line[0] >= '1' && line[0] <= '9')
                        table++;
                    if (strncmp(line, "frame,time,", 11) == 0 && blocks)
                        in_rows = 1;
                    if (strncmp(line, "scene,name,", 11) == 0)
                        in_rows = 2;
                    if (line[0] == '\n')
                        in_rows = 0;
                    end_ok = strncmp(line, stop ? "stopped by" : "done", stop ? 10 : 4) == 0;
                }
                if (f)
                    fclose(f);
                printf("%s: %d scenes, %d frames' lines, %d in the table\n", bench_file(), blocks, rows, table);
                if (!stop)
                {
                    check(!bench_on() && !saves_frozen && strcmp(app.toast, txt(S_BENCH_SAVED)) == 0 && frames < 12000,
                          "it goes through by itself, then says it's saved");
                    check(now && summary && end_ok && blocks == bench_scenes() && scenes_seen == bench_scenes()
                          && table == blocks && rows > 50 * blocks && bad_rows == 0,
                          "the file: what's going on, each scene with its frames, the table at the end");
                    check(loud == 0, "the music muted all along");
                }
                else
                {
                    check(!bench_on() && !saves_frozen && strcmp(app.toast, txt(S_BENCH_STOPPED)) == 0
                          && scenes_seen == 6, "a key stops it, at once");
                    check(now && summary && end_ok && blocks == 6 && stopped_scene && table == 6 && bad_rows == 0,
                          "the file: the scenes so far (the last one stopped there), the table");
                }
                check(restored && written == 0 && n0 > 0 && n1 == n0 && memcmp(saved0, saved1, n0) == 0,
                      "nothing saved meanwhile; the settings, the queue, the song, the screens as they were");
                check(pos1 + 100 >= pos0 && pos1 < pos0 + 1000, "the song where it was (as it opens there)");
                free(q0);
                tick(0);
                run(10);
                check(app.player_mode == pm0 && app.overlay == OV_NONE, "the key that stopped it does nothing else");
            }
        }
        press(KEY_SELECT);
        run(SLIDE_TICKS + 4);
        check(!app.player_mode && app.debug_at == DEBUG_TOP, "a short press: to the list, the debug screen stays");
        tap(240, BAR_Y + 14);
        run(20);
        for (int i = 0; i < 8; i++)
            press(KEY_DOWN);
        press(KEY_A);
        run(20);
        check(app.overlay == OV_SETTINGS && app.set_shown == PAGE_MISC, "(Settings › Misc)");
        tap(100, SET_Y + 1 * SET_H + 10);
        check(!app.set.debug_screen && app.debug_at == DEBUG_OFF, "turned off: the debug screen goes with it");
        press(KEY_B);
        run(20);
        press(KEY_B);
        run(20);
        press(KEY_SELECT);
        run(SLIDE_TICKS + 4);
        check(app.player_mode, "SELECT slides at once again");
        press(KEY_SELECT);
        run(SLIDE_TICKS + 4);
        player_stop();
    }

    // Moving in the list redraws only the bottom screen, only the rows that
    // changed; scrolling it the bottom screen alone. What's left equals a whole
    // drawing.
    {
        player_stop();
        show_tab(TAB_ARTIST);
        run(TAB_TICKS + 4);
        select_index(0);
        app.sel_on = true;
        run(30);
        Canvas *t = gfx_canvas(SCREEN_TOP), *b = gfx_canvas(SCREEN_BOTTOM);
        uint32_t top_draws = 0, parts = 0, wholes = 0;
        for (int k = 0; k < 4; k++)
        {
            for (int f = 0; f < 12; f++)
            {
                gfx_present();
                if (f == 0)
                    tick_down(KEY_DOWN);
                else
                    tick(0);
                top_draws += t->dirty;
                parts += b->dirty && b->rows_only;
                wholes += b->dirty && !b->rows_only;
            }
        }
        printf("down 4x: top drawn %lu times, bottom %lu in parts, %lu whole\n", (unsigned long)top_draws,
               (unsigned long)parts, (unsigned long)wholes);
        check(top_draws == 0, "moving down the list: the top screen isn't drawn again");
        check(parts > 4 && wholes == 0, "only the rows that changed (the highlight gliding)");
        check(screen_like_whole(SCREEN_BOTTOM), "what's left equals a whole drawing");
        for (int k = 0; k < ROWS + 2; k++)
            press(KEY_DOWN);
        run(20);
        check(app.scroll > 0 && screen_like_whole(SCREEN_BOTTOM), "scrolled down: the same");
        // Scrolling: the rows are moved as they are, only the one coming in is
        // drawn (with the scroll bar and the highlight's rows); the top not at all.
        // In the songs (long titles), each long one's text scrolling.
        int artist_sel = app.sel, artist_scroll = app.scroll;
        show_tab(TAB_TITLE);
        run(TAB_TICKS + 4);
        for (int pass = 0; pass < 2; pass++)
        {
            app.set.scroll_all = pass == 1;
            select_index(0);
            select_index(ROWS - 1);
            redraw = true;
            run(30);
            int scroll0 = app.scroll, n_scroll = app.n_items - ROWS < 6 ? app.n_items - ROWS : 6;
            after_full_redraw();
            top_draws = parts = wholes = 0;
            uint32_t rows_copied = 0;
            for (int k = 0; k < 6; k++)
                for (int f = 0; f < 8; f++)
                {
                    gfx_present();
                    if (f == 0)
                        tick_down(KEY_DOWN);
                    else
                        tick(0);
                    top_draws += t->dirty;
                    parts += b->dirty && b->rows_only;
                    wholes += b->dirty && !b->rows_only;
                    if (b->dirty && b->rows_only && f < 2)
                        rows_copied += (uint32_t)(b->ry1 - b->ry0);
                }
            printf("scrolled down %d rows%s: top drawn %lu times, bottom %lu in parts, %lu whole\n",
                   app.scroll - scroll0, pass ? " (all long rows scrolling)" : "", (unsigned long)top_draws,
                   (unsigned long)parts, (unsigned long)wholes);
            check(n_scroll >= 3 && app.scroll == scroll0 + n_scroll, "Down at the last row: the list scrolls");
            check(top_draws == 0 && wholes == 0 && rows_copied >= (uint32_t)(n_scroll * ROWS * ROW_H),
                  "scrolling: rows moved, no whole drawing (all the list's rows copied to the screen)");
            run(25);
            check(screen_like_whole(SCREEN_BOTTOM), "scrolled: as drawn whole (the stripes went with the rows)");
            // up again: the highlight to the top row, then past it
            redraw = true;
            run(4);
            scroll0 = app.scroll;
            wholes = 0;
            for (int k = 0; k < ROWS + 2; k++)
                for (int f = 0; f < 6; f++)
                {
                    gfx_present();
                    if (f == 0)
                        tick_down(KEY_UP);
                    else
                        tick(0);
                    wholes += b->dirty && !b->rows_only;
                }
            run(25);
            check(app.scroll == scroll0 - 3 && wholes == 0 && screen_like_whole(SCREEN_BOTTOM),
                  "up past the top row: the same");
            // held: faster, more rows at a time
            redraw = true;
            run(4);
            scroll0 = app.scroll;
            wholes = 0;
            for (int f = 0; f < 100; f++)
            {
                gfx_present();
                if (f % 4 == 0)
                    tick_down(KEY_DOWN);
                else
                    tick(KEY_DOWN);
                wholes += b->dirty && !b->rows_only;
            }
            run(25);
            printf("Down held: %d rows, %lu whole drawings\n", app.scroll - scroll0, (unsigned long)wholes);
            check(app.scroll - scroll0 > 15 && screen_like_whole(SCREEN_BOTTOM), "Down held: the same");
        }
        app.set.scroll_all = false;
        // the scroll bar dragged: rows moved too, many at once drawn whole
        {
            redraw = true;
            run(4);
            int scroll0 = app.scroll;
            hold(SCROLL_X + 6, list_y() + 40, 2);
            wholes = parts = 0;
            for (int i = 1; i <= 30; i++)
            {
                gfx_present();
                sim_set_touch(SCROLL_X + 6, list_y() + 40 + i);
                tick(KEY_TOUCH);
                wholes += b->dirty && !b->rows_only;
                parts += b->dirty && b->rows_only;
            }
            printf("scroll bar dragged %d rows: bottom %lu in parts, %lu whole\n", app.scroll - scroll0,
                   (unsigned long)parts, (unsigned long)wholes);
            check(app.scroll != scroll0 && parts > 0, "the scroll bar dragged: rows moved");
            check(screen_like_whole(SCREEN_BOTTOM), "(as drawn whole)");
            {
                // let go there, then Down: on from what's shown, the view stays
                release();
                run(4);
                int sc = app.scroll, sel = app.sel;
                press(KEY_DOWN);
                printf("the list's scroll bar, then Down: scroll %d -> %d, sel %d -> %d\n", sc, app.scroll, sel, app.sel);
                check(app.scroll >= sc && app.scroll <= sc + 1 && app.sel == sel + 1,
                      "the list's scroll bar, then Down: on from what's shown");
                hold(SCROLL_X + 6, list_y() + 70, 2);
            }
            drag_to(SCROLL_X + 6, list_y() + 4, 3);
            check(screen_like_whole(SCREEN_BOTTOM), "dragged to the top at once: the same");
            release();
            run(10);
            check(screen_like_whole(SCREEN_BOTTOM), "let go: the same");
        }
        show_tab(TAB_ARTIST);
        run(TAB_TICKS + 4);
        app.scroll = artist_scroll;
        select_index(artist_sel);
        redraw = true;
        run(10);
        // the stylus held still on a row (not long enough for its menu): nothing drawn again
        hold(100, LIST_Y + 2 * ROW_H + 8, 3);
        gfx_present();
        int drawn = 0;
        for (int f = 0; f < 10; f++)
        {
            tick(KEY_TOUCH);
            drawn += b->dirty || t->dirty;
            gfx_present();
        }
        run(10);
        check(drawn <= 1, "the stylus held still: nothing drawn again");
        check(screen_like_whole(SCREEN_BOTTOM), "(the list as drawn whole)");
    }

    // Only scrolling text moving: just its rows are drawn again, they come out
    // as a whole redraw would, and only they are copied to the screen.
    {
        uint32_t long_t = LIB_NONE;
        for (uint32_t t = 0; t < lib_track_count() && long_t == LIB_NONE; t++)
        {
            char title[256];
            if (lib_tag_joined(t, "title", " / ", title, sizeof(title)) > 0 && font_text_width(title) > 300)
                long_t = t;
        }
        check(long_t != LIB_NONE, "(a song with a long title)");
        queue_set(&long_t, 1, 0);
        open_pos(0, 0, true, SA_NONE);
        run(40);
        if (!app.player_mode)
        {
            slide_to(true);
            run(SLIDE_TICKS + 4);
        }
        run(60);
        check(partial_like_whole(SCREEN_BOTTOM), "the player's title: only its rows, as drawn whole");
        check(ui_moving_own(SCREEN_BOTTOM) == 1, "(the title drawn again in place)");
        press(KEY_Y);
        run(OV_TICKS + 4);
        check(app.ov_vis == OV_QUEUE && partial_like_whole(SCREEN_BOTTOM), "the queue's row playing: the same");
        // a long queue: a number of three digits scrolls in its 20 px (all of
        // them in step), none is cut off at the screen's edge; two digits stay
        {
            bool was_playing = player_state() == PLAYER_PLAYING;
            if (was_playing)
                toggle_pause();             // (the test's song mustn't end meanwhile)
            static uint32_t many[150];
            for (int i = 0; i < 150; i++)
                many[i] = (uint32_t)i % lib_track_count();
            queue_set(many, 150, 0);
            app.q_scroll = 95;              // numbers 96..104: rows 4..8 have three digits
            redraw = true;
            run(4);
            UiRect r[UI_MOVING_MAX];
            int nm = ui_moving(SCREEN_BOTTOM, r, UI_MOVING_MAX);
            bool three = false, two = false;
            for (int k = 0; k < nm; k++)
            {
                if (r[k].x0 == 0 && r[k].x1 <= 20 && r[k].y0 <= 20 + 4 * ROW_H && r[k].y1 >= 20 + 9 * ROW_H)
                    three = true;           // (one part, or in place one by one: see below)
                if (r[k].x0 < 20 && r[k].y0 < 20 + 4 * ROW_H)
                    two = true;
            }
            int own = 0;
            for (int k = 0; k < nm; k++)
                own += r[k].x0 == 0 && r[k].x1 <= 20 && r[k].y0 >= 20 + 4 * ROW_H;
            printf("queue numbers 96..104: %d moving parts\n", nm);
            check((three || own >= 5) && !two && ui_moving_own(SCREEN_BOTTOM) >= 5,
                  "a long queue: three digits scroll in their column (in place), two don't");
            // (a lap: 1 s resting on the last digits, right-aligned, then moving
            // right, the first digits coming in from the left, till it's there again)
            uint32_t lap = 30 + (uint32_t)font_text_width("100") + 32;
            printf("queue numbers: %d px wide (104: %d), a lap of %u frames\n", font_text_width("100"),
                   font_text_width("104"), (unsigned)lap);
            for (int i = 0; i < 300 && app.frame % lap != 10; i++)
                run(1);
            shot("07b_queue_numbers");
            for (int i = 0; i < 300 && app.frame % lap != 30 + 8; i++)
                run(1);
            shot("07c_queue_numbers_moving");
            for (int i = 0; i < 300 && app.frame % lap != lap - 10; i++)
                run(1);
            shot("07d_queue_numbers_coming_back");
            check(partial_like_whole(SCREEN_BOTTOM), "(as drawn whole)");
            // Up / Down: only the rows drawn again; past the last one: moved
            {
                Canvas *b = gfx_canvas(SCREEN_BOTTOM);
                app.q_scroll = 0;           // (the song playing in sight: the first Down goes on from it)
                redraw = true;
                run(4);
                press(KEY_DOWN);
                run(10);
                after_full_redraw();
                int scroll0 = app.q_scroll, b_parts = 0, b_wholes = 0;
                for (int k = 0; k < 14; k++)
                    for (int f = 0; f < 6; f++)
                    {
                        gfx_present();
                        if (f == 0)
                            tick_down(KEY_DOWN);
                        else
                            tick(0);
                        b_parts += b->dirty && b->rows_only;
                        b_wholes += b->dirty && !b->rows_only;
                    }
                printf("queue, down 14x: scrolled %d, %d in parts, %d whole\n", app.q_scroll - scroll0, b_parts, b_wholes);
                check(app.q_scroll > scroll0 && b_parts > 0 && b_wholes == 0,
                      "the queue: Up / Down draw its rows, scrolling moves them");
                run(20);
                check(screen_like_whole(SCREEN_BOTTOM), "(as drawn whole)");
                // its scroll bar dragged
                hold(SCROLL_X + 6, 20 + 40, 2);
                b_parts = b_wholes = 0;
                for (int i = 1; i <= 20; i++)
                {
                    gfx_present();
                    sim_set_touch(SCROLL_X + 6, 20 + 40 + i);
                    tick(KEY_TOUCH);
                    b_parts += b->dirty && b->rows_only;
                    b_wholes += b->dirty && !b->rows_only;
                }
                for (int i = 0; i < 4; i++)
                    tick(KEY_TOUCH);            // (held still: what's left drawn)
                printf("queue's scroll bar dragged: %d in parts, %d whole\n", b_parts, b_wholes);
                check(b_parts > 0 && b_wholes == 0 && screen_like_whole(SCREEN_BOTTOM), "its scroll bar dragged: the same");
                release();
                run(10);
                check(screen_like_whole(SCREEN_BOTTOM), "(let go)");
                // then the D-pad: on from what's shown, the view stays (it jumped
                // back to the highlighted song, out of sight above)
                {
                    int sc = app.q_scroll, sel = app.q_sel;
                    press(KEY_DOWN);
                    printf("queue's scroll bar, then Down: scroll %d -> %d, sel %d -> %d\n", sc, app.q_scroll, sel,
                           app.q_sel);
                    check(sel < sc && app.q_scroll == sc && app.q_sel == sc,
                          "the queue's scroll bar, then Down: the first song shown highlighted, the view stays");
                    press(KEY_DOWN);
                    check(app.q_scroll == sc && app.q_sel == sc + 1, "Down again: the next one");
                    // nothing highlighted yet (the queue opened by touch): the song
                    // playing, if it's in sight; else the nearest one that is
                    app.q_sel = -1;
                    tap(SCROLL_X + 6, 20 + ROWS * ROW_H - 1);
                    run(4);
                    sc = app.q_scroll;
                    press(KEY_UP);
                    check(queue_pos() < sc && app.q_scroll == sc && app.q_sel == sc,
                          "the scroll bar, nothing highlighted, then Up: the shown one nearest the song playing");
                    // a song dragged from above the highlighted one to below it: the same song stays highlighted
                    press(KEY_DOWN);
                    press(KEY_DOWN);
                    uint32_t was = queue_track(app.q_sel);
                    hold(100, 20 + 8, HOLD_TICKS + 2);
                    drag_to(100, 20 + 5 * ROW_H + 8, 4);
                    release();
                    check(app.q_scroll == sc && app.q_sel == sc + 1 && queue_track(app.q_sel) == was,
                          "a song dragged past the highlighted one: it stays highlighted");
                }
                // L / R in the queue: the view follows the song playing (2 rows
                // around it), the selection goes along, Up / Down on from there;
                // a tap on a song: the selection there too
                {
                    uint32_t at_ms = player_position_ms();      // (the test's song, paused: back to it after)
                    open_pos(0, 0, true, SA_NONE);
                    app.q_scroll = 0;
                    app.q_sel = 0;
                    redraw = true;
                    run(4);
                    bool seen = true, along = true;
                    for (int k = 0; k < 12; k++)
                    {
                        press(KEY_R);
                        int p = queue_pos();
                        seen &= (p >= app.q_scroll + 2 && p <= app.q_scroll + ROWS - 3) || (p < 2 && app.q_scroll == 0);
                        along &= app.q_sel == p;
                    }
                    check(queue_pos() == 12 && seen && along,
                          "R in the queue, 12 times: the song playing stays in sight, 2 rows around it, the selection with it");
                    int p = queue_pos(), sc = app.q_scroll;
                    press(KEY_DOWN);
                    check(app.q_sel == p + 1 && app.q_scroll == sc, "then Down: the song after it, the view stays");
                    run(SA_STACK_TICKS + 4);
                    press(KEY_L);
                    check(queue_pos() == p - 1 && app.q_sel == p - 1 && p - 1 >= app.q_scroll + 2,
                          "L: the one before, the selection with it, in sight");
                    run(SA_STACK_TICKS + 4);
                    sc = app.q_scroll;
                    tap(100, 20 + 5 * ROW_H + 8);
                    run(4);
                    check(queue_pos() == sc + 5 && app.q_sel == sc + 5 && app.q_scroll == sc,
                          "a tap on a song: it plays, the selection there, the view stays");
                    press(KEY_DOWN);
                    check(app.q_sel == sc + 6, "then Down: the song after it");
                    // a song's end, the selection elsewhere, the song playing out of sight: nothing moves
                    app.q_scroll = sc + 20;
                    app.q_sel = sc + 22;
                    redraw = true;
                    run(4);
                    next_song(true);
                    run(4);
                    check(queue_pos() == sc + 6 && app.q_scroll == sc + 20 && app.q_sel == sc + 22,
                          "on by itself, the view elsewhere: the view and the selection stay");
                    run(SA_STACK_TICKS + 4);
                    queue_set(&long_t, 1, 0);
                    open_pos(0, at_ms, false, SA_NONE);
                }
            }
            queue_set(&long_t, 1, 0);
            app.q_scroll = 0;
            redraw = true;
            run(4);
            if (was_playing)
                toggle_pause();
        }
        press(KEY_B);
        run(OV_TICKS + 4);
        // in the app's own frames: the title's rows, nothing else (paused: the
        // test's songs are short, their progress bars move all the time)
        toggle_pause();
        run(30);
        UiRect parts[UI_MOVING_MAX];
        int np = ui_moving(SCREEN_BOTTOM, parts, UI_MOVING_MAX);
        int y0 = np ? parts[0].y0 : 0, y1 = np ? parts[0].y1 : 0;
        Canvas *b = gfx_canvas(SCREEN_BOTTOM);
        bool rows_ok = true, partial_seen = false;
        for (int i = 0; i < 30; i++)
        {
            gfx_present();
            tick(0);
            if (b->dirty && b->rows_only)
            {
                partial_seen = true;
                rows_ok &= b->ry0 == y0 && b->ry1 == y1;
            }
        }
        check(partial_seen && rows_ok && y1 - y0 <= 2 * ROW_H, "while it scrolls: only those rows go to the screen");
        gfx_present();
        check(memcmp(bgGetGfxPtr(2), b->px, SCREEN_W * SCREEN_H * 2) == 0, "(the screen as drawn)");
        toggle_pause();
        slide_to(false);
        run(SLIDE_TICKS + 4);
        check(partial_like_whole(SCREEN_TOP), "the top screen's song title: the same");
        // the player's top screen: the record turning, the rest stays
        slide_to(true);
        run(SLIDE_TICKS + 4);
        {
            // playing: the top screen is drawn again in parts only (the record,
            // the bars; a full one each second for the clock and the time)
            Canvas *t = gfx_canvas(SCREEN_TOP);
            int parts_seen = 0, wholes = 0, unlike = 0;
            long copied = 0, rows_px = 0;
            for (int i = 0; i < 40; i++)
            {
                gfx_present();
                unlike += memcmp(bgGetGfxPtr(7), t->px, SCREEN_W * SCREEN_H * 2) != 0;
                tick(0);
                if (t->dirty && t->rows_only)
                {
                    parts_seen++;
                    for (int k = 0; k < t->n_areas; k++)
                        copied += (t->areas[k].x1 - t->areas[k].x0) * (t->areas[k].y1 - t->areas[k].y0);
                    rows_px += (t->ry1 - t->ry0) * SCREEN_W;
                }
                else if (t->dirty)
                    wholes++;
            }
            gfx_present();
            unlike += memcmp(bgGetGfxPtr(7), t->px, SCREEN_W * SCREEN_H * 2) != 0;
            printf("top while playing: %d in parts, %d whole; copied %ld pixels of their %ld rows' %ld\n", parts_seen,
                   wholes, copied / (parts_seen ? parts_seen : 1), rows_px / (parts_seen ? parts_seen : 1),
                   rows_px / (parts_seen ? parts_seen : 1));
            check(parts_seen > 10 && wholes <= 6, "the player's top screen while playing: in parts");
            check(unlike == 0, "the screen always as drawn (only what changed copied)");
            check(copied * 2 < rows_px, "copied: under half of the rows the parts are in");
            // the bars in place, like the record: parts of their own, as drawn whole
            check(partial_like_whole(SCREEN_TOP), "playing: the record and the bars in their parts, as drawn whole");
            printf("top while playing: %d parts drawn their own way\n", ui_moving_own(SCREEN_TOP));
            check(ui_moving_own(SCREEN_TOP) >= 2, "(both drawn their own way)");
        }
        toggle_pause();
        run(90);                    // the bars have fallen
        app.vinyl_speed = 256;
        check(partial_like_whole(SCREEN_TOP), "the record turning: only its part, as drawn whole");
        {
            UiRect r[UI_MOVING_MAX];
            int n = ui_moving(SCREEN_TOP, r, UI_MOVING_MAX);
            int rec = -1;
            for (int i = 0; i < n; i++)
                if (r[i].x1 <= 64)
                    rec = i;
                else if (r[i].x0 < 64)
                    rec = -2;                   // (scrolling text elsewhere: parts of its own)
            check(rec >= 0 && r[rec].x0 == 28 && r[rec].y0 == 32 && r[rec].y1 == 161,
                  "the record's part: left of the cover, its rows (down to below the cover)");
            // the cover in front of it: its shadow on the record, 45 % darker
            // at the cover's left and bottom edges, gone 8 px from them; the
            // record (centre 92, 96; radius 64) shows 8 px below the cover.
            // There its plain body: no label, groove, mark or rim.
            static uint16_t before[SCREEN_W * SCREEN_H];
            Canvas *t = gfx_canvas(SCREEN_TOP);
            {
                const uint16_t v = pal[P_VINYL], *q = t->px;
                uint16_t edge = COLOR((int)((v & 31) * 0.55f), (int)(((v >> 5) & 31) * 0.55f), (int)(((v >> 10) & 31) * 0.55f));
#define AT(x, y) q[(y) * SCREEN_W + (x)]
#define SUM(c) (((c) & 31) + (((c) >> 5) & 31) + (((c) >> 10) & 31))
                check(AT(50, 96) == v, "the record 14 px left of the cover: its own colour");
                check(AT(63, 96) == edge && AT(92, 152) == edge,
                      "the cover's shadow on the record: 45 % darker at its left edge and below it");
                check(SUM(AT(63, 96)) <= SUM(AT(60, 96)) && SUM(AT(60, 96)) <= SUM(AT(57, 96))
                          && SUM(AT(57, 96)) <= SUM(v) && SUM(AT(92, 152)) <= SUM(AT(92, 156))
                          && SUM(AT(92, 156)) <= SUM(v) && SUM(edge) < SUM(v),
                      "the shadow fades out away from the cover");
                // the rim softer towards its end below the cover, still a line
                // of its own: straight down (92, 160; past the shadow) closer to
                // the record's colour, but at least half its contrast left
#define DIST(a, b) (abs(((a) & 31) - ((b) & 31)) + abs((((a) >> 5) & 31) - (((b) >> 5) & 31)) \
                    + abs((((a) >> 10) & 31) - (((b) >> 10) & 31)))
                int d_rim = DIST(pal[P_RIM], v), d_end = DIST(AT(92, 160), v);
                printf("the rim below the cover: %d of its %d steps from the record's colour\n", d_end, d_rim);
                check(d_end < d_rim && d_end * 2 >= d_rim, "the rim softer below the cover, still a line of its own");
#undef DIST
#undef AT
#undef SUM
            }
            // turned a bit: only pixels on the marks' radii change
            memcpy(before, t->px, sizeof(before));
            app.vinyl_rot = (app.vinyl_rot + 90) % 1080;
            app.frame += 2;
            draw_screen(SCREEN_TOP, 1, &r[rec]);
            int changed_px = 0;
            for (int i = 0; i < SCREEN_W * SCREEN_H; i++)
                changed_px += t->px[i] != before[i];
            printf("record turned: %d pixels changed\n", changed_px);
            check(changed_px > 20 && changed_px < 400, "the record turned: only some pixels of its marks drawn");
            // turning all the way round, its marks drawn in place: always as
            // drawn whole (where they pass through the cover's shadow too)
            int unlike_turn = 0;
            for (int k = 0; k < 72; k++)
            {
                app.vinyl_rot = (app.vinyl_rot + 15) % 1080;
                draw_screen(SCREEN_TOP, 1, &r[rec]);
                unlike_turn += !top_like_whole_keep();
            }
            check(unlike_turn == 0, "the record turning round in its part: as drawn whole, its shadow too");
        }
        toggle_pause();
        slide_to(false);
        run(SLIDE_TICKS + 4);
        // the list: the long title highlighted scrolls in its row
        show_tab(TAB_TITLE);
        run(TAB_TICKS + 4);
        int lr = -1;
        for (int i = 0; i < app.n_items && lr < 0; i++)
        {
            char lb[256];
            ui_item_label(&app.items[i], lb, sizeof(lb));
            if (font_text_width(lb) > 300)
                lr = i;
        }
        select_index(lr);
        app.sel_on = true;
        run(20);
        check(lr >= 0 && partial_like_whole(SCREEN_BOTTOM), "a long row in the list: the same");
        check(ui_moving_own(SCREEN_BOTTOM) == 1, "(in place)");
        // moving off it (after a whole drawing: its text kept in place): its
        // row no longer scrolls, the screen right
        redraw = true;
        run(4);
        int lr_row = app.sel - app.scroll;
        tick_down(lr_row > 0 ? KEY_UP : KEY_DOWN);
        run(12);
        check(app.sel != lr && screen_like_whole(SCREEN_BOTTOM),
              "moving off a long row: right at once, not after the next whole drawing");
        select_index(lr);
        run(20);
        partial_like_whole(SCREEN_BOTTOM);
        // a menu open over the list: right all the same (in place only where nothing lies over it)
        open_row_menu(app.sel);
        run(OV_TICKS + 4);
        check(app.ov_vis == OV_ROWMENU && partial_like_whole(SCREEN_BOTTOM), "a row's menu open: the same");
        printf("row menu open: %d of the moving parts in place\n", ui_moving_own(SCREEN_BOTTOM));
        press(KEY_B);
        run(OV_TICKS + 4);
        show_tab(TAB_ARTIST);
        run(TAB_TICKS + 4);
        player_stop();
        run(10);
    }

    if (film_on)
    {
        // a queue with different covers, filmed for a look at the animations
        uint32_t mix[4];
        int k = 0;
        for (uint32_t i = 0; i < lib_album_count() && k < 4; i++)
        {
            const LibAlbum *al = lib_album(i);
            if (strcmp(lib_value(al->name), "Paper Archive vol.1") == 0 || strcmp(lib_value(al->name), "Echoes Of Quiet Worlds") == 0)
            {
                mix[k++] = lib_album_track(al, 0);
                mix[k++] = lib_album_track(al, 1);
            }
        }
        uint32_t order[4] = { mix[0], mix[2], mix[1], mix[3] };
        slide_to(true);
        run(40);
        play_tracks(order, 4, 0, false, SA_PUT);
        run(80);
        tap(178, 100);
        film("demo_next", 60);
        run(40);
        tap(78, 100);
        film("demo_prev", 60);
        run(40);
        tap(236, 146);
        tap(100, 20 + 3 * ROW_H + 8);
        tap(240, 8);
        film("demo_jump", 75);

        // browse mode: the cover stack, in Kivara's songs
        slide_to(false);
        run(40);
        app.artist = lib_track_group(lib_find_path(lib_path(order[0])));
        app.album = LIB_NONE;
        show_tab(TAB_TITLE);
        run(20);
        tap_row("Persist");
        run(30);
        tap_row("Eternal");     // further up: put on
        film("stack_put", 24);
        run(20);
        tap_row("Gone");        // further down: lifted off
        film("stack_lift", 24);

        // menus sliding up and down
        run(40);
        tap(240, BAR_Y + 14);                       // settings
        film_screen("menu_settings_open", 18, SCREEN_BOTTOM);
        tap(240, 8);
        film_screen("menu_settings_close", 18, SCREEN_BOTTOM);
        tap(176, BAR_Y + 14);                       // sort
        film_screen("menu_sort_open", 18, SCREEN_BOTTOM);
        tap(20, LIST_Y + 8);
        film_screen("menu_sort_close", 18, SCREEN_BOTTOM);
        slide_to(true);
        run(40);
        tap(236, 146);                              // queue
        film_screen("menu_queue_open", 18, SCREEN_BOTTOM);
        tap(240, 8);
        film_screen("menu_queue_close", 18, SCREEN_BOTTOM);
        run(20);

        // play/pause morph with the lit button
        sim_set_touch(128, 100);
        tick(KEY_TOUCH);
        film_screen("fx_pause", 4, SCREEN_BOTTOM);
        film_screen("fx_pause_b", 16, SCREEN_BOTTOM);
        run(20);
        tap(128, 100);
        film_screen("fx_play", 16, SCREEN_BOTTOM);

        // the row highlight gliding
        slide_to(false);
        run(40);
        select_index(0);
        run(20);
        for (int k = 1; k <= 3; k++)
        {
            select_index(k * 2);
            char nm[24];
            snprintf(nm, sizeof(nm), "fx_glide%d", k);
            film_screen(nm, 10, SCREEN_BOTTOM);
        }
    }

    // ---- the background fading in after song changes, songs with other
    // covers: at each step drawn whole; between them the bars (drawn their own
    // way, in place) on the step the rest has, not a step ahead
    {
        app.toast_until = 0;
        if (app.player_mode)
        {
            slide_to(false);
            run(SLIDE_TICKS + 10);
        }
        app.artist = -1;
        app.album = LIB_NONE;
        show_tab(TAB_ARTIST);
        run(TAB_TICKS + 10);
        tap_row("Kivara");
        run(TAB_TICKS + 10);
        show_tab(TAB_TITLE);                    // all of her songs: from her albums, her singles
        run(TAB_TICKS + 10);
        tap(100, LIST_Y + 8);
        run(60);
        slide_to(true);
        run(SLIDE_TICKS + 60);
        // two songs one after the other with other covers (the corner, no text
        // or cover there, changes with the background)
        const int corner = (SCREEN_H - 1) * SCREEN_W + SCREEN_W - 1;
        bool found = false;
        for (int i = 0; i < 12 && !found; i++)
        {
            uint16_t was = gfx_canvas(SCREEN_TOP)->px[corner];
            tap(178, 100);
            run(100);
            found = gfx_canvas(SCREEN_TOP)->px[corner] != was;
        }
        check(found, "(two songs one after the other with other covers)");
        // back and forth between them, each a tick later than the one before
        // (the steps then fall on other frames than the bars' measuring)
        int changes = 0, unlike = 0, new_bg = 0;
        for (int rep = 0; rep < 10; rep++)
        {
            uint16_t was = gfx_canvas(SCREEN_TOP)->px[corner];
            tap(rep % 2 ? 178 : 78, 100);
            for (int i = 0; i < 100 + rep; i++)
            {
                if ((i + rep) % 7 == 0)
                    vblank_count++;     // now and then a frame that took two vblanks, as on the DS
                tick(0);
                uint8_t d = perf_log[(perf_logged - 1) % PERF_LOG].draw[0];
                if (app.sa_kind == SA_NONE && d)
                    unlike += !top_like_whole_keep();
            }
            changes++;
            new_bg += gfx_canvas(SCREEN_TOP)->px[corner] != was;
        }
        printf("song changes to another background: %d of %d; drawings unlike whole: %d\n", new_bg, changes, unlike);
        check(new_bg == changes && unlike == 0,
              "the background fading in to another one: the bars on the step the rest has, like whole all the way");
        if (player_state() == PLAYER_PLAYING)
            player_toggle_pause();      // (the slides below: nothing else moving, the record stopped)
        run(300);
    }

    // ---- slides moved by the hardware: the browser down and up, menus in
    // the player up and down, the settings over all, lists sideways
    {
        app.toast_until = 0;        // (none while a toast shows)
        app.artist = -1;
        app.album = LIB_NONE;
        if (app.player_mode)
        {
            slide_to(false);
            run(SLIDE_TICKS + 10);
        }
        show_tab(TAB_ARTIST);
        run(TAB_TICKS + 10);
        slide_to(true);
        hw_slide("the browser going down", SLIDE_TICKS, 3, 0);
        {
            // a button's light going out a moment after it was pressed (the
            // queue's, as a key lights it): just the button drawn again
            app.press_id = BTN_QUEUE;
            app.press_down = false;
            app.press_until = app.frame + 6;
            run(4);
            UiRect r;
            bool box = ui_button_box(BTN_QUEUE, &r);
            uint16_t on = gfx_canvas(SCREEN_BOTTOM)->px[(r.y0 + (r.y1 - r.y0) / 2) * SCREEN_W + r.x0 + 2];
            uint32_t from = perf_logged;
            run(20);
            int wholes = bottom_wholes_since(from);
            uint16_t off = gfx_canvas(SCREEN_BOTTOM)->px[(r.y0 + (r.y1 - r.y0) / 2) * SCREEN_W + r.x0 + 2];
            bool like = bottom_like_whole_keep();
            printf("a button's light going out: the bottom drawn whole %d times\n", wholes);
            check(box && on != off && wholes == 0 && like,
                  "a button's light going out: just the button drawn again, like whole");
        }
        tap(236, 146);
        // (the song playing's title scrolls in the queue: it waits in the layer)
        hw_slide("the queue rising", OV_TICKS, 3, 148 * ROW_H);
        check(hw_wholes <= 1, "the queue rising: its button's light going out meanwhile, just the button drawn");
        tap(240, 8);
        hw_slide("the queue going down", OV_TICKS, 3, 148 * ROW_H);
        tap(20, 140);
        hw_slide("the song's info rising", OV_TICKS, 3, 0);
        tap(240, 8);
        hw_slide("the song's info going down", OV_TICKS, 3, 0);
        tap(48, 148);
        hw_slide("the equalizer rising", OV_TICKS, 3, 0);
        tap(240, 8);
        hw_slide("the equalizer going down", OV_TICKS, 3, 0);
        app.toast_until = 0;
        slide_to(false);
        hw_slide("the browser coming up", SLIDE_TICKS, 3, 0);
        check(hw_first_bare, "the browser coming up: the frame it begins draws neither screen (what's under it: the next)");
        tap(240, BAR_Y + 14);
        hw_slide("the settings rising", OV_TICKS, 3, 0);
        tap(240, 8);
        hw_slide("the settings going down", OV_TICKS, 3, 0);
        // a page of the settings pushing the top page out, and back; a setting's choices
        tap(240, BAR_Y + 14);
        run(OV_TICKS + 4);
        tap(100, SET_Y + 3 * SET_H + 10);
        hw_slide("the Player page pushing the top page out", TAB_TICKS, 3, 0);
        tap(100, SET_Y + 0 * SET_H + 10);
        hw_slide("a setting's choices rising", OV_TICKS, 3, 0);
        tap(20, 180);
        hw_slide("a setting's choices going down", OV_TICKS, 3, 0);
        tap(20, 8);
        hw_slide("the Player page going back out", TAB_TICKS, 3, 0);
        run(4);
        tap(100, SET_Y + 4 * SET_H + 10);       // Theme
        run(TAB_TICKS + 4);
        tap(THEME_CHIP_X + 20, THEME_PRESETS_Y + 10);
        hw_slide("the presets rising out of their button", OV_TICKS, 3, 0);
        press(KEY_B);
        hw_slide("the presets going back", OV_TICKS, 3, 0);
        tap(THEME_CHIP_X + 20, THEME_PRIDE_Y + 10);
        hw_slide("the pride flags rising out of their button", OV_TICKS, 3, 0);
        press(KEY_B);
        hw_slide("the pride flags going back", OV_TICKS, 3, 0);
        tap(20, 8);
        run(TAB_TICKS + 4);
        press(KEY_B);
        run(OV_TICKS + 4);
        // dropdowns: the sort's, the sleep timer's
        tap(176, BAR_Y + 14);
        hw_slide("the sort's choices rising", OV_TICKS, 3, 0);
        tap(20, LIST_Y + 8);
        hw_slide("the sort's choices going down", OV_TICKS, 3, 0);
        slide_to(true);
        run(SLIDE_TICKS + 4);
        tap((SLEEP_X0 + SLEEP_X1) / 2, 148);
        hw_slide("the sleep timer's choices rising", OV_TICKS, 3, 0);
        press(KEY_B);
        hw_slide("the sleep timer's choices going down", OV_TICKS, 3, 0);
        slide_to(false);
        run(SLIDE_TICKS + 4);
        app.toast_until = 0;
        tap(100, 10);
        hw_slide("the lists sideways (albums from the right)", TAB_TICKS, 3, 0);
        tap(20, 10);
        hw_slide("the lists sideways (artists from the left)", TAB_TICKS, 3, 0);
        // the same slide begun again before it ends: the layer drawn anew
        tap(100, 10);
        run(5);
        tap(20, 10);
        hw_slide("the lists sideways, again before the end", TAB_TICKS, 4, 0);
        // the search's keyboard (no results with it): by the hardware, the top
        // screen not drawn again
        app.query[0] = 0;
        tap(240, 10);
        for (int i = 0; i < 60 && app.tab_anim > 0; i++)
            run(1);
        {
            uint32_t top_from = perf_logged;
            check(app.tab == TAB_SEARCH && app.kb_up && app.n_items == 0, "(the search, nothing typed)");
            hw_slide("the keyboard rising", KB_TICKS, 3, 0);
            press(KEY_B);
            hw_slide("the keyboard going down", KB_TICKS, 3, 0);
            int tw = top_wholes_since(top_from);
            printf("the keyboard up and down: the top screen drawn whole %d times\n", tw);
            check(tw <= 1 && screen_like_whole(SCREEN_TOP), "the keyboard up and down: the top screen as it was");
            run(4);
        }
        tap(20, 10);
        run(TAB_TICKS + 4);
        {
            // tabs by hand (keys): the top screen stays as it is
            check(app.tab == TAB_ARTIST && !app.player_mode && app.overlay == OV_NONE, "(the browser, Artists)");
            run(30);
            uint32_t from = perf_logged;
            press(KEY_RIGHT);
            run(TAB_TICKS + 4);
            press(KEY_RIGHT);
            run(TAB_TICKS + 4);
            press(KEY_LEFT);
            run(TAB_TICKS + 4);
            press(KEY_LEFT);
            run(TAB_TICKS + 4);
            int tw = top_wholes_since(from);
            printf("tabs by hand: the top screen drawn whole %d times\n", tw);
            check(app.tab == TAB_ARTIST && tw <= 1 && screen_like_whole(SCREEN_TOP),
                  "tabs by hand: the top screen stays as it is (not drawn again), like whole");
        }
        {
            // a key tapped: lit, held and let go drawn only where it is (the
            // query changing asks for the rest), like whole
            app.query[0] = 0;
            tap(240, 10);
            for (int i = 0; i < 120 && !kb_ready(); i++)
                run(1);
            run(10);
            int kx, ky, unlike = 0;
            check(kb_ready() && key_pos('e', K_CHAR, &kx, &ky), "(the keyboard up)");
            uint32_t from = perf_logged;
            sim_set_touch(kx, ky);
            for (int i = 0; i < 6; i++)
            {
                if (i == 0)
                    tick_down(KEY_TOUCH);
                else
                    tick(KEY_TOUCH);
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[SCREEN_BOTTOM])
                    unlike += !bottom_like_whole_keep();
            }
            int wb = bottom_wholes_since(from), wt = top_wholes_since(from);
            uint32_t up_from = perf_logged;
            for (int i = 0; i < 30; i++)
            {
                tick(0);
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[SCREEN_BOTTOM])
                    unlike += !bottom_like_whole_keep();
            }
            // let go: the first letter, the results coming up on the top
            // screen (not the bottom: drawn only the query and the key)
            int up_wb = bottom_wholes_since(up_from), up_wt = top_wholes_since(up_from);
            printf("the first letter: the results up with the bottom drawn whole %d times, the top %d\n", up_wb, up_wt);
            check(up_wb == 0 && up_wt >= 2 && app.sheet_t == SHEET_TICKS,
                  "the first letter: the results come up on the top screen, the bottom not drawn whole");
            printf("a key held: the bottom drawn whole %d times, the top %d; %d unlike whole\n", wb, wt, unlike);
            check(wb == 0 && wt == 0 && unlike == 0 && strcmp(app.query, "e") == 0,
                  "a key tapped: only it drawn while held, then the query; like whole");
            // more letters and ⌫: the results on the top screen, on the
            // bottom only the key and the query's box
            from = perf_logged;
            unlike = 0;
            int bx, by;
            check(key_pos('v', K_CHAR, &kx, &ky) && key_pos(0, K_BACK, &bx, &by), "(v and ⌫)");
            int at[3][2] = { { kx, ky }, { bx, by }, { kx, ky } };
            for (int k = 0; k < 3; k++)
            {
                sim_set_touch(at[k][0], at[k][1]);
                for (int i = 0; i < 20; i++)
                {
                    if (i == 0)
                        tick_down(KEY_TOUCH);
                    else
                        tick(i < 4 ? KEY_TOUCH : 0);
                    if (perf_log[(perf_logged - 1) % PERF_LOG].draw[SCREEN_BOTTOM])
                        unlike += !bottom_like_whole_keep();
                }
            }
            wb = bottom_wholes_since(from);
            wt = top_wholes_since(from);
            printf("ev, ⌫, v typed: the bottom drawn whole %d times, the top %d; %d unlike whole\n", wb, wt, unlike);
            check(wb == 0 && wt >= 3 && unlike == 0 && strcmp(app.query, "ev") == 0,
                  "letters and ⌫: the bottom only where the key and the query are; like whole");
            // another input method: the keys pushed out and in on the bottom
            // screen; the top only drawn again for the results (once)
            int ix, iy;
            check(key_pos(0, K_IM, &ix, &iy), "(the input method key)");
            from = perf_logged;
            int im_was = app.im;
            unlike = 0;
            sim_set_touch(ix, iy);
            for (int i = 0; i < IM_TICKS + 20; i++)
            {
                if (i == 0)
                    tick_down(KEY_TOUCH);
                else
                    tick(i < 4 ? KEY_TOUCH : 0);
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[SCREEN_TOP])
                    unlike += !top_like_whole_keep();
            }
            wt = top_wholes_since(from);
            printf("another input method: the top drawn whole %d times; %d unlike whole\n", wt, unlike);
            check(app.im != im_was && wt <= 2 && unlike == 0,
                  "another input method: the keys move on the bottom screen, the top drawn once for the results");
            im_switch(im_was);
            run(IM_TICKS + 4);
            tap(240, FIELD_Y + 10);
            run(10);
            press(KEY_B);
            run(KB_TICKS + 4);
        }
        tap(20, 10);
        run(TAB_TICKS + 4);
        // a slide turning back: the browser going down, then up again
        slide_to(true);
        run(8);
        slide_to(false);
        hw_slide("the browser turning back up", 8, 4, 0);
        // the hardware's slides off: all drawn the usual way (as before)
        ui_hw_slides_off = true;
        slide_to(true);
        uint32_t from = perf_logged;
        run(SLIDE_TICKS);
        int wholes = bottom_wholes_since(from);
        ui_hw_slides_off = false;
        run(4);
        printf("the browser going down the usual way: the bottom drawn whole %d times\n", wholes);
    }
    {
        // the browser sliding up and down again (the top screen's background
        // fading out to the plain color and in again): as drawn whole after
        for (int way = 0; way < 2; way++)
        {
            slide_to(way == 1);
            run(SLIDE_TICKS + 2);
        }
        check(app.player_mode && screen_like_whole(SCREEN_TOP), "the browser up and down: the top screen as drawn whole");
        run(4);     // (that asked for both screens whole)
    }
    {
        // the time jumps: the progress bar glides there, briefly, easing out;
        // drawn in parts (only where it moved, and the times), like whole.
        // In the player (a seek to the middle, back to the start), on the
        // top screen in browse mode (the same), another song in the player
        // (from the middle of one).
        const char *what[3] = { "in the player", "in browse mode", "to another song" };
        for (int k = 0; k < 6; k++)
        {
            int way = k / 2;
            if (k == 2)
            {
                slide_to(false);
                run(SLIDE_TICKS + 30);
            }
            if (k == 4)
            {
                slide_to(true);
                run(SLIDE_TICKS + 30);
            }
            // (not over a 10 s redraw)
            while (app.frame % 300 > 300 - BAR_TICKS - 30)
                run(1);
            uint32_t dur = player_duration_ms();
            if (k == 5)
                tap(178, 100);
            else
                player_seek_ms(k % 2 == 0 ? dur / 2 : 0);
            if (k == 4)
            {
                run(BAR_TICKS + 30);
                continue;       // (the middle: from there)
            }
            uint32_t from_f = app.bar_f, from = perf_logged, prev = app.bar_f;
            int steps = 0, back = 0, unlike = 0, drawn = 0;
            Screen s = app.player_mode ? SCREEN_BOTTOM : SCREEN_TOP;
            for (int i = 0; i < BAR_TICKS + 4; i++)
            {
                // (what makes the time jump takes a long frame: reading from
                // there, opening the song)
                if (i == 0)
                    vblank_count += 8;
                tick(0);
                if (i < BAR_TICKS && perf_log[(perf_logged - 1) % PERF_LOG].draw[s])
                    drawn++;
                uint32_t f = app.bar_f;
                if (f != prev)
                {
                    steps++;
                    back += (f > prev) != (from_f < f) && i < BAR_TICKS - 1;
                }
                prev = f;
                // (when it was drawn: the screens take turns)
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[s])
                    unlike += s == SCREEN_BOTTOM ? !bottom_like_whole_keep() : !top_like_whole_keep();
            }
            uint32_t pos = player_position_smooth_ms();
            dur = player_duration_ms();
            uint32_t target = (uint32_t)(((uint64_t)pos << 20) / dur);
            int wholes = s == SCREEN_BOTTOM ? bottom_wholes_since(from) : top_wholes_since(from);
            printf("the bar glides %s (%u to %u of %u): %d steps, %d back, %d unlike whole, drawn whole %d times, "
                   "its screen drawn in %d of its %d frames\n", what[way], (unsigned)from_f, (unsigned)app.bar_f, BAR_ONE,
                   steps, back, unlike, wholes, drawn, BAR_TICKS);
            char m[200];
            snprintf(m, sizeof(m), "the bar glides %s (%s), after a long frame: a step each frame, its screen drawn "
                     "each, one way, then where the time is; in parts like whole", what[way], k % 2 == 0 ? "on" : "back");
            check(app.bar_f == target && from_f != target && steps >= BAR_TICKS - 1 && drawn >= BAR_TICKS - 1
                  && back == 0 && unlike == 0 && (way == 2 || wholes == 0), m);
        }
    }

    {
        // the seek knob dragged along the bar, and let go: only the bar and
        // the times drawn again (the knob growing and shrinking too), like
        // whole; the top screen not at all
        check(app.player_mode && app.slide == SLIDE_TICKS && player_path() != NULL, "(the player, a song)");
        // (from its start: the song goes on meanwhile; not over a 10 s redraw
        // (app.frame: 30 a second), waited for that first: the song could
        // end meanwhile)
        run(90);
        while (app.frame % 300 != 300 - 43)       // (then 47 more: 4)
            run(1);
        player_seek_ms(0);
        run(94);
        int unlike = 0, frames = 0, wb = 0, wt = 0, counted = 0;
        sim_set_touch(40, 41);
        for (int i = 0; i < 60 + KNOB_TICKS + 30; i++)
        {
            if (i < KNOB_TICKS + 60)
            {
                int x = i < KNOB_TICKS ? 40 : 40 + (200 - 40) * (i - KNOB_TICKS) / 60;
                sim_set_touch(x, 41);
                if (i == 0)
                    tick_down(KEY_TOUCH);
                else
                    tick(KEY_TOUCH);
            }
            else
                tick(0);
            frames++;
            const PerfLog *l = &perf_log[(perf_logged - 1) % PERF_LOG];
            if (l->events & PERF_EV_PLAY)
                counted = 4;        // (a play counted: its numbers drawn again, whole)
            else if (counted)
                counted--;
            else
            {
                wb += l->draw[SCREEN_BOTTOM] == 255;
                wt += l->draw[SCREEN_TOP] == 255;
            }
            if (l->draw[SCREEN_BOTTOM])
                unlike += !bottom_like_whole_keep();
        }
        printf("the knob dragged: bottom drawn whole %d times, top %d times, %d unlike whole, in %d frames\n", wb, wt,
               unlike, frames);
        check(wb == 0 && wt == 0 && unlike == 0 && app.knob_t == 0,
              "the seek knob dragged and let go: only the bar and the times drawn again, like whole");
    }
    {
        // pause and play: once whole, then the button's morph only its place,
        // in the player and in the list's bar
        for (int k = 0; k < 4; k++)
        {
            if (k == 2)
            {
                slide_to(false);
                run(SLIDE_TICKS + 30);
            }
            run(30);
            uint32_t from = perf_logged;
            int unlike = 0;
            if (k < 2)
                press(KEY_A);
            else
                toggle_pause();     // (the list: A is a row)
            for (int i = 0; i < PP_TICKS + 6; i++)
            {
                tick(0);
                if (perf_log[(perf_logged - 1) % PERF_LOG].draw[SCREEN_BOTTOM])
                    unlike += !bottom_like_whole_keep();
            }
            int wb = bottom_wholes_since(from);
            printf("%s %s: the bottom drawn whole %d times, %d unlike whole\n", k % 2 ? "play" : "pause",
                   k < 2 ? "in the player" : "in the list", wb, unlike);
            check(wb <= 1 && unlike == 0 && app.pp_t == (player_state() == PLAYER_PLAYING ? PP_TICKS : 0),
                  "pause / play: the button's morph drawn only where it is, like whole");
        }
        slide_to(true);
        run(SLIDE_TICKS + 30);
    }

    {
        // a song change: the Next picture is read from the song after it as
        // the player opens that one anyway (half a second later), not opened
        // a second time in the change's frame; skipping on, not at all
        check(app.player_mode && player_path() != NULL, "(the player, a song)");
        for (int k = 0; k < 2; k++)
        {
            int skips = k == 0 ? 1 : 4;
            uint32_t from = perf_logged;
            for (int i = 0; i < skips; i++)
            {
                press(KEY_R);
                run(6);
            }
            uint32_t skipped = perf_logged;
            run(ARM_AFTER * 2 + 30);
            int thumbs = 0, with_open = 0, early = 0;
            for (uint32_t i = from; i < perf_logged; i++)
            {
                uint8_t e = perf_log[i % PERF_LOG].events;
                if (e & PERF_EV_THUMB)
                {
                    thumbs++;
                    with_open += (e & PERF_EV_OPEN) != 0;
                    early += i < skipped;
                }
            }
            int np = queue_next_pos(true);
            printf("%d song change(s): the Next picture read %d times (%d with the next song's opening, %d while skipping)\n",
                   skips, thumbs, with_open, early);
            check(thumbs == 1 && with_open == 1 && early == 0 && np >= 0 && app.thumb_track == queue_track(np),
                  "a song change: the Next picture read once, from the next song as it's opened");
        }
        // its cover read ahead meanwhile, a piece each frame: Next takes it
        // as it is (not read in the change's frame), the same as read then
        {
            int np = queue_next_pos(true);
            char path[700];
            snprintf(path, sizeof(path), "%s/%s", music_root, lib_path(queue_track(np)));
            FILE *f = fopen(path, "rb");
            DsaHeader h;
            char err[64];
            static uint16_t want[DSA_COVER_SIZE * DSA_COVER_SIZE];
            bool has = f && dsa_read_header(f, &h, err, sizeof(err)) && dsa_read_cover(f, &h, want);
            if (f)
                fclose(f);
            bool done = !player_next_cover_step(1u << 30);      // (all of it read by now)
            const uint16_t *before = player_cover();
            press(KEY_R);
            run(2);
            const uint16_t *now = player_cover();
            bool same = has && now && memcmp(now, want, sizeof(want)) == 0;
            printf("Next: its cover read ahead %s, taken %s, %s\n", done ? "all" : "not all",
                   now != before ? "as it was" : "read again", same ? "the same as read then" : "NOT the same");
            check(has && done && now != before && same,
                  "Next: the cover read ahead in the frames before, taken as it is, the same as read then");
        }
    }

    // ---- Settings › Misc › Mockup mode: the made-up library for pictures (the
    // converter's; on the test card a few short songs of it), muted, made-up
    // ratings and plays, nothing saved; off, everything as it was
    {
        if (app.player_mode)
            slide_to(false);
        bench_close();
        run(40);
        if (player_path() == NULL)
        {
            uint32_t t = 0;
            play_tracks(&t, 1, 0, false, SA_NONE);
            run(30);
        }
        uint32_t track = app_current_track();
        stats_set_rating(lib_path(track), 4);
        save_all_now();
        uint32_t lib_n = lib_track_count(), pos = player_position_ms();
        int qn = queue_count(), qpos = queue_pos(), pls = pl_count();
        PlayerState st = player_state();
        Tab tab = app.tab;
        Settings set_was = app.set;
        static char root[300], mroot[400], away[420];
        snprintf(root, sizeof(root), "%s", music_root);
        snprintf(mroot, sizeof(mroot), "%s/.dsmusic/mockup", root);
        snprintf(away, sizeof(away), "%s.away", mroot);
        // the files (nothing may change them meanwhile)
        static char files[3][700];
        static uint8_t was[3][1 << 16], now[3][1 << 16];
        long was_n[3], now_n[3];
        snprintf(files[0], sizeof(files[0]), "%s/state.bin", out_dir);
        snprintf(files[1], sizeof(files[1]), "%s/stats.bin", out_dir);
        snprintf(files[2], sizeof(files[2]), "%s/eq.bin", out_dir);
#define READ_ALL(buf, n)                                                         \
        for (int i = 0; i < 3; i++)                                              \
        {                                                                        \
            FILE *f = fopen(files[i], "rb");                                     \
            n[i] = f ? (long)fread(buf[i], 1, sizeof(buf[i]), f) : -1;           \
            if (f)                                                               \
                fclose(f);                                                       \
        }
        bool files_same = true;
#define FILES_SAME()                                                             \
        do                                                                       \
        {                                                                        \
            READ_ALL(now, now_n);                                                \
            files_same = true;                                                   \
            for (int i = 0; i < 3; i++)                                          \
                files_same &= was_n[i] == now_n[i] && (was_n[i] <= 0 || memcmp(was[i], now[i], was_n[i]) == 0); \
        } while (0)

        tap(240, BAR_Y + 14);
        run(20);
        set_open_page(PAGE_MISC);
        run(20);
        shot("13w_misc_mockup");
        tap(100, SET_Y + 2 * SET_H + 10);
        run(20);
        check(app.mockup && saves_frozen && strcmp(music_root, mroot) == 0 && lib_track_count() == 6 && lib_n != 6,
              "Mockup mode: the made-up library (the music folder's .dsmusic/mockup)");
        // (everything was saved just before it: from here on nothing is written)
        READ_ALL(was, was_n);
        check(app.overlay == OV_NONE && !app.player_mode && app.tab == TAB_ARTIST && find_row("Nightglass") >= 0
              && strcmp(app.toast, txt(S_MOCKUP_ON)) == 0, "the settings closed, its artists, a toast says so");
        check(queue_count() == 0 && player_state() == PLAYER_IDLE && pl_count() == 2, "nothing playing, its own playlists");
        int rated = 0, played = 0;
        static char made_up[300];       // a song with a made-up rating: gone after
        for (uint32_t t = 0; t < lib_track_count(); t++)
        {
            rated += stats_rating(lib_path(t)) != STATS_UNRATED;
            played += stats_plays(lib_path(t)) > 0;
            if (!made_up[0] && stats_rating(lib_path(t)) != STATS_UNRATED)
                snprintf(made_up, sizeof(made_up), "%s", lib_path(t));
        }
        check(lib_find_path("Nightglass/Afterglow Arcade/01 Neon Rain.dsa") != LIB_NONE,
              "its artists' folders right in it (no Bandcamp folder)");
        check(rated > 0 && rated < 6 && played > 0, "made-up ratings and plays (not all of them)");
        {
            uint32_t t = 0;
            play_tracks(&t, 1, 0, false, SA_NONE);
            run(60);
        }
        check(player_state() == PLAYER_PLAYING && player_muted(), "a song plays, muted");
        slide_to(true);
        run(60);
        shot("13x_mockup_player");
        slide_to(false);
        run(40);
        // nothing written meanwhile, its music folder not changed
        save_now();
        stats_save();
        FILES_SAME();
        check(files_same, "nothing saved meanwhile (state, plays, equalizer)");
        tap(240, BAR_Y + 14);
        run(20);
        set_open_page(PAGE_BROWSING);
        run(20);
        tap(100, SET_Y + 2 * SET_H + 10);
        run(4);
        check(!app.picking && strcmp(app.toast, txt(S_MOCKUP_NOT_NOW)) == 0, "the music folder can't be changed meanwhile");
        app.set.scroll_all ^= 1;        // a setting changed meanwhile
        // off: everything as it was
        set_open_page(PAGE_MISC);
        run(20);
        check(app.mockup && app.set_shown == PAGE_MISC, "Misc again, still on (its row shows app.mockup)");
        tap(100, SET_Y + 2 * SET_H + 10);
        run(30);
        check(!app.mockup && !saves_frozen && strcmp(music_root, root) == 0 && lib_track_count() == lib_n
              && strcmp(app.toast, txt(S_MOCKUP_OFF)) == 0 && app.overlay == OV_NONE,
              "off: the library as before, the settings closed, a toast says so");
        check(app_current_track() == track && queue_count() == qn && queue_pos() == qpos && player_state() == st
              && abs((int)player_position_ms() - (int)pos) < 3000 && app.tab == tab && !player_muted(),
              "the queue, the song where it was, playing or paused, the tab, not muted");
        check(memcmp(&app.set, &set_was, sizeof(Settings)) == 0, "the settings as they were");
        check(stats_rating(lib_path(track)) == 4 && pl_count() == pls
              && made_up[0] && stats_rating(made_up) == STATS_UNRATED && stats_plays(made_up) == 0,
              "its own ratings and playlists again, the made-up ones gone");
        FILES_SAME();
        check(files_same, "the files still as they were");
        // none on the card: says so, stays off
        check(rename(mroot, away) == 0, "(the mockup library away)");
        tap(240, BAR_Y + 14);
        run(20);
        set_open_page(PAGE_MISC);
        run(20);
        tap(100, SET_Y + 2 * SET_H + 10);
        run(4);
        check(!app.mockup && !saves_frozen && strcmp(app.toast, txt(S_MOCKUP_NONE)) == 0 && lib_track_count() == lib_n,
              "no mockup library: a toast says to make it, nothing changes");
        check(rename(away, mroot) == 0, "(back)");
        bench_close();
        run(30);
#undef READ_ALL
#undef FILES_SAME
    }

    if (toast_warnings)
        printf("%d toast(s) longer than their box: they scroll (see the warnings)\n", toast_warnings);
    printf("%s\n", failures ? "SOME CHECKS FAILED" : "all checks passed");
    return failures != 0;
}
