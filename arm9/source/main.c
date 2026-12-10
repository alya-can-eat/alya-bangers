// SPDX-License-Identifier: GPL-3.0-or-later
//
// dsplayer: browse the library by artist, album, title or folder on the
// bottom screen, see what plays on the top screen.

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>

#include <fat.h>
#include <nds.h>

#include "app.h"
#include "bench.h"
#include "boot.h"
#include "debug.h"
#include "default_cover.h"
#include "eq.h"
#include "eqprof.h"
#include "font.h"
#include "ipc.h"
#include "keyboard.h"
#include "perf.h"
#include "player.h"
#include "playlist.h"
#include "pride.h"
#include "queue.h"
#include "smart.h"
#include "stats.h"
#include "util.h"

#define TAP_SLOP        6       // pixels a tap may move
#define HOLD_TICKS      30      // 0.5 s at 60 Hz: hold for the row menu / to lift a queue row
#define TOAST_FRAMES    60      // 2 s at 30 fps
#define SAVE_DELAY      120     // ticks after a change before the state is written
#define SAVE_EVERY      (30 * 60)
#define LAUNCH_FADE     40      // vblanks: the music and the screens fade out, then the launcher starts
#define HOLD_START      60      // START held this long (1 s) starts it (Settings › Misc)
#define HOLD_SELECT     45      // SELECT held this long shows or hides the debug screen (Settings › Misc)

App app;

static char music_root[256];        // the music folder in use, "" none found
static int item_cap;
static uint32_t *tracks_buf;
static int tracks_cap;
volatile uint32_t vblank_count;    // counted in the vblank interrupt: real time
static uint32_t ticks;              // vblanks (60 per second) at the start of this loop
static uint32_t last_vblank;
static bool redraw = true;
// Only the bottom screen changed (all of it): the top isn't drawn again for it.
static bool redraw_b;
// Only the top screen (the search results on it).
static bool redraw_t;
// The browser and the player slid on: the top screen drawn again, but for the
// clock's strip while they slide (app_tick).
static bool slid_top;
// The bottom screen drawn before the top one (a slide by the hardware begins
// or ends: it shows with what's under it).
static bool bottom_first;
static bool bar_gliding;        // the progress bar glides: its screen drawn each frame
// The frame's end for what can wait (reading ahead, the equalizer, saving
// the debug data): app_tick.
static uint32_t frame_deadline;
// Only these parts of a screen changed: drawn again cut to them, if nothing
// else asks for more (up to CHANGED_MAX each; more, and they're joined).
#define CHANGED_MAX 3
static UiRect changed[2][CHANGED_MAX];
static int changed_n[2];

static int rect_area(int x0, int y0, int x1, int y1)
{
    return (x1 - x0) * (y1 - y0);
}

static void mark_changed(Screen s, int x0, int y0, int x1, int y1)
{
    x0 = x0 < 0 ? 0 : x0 & ~1;
    x1 = x1 > SCREEN_W ? SCREEN_W : (x1 + 1) & ~1;
    y0 = y0 < 0 ? 0 : y0;
    y1 = y1 > SCREEN_H ? SCREEN_H : y1;
    if (x1 <= x0 || y1 <= y0)
        return;
    // joined with one where that draws nothing more (in it, or a neighbour as
    // wide or as high); when there's no room left, with the one that adds least
    int best = -1, best_more = 0;
    for (int i = 0; i < changed_n[s]; i++)
    {
        UiRect *r = &changed[s][i];
        int ux0 = x0 < r->x0 ? x0 : r->x0, uy0 = y0 < r->y0 ? y0 : r->y0;
        int ux1 = x1 > r->x1 ? x1 : r->x1, uy1 = y1 > r->y1 ? y1 : r->y1;
        int more = rect_area(ux0, uy0, ux1, uy1) - rect_area(r->x0, r->y0, r->x1, r->y1) - rect_area(x0, y0, x1, y1);
        if (best < 0 || more < best_more)
        {
            best = i;
            best_more = more;
        }
    }
    if (best >= 0 && (best_more <= 0 || changed_n[s] == CHANGED_MAX))
    {
        UiRect *r = &changed[s][best];
        r->x0 = x0 < r->x0 ? x0 : r->x0;
        r->y0 = y0 < r->y0 ? y0 : r->y0;
        r->x1 = x1 > r->x1 ? x1 : r->x1;
        r->y1 = y1 > r->y1 ? y1 : r->y1;
        return;
    }
    changed[s][changed_n[s]++] = (UiRect){ (int16_t)x0, (int16_t)y0, (int16_t)x1, (int16_t)y1 };
}
static uint32_t save_at, last_save;
static uint32_t stats_save_at;
static uint32_t song_starts;        // songs opened or restarted: each is a new listen
static bool lid_closed, paused_by_lid;
static int lid_fade, lid_fade_in = LID_IN;

static void music_switch(const char *dir);
static void mockup_set(bool on);
static void launch_start(void);
static void lang_keys(uint32_t rep, uint32_t down);
static void lang_tap(int x, int y);
static void lang_page_open(void);

const char *app_music_root(void)
{
    return music_root;
}

// ------------------------------------------------------------------ helpers

__attribute__((format(printf, 1, 2)))
static void toast(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(app.toast, sizeof(app.toast), fmt, ap);
    va_end(ap);
    utf8_trim_partial(app.toast);
    // longer than its box (a name in it): it scrolls through once from the
    // start, waiting a second first, and stays until the end has been seen
    int over = font_text_width(app.toast) - TOAST_W;
    app.toast_from = app.frame;
    app.toast_until = app.frame + (over > 0 ? TOAST_FRAMES / 2 + over + TOAST_FRAMES / 2 : TOAST_FRAMES);
    redraw = true;
}

static void touch_state(void)
{
    save_at = ticks + SAVE_DELAY;
}

// Ratings and plays: saved a second after the last change.
static void touch_stats(void)
{
    stats_save_at = ticks + 60;
    redraw = true;
}

// Give the playing song 0..5 stars.
static void rate_current(int stars)
{
    uint32_t t = app_current_track();
    if (t == LIB_NONE)
        return;
    stats_set_rating(lib_path(t), stars < 0 ? 0 : (stars > 5 ? 5 : stars));
    touch_stats();
}

// Shuffle by rating: each star doubles the weight. Unrated songs count as
// 3 stars, so they don't get buried: 5 stars come up 4x as often, 1 star 1/4.
static uint32_t rating_weight(uint32_t t)
{
    static const uint8_t w[6] = { 1, 2, 4, 8, 16, 32 };
    int r = stats_rating(lib_path(t));
    if (r == STATS_UNRATED)
        r = lib_tag(t, "~#rating") ? app_song_rating(t) : 3;
    return w[r < 0 ? 0 : (r > 5 ? 5 : r)];
}

// Shuffle by album: a song's album and its place in it.
static uint32_t track_album(uint32_t t)
{
    return lib_track(t)->album;
}

static uint32_t track_order(uint32_t t)
{
    const LibTrack *x = lib_track(t);
    return (uint32_t)x->disc * 10000u + x->track;
}

static void apply_weighting(void)
{
    queue_set_weight_fn(app.set.shuffle_weighted ? rating_weight : NULL);
    queue_set_album_fn(track_album, track_order);
}

// Shuffle: off, songs, albums, round (its icon says which); albums only if
// some album has more than one song in the queue, else off and songs.
static void shuffle_cycle(void)
{
    int shown = queue_shuffle_shown();
    queue_set_shuffle_mode(shown == SHUFFLE_OFF ? SHUFFLE_SONGS
                           : shown == SHUFFLE_SONGS && queue_has_albums() ? SHUFFLE_ALBUMS : SHUFFLE_OFF);
    app.thumb_track = LIB_NONE;     // the next song shown may be another
    touch_state();
}

// A song counts as played once it has been listened to for half its length
// or 4 minutes, whichever comes first, like Last.fm. Listening time, not the
// position: seeking ahead doesn't count. Once per listen.
static void count_plays(uint32_t elapsed)
{
    static uint32_t session = 0xFFFFFFFFu, heard;
    static bool counted;
    if (session != song_starts)
    {
        session = song_starts;
        heard = 0;
        counted = false;
    }
    if (counted || player_state() != PLAYER_PLAYING)
        return;
    heard += elapsed;
    uint32_t dur = player_duration_ms(), need = dur / 2 < 240000 ? dur / 2 : 240000;
    uint32_t t = app_current_track();
    if (need && (uint64_t)heard * 1000 / 60 >= need && t != LIB_NONE)
    {
        counted = true;
        stats_count_play(lib_path(t), (uint32_t)time(NULL));
        touch_stats();
        perf_event(PERF_EV_PLAY);
    }
}

static void full_path(char *out, int size, uint32_t track)
{
    snprintf(out, size, "%s/%s", music_root, lib_path(track));
}

static DdKind dd_open(void);

// The list fills the bottom screen and nothing lies over it (the top screen
// doesn't show it: no search sheet). Then a change to it is the bottom's alone.
static bool list_in_view(void)
{
    return !app.player_mode && app.slide == 0 && app.overlay == OV_NONE && app.ov_vis == OV_NONE
           && app.tab != TAB_SEARCH && dd_open() == DD_NONE && app.pl_drag_from < 0 && app.debug_at != DEBUG_BOTTOM;
}

// A list that scrolls, shown and holding still (nothing sliding, nothing
// over it): the browser's, the search results (under the filters, or on the
// top screen while typing), the queue. Moving in it draws only the rows
// that changed; scrolling moves its rows' pixels (the stripes go with them)
// and draws only the rows that came in (sync_lists).
typedef enum { LV_NONE, LV_LIST, LV_SEARCH, LV_SHEET, LV_QUEUE } ListId;
typedef struct {
    ListId id;
    Screen s;
    int y0, y1, rows;           // its rows' band (the sheet's last row cut by the screen's edge)
    int x1;                     // what moves: 0..x1 - 1; a scroll bar right of it if bar
    bool bar;
    int scroll, sel, vis;       // its first row shown, the selection, the highlight (pixels under y0)
    bool hl;                    // the highlight shown
} ListView;

static bool list_view(ListView *v)
{
    *v = (ListView){ LV_NONE };
    if (app.overlay == OV_QUEUE && app.ov_vis == OV_QUEUE && app.ov_t == OV_TICKS && app.q_drag_from < 0
        && app.debug_at != DEBUG_BOTTOM)
    {
        *v = (ListView){ LV_QUEUE, SCREEN_BOTTOM, 20, 20 + ROWS * ROW_H, ROWS, SCROLL_X, true,
                         app.q_scroll, app.q_sel, app.q_vis, app.q_sel >= 0 && app.q_sel < queue_count() };
        return true;
    }
    if (list_in_view())
    {
        *v = (ListView){ LV_LIST, SCREEN_BOTTOM, LIST_Y, LIST_Y + ROWS * ROW_H, ROWS, SCROLL_X, true,
                         app.scroll, app.sel, app.sel_vis, true };
        return true;
    }
    if (app.player_mode || app.slide != 0 || app.overlay != OV_NONE || app.ov_vis != OV_NONE || app.tab != TAB_SEARCH
        || dd_open() != DD_NONE)
        return false;
    if (app.kb_t == 0 && !app.kb_up && app.debug_at != DEBUG_BOTTOM)
        *v = (ListView){ LV_SEARCH, SCREEN_BOTTOM, SEARCH_LIST_Y, SEARCH_LIST_Y + SEARCH_ROWS * ROW_H, SEARCH_ROWS,
                         SCROLL_X, true, app.scroll, app.sel, app.sel_vis, true };
    else if (app.kb_t == KB_TICKS && app.kb_up && app.sheet_t == SHEET_TICKS && app.debug_at != DEBUG_TOP)
        *v = (ListView){ LV_SHEET, SCREEN_TOP, SHEET_Y, SCREEN_H, SHEET_ROWS, SCREEN_W, false,
                         app.scroll, app.sel, app.sel_vis, app.sel_on };
    return v->id != LV_NONE;
}

// The list as the pixels have it, or will once what's marked changed is
// drawn again; and, on each screen, rows moved there still to be copied.
static struct {
    ListId id;
    int scroll, sel, vis;
    bool hl;
} lv_drawn;
static UiRect moved[2];

// Marks the rows of a list's band from y (pixels under its top) to y + h.
static void list_rows_changed(const ListView *v, int y, int h)
{
    int a = v->y0 + y, b = v->y0 + y + h;
    mark_changed(v->s, 0, a < v->y0 ? v->y0 : a, v->x1, b > v->y1 ? v->y1 : b);
}

// The list shown against what its pixels have: scrolled, its rows are moved
// and only what that doesn't make right is drawn again (the rows that came
// in, the scroll bar, where the highlight was and is); the selection or the
// highlight moved, only their rows. Once a frame, before drawing.
static void sync_lists(void)
{
    ListView v;
    if (!list_view(&v) || v.id != lv_drawn.id)
    {
        lv_drawn.id = LV_NONE;      // (a list newly shown is drawn whole: it starts then)
        return;
    }
    int d = v.scroll - lv_drawn.scroll;
    if (d != 0)
    {
        bool whole = v.s == SCREEN_TOP ? redraw || redraw_t
                                       : redraw || redraw_b || app.frame < app.toast_until || app.tab_anim > 0;
        if (whole || d >= v.rows || -d >= v.rows)
        {
            // far, or drawn whole anyway
            if (v.s == SCREEN_TOP)
                redraw_t = true;
            else
                redraw_b = true;
            lv_drawn.id = LV_NONE;
            return;
        }
        int dy = -d * ROW_H;
        gfx_shift(gfx_canvas(v.s), 0, v.y0, v.x1, v.y1, dy);
        perf_event(PERF_EV_SHIFT);
        ui_shifted(v.s, 0, v.y0, v.x1, v.y1, dy);
        UiRect *m = &moved[v.s];
        if (m->y1 > m->y0)
        {
            m->x0 = 0;
            m->x1 = (int16_t)(v.x1 > m->x1 ? v.x1 : m->x1);
            m->y0 = (int16_t)(v.y0 < m->y0 ? v.y0 : m->y0);
            m->y1 = (int16_t)(v.y1 > m->y1 ? v.y1 : m->y1);
        }
        else
            *m = (UiRect){ 0, (int16_t)v.y0, (int16_t)v.x1, (int16_t)v.y1 };
        // what was still to be drawn again moved too: there and where it was
        int n = changed_n[v.s];
        UiRect was[CHANGED_MAX];
        memcpy(was, changed[v.s], sizeof(was));
        changed_n[v.s] = 0;
        for (int i = 0; i < n; i++)
        {
            UiRect r = was[i];
            if (r.y1 > v.y0 && r.y0 < v.y1)
            {
                int a = r.y0 + dy, b = r.y1 + dy;
                r.y0 = (int16_t)(a < r.y0 ? (a < v.y0 ? v.y0 : a) : r.y0);
                r.y1 = (int16_t)(b > r.y1 ? (b > v.y1 ? v.y1 : b) : r.y1);
            }
            mark_changed(v.s, r.x0, r.y0, r.x1, r.y1);
        }
        if (dy < 0)
            mark_changed(v.s, 0, v.y1 + dy, v.x1, v.y1);
        else
            mark_changed(v.s, 0, v.y0, v.x1, v.y0 + dy);
        if (v.bar)
            mark_changed(v.s, app.scroll_drag ? LETTER_X : SCROLL_X, v.y0, SCREEN_W, v.y1);   // the bar (its letter)
        lv_drawn.scroll = v.scroll;
        lv_drawn.vis += dy;
        list_rows_changed(&v, lv_drawn.vis, ROW_H);         // where the highlight was
        list_rows_changed(&v, v.vis, ROW_H);                // and is
    }
    if (v.vis != lv_drawn.vis || v.sel != lv_drawn.sel || v.hl != lv_drawn.hl)
    {
        // the highlight's way (it glides) and the two rows' texts
        int a = v.vis < lv_drawn.vis ? v.vis : lv_drawn.vis, b = v.vis < lv_drawn.vis ? lv_drawn.vis : v.vis;
        list_rows_changed(&v, a, b - a + ROW_H);
        list_rows_changed(&v, (lv_drawn.sel - v.scroll) * ROW_H, ROW_H);
        list_rows_changed(&v, (v.sel - v.scroll) * ROW_H, ROW_H);
        lv_drawn.vis = v.vis;
        lv_drawn.sel = v.sel;
        lv_drawn.hl = v.hl;
    }
}

// Screen s was drawn whole: a list on it is as it is now.
static void lists_drawn_whole(Screen s)
{
    ListView v;
    if (list_view(&v) && v.s == s)
    {
        lv_drawn.id = v.id;
        lv_drawn.scroll = v.scroll;
        lv_drawn.sel = v.sel;
        lv_drawn.vis = v.vis;
        lv_drawn.hl = v.hl;
    }
}

static void select_index(int i)
{
    if (i >= app.n_items) i = app.n_items - 1;
    if (i < 0) i = 0;
    if (i != app.sel)
        app.sel_frame = app.frame;
    app.sel = i;
    if (app.sel < app.scroll)
        app.scroll = app.sel;
    int rows = list_rows();
    if (app.sel >= app.scroll + rows)
        app.scroll = app.sel - rows + 1;
    int max_scroll = app.n_items > rows ? app.n_items - rows : 0;
    if (app.scroll > max_scroll) app.scroll = max_scroll;
    if (app.scroll < 0) app.scroll = 0;
    ListView v;
    if (!list_view(&v) || v.id == LV_QUEUE)
        redraw = true;
    // (a list shown: sync_lists draws what changed)
}

uint8_t *app_sort_of(int slot)
{
    return slot == SLOT_PLAYLIST ? &app.set.pl_sort : &app.set.sort[slot < SORT_SLOTS ? slot : 0];
}

// A playlist's songs sorted for showing: 1 name A→Z, 2 Z→A, 3 year old→new.
static int pl_sort_mode;
static int cmp_pl_songs(const void *pa, const void *pb)
{
    const LibTrack *a = lib_track(((const Item *)pa)->id), *b = lib_track(((const Item *)pb)->id);
    if (pl_sort_mode == 3 && a->year != b->year)
        return a->year < b->year ? -1 : 1;
    if (a->title_sort != b->title_sort)
        return (a->title_sort < b->title_sort ? -1 : 1) * (pl_sort_mode == 2 ? -1 : 1);
    return ((const Item *)pa)->id < ((const Item *)pb)->id ? -1 : 1;
}

static void rebuild_list(void)
{
    redraw = true;                  // another list (even with the same rows selected and shown)
    app.n_items = 0;
    if (!lib_loaded())
        return;
    int slot = ui_sort_slot();
    if (*app_sort_of(slot) >= ui_sort_option_count(slot))
        *app_sort_of(slot) = 0;     // an option that's gone (saved by an older version)
    int sort = *app_sort_of(slot);
    switch (app.tab)
    {
    case TAB_ARTIST:
        app.n_items = lib_list_artists(app.items, sort);
        break;
    case TAB_ALBUM:
        app.n_items = lib_list_albums(app.items, app.artist, sort);
        break;
    case TAB_TITLE:
        app.n_items = lib_list_tracks(app.items, app.artist, app.album, sort, app.album != LIB_NONE);
        break;
    case TAB_FOLDER:
    {
        int n = 0;
        uint32_t smart[SMART_MAX];
        int n_smart = smart_lists(smart, NULL, SMART_MAX);
        if (app.pl >= pl_count())
            app.pl = pl_count() || n_smart ? PL_LIST : PL_FOLDERS;   // that playlist is gone
        if (app.pl == PL_LIST && pl_count() == 0 && n_smart == 0)
            app.pl = PL_FOLDERS;
        if (app.pl == PL_LIST)
        {
            // the smart ones on top, then mine
            app.items[n++] = (Item){ ITEM_UP, 0 };
            for (int i = 0; i < n_smart; i++)
                app.items[n++] = (Item){ ITEM_SMART, smart[i] };
            for (int i = 0; i < pl_count(); i++)
            {
                int k = sort == SORT_NAME_DOWN ? pl_count() - 1 - i : i;   // (the folders' sort)
                app.items[n++] = (Item){ ITEM_PLAYLIST, (uint32_t)k };
            }
        }
        else if (PL_IS_SMART(app.pl) && SMART_KIND(PL_SMART_ID(app.pl)) == SMART_MOST_GROUP)
        {
            // Most played: all time, then the years
            app.items[n++] = (Item){ ITEM_UP, 0 };
            uint32_t kids[SMART_MAX];
            int nk = smart_children(PL_SMART_ID(app.pl), kids, SMART_MAX);
            for (int i = 0; i < nk; i++)
                app.items[n++] = (Item){ ITEM_SMART, kids[i] };
        }
        else if (app.pl >= 0 || PL_IS_SMART(app.pl))
        {
            // its songs: in its order, or sorted for showing (the order it keeps doesn't change)
            app.items[n++] = (Item){ ITEM_UP, 0 };
            const uint32_t *t = app.pl >= 0 ? pl_tracks(app.pl) : tracks_buf;
            int size = app.pl >= 0 ? pl_size(app.pl)
                                   : smart_tracks(PL_SMART_ID(app.pl), app.smart_seed, tracks_buf, tracks_cap);
            for (int i = 0; i < size && n < item_cap; i++)
                app.items[n++] = (Item){ ITEM_TRACK, t[i] };
            if (sort > 0)
            {
                pl_sort_mode = sort;
                qsort(app.items + 1, n - 1, sizeof(Item), cmp_pl_songs);
            }
        }
        else
        {
            if (app.folder[0])
                app.items[n++] = (Item){ ITEM_UP, 0 };
            else if (pl_count() || n_smart)
                app.items[n++] = (Item){ ITEM_PLAYLISTS, 0 };   // on top of the folders
            n += lib_list_folder(app.items + n, app.folder, sort);
        }
        app.n_items = n;
        break;
    }
    case TAB_SEARCH:
        app.n_items = search_run(app.query, app.im, &app.sf, app.items, app.marks, item_cap);
        break;
    default:
        break;
    }
}

// Select the row showing `want`, if it is in the list.
static bool select_item(ItemKind kind, uint32_t id)
{
    for (int i = 0; i < app.n_items; i++)
    {
        if (app.items[i].kind == kind && app.items[i].id == id)
        {
            app.scroll = i - list_rows() / 2;
            select_index(i);
            return true;
        }
    }
    return false;
}

// Switch list. dir: +1 the new list slides in from the right, -1 from the
// left, 0 no slide (default: from the side of the new tab).
static void search_leave(void);
static int search_first_row(void);

// by_hand: going from list to list in the browser (a tab, into an artist,
// a folder): then the top screen stays as it is, unless the search's results
// may be on it or an overlay covers it.
static void show_tab_as(Tab t, int dir, bool by_hand)
{
    bool top_stays = by_hand && app.tab != TAB_SEARCH && t != TAB_SEARCH && app.overlay == OV_NONE
                     && !app.player_mode && app.slide == 0;
    bool was = redraw;
    if (app.tab == TAB_SEARCH && t != TAB_SEARCH)
        search_leave();
    if (t == TAB_SEARCH && app.tab != TAB_SEARCH)
    {
        app.kb_t = 0;           // comes up once the search page is in place
        app.sheet_t = 0;
    }
    if (dir == 0)
        dir = t > app.tab ? 1 : (t < app.tab ? -1 : 0);
    if (dir != 0 && app.slide == 0 && !app.player_mode && app.overlay != OV_SETTINGS)
    {
        ui_capture_list();
        app.tab_prev = app.tab_anim ? app.tab_prev : app.tab;
        app.tab_dir = dir;
        app.tab_anim = TAB_TICKS;
    }
    app.tab = t;
    app.overlay = OV_NONE;
    app.sel = app.scroll = 0;
    app.sel_frame = app.frame;
    if (t == TAB_SEARCH)
        app.kb_up = true;       // ready to type
    rebuild_list();
    if (t == TAB_SEARCH)
    {
        app.sel = search_first_row();
        app.sel_on = false;
        app.sel_vis = (app.sel - app.scroll) * ROW_H;
        redraw = true;
        return;
    }
    uint32_t cur = app_current_track();
    bool found = false;
    app.sel_vis = 0;
    if (t == TAB_ARTIST && app.artist >= 0)
        found = select_item(ITEM_ARTIST, app.artist);
    else if (t == TAB_ALBUM && app.album != LIB_NONE)
        found = select_item(ITEM_ALBUM, app.album);
    if (!found && cur != LIB_NONE)
        found = select_item(ITEM_TRACK, cur);
    if (!found && t == TAB_FOLDER && cur != LIB_NONE)
    {
        // the folder the playing song is in
        const char *cp = lib_path(cur);
        size_t dl = strlen(app.folder);
        for (int i = 0; i < app.n_items && !found; i++)
        {
            if (app.items[i].kind != ITEM_FOLDER)
                continue;
            char name[256];
            lib_folder_name(&app.items[i], app.folder, name, sizeof(name));
            const char *rest = dl ? cp + dl + 1 : cp;
            size_t nl = strlen(name);
            if ((!dl || (strncmp(cp, app.folder, dl) == 0 && cp[dl] == '/'))
                && strncmp(rest, name, nl) == 0 && rest[nl] == '/')
            {
                app.scroll = i - list_rows() / 2;
                select_index(i);
                found = true;
            }
        }
    }
    if (!found && app.n_items > 1 && app.items[0].kind == ITEM_UP)
        select_index(1);
    app.sel_vis = (app.sel - app.scroll) * ROW_H;     // a new list: no gliding
    if (top_stays)
    {
        redraw = was;
        redraw_b = true;
    }
    else
        redraw = true;
}

static void show_tab_dir(Tab t, int dir)
{
    show_tab_as(t, dir, false);
}

static void show_tab(Tab t)
{
    show_tab_dir(t, 0);
}

static void browse_to(Tab t, int dir)
{
    show_tab_as(t, dir, true);
}

static void slide_to(bool player)
{
    if (player && app.tab == TAB_SEARCH)
    {
        app.kb_up = false;
        app.kb_t = app.sheet_t = 0;
        app.acc_key = app.key_down = -1;
    }
    app.player_mode = player;
    app.overlay = OV_NONE;
    redraw = true;
}

// ------------------------------------------------------------------ playback

static uint8_t replaygain_volume(void)
{
    const DsaHeader *h = player_header();
    if (h == NULL || app.set.rg_mode == RG_OFF)
        return 127;
    bool album = app.set.rg_mode == RG_ALBUM || (app.set.rg_mode == RG_AUTO && app.album_queue);
    int32_t mdb;
    if (album && (h->flags & DSA_FLAG_RG_ALBUM))
        mdb = h->rg_album_gain_mdb;
    else if (h->flags & DSA_FLAG_RG_TRACK)
        mdb = h->rg_track_gain_mdb;
    else
        return 127;
    // The hardware volume only turns down; louder than the file is not possible.
    float v = 127.0f * powf(10.0f, mdb / 20000.0f);
    return v >= 127.0f ? 127 : (v <= 0 ? 0 : (uint8_t)(v + 0.5f));
}

// ---- song change animation: remember what the top screen shows before the
// queue or the song changes, then start the animation once the new song is open

static bool sa_captured;
static uint32_t sa_old_track, sa_old_next;

static bool player_layout(void) { return app.player_mode && app.slide == SLIDE_TICKS; }
static bool browse_layout(void) { return !app.player_mode && app.slide == 0; }

// The animation for the layout the top screen shows right now.
static SongAnim by_layout(SongAnim player, SongAnim browse)
{
    return player_layout() ? player : (browse_layout() ? browse : SA_NONE);
}

static void sa_capture(void)
{
    sa_captured = false;
    if (!lib_loaded() || !app.sa_cover || lid_closed)
        return;
    if (!(player_layout() && app_current_track() != LIB_NONE) && !browse_layout())
        return;
    sa_old_track = app_current_track();
    app.time_from_pos = player_position_ms();       // (its time on the bottom screen fades out)
    app.time_from_dur = player_duration_ms();
    int np = queue_next_pos(true);
    sa_old_next = np >= 0 ? queue_track(np) : LIB_NONE;
    memcpy(app.sa_cover, player_cover() ? player_cover() : default_cover, 128 * 128 * 2);
    app.sa_has_thumb = sa_old_next != LIB_NONE && app.has_thumb && app.thumb_track == sa_old_next;
    if (app.sa_has_thumb)
        memcpy(app.sa_thumb, app.thumb, sizeof(app.sa_thumb));
    sa_captured = true;
}

// The song change has just begun: its clock starts after the frame it began
// in (its own tick, then the next one, which gets that frame's vblanks). That
// frame (the song opened, read, equalized: 100 to 170 ms) counted, and the
// first 6 to 10 vblanks were never seen: the old cover mostly gone already
// the first time it was drawn.
static int sa_fresh;

static void sa_start(SongAnim kind)
{
    if (!sa_captured || kind == SA_NONE)
    {
        sa_captured = false;
        return;
    }
    sa_captured = false;
    uint32_t cur = app_current_track();
    int np = queue_next_pos(true);
    uint32_t next = np >= 0 ? queue_track(np) : LIB_NONE;
    if (kind == SA_JUMP && cur == sa_old_next)
        kind = SA_FORWARD;      // it was already the one shown under Next
    if (SA_STACK(kind) && cur == sa_old_track)
        kind = SA_NONE;         // the same song again
    if (kind == SA_BACK)
    {
        app.sa_a = cur;
        app.sa_b = sa_old_track;
        app.sa_c = sa_old_next;
    }
    else
    {
        app.sa_a = sa_old_track;
        app.sa_b = cur;
        app.sa_c = next;
        app.sa_n = sa_old_next;
    }
    app.sa_kind = kind;
    app.sa_t = 0;
    sa_fresh = 2;
}

// ---- gapless: the queue's next song waits in the player, which goes on into
// it without a stop; then it's taken over here like any other song change.
static int armed_pos = -2;          // the next the player has (-2: nothing asked since it opened)
static uint32_t armed_track = LIB_NONE;
static uint32_t song_began;         // app.frame a song began (song_started)
#define ARM_AFTER       15          // frames (half a second) into a song before the next one is opened
#define ARM_NEAR_END    3000        // or less than this many ms of it left

static void arm_next(void)
{
    if (player_state() != PLAYER_PLAYING && player_state() != PLAYER_PAUSED)
        return;
    // not right as a song begins: skipping through songs, each would open
    // the one after it. Half a second into it (or near its end, a short one)
    uint32_t left = player_duration_ms() - player_position_ms();
    if (app.frame - song_began < ARM_AFTER && left > ARM_NEAR_END)
        return;
    int p = app.sleep == SLEEP_SONG ? -1 : queue_next_pos(true);     // stopping after this one: none
    uint32_t t = p >= 0 ? queue_track(p) : LIB_NONE;
    if (p == armed_pos && t == armed_track)
        return;
    char path[600];
    if (t != LIB_NONE)
        full_path(path, sizeof(path), t);
    if (player_set_next(t != LIB_NONE ? path : NULL) != PLAYER_NEXT_LATE)
    {
        armed_pos = p;              // also when it couldn't: not tried again every frame
        armed_track = t;
        // its picture for "Next" from there, the file open already (update_thumb)
        int th = t != LIB_NONE && t != app.thumb_track ? player_next_thumb(app.thumb) : -1;
        if (th >= 0)
        {
            app.thumb_track = t;
            app.has_thumb = th > 0;
            perf_event(PERF_EV_THUMB);
            redraw_t = true;        // the top screen shows it
        }
    }
}

static void song_started(SongAnim anim);
static void next_song(bool automatic);
static void toggle_pause(void);
static void sleep_off(void);

// A song in the queue chosen (A, a tap): it plays, with the song change
// going forward, or back for one before the one playing. The one playing
// goes on as it is (paused: it plays on), without an animation.
static bool open_pos(int pos, uint32_t start_ms, bool play, SongAnim anim);

static void queue_choose(int i)
{
    if (i == queue_pos() && (player_state() == PLAYER_PLAYING || player_state() == PLAYER_PAUSED))
    {
        if (player_state() == PLAYER_PAUSED)
            toggle_pause();
        return;
    }
    open_pos(i, 0, true, i == queue_pos() ? SA_NONE : (i < queue_pos() ? SA_BACK : SA_JUMP));
}

// Playback went on into the armed song: the queue follows.
static void take_next(void)
{
    int p = armed_pos;
    if (p < 0 || p >= queue_count() || queue_track(p) != armed_track)
    {
        // the queue changed after the player had it: where is it now?
        p = -1;
        for (int i = 0; i < queue_count() && p < 0; i++)
            if (queue_track((queue_pos() + 1 + i) % queue_count()) == armed_track)
                p = (queue_pos() + 1 + i) % queue_count();
    }
    if (p < 0)
    {
        next_song(true);            // not in it any more: the queue's next, after a stop
        return;
    }
    sa_capture();                   // the cover still the one before
    player_take_next();
    queue_jump(p);
    armed_pos = -2;
    armed_track = LIB_NONE;
    player_set_volume(replaygain_volume());
    song_started(by_layout(SA_FORWARD, SA_LIFT));
    if (app.sleep == SLEEP_SONG)
    {
        toggle_pause();             // it had gone on already: stopped at its start
        sleep_off();
    }
}

// A song began: its animation, its texts from the start, its play counted anew.
static void song_started(SongAnim anim)
{
    // the old title fades out on the bottom screen, the new one in (none before: just in)
    app.title_from = sa_captured ? sa_old_track : LIB_NONE;
    app.title_t0 = app.text_t0;
    sa_start(anim);
    touch_state();
    song_starts++;
    app.text_t0 = app.frame;        // its texts scroll from the start
    redraw = true;
}

// Open the song at queue position pos. Skips songs that can't be opened.
static bool open_pos(int pos, uint32_t start_ms, bool play, SongAnim anim)
{
    armed_pos = -2;                 // the player forgets the next one it had
    armed_track = LIB_NONE;
    if (anim != SA_NONE && !sa_captured)
        sa_capture();
    for (int tries = 0; tries < queue_count() && pos >= 0; tries++)
    {
        queue_jump(pos);
        char path[600], err[96];
        full_path(path, sizeof(path), queue_track(pos));
        if (player_open(path, start_ms, false, err, sizeof(err)))
        {
            song_began = app.frame;     // (gapless, going on by itself: the one after it right away)
            player_set_volume(replaygain_volume());
            if (play)
                player_toggle_pause();
            song_started(anim);
            return true;
        }
        toast(txt(S_CANT_PLAY), path_basename(path), err);
        start_ms = 0;
        pos = queue_next_pos(false);
    }
    sa_captured = false;
    player_stop();
    return false;
}

// browse_anim: how the cover changes if the browser is showing.
static void play_tracks(const uint32_t *t, int n, int start, bool album_queue, SongAnim browse_anim)
{
    if (n <= 0)
        return;
    sa_capture();       // before the queue changes: what Next showed
    if (!queue_set(t, n, start))
        return;
    app.album_queue = album_queue;
    open_pos(queue_pos(), 0, true, by_layout(SA_JUMP, browse_anim));
}

bool app_can_prev(void)
{
    return queue_count() > 0 && (queue_pos() > 0 || queue_repeat() != REPEAT_OFF);
}

bool app_can_next(void)
{
    return queue_count() > 0 && queue_next_pos(false) >= 0;
}

static void next_song(bool automatic)
{
    if (!automatic && !app_can_next())
        return;                     // the last song: Next does nothing, it plays on
    int p = queue_next_pos(automatic);
    if (p < 0)
    {
        // end of the queue: stay on the last song, paused at its start
        if (queue_pos() >= 0)
            open_pos(queue_pos(), 0, false, SA_NONE);
        return;
    }
    open_pos(p, 0, true, by_layout(SA_FORWARD, SA_LIFT));
}

static void previous_song(void)
{
    if (!app_can_prev())
        return;                     // the first song: nothing before it
    // like most players: first back to the start of this song
    if (player_position_ms() > 3000)
    {
        player_restart();
        song_starts++;
        app.text_t0 = app.frame;
        app.title_from = app_current_track();      // the same title: no fade, it just starts over
        redraw = true;
        return;
    }
    open_pos(queue_prev_pos(), 0, player_state() == PLAYER_PLAYING, by_layout(SA_BACK, SA_PUT));
}

// Hold (🔒): L/R change no songs while the lid is closed, so the DS can go in
// a pocket; the same as Settings › Playback › L/R skip, lid closed.
static void hold_toggle(void)
{
    app.set.lr_skip_lid ^= 1;
    toast("%s", txt(app.set.lr_skip_lid ? S_LR_LID : S_LR_HOLD));
    touch_state();
    redraw = true;
}

static void toggle_pause(void)
{
    if (player_state() == PLAYER_IDLE && queue_count() > 0)
        open_pos(queue_pos() < 0 ? 0 : queue_pos(), 0, true, SA_NONE);
    else
        player_toggle_pause();
    touch_state();
    redraw = true;
}

static void update_thumb(void)
{
    int np = queue_next_pos(true);
    if (np < 0 || !lib_loaded())
        return;
    // a song just began: the player opens the one after it a moment later
    // anyway, and its picture comes from there (arm_next), not opened twice
    // in the song change's frame (skipping on, not at all)
    if (armed_pos == -2 && (player_state() == PLAYER_PLAYING || player_state() == PLAYER_PAUSED)
        && app.sleep != SLEEP_SONG)
        return;
    uint32_t t = queue_track(np);
    if (t == app.thumb_track)
        return;
    app.thumb_track = t;
    app.has_thumb = false;
    char path[600], err[64];
    full_path(path, sizeof(path), t);
    FILE *f = fopen(path, "rb");
    if (f == NULL)
        return;
    DsaHeader h;
    if (dsa_read_header(f, &h, err, sizeof(err)))
        app.has_thumb = dsa_read_thumb(f, &h, app.thumb);
    fclose(f);
    perf_event(PERF_EV_THUMB);
    redraw_t = true;                // the top screen shows it
}

// ------------------------------------------------------------------ list actions

static void mark(uint32_t t) { app.added[t >> 3] |= 1 << (t & 7); }

static int item_tracks(const Item *it)
{
    if (it->kind == ITEM_PLAYLIST)
    {
        int n = pl_size((int)it->id);
        n = n < tracks_cap ? n : tracks_cap;
        if (n > 0)
            memcpy(tracks_buf, pl_tracks((int)it->id), n * sizeof(uint32_t));
        return n;
    }
    if (it->kind == ITEM_SMART)
        return smart_tracks(it->id, app.smart_seed, tracks_buf, tracks_cap);
    if (it->kind == ITEM_PLAYLISTS)
        return 0;
    return lib_item_tracks(it, app.folder, tracks_buf, tracks_cap);
}

static void add_to_queue(const Item *it, bool next)
{
    int n = item_tracks(it);
    if (n <= 0)
        return;
    bool was_empty = queue_count() == 0;
    if (next ? !queue_insert_next(tracks_buf, n) : !queue_append(tracks_buf, n))
    {
        toast("%s", txt(S_QUEUE_FULL));
        return;
    }
    for (int i = 0; i < n; i++)
        mark(tracks_buf[i]);
    if (n == 1)
        toast("%s", txt(next ? S_PLAYS_NEXT : S_ADDED));
    else
        toast(txt(next ? S_N_PLAY_NEXT : S_N_ADDED), n);
    if (was_empty)
        open_pos(0, 0, false, SA_NONE);
    touch_state();
}

// The songs of the current list, for playing one of them.
static void play_from_list(int index)
{
    int n = 0, start = 0;
    for (int i = 0; i < app.n_items && n < tracks_cap; i++)
    {
        if (app.items[i].kind != ITEM_TRACK)
            continue;
        if (i == index)
            start = n;
        tracks_buf[n++] = app.items[i].id;
    }
    // covers as a stack in list order: further up is put on, further down
    // lifts the old one off; a song from another list is put on
    SongAnim anim = SA_PUT;
    uint32_t cur = app_current_track();
    for (int i = 0; i < app.n_items && cur != LIB_NONE; i++)
        if (app.items[i].kind == ITEM_TRACK && app.items[i].id == cur)
            anim = index < i ? SA_PUT : SA_LIFT;
    play_tracks(tracks_buf, n, start, app.tab == TAB_TITLE && app.album != LIB_NONE, anim);
}

static void query_clear(void);

static void activate(int i)
{
    if (i < 0 || i >= app.n_items)
        return;
    if (app.items[i].kind == ITEM_HEADER)
        return;
    select_index(i);
    const Item *it = &app.items[i];
    if (app.add_mode && it->kind != ITEM_UP)
    {
        add_to_queue(it, false);
        return;
    }
    switch (it->kind)
    {
    case ITEM_ARTIST:
        app.artist = it->id;
        app.album = LIB_NONE;
        browse_to(TAB_ALBUM, 0);
        break;
    case ITEM_ALBUM:
        app.album = it->id;
        browse_to(TAB_TITLE, 0);
        break;
    case ITEM_TRACK:
        play_from_list(i);
        break;
    case ITEM_TAG:
        // a chip for it, the query cleared: its songs
        search_tag_toggle(&app.sf, (int)TAG_ITEM_KEY(it->id), TAG_ITEM_VALUE(it->id));
        query_clear();
        break;
    case ITEM_PLAYLISTS:
        app.pl = PL_LIST;
        browse_to(TAB_FOLDER, 1);
        break;
    case ITEM_PLAYLIST:
        app.pl = (int)it->id;
        browse_to(TAB_FOLDER, 1);
        break;
    case ITEM_SMART:
        app.pl = PL_OF_SMART(it->id);
        app.smart_seed = (uint32_t)time(NULL) * 2654435761u ^ app.frame;     // Never played: shuffled anew
        browse_to(TAB_FOLDER, 1);
        break;
    case ITEM_FOLDER:
    {
        char name[256];
        lib_folder_name(it, app.folder, name, sizeof(name));
        size_t l = strlen(app.folder);
        snprintf(app.folder + l, sizeof(app.folder) - l, "%s%s", l ? "/" : "", name);
        browse_to(TAB_FOLDER, 1);
        break;
    }
    case ITEM_UP:
    {
        if (app.pl != PL_FOLDERS)
        {
            // a playlist: back to the playlists; the playlists: back to the folders
            // (all time or a year: back to Most played)
            int was = app.pl;
            bool child = PL_IS_SMART(was) && smart_is_child(PL_SMART_ID(was));
            app.pl = child ? PL_OF_SMART(SMART_ID(SMART_MOST_GROUP, 0))
                     : was >= 0 || PL_IS_SMART(was) ? PL_LIST : PL_FOLDERS;
            browse_to(TAB_FOLDER, -1);
            if (was >= 0)
                select_item(ITEM_PLAYLIST, (uint32_t)was);
            else if (PL_IS_SMART(was))
                select_item(ITEM_SMART, PL_SMART_ID(was));
            else
                select_item(ITEM_PLAYLISTS, 0);
            app.sel_vis = (app.sel - app.scroll) * ROW_H;
            break;
        }
        char *slash = strrchr(app.folder, '/');
        char left[512];
        snprintf(left, sizeof(left), "%s", slash ? slash + 1 : app.folder);
        if (slash) *slash = 0; else app.folder[0] = 0;
        browse_to(TAB_FOLDER, -1);
        // put the selection on the folder we came from
        for (int k = 0; k < app.n_items; k++)
        {
            char name[256];
            if (app.items[k].kind != ITEM_FOLDER)
                continue;
            lib_folder_name(&app.items[k], app.folder, name, sizeof(name));
            if (strcmp(name, left) == 0)
            {
                app.scroll = k - list_rows() / 2;
                select_index(k);
                break;
            }
        }
        break;
    }
    }
}

// ---- playlists

// The rows after Play now, Play next, Add to queue: how many, which.
static int row_extras(int i, int *out)
{
    if (i < 0 || i >= app.n_items)
        return 0;
    const Item *it = &app.items[i];
    if (it->kind == ITEM_PLAYLIST)
    {
        out[0] = ROWX_RENAME;
        out[1] = ROWX_DELETE;
        return 2;
    }
    if (it->kind == ITEM_UP || it->kind == ITEM_HEADER || it->kind == ITEM_PLAYLISTS)
        return 0;
    out[0] = it->kind == ITEM_TRACK && app.tab == TAB_FOLDER && app.pl >= 0 ? ROWX_REMOVE : ROWX_ADD;
    return 1;
}

int app_row_action(int i, int row)
{
    int x[2];
    int n = row_extras(i, x);
    return row >= 3 && row - 3 < n ? x[row - 3] : ROWX_NONE;
}

int app_row_count(int i)
{
    int x[2];
    return 3 + row_extras(i, x);
}

// A playlist's song that can be moved by holding it: in its own order only.
static bool pl_draggable(int i)
{
    return app.tab == TAB_FOLDER && app.pl >= 0 && app.set.pl_sort == 0 && i >= 1 && i < app.n_items
           && app.items[i].kind == ITEM_TRACK;
}

// The list again after a playlist changed, staying where it was.
static void refresh_list(void)
{
    int sel = app.sel, scroll = app.scroll;
    rebuild_list();
    app.sel = sel < app.n_items ? sel : app.n_items - 1;
    if (app.sel < 0)
        app.sel = 0;
    int max = app.n_items > list_rows() ? app.n_items - list_rows() : 0;
    app.scroll = scroll < max ? scroll : max;
    app.sel_vis = (app.sel - app.scroll) * ROW_H;
    redraw = true;
}

// "Added to …", "Already in …"
static void pl_added_toast(int pl, int added, int n)
{
    const char *nm = pl_name(pl);
    if (added < 0)
        toast(txt(S_PL_FULL), nm);
    else if (added == 0)
        toast(txt(S_PL_ALREADY), nm);
    else if (n == 1)
        toast(txt(S_PL_ADDED), nm);
    else
        toast(txt(S_PL_N_ADDED), added, nm);
}

// Its songs to playlist pl (the songs of the queue for NAME_PL_QUEUE).
static void pl_add_songs(int pl, bool queue)
{
    int n = 0;
    if (queue)
        for (int i = 0; i < queue_count() && n < tracks_cap; i++)
            tracks_buf[n++] = queue_track(i);
    else
        n = item_tracks(&app.pl_item);
    pl_added_toast(pl, n ? pl_add(pl, tracks_buf, n) : 0, n);
    if (app.tab == TAB_FOLDER)
        refresh_list();
}

static void name_start(int kind)
{
    app.eq_name[0] = 0;
    app.key_down = app.acc_key = -1;
    app.shift = app.kb_num = false;
    app.name_for = (uint8_t)kind;
    app.overlay = OV_EQ_NAME;
}

// "Add to playlist": New playlist, then the playlists.
static void pl_picker_open(const Item *it)
{
    app.pl_item = *it;
    app.pl_scroll = 0;
    app.menu_sel = 0;
    app.overlay = OV_PL_ADD;
}

static void pl_picker_choose(int r)
{
    if (r == 0)
        name_start(NAME_PL);
    else if (r > 0 && r <= pl_count())
    {
        app.overlay = OV_NONE;
        pl_add_songs(r - 1, false);
    }
}

// A playlist's new name; one another playlist has: not taken.
static void pl_rename_done(void)
{
    int pl = (int)app.pl_item.id;
    int other = pl_find(app.eq_name);
    if (other >= 0 && other != pl)
    {
        toast(txt(S_PL_EXISTS), pl_name(other));
        return;                     // the keyboard stays, for another name
    }
    app.overlay = OV_NONE;
    int now = pl_rename(pl, app.eq_name);
    if (app.tab == TAB_FOLDER && app.pl == PL_LIST)
    {
        refresh_list();
        if (now >= 0)
            select_item(ITEM_PLAYLIST, (uint32_t)now);
        app.sel_vis = (app.sel - app.scroll) * ROW_H;
    }
}

// The typed name: a new playlist (or the one with that name) gets the songs.
static void pl_name_done(void)
{
    if (app.name_for == NAME_PL_RENAME)
    {
        pl_rename_done();
        return;
    }
    bool queue = app.name_for == NAME_PL_QUEUE;
    // a new one changes the others' places (they're sorted by name)
    char shown[PL_NAME] = "";
    if (app.pl >= 0)
        snprintf(shown, sizeof(shown), "%s", pl_name(app.pl));
    int pl = pl_find(app.eq_name);
    if (pl < 0)
    {
        if (pl_count() >= PL_MAX)
        {
            toast("%s", txt(S_PL_TOO_MANY));
            app.overlay = queue ? OV_QUEUE : OV_NONE;
            return;
        }
        pl = pl_create(app.eq_name);
        if (shown[0])
            app.pl = pl_find(shown);
    }
    app.overlay = queue ? OV_QUEUE : OV_NONE;
    if (pl >= 0)
        pl_add_songs(pl, queue);
}

// Deleting a playlist asks first.
static void pl_ask_open(const Item *it)
{
    app.pl_item = *it;
    app.eq_ask_sel = 0;
    app.overlay = OV_PL_ASK;
}

static void pl_ask_answer(bool del)
{
    app.overlay = OV_NONE;
    if (del)
    {
        pl_delete((int)app.pl_item.id);
        refresh_list();
    }
}

static void row_menu_choose(int option)
{
    int i = app.menu_item;
    app.overlay = OV_NONE;
    if (i < 0 || i >= app.n_items || app.items[i].kind == ITEM_UP)
        return;
    const Item *it = &app.items[i];
    if (option >= 3)
    {
        switch (app_row_action(i, option))
        {
        case ROWX_ADD: pl_picker_open(it); break;
        case ROWX_DELETE: pl_ask_open(it); break;
        case ROWX_RENAME:
            // the keyboard with its name
            app.pl_item = *it;
            name_start(NAME_PL_RENAME);
            snprintf(app.eq_name, sizeof(app.eq_name), "%s", pl_name((int)it->id));
            break;
        case ROWX_REMOVE:
        {
            char nm[PL_NAME];
            snprintf(nm, sizeof(nm), "%s", pl_name(app.pl));
            const uint32_t *t = pl_tracks(app.pl);
            for (int k = 0; k < pl_size(app.pl); k++)
                if (t[k] == it->id)
                {
                    pl_remove(app.pl, k);   // its place in the playlist (the list may be sorted)
                    break;
                }
            toast(txt(S_PL_REMOVED), nm);
            refresh_list();
            break;
        }
        default: break;
        }
        redraw = true;
        return;
    }
    if (option == 0)
    {
        if (it->kind == ITEM_TRACK)
            play_from_list(i);
        else
        {
            int n = item_tracks(it);
            play_tracks(tracks_buf, n, 0, it->kind == ITEM_ALBUM, SA_PUT);
        }
    }
    else
        add_to_queue(it, option == 1);
    redraw = true;
}

static void open_row_menu(int i)
{
    if (i < 0 || i >= app.n_items || app.items[i].kind == ITEM_UP || app.items[i].kind == ITEM_HEADER
        || app.items[i].kind == ITEM_PLAYLISTS || !lib_loaded())
        return;
    select_index(i);
    app.menu_item = i;
    app.menu_sel = 0;
    app.overlay = OV_ROWMENU;
    redraw = true;
}

static void open_sort_menu(void)
{
    if (app.tab == TAB_SEARCH)
        return;
    app.overlay = app.overlay == OV_SORT ? OV_NONE : OV_SORT;
    app.menu_sel = *app_sort_of(ui_sort_slot());
    redraw = true;
}

static void choose_sort(int option)
{
    int slot = ui_sort_slot();
    app.overlay = OV_NONE;
    if (option < 0 || option >= ui_sort_option_count(slot))
        return;
    *app_sort_of(slot) = (uint8_t)option;
    uint32_t keep = app.sel < app.n_items ? app.items[app.sel].id : LIB_NONE;
    ItemKind kind = app.sel < app.n_items ? app.items[app.sel].kind : ITEM_TRACK;
    rebuild_list();
    if (!select_item(kind, keep))
        select_index(0);
    touch_state();
}

static void toggle_add_mode(void)
{
    app.add_mode = !app.add_mode;
    if (app.add_mode && app.added)
        memset(app.added, 0, (lib_track_count() + 7) / 8);
    redraw = true;
}

// Launchers keep a brightness of their own and set it when they start, so
// going back to one would undo the brightness set here. There's no place
// all of them read (the DS Lite's firmware has one, but they don't), so it
// goes where the ones known keep theirs, if they're on the card:
// - akmenu-next: /_nds/akmenunext/backlight.ini, "[brightness]" "brightness = 0..3"
// - Pico Launcher Enhanced: /_pico/settings.json, "backlightLevel": 0..3
// Only that one digit is overwritten, in place; nothing else of a file
// changes, and no other app's file is made: without it, nothing is written.
static const char *akmenu_dir = "/_nds/akmenunext";
static const char *ple_settings = "/_pico/settings.json";
static bool launcher_bl_pending;

// In the file: after `after` (or from the start), `key`, then `sep`, then a
// digit 0..3 alone: that digit becomes `want`. False if it isn't there.
static bool set_level_digit(const char *path, const char *after, const char *key, char sep, char want)
{
    FILE *f = fopen(path, "r+b");
    if (!f)
        return false;
    bool found = false;
    char *s = NULL;
    long size = fseek(f, 0, SEEK_END) == 0 ? ftell(f) : -1;
    if (size > 0 && size <= 65536 && (s = malloc((size_t)size + 1)) != NULL && fseek(f, 0, SEEK_SET) == 0
        && fread(s, 1, (size_t)size, f) == (size_t)size)
    {
        s[size] = 0;
        char *p = after ? strstr(s, after) : s;
        p = p ? strstr(p + (after ? strlen(after) : 0), key) : NULL;
        if (p)
        {
            p += strlen(key);
            while (*p == ' ' || *p == '\t')
                p++;
            if (*p++ == sep)
            {
                while (*p == ' ' || *p == '\t')
                    p++;
                found = *p >= '0' && *p <= '3' && !(p[1] >= '0' && p[1] <= '9');
                if (found && *p != want && fseek(f, (long)(p - s), SEEK_SET) == 0)
                    fputc(want, f);
            }
        }
    }
    free(s);
    fclose(f);
    return found;
}

static void launcher_brightness_save(void)
{
    if (saves_frozen)
        return;                     // (later)
    launcher_bl_pending = false;
    char want = (char)('0' + (app.set.brightness - 2));
    char ini[300];
    snprintf(ini, sizeof(ini), "%s/backlight.ini", akmenu_dir);
    set_level_digit(ini, "[brightness]", "brightness", '=', want);
    set_level_digit(ple_settings, NULL, "\"backlightLevel\"", ':', want);
}

static void cycle_brightness(void)
{
    app.set.brightness = app.set.brightness >= 5 ? 2 : app.set.brightness + 1;
    systemSetBacklightLevel(app.set.brightness);
    launcher_bl_pending = true;     // to the launcher's too, with the next save
    touch_state();
}

// Settings: change one.
// ------------------------------------------------------------------ search

static int search_first_row(void)
{
    for (int i = 0; i < app.n_items; i++)
        if (app.items[i].kind != ITEM_HEADER)
            return i;
    return 0;
}

// New results (the query or a filter changed): from the top, no highlight
// until the D-pad asks for it.
static void search_refresh_as(bool query_only);

static void search_refresh(void)
{
    search_refresh_as(false);
}

// query_only: only the query changed (typed): with the keyboard up, the
// results are on the top screen, the bottom keeps all but the query's box.
static void search_refresh_as(bool query_only)
{
    // searching takes a few frames on the DS: animations go on from where they
    // were instead of jumping over that time
    uint32_t before = vblank_count;
    bool was = redraw;
    rebuild_list();
    redraw = was;                   // (what's drawn again: below)
    last_vblank += vblank_count - before;
    app.scroll = 0;
    app.sel = search_first_row();
    app.sel_frame = app.frame;
    app.sel_on = false;
    app.sel_vis = (app.sel - app.scroll) * ROW_H;
    if (query_only && app.tab == TAB_SEARCH && app.kb_up && app.kb_t == KB_TICKS && !app.player_mode
        && app.slide == 0 && app.overlay == OV_NONE && app.ov_vis == OV_NONE)
    {
        redraw_t = true;
        mark_changed(SCREEN_BOTTOM, 4, FIELD_Y, 252, FIELD_Y + 20);
    }
    else
        redraw = true;
}

static bool search_has_content(void)
{
    return app.query[0] || search_songs_filtered(&app.sf);
}

static void search_leave(void)
{
    app.kb_up = false;
    app.kb_t = 0;
    app.key_down = app.acc_key = -1;
    app.shift = false;
    search_forget();
}

static void kb_raise(void)
{
    app.kb_up = true;
    if (search_has_content())
        app.sheet_t = SHEET_TICKS;      // the results go straight up to the top screen
    select_index(app.sel);
}

static void kb_lower(void)
{
    app.kb_up = false;
    app.acc_key = app.key_down = -1;
    select_index(app.sel);              // fewer rows: the selection stays in view
}

// D-pad in the results: header rows are stepped over.
static void search_step(int d)
{
    if (app.n_items == 0)
        return;
    int dir = d > 0 ? 1 : -1, i = app.sel + d;
    if (i < 0) i = 0;
    if (i >= app.n_items) i = app.n_items - 1;
    while (i >= 0 && i < app.n_items && app.items[i].kind == ITEM_HEADER)
        i += dir;
    if (i < 0 || i >= app.n_items)
        return;
    select_index(i);
    // a section's first result shows its header too
    if (i > 0 && app.items[i - 1].kind == ITEM_HEADER && app.scroll == i)
        app.scroll = i - 1;
}

static int utf8_encode(uint32_t c, char *out)
{
    if (c < 0x80) { out[0] = (char)c; return 1; }
    if (c < 0x800) { out[0] = (char)(0xC0 | c >> 6); out[1] = (char)(0x80 | (c & 63)); return 2; }
    if (c < 0x10000)
    {
        out[0] = (char)(0xE0 | c >> 12); out[1] = (char)(0x80 | ((c >> 6) & 63)); out[2] = (char)(0x80 | (c & 63));
        return 3;
    }
    out[0] = (char)(0xF0 | c >> 18); out[1] = (char)(0x80 | ((c >> 12) & 63));
    out[2] = (char)(0x80 | ((c >> 6) & 63)); out[3] = (char)(0x80 | (c & 63));
    return 4;
}

// What the keys type into: the search, or the name of a new equalizer profile.
static char *kb_text(size_t *cap)
{
    if (app.overlay == OV_EQ_NAME)
    {
        *cap = sizeof(app.eq_name);
        return app.eq_name;
    }
    *cap = sizeof(app.query);
    return app.query;
}

static void kb_changed(void)
{
    if (app.overlay == OV_EQ_NAME)
        redraw = true;
    else
        search_refresh_as(true);
}

// The last character typed and where it starts.
static uint32_t query_last(int *at)
{
    size_t cap;
    char *q = kb_text(&cap);
    int n = (int)strlen(q), i = n;
    if (n == 0)
    {
        *at = 0;
        return 0;
    }
    do
        i--;
    while (i > 0 && (q[i] & 0xC0) == 0x80);
    *at = i;
    const char *p = q + i;
    return utf8_next(&p);
}

static void query_put(uint32_t c)
{
    char u[4];
    int l = utf8_encode(c, u);
    size_t cap;
    char *q = kb_text(&cap);
    size_t n = strlen(q);
    if (n + l >= cap)
        return;
    memcpy(q + n, u, l);
    q[n + l] = 0;
    kb_changed();
}

static void query_back(void)
{
    int at;
    if (query_last(&at) == 0)
        return;
    size_t cap;
    kb_text(&cap)[at] = 0;
    kb_changed();
}

static void query_clear(void)
{
    size_t cap;
    kb_text(&cap)[0] = 0;
    kb_changed();
}

// ゛ ゜ 小: change the last kana.
static void query_kana(int mod)
{
    int at;
    uint32_t c = kana_mod(query_last(&at), mod);
    if (c == 0)
        return;
    size_t cap;
    kb_text(&cap)[at] = 0;
    query_put(c);
}

static void im_switch(int im)
{
    if (im == app.im)
        return;
    app.im_from = app.im;
    app.im = im;
    app.im_t = IM_TICKS;
    app.kb_num = app.shift = false;
    kb_changed();                   // pinyin readings count only with pinyin
}

static Key kb_keys[KB_MAX_KEYS];
static int kb_n;
static bool kb_pressing;            // the stylus went down on the keyboard
static int acc_x0, acc_y0;          // where the stylus was when the forms popped up
static uint32_t kb_repeat_at;       // ⌫ held: when it last deleted

static void kb_load(void)
{
    kb_n = kb_layout(app.im, app.kb_num, app.set.keyboard, app.shift, kb_keys);
}

static void kb_flash(int k)
{
    app.key_flash = k;
    app.key_flash_until = app.frame + 5;
}

// A key lit or going out: only it drawn again (the screen's other drawing
// comes from what the key changes: the query, the layout).
static void mark_key(int i)
{
    kb_load();                      // (the layout as it is now)
    if (i < 0 || i >= kb_n)
        return;
    const Key *k = &kb_keys[i];
    mark_changed(SCREEN_BOTTOM, k->x - 1, KB_Y + k->y - 1, k->x + k->w + 1, KB_Y + k->y + k->h + 1);
}

static void eq_name_done(void);

static void key_act(const Key *k)
{
    bool keys = true;               // the keys change (else the query asks for what it changes: kb_changed)
    switch (k->kind)
    {
    case K_CHAR:
        keys = app.shift;           // (upper case: lower again)
        app.shift = false;
        query_put(k->cp);
        break;
    case K_SPACE: query_put(' '); keys = false; break;
    case K_SHIFT: app.shift = !app.shift; break;
    case K_BACK: query_back(); keys = false; break;
    case K_NUM: app.kb_num = !app.kb_num; app.shift = false; break;
    case K_IM: im_switch((app.im + 1) % IM_COUNT); break;
    case K_DONE:
        if (app.overlay == OV_EQ_NAME)
            eq_name_done();
        else
            kb_lower();
        break;
    case K_KANA: query_kana((int)k->cp); keys = false; break;
    default: break;
    }
    if (keys)
        redraw_b = true;
}

// The n-th of a held letter's other forms (upper case with shift), 0: none.
static uint32_t form_at(const Key *k, int n)
{
    const char *f = k->kind == K_CHAR ? letter_forms(cp_lower(k->cp)) : NULL;
    uint32_t c = 0;
    for (int i = 0; f && i <= n; i++)
        if ((c = utf8_next(&f)) == 0)
            return 0;
    return app.shift ? cp_upper(c) : c;
}

static int forms_count(const Key *k)
{
    const char *f = k->kind == K_CHAR ? letter_forms(cp_lower(k->cp)) : NULL;
    int n = 0;
    while (f && utf8_next(&f))
        n++;
    return n;
}

static bool kb_ready(void)
{
    if (app.overlay == OV_EQ_NAME)
        return app.ov_t == OV_TICKS;
    return app.tab == TAB_SEARCH && app.kb_up && app.kb_t == KB_TICKS && app.overlay == OV_NONE
           && app_panel_offset() == 0;
}

static void kb_touch_down(int x, int y)
{
    kb_load();
    kb_pressing = true;
    app.key_down = kb_key_at(kb_keys, kb_n, x, y - KB_Y);
    app.key_since = ticks;
    if (app.key_down >= 0 && kb_keys[app.key_down].kind == K_BACK)
    {
        query_back();               // at once, then again while held
        kb_flash(app.key_down);
        kb_repeat_at = ticks + 24;
    }
}

static void acc_follow(int x, int y)
{
    const Key *k = &kb_keys[app.acc_key];
    int n = forms_count(k), bx, by, bw;
    kb_forms_box(k, n, &bx, &by, &bw);
    int ky = y - KB_Y;
    if (ky >= by - 16 && ky < k->y + k->h && x >= bx - 8 && x < bx + bw + 8)
    {
        int i = (x - bx - 2) / 25;
        app.acc_sel = i < 0 ? 0 : (i >= n ? n - 1 : i);
    }
    else
        app.acc_sel = -1;
}

static void kb_touch_move(int x, int y)
{
    if (app.acc_key >= 0)
    {
        // the first form stays chosen until the stylus moves
        if (abs(x - acc_x0) > 4 || abs(y - acc_y0) > 4)
        {
            acc_x0 = -100;
            acc_follow(x, y);
        }
        return;
    }
    int k = kb_key_at(kb_keys, kb_n, x, y - KB_Y);
    if (k != app.key_down)
    {
        // slid onto another key: that one counts now
        app.key_down = k;
        app.key_since = ticks;
        kb_repeat_at = ticks + 24;
        return;
    }
    if (k < 0)
        return;
    const Key *key = &kb_keys[k];
    uint32_t held = ticks - app.key_since;
    if (key->kind == K_BACK && ticks >= kb_repeat_at)
    {
        query_back();
        kb_flash(k);
        kb_repeat_at = ticks + 4;
    }
    else if (key->kind == K_IM && held >= HOLD_TICKS && app.overlay != OV_EQ_NAME)
    {
        // held: the list of input methods
        app.overlay = OV_IM;
        app.menu_sel = app.im;
        app.key_down = -1;
        kb_pressing = false;
    }
    else if (key->kind == K_CHAR && held >= HOLD_TICKS && forms_count(key) > 0)
    {
        app.acc_key = k;
        app.acc_t = 0;
        app.acc_sel = 0;
        acc_x0 = x;
        acc_y0 = y;
        int bx, by, bw;
        kb_forms_box(key, forms_count(key), &bx, &by, &bw);
        app.acc_vis = bx + 2;
    }
}

static void kb_touch_up(void)
{
    kb_pressing = false;
    if (app.acc_key >= 0)
    {
        const Key *k = &kb_keys[app.acc_key];
        if (app.acc_sel >= 0)
        {
            uint32_t c = form_at(k, app.acc_sel);
            app.shift = false;
            if (c)
                query_put(c);
        }
        kb_flash(app.acc_key);
        app.acc_key = -1;
        redraw = true;              // (its forms go)
    }
    else if (app.key_down >= 0 && kb_keys[app.key_down].kind != K_BACK)
    {
        int k = app.key_down;
        kb_flash(k);
        key_act(&kb_keys[k]);
    }
    mark_key(app.key_down);         // out (or flashing: the same key)
    app.key_down = -1;
}

// ---- filter menu: the filters, Tags (the tags), then a filter's choices

// The page in front: its list, how many rows, where it's scrolled to.
static int fpage_count(void)
{
    return app.fpage < 0 ? FM_COUNT : (app.fpage == F_TAGS ? app.n_tkeys : app.n_fopts);
}

static int *fpage_scroll(void)
{
    static int none;
    none = 0;
    return app.fpage < 0 ? &none : (app.fpage == F_TAGS ? &app.tscroll : &app.fscroll);
}

static const SearchOpt *fpage_opts(void)
{
    return app.fpage == F_TAGS ? app.tkeys : app.fopts;
}

// The highlight on the choice that's on, in view.
static void fpage_select_on(void)
{
    app.menu_sel = -1;
    const SearchOpt *o = fpage_opts();
    int *scroll = fpage_scroll();
    *scroll = 0;
    for (int i = 0; i < fpage_count(); i++)
        if (search_option_on(&app.sf, app.fpage, app.fkey, o[i].value))
        {
            app.menu_sel = i;
            *scroll = i >= FMENU_ROWS ? i - FMENU_ROWS + 1 : 0;
            break;
        }
}

static void tags_load(void)
{
    app.n_tkeys = search_options(F_TAGS, 0, app.tkeys, 256);
    app.tscroll = 0;
}

static void fpage_open(int kind)
{
    app.fpage = app.fkind = kind;
    if (kind == F_TAGS)
        tags_load();
    else
        app.n_fopts = search_options(kind, app.fkey, app.fopts, FOPTS_MAX);
    fpage_select_on();
}

static void filter_menu(int page)
{
    app.overlay = OV_FILTER;
    app.fpage = -1;
    app.fbase = -1;
    app.fpage_t = 0;
    app.menu_sel = -1;
    if (F_IS_TAG(page))
    {
        // a tag chip: its values, with the list of tags behind them
        app.fkey = app.sf.tag[page - F_TAG].key;
        tags_load();
        app.fbase = F_TAGS;
    }
    if (page > F_IN)
    {
        fpage_open(page);
        app.fpage_t = TAB_TICKS;    // straight to its choices
    }
    redraw = true;
}

static void filter_in_cycle(void)
{
    app.sf.in = (uint8_t)((app.sf.in + 1) % IN_COUNT);
    search_refresh();
}

static void filter_choose(int i)
{
    if (i < 0 || i >= app.n_fopts)
        return;
    uint32_t v = app.fopts[i].value;
    if (F_IS_TAG(app.fkind))
        search_tag_toggle(&app.sf, app.fkey, v);    // another value: "or"; one that's on: off
    else if (search_option_on(&app.sf, app.fkind, app.fkey, v))
        search_filter_off(&app.sf, app.fkind);      // the one that's on: off again
    else
        search_filter_set(&app.sf, app.fkind, v);
    app.overlay = OV_NONE;
    search_refresh();
}

// Tags: a tag's values push the list of tags out.
static void tags_choose(int i)
{
    if (i < 0 || i >= app.n_tkeys)
        return;
    app.fkey = (int)app.tkeys[i].value;
    app.fbase = F_TAGS;
    app.fpage_t = 0;
    fpage_open(search_tag_chip(&app.sf, app.fkey));
}

static void filter_list_choose(int r)
{
    int kind = search_menu_kind(r);
    if (kind == F_IN)
        filter_in_cycle();
    else if (kind > F_IN)
    {
        app.fbase = -1;
        fpage_open(kind);
    }
}

static void filter_scroll_to_sel(void);

static void filter_back(void)
{
    if (app.fpage >= 0 && app.fpage != F_TAGS && app.fbase == F_TAGS)
    {
        // a tag's values: back to the tags, on its row
        app.fpage = F_TAGS;
        app.menu_sel = -1;
        for (int i = 0; i < app.n_tkeys; i++)
            if ((int)app.tkeys[i].value == app.fkey)
                app.menu_sel = i;
        filter_scroll_to_sel();
    }
    else if (app.fpage == F_TAGS && app.fbase == F_TAGS)
    {
        // the tags (on the left, after a tag's values): now on the right, sliding out
        app.fbase = -1;
        app.fkind = F_TAGS;
        app.fpage_t = TAB_TICKS;
        app.fpage = -1;
        app.menu_sel = FM_TAGS;
    }
    else if (app.fpage >= 0)
    {
        app.menu_sel = search_menu_row(app.fpage);  // back on its row
        app.fpage = -1;
    }
    else
        app.overlay = OV_NONE;
    redraw = true;
}

static void filter_scroll_to_sel(void)
{
    if (app.fpage < 0 || app.menu_sel < 0)
        return;
    int *scroll = fpage_scroll();
    if (app.menu_sel < *scroll)
        *scroll = app.menu_sel;
    if (app.menu_sel >= *scroll + FMENU_ROWS)
        *scroll = app.menu_sel - FMENU_ROWS + 1;
}

static void filter_pick(int i)
{
    if (app.fpage < 0)
        filter_list_choose(i);
    else if (app.fpage == F_TAGS)
        tags_choose(i);
    else
        filter_choose(i);
}

static void filter_tap(int x, int y)
{
    (void)x;
    if (y < FMENU_Y)
    {
        app.overlay = OV_NONE;      // a tap above the menu closes it
        return;
    }
    if (y < FMENU_Y + 20)
    {
        if (app.fpage >= 0)
            filter_back();          // "‹ Genre"
        return;
    }
    int r = (y - FMENU_Y - 20) / 16;
    if (r >= FMENU_ROWS)
        return;
    filter_pick(*fpage_scroll() + r);
}

static void im_menu_choose(int i)
{
    app.overlay = OV_NONE;
    if (i >= 0 && i < IM_COUNT)
        im_switch(i);
}

// Taps on the search page above the keyboard (or above the bar): the query,
// the chips, the results. True if it was one of those.
static bool tap_search(int x, int y)
{
    if (y < TAB_H || (y >= BAR_Y && !app.kb_up))
        return false;
    if (y < CHIPS_Y - 1)
    {
        if (x >= 228 && app.query[0])
            query_clear();
        else if (!app.kb_up)
            kb_raise();
        return true;
    }
    if (y < SEARCH_LIST_Y)
    {
        bool on_x;
        int k = ui_chip_at(x, y, &on_x);
        if (k == F_COUNT)
            filter_menu(-1);
        else if (k >= 0 && on_x)
        {
            search_filter_off(&app.sf, k);
            search_refresh();
        }
        else if (k >= 0)
            filter_menu(k == F_IN ? -1 : k);
        return true;
    }
    if (!app.kb_up && y < BAR_Y && x < SCROLL_X && lib_loaded())
        activate(app.scroll + (y - SEARCH_LIST_Y) / ROW_H);
    return true;
}

// ---- the file and folder picker: the launcher's .nds (Settings › Misc),
// the music folder (Settings › Browsing). A page past the one it's for.

static bool join_path(char *out, size_t size, const char *dir, const char *name)
{
    size_t l = strlen(dir);
    return (size_t)snprintf(out, size, "%s%s%s", dir, l && dir[l - 1] == '/' ? "" : "/", name) < size;
}

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool has_library(const char *dir)
{
    char p[300];
    struct stat st;
    return join_path(p, sizeof(p), dir, ".dsmusic/library.idx") && stat(p, &st) == 0;
}

// The folder a path is in: "/a/b" -> "/a", "/a" -> "/", "fat:/a" -> "fat:/".
// False at the card's top.
static bool parent_dir(char *p)
{
    char *s = strrchr(p, '/');
    if (s == NULL || s[1] == 0)
        return false;
    if (s == p || s[-1] == ':')
        s[1] = 0;
    else
        *s = 0;
    return true;
}

static int pick_cmp(const void *a, const void *b)
{
    const PickEntry *x = a, *y = b;
    if (x->dir != y->dir)
        return x->dir ? -1 : 1;         // folders first
    return strcasecmp(app.pick_names + x->name, app.pick_names + y->name);
}

// Up / Down while the highlighted row isn't in sight (none yet, or the
// view was moved by touch: a scroll bar, the options dragged): that press
// highlights the row in sight nearest to it (from none: Down the first one
// shown, Up the last), and the view stays. Without this the highlight went
// on from where it was, and the view jumped back there. top..bot: the rows
// in sight. true: it did.
static bool sel_into_sight(int *sel, int top, int bot, uint32_t rep)
{
    if (!(rep & (KEY_UP | KEY_DOWN)) || top > bot || (*sel >= top && *sel <= bot))
        return false;
    *sel = *sel < 0 ? ((rep & KEY_UP) ? bot : top) : (*sel < top ? top : bot);
    return true;
}

// Up / Down one row of n, stopping at the first and the last like the
// lists (they went round: held, the highlight never stopped); from none:
// Down the first, Up the last.
static int sel_step(int sel, int n, uint32_t rep)
{
    if (rep & KEY_UP)
        return sel < 0 ? n - 1 : (sel > 0 ? sel - 1 : 0);
    if (rep & KEY_DOWN)
        return sel < 0 ? 0 : (sel + 1 < n ? sel + 1 : n - 1);
    return sel;
}

// The rows of the settings page (or the picker) wholly in sight: top..bot.
static void set_rows_in_sight(int *top, int *bot)
{
    int scroll = app.picking ? app.pick_scroll : app.set_scroll[ui_page_depth(app.set_page)];
    int n = app.picking ? ui_pick_rows() : ui_set_count(app.set_page), room = SCREEN_H - SET_Y;
    *top = n;
    *bot = -1;
    for (int i = 0; i < n; i++)
    {
        int y = app.picking ? i * SET_H : ui_set_row_y(app.set_page, i) - SET_Y;
        int h = app.picking ? SET_H : ui_set_row_h(app.set_page, i);
        if (y >= scroll && y + h <= scroll + room)
        {
            *top = *top < i ? *top : i;
            *bot = i;
        }
    }
}

static void keep_in_view(int *scroll, int top, int h, int max)
{
    int room = SCREEN_H - SET_Y;
    if (top < *scroll)
        *scroll = top;
    if (top + h > *scroll + room)
        *scroll = top + h - room;
    *scroll = *scroll < 0 ? 0 : (*scroll > max ? max : *scroll);
}

static void pick_keep_sel(void)
{
    if (app.menu_sel >= 0)
        keep_in_view(&app.pick_scroll, app.menu_sel * SET_H, SET_H, ui_pick_max_scroll());
}

// The picker shows a folder: its folders and, for the launcher, its .nds files.
static void pick_load(const char *path)
{
    char dir[sizeof(app.pick_dir)];
    snprintf(dir, sizeof(dir), "%s", path);
    snprintf(app.pick_dir, sizeof(app.pick_dir), "%s", dir);
    app.pick_n = app.pick_scroll = 0;
    app.menu_sel = app.menu_sel >= 0 ? 0 : -1;      // by D-pad: from the first row
    app.menu_vis = 0;
    app.pick_has_lib = app.pick_for == PICK_MUSIC && has_library(dir);
    redraw = true;
    if (app.pick == NULL)
        app.pick = malloc(PICK_MAX * sizeof(PickEntry));
    if (app.pick_names == NULL)
        app.pick_names = malloc(PICK_NAMES);
    DIR *d = app.pick && app.pick_names ? opendir(dir) : NULL;
    if (d == NULL)
        return;
    int used = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && app.pick_n < PICK_MAX)
    {
        const char *n = e->d_name;
        size_t l = strlen(n);
        if (n[0] == '.' || used + (int)l + 1 > PICK_NAMES)
            continue;                   // ., .., hidden ones (.dsmusic)
        bool folder;
        if (e->d_type == DT_DIR || e->d_type == DT_REG)
            folder = e->d_type == DT_DIR;
        else
        {
            char full[300];
            folder = join_path(full, sizeof(full), dir, n) && is_dir(full);
        }
        if (!folder && (app.pick_for != PICK_LAUNCHER || l < 5 || strcasecmp(n + l - 4, ".nds") != 0))
            continue;
        memcpy(app.pick_names + used, n, l + 1);
        app.pick[app.pick_n++] = (PickEntry){ (uint16_t)used, folder, 0 };
        used += (int)l + 1;
    }
    closedir(d);
    qsort(app.pick, app.pick_n, sizeof(PickEntry), pick_cmp);
}

static void pick_open(int what)
{
    app.pick_for = (uint8_t)what;
    app.pick_back_sel = app.menu_sel;
    // it starts in the launcher's folder, or the one the music folder is in
    char start[sizeof(app.pick_dir)];
    const char *cur = what == PICK_LAUNCHER ? app.paths.launcher : music_root;
    snprintf(start, sizeof(start), "%s", cur[0] ? cur : "/");
    parent_dir(start);
    if (!is_dir(start))
        snprintf(start, sizeof(start), "/");
    app.picking = true;
    pick_load(start);
}

static void pick_close(void)
{
    app.picking = false;
    app.menu_sel = app.pick_back_sel;
    redraw = true;
}

// Up a folder (the one come from highlighted); at the top, back to the page.
static void pick_up(void)
{
    char dir[sizeof(app.pick_dir)], child[sizeof(app.pick_dir)];
    snprintf(dir, sizeof(dir), "%s", app.pick_dir);
    const char *s = strrchr(dir, '/');
    snprintf(child, sizeof(child), "%s", s ? s + 1 : "");
    if (!parent_dir(dir))
    {
        pick_close();
        return;
    }
    bool by_dpad = app.menu_sel >= 0;
    pick_load(dir);
    for (int i = 0; i < app.pick_n; i++)
        if (app.pick[i].dir && strcmp(app.pick_names + app.pick[i].name, child) == 0)
        {
            int row = ui_pick_first() + i;
            if (by_dpad)
                app.menu_sel = row;
            app.menu_vis = by_dpad ? row * SET_H : 0;
            keep_in_view(&app.pick_scroll, row * SET_H, SET_H, ui_pick_max_scroll());
        }
}

static void pick_choose(int i)
{
    int first = ui_pick_first();
    if (i < 0 || i >= ui_pick_rows())
        return;
    if (i < first)
    {
        if (app.pick_for == PICK_LAUNCHER)
        {
            app.paths.launcher[0] = 0;      // No launcher
            paths_save(&app.paths);
            pick_close();
        }
        else if (!app.pick_has_lib)
            toast("%s", txt(S_NO_LIBRARY_THERE));
        else
        {
            char dir[sizeof(app.pick_dir)];
            snprintf(dir, sizeof(dir), "%s", app.pick_dir);
            pick_close();
            music_switch(dir);
        }
        return;
    }
    const PickEntry *e = &app.pick[i - first];
    char full[sizeof(app.pick_dir)];
    if (!join_path(full, sizeof(full), app.pick_dir, app.pick_names + e->name))
        return;                         // too long a path
    if (e->dir)
        pick_load(full);
    else
    {
        snprintf(app.paths.launcher, sizeof(app.paths.launcher), "%s", full);
        paths_save(&app.paths);
        pick_close();
    }
}

static void pick_tap(int x, int y)
{
    if (y < 20)
    {
        if (x >= 224)
            app.overlay = OV_NONE;      // ×: out of the settings
        else if (x < 112)
            pick_up();                  // ‹
    }
    else if (y + app.pick_scroll >= SET_Y)
        pick_choose((y + app.pick_scroll - SET_Y) / SET_H);
    redraw = true;
}

static void pick_keys(uint32_t rep, uint32_t down)
{
    int n = ui_pick_rows(), first = ui_pick_first(), was = app.menu_sel;
    if (down & (KEY_B | KEY_LEFT))
        pick_up();
    else if ((down & KEY_RIGHT) && app.menu_sel >= first && app.menu_sel < n && app.pick[app.menu_sel - first].dir)
        pick_choose(app.menu_sel);
    else if (n > 0)
    {
        int top, bot;
        set_rows_in_sight(&top, &bot);
        if (sel_into_sight(&app.menu_sel, top, bot, rep))
            ;
        else
            app.menu_sel = sel_step(app.menu_sel, n, rep);
        if (down & KEY_A) pick_choose(app.menu_sel);
    }
    if (app.menu_sel != was)
        pick_keep_sel();                // moved by D-pad: in sight
}

static void set_change(int id)
{
    switch (id)
    {
    case SET_SCROLL_ALL: app.set.scroll_all ^= 1; break;
    case SET_CASE:
        app.set.case_sensitive ^= 1;
        lib_group_artists(app.set.case_sensitive);
        app.artist = -1;    // group numbers changed
        rebuild_list();
        select_index(0);
        break;
    case SET_PAUSE_LID: app.set.pause_on_lid ^= 1; break;
    case SET_AUTOPLAY: app.set.play_at_start ^= 1; break;
    case SET_BATT:
        app.set.batt_sound_off ^= 1;
        if (!app.set.batt_sound_off)
            player_chime();         // on: what it sounds like
        break;
    case SET_DITHER:
        app.set.dither ^= 1;
        eq_set_output(app.set.highcut, app.set.dither);
        break;
    case SET_COVER_BG: app.set.plain_bg ^= 1; break;
    case SET_LANG: lang_page_open(); return;
    case SET_MUSIC_DIR:
        if (app.mockup)
        {
            toast("%s", txt(S_MOCKUP_NOT_NOW));     // (its own music folder meanwhile)
            return;
        }
        pick_open(PICK_MUSIC);
        return;
    case SET_MOCKUP: mockup_set(!app.mockup); return;
    case SET_LAUNCHER: pick_open(PICK_LAUNCHER); return;
    case SET_LAUNCH_BUTTON:
    case SET_LAUNCH_HOLD:
    {
        uint8_t *on = id == SET_LAUNCH_BUTTON ? &app.set.launch_button : &app.set.launch_hold;
        *on ^= 1;
        if (*on && !app.paths.launcher[0])
            toast("%s", txt(S_PICK_LAUNCHER_FIRST));    // no use yet: which .nds
        break;
    }
    case SET_DEBUG:
        app.set.debug_screen ^= 1;
        app.debug_at = DEBUG_OFF;
        if (app.set.debug_screen)
            toast("%s", txt(S_DEBUG_HINT));
        break;
    case SET_SHUFFLE_W:
        app.set.shuffle_weighted ^= 1;
        apply_weighting();
        queue_reshuffle_rest();     // the songs still to come, in the new way
        app.thumb_track = LIB_NONE;
        break;
    default: return;
    }
    touch_state();
    redraw = true;
}

// ---- theme page
static uint16_t *theme_slot(int i)
{
    return i == 0 ? &app.theme.acc : (i == 1 ? &app.theme.bg : &app.theme.text);
}

// Up / Down go through the three colours, Pride and Presets (round); the
// circle keeps the last colour's while Pride or Presets is chosen.
static int theme_col;               // that colour

static void theme_select(int i)
{
    app.theme_sel = (i + THEME_SEL_PRESETS + 1) % (THEME_SEL_PRESETS + 1);
    if (app.theme_sel < THEME_SEL_PRIDE)
    {
        theme_col = app.theme_sel;
        app.theme_hsv = cp_rgb_to_hsv(*theme_slot(app.theme_sel), app.theme_hsv.h);
    }
    redraw = true;
}

// The picker's colour into the theme: the whole app changes at once.
static void theme_apply(void)
{
    if (app.theme_sel >= THEME_SEL_PRIDE)
        app.theme_sel = theme_col;      // the circle touched: back to the colour it shows
    *theme_slot(app.theme_sel) = cp_hsv_to_rgb(app.theme_hsv);
    palette_make(&app.theme);
    touch_state();
    redraw = true;
}

static void presets_open(bool open)
{
    if (open)
        app.pride_open = false;
    app.presets_open = open;
    app.menu_sel = -1;
    // the one in use is highlighted
    for (int i = 0; open && i < THEME_PRESETS; i++)
    {
        const Theme *t = &theme_presets[i].theme;
        if (t->bg == app.theme.bg && t->text == app.theme.text && t->acc == app.theme.acc)
            app.menu_sel = i;
    }
    redraw = true;
}

// ---- Pride: the play button's flag
static void pride_open(bool open)
{
    if (open && app.presets_open)
        app.presets_open = false;
    app.pride_open = open;
    // the one in use highlighted (by D-pad, else just marked) and in sight
    app.menu_sel = open && app.theme_sel == THEME_SEL_PRIDE ? app.set.pride : -1;
    int at = app.set.pride;
    app.pride_scroll = at < PRIDE_ROWS ? 0 : (at > PRIDE_COUNT - PRIDE_ROWS ? PRIDE_COUNT - PRIDE_ROWS : at - PRIDE_ROWS / 2);
    app.menu_vis = (app.menu_sel - app.pride_scroll) * 16;
    redraw = true;
}

static void pride_choose(int i)
{
    if (i >= 0 && i < PRIDE_COUNT)
    {
        app.set.pride = (uint8_t)i;
        touch_state();
    }
    pride_open(false);
}

static void preset_choose(int i)
{
    if (i >= 0 && i < THEME_PRESETS)
    {
        app.theme = theme_presets[i].theme;
        palette_make(&app.theme);
        theme_select(app.theme_sel);
        touch_state();
    }
    presets_open(false);
}

// ---- a setting's choices: a dropdown under its row
static bool by_stylus;              // set_activate from a tap

static void choice_open(int row)
{
    app.choice_back_sel = app.menu_sel;
    app.choice_row = row;
    app.choice_open = true;
    // came by D-pad: the one it is highlighted; by stylus: just marked
    app.menu_sel = !by_stylus && app.menu_sel >= 0 ? ui_choice_cur(ui_set_item(app.set_page, row)->id) : -1;
    app.menu_vis = app.menu_sel * DD_ROW;
    redraw = true;
}

static void choice_close(void)
{
    if (!app.choice_open)
        return;
    app.choice_open = false;
    app.menu_sel = app.choice_back_sel;
    redraw = true;
}

static void choice_choose(int i)
{
    int id = ui_set_item(app.set_page, app.choice_row)->id;
    choice_close();
    if (i < 0 || i >= ui_choice_count(id))
        return;
    switch (id)
    {
    case SET_RG:
        app.set.rg_mode = (uint8_t)i;
        player_set_volume(replaygain_volume());
        break;
    case SET_TIME_RIGHT: app.set.show_remaining = (uint8_t)i; break;
    case SET_KEYBOARD: app.set.keyboard = (uint8_t)i; break;
    case SET_CLOCK: app.set.clock_12h = (uint8_t)i; break;
    case SET_DATE: app.set.date_fmt = (uint8_t)i; break;
    default: return;
    }
    touch_state();
}

// ---- dropdowns: every menu is one (ui_dropdown: where it is, what it holds)
static DdKind dd_open(void)
{
    switch (app.overlay)
    {
    case OV_SORT: return DD_SORT;
    case OV_ROWMENU: return DD_ROWMENU;
    case OV_PL_ADD: return DD_PL_ADD;
    case OV_IM: return DD_IM;
    case OV_SLEEP: return DD_SLEEP;
    case OV_SETTINGS:
        if (app.set_page == PAGE_THEME && app.pride_open) return DD_PRIDE;
        if (app.set_page == PAGE_THEME && app.presets_open) return DD_PRESETS;
        if (app.choice_open && !app.picking) return DD_CHOICE;
        return DD_NONE;
    default: return DD_NONE;
    }
}

// ---- the sleep timer (the crescent in the player): the music fades out over
// its last 30 s and pauses; or it pauses at the end of the song playing.
const uint8_t sleep_minutes[SLEEP_CHOICES] = { 0, 15, 30, 45, 60, 90, 0 };
static bool sleep_fading;

int app_sleep_left(void)
{
    if (app.sleep == SLEEP_SONG)
        return -1;
    if (app.sleep <= 0)
        return 0;
    uint32_t left = app.sleep_until > ticks ? app.sleep_until - ticks : 0;
    return (int)((left + 3599) / 3600);
}

static void sleep_choose(int i)
{
    app.overlay = OV_NONE;
    if (i < 0 || i >= SLEEP_CHOICES)
        return;
    if (sleep_fading)
    {
        player_fade_out(0);         // the song's volume again
        sleep_fading = false;
    }
    app.sleep = i;
    if (i == 0)
        toast("%s", txt(S_SLEEP_OFF));
    else if (i == SLEEP_SONG)
        toast("%s", txt(S_SLEEP_AFTER));
    else
    {
        app.sleep_until = ticks + (uint32_t)sleep_minutes[i] * 3600;
        toast(txt(S_SLEEP_IN), sleep_minutes[i]);
    }
    redraw = true;
}

static void sleep_off(void)
{
    if (sleep_fading)
        player_fade_out(0);         // paused: the volume back for the next play
    sleep_fading = false;
    app.sleep = 0;
    redraw = true;
}

// Every loop: the fade, then the pause.
static void sleep_tick(void)
{
    if (app.sleep <= 0 || app.sleep == SLEEP_SONG)
        return;
    if (!sleep_fading && ticks + SLEEP_FADE >= app.sleep_until && player_state() == PLAYER_PLAYING)
    {
        uint32_t left = app.sleep_until > ticks ? app.sleep_until - ticks : 1;
        player_fade_out(left);
        sleep_fading = true;
    }
    if (ticks >= app.sleep_until)
    {
        if (player_state() == PLAYER_PLAYING)
            toggle_pause();
        sleep_off();
        touch_state();              // where it stopped
    }
}

static void dd_close(DdKind k)
{
    if (k == DD_PRIDE) pride_open(false);
    else if (k == DD_PRESETS) presets_open(false);
    else if (k == DD_CHOICE) choice_close();
    else app.overlay = OV_NONE;
    redraw = true;
}

static void dd_choose(DdKind k, int i)
{
    switch (k)
    {
    case DD_SORT: choose_sort(i); break;
    case DD_ROWMENU: row_menu_choose(i); break;
    case DD_PL_ADD: pl_picker_choose(i); break;
    case DD_IM: im_menu_choose(i); break;
    case DD_PRESETS: preset_choose(i); break;
    case DD_PRIDE: pride_choose(i); break;
    case DD_CHOICE: choice_choose(i); break;
    case DD_SLEEP: sleep_choose(i); break;
    default: break;
    }
    redraw = true;
}

// Up / Down, A, B; the highlighted one is kept in sight.
static void dd_keys(DdKind k, uint32_t rep, uint32_t down)
{
    Dropdown d;
    if (!ui_dropdown(k, &d))
        return;
    if (down & KEY_B)
    {
        dd_close(k);
        return;
    }
    int top = d.scroll ? *d.scroll : 0, bot = d.scroll && *d.scroll + d.rows < d.n ? *d.scroll + d.rows - 1 : d.n - 1;
    int was = app.menu_sel;
    if (sel_into_sight(&app.menu_sel, top, bot, rep))
        ;
    else
        app.menu_sel = sel_step(app.menu_sel, d.n, rep);
    // moved by the D-pad: in sight. Only then: every frame, it pulled the
    // options back to it as soon as the stylus let go of their scroll bar.
    if (d.scroll && app.menu_sel >= 0 && app.menu_sel != was)
    {
        if (app.menu_sel < *d.scroll)
            *d.scroll = app.menu_sel;
        if (app.menu_sel >= *d.scroll + d.rows)
            *d.scroll = app.menu_sel - d.rows + 1;
    }
    if ((down & KEY_A) && app.menu_sel >= 0 && app.menu_sel < d.n)
        dd_choose(k, app.menu_sel);
}

// Its scroll bar at y, a row at a time (like the lists').
static void dd_scroll_to_y(int y)
{
    Dropdown d;
    if (!ui_dropdown(dd_open(), &d) || !d.scroll)
        return;
    int top = d.y0 + 20, h = DD_ROW * d.rows, max = d.n - d.rows;
    int s = (y - top) * (max + 1) / h;
    *d.scroll = s < 0 ? 0 : (s > max ? max : s);
    redraw = true;
}

// A tap: an option chosen; on the box nothing; beside it, it closes.
static void dd_tap(DdKind k, int x, int y)
{
    Dropdown d;
    int at = ui_dropdown(k, &d) ? ui_dd_at(&d, x, y) : DD_AT_OUT;
    if (at >= 0)
        dd_choose(k, at);
    else if (at == DD_AT_OUT)
        dd_close(k);
}

// The stylus on the theme page (below the header). down: it just touched.
static bool theme_touch(int x, int y, bool down)
{
    if (down)
    {
        app.theme_drag = CP_NONE;
        if (x >= THEME_CHIP_X && x < THEME_CHIP_X + THEME_CHIP_W)
        {
            for (int i = 0; i < 3; i++)
            {
                int cy = THEME_CHIP_Y + i * THEME_CHIP_PITCH;
                if (y >= cy - 3 && y < cy + THEME_CHIP_H + 3)
                {
                    theme_select(i);
                    return true;
                }
            }
            if (y >= THEME_PRESETS_Y && y < THEME_PRESETS_Y + THEME_CHIP_H)
            {
                presets_open(true);
                return true;
            }
            if (y >= THEME_PRIDE_Y && y < THEME_PRIDE_Y + THEME_CHIP_H)
            {
                pride_open(true);
                return true;
            }
        }
        app.theme_drag = cp_part_at(x, y);
    }
    if (app.theme_drag == CP_RING)
        app.theme_hsv.h = cp_hue_at(x, y);
    else if (app.theme_drag == CP_TRIANGLE)
        cp_sv_at(app.theme_hsv.h, x, y, &app.theme_hsv.s, &app.theme_hsv.v);
    else
        return false;
    theme_apply();
    return true;
}

static void set_open_page(int page)
{
    if (page == PAGE_THEME)
        theme_select(app.theme_sel);
    *(ui_page_depth(page) == 1 ? &app.set_back_sel : &app.set_back_sel2) = app.menu_sel;
    // came by D-pad: the highlight starts on the first row (About has none)
    app.menu_sel = app.menu_sel >= 0 && ui_set_count(page) > 0 ? 0 : -1;
    if (ui_page_parent(page) != PAGE_TOP)
        app.page_t = 0;             // a page in a page: its page (fully there) is what it slides in over
    app.set_page = app.set_shown = page;
    app.set_scroll[ui_page_depth(page)] = 0;
    redraw = true;
}

static void set_back(void)
{
    if (app.set_page == PAGE_TOP)
        return;
    if (app.set_shown != app.set_page)
    {
        // still sliding back out of a page in a page: that's done now
        app.set_shown = app.set_page;
        app.page_t = TAB_TICKS;
    }
    int parent = ui_page_parent(app.set_page);
    app.set_page = parent;          // set_shown stays while it slides back out
    app.menu_sel = parent == PAGE_TOP ? app.set_back_sel : app.set_back_sel2;
    redraw = true;
}

// A row of the settings page that's showing: open its page or change it.
// The high cut's slider at a position: 0 .. 7 its edges (12.0 .. 15.5 kHz),
// 8 off (the right end).
static void highcut_to(int pos)
{
    pos = pos < 0 ? 0 : (pos > EQ_HIGHCUT_STEPS ? EQ_HIGHCUT_STEPS : pos);
    int k = pos == EQ_HIGHCUT_STEPS ? 0 : pos + 1;
    if (k == app.set.highcut)
        return;
    app.set.highcut = (uint8_t)k;
    eq_set_output(app.set.highcut, app.set.dither);
    touch_state();
    redraw = true;
}

static int highcut_pos(void)
{
    return app.set.highcut ? app.set.highcut - 1 : EQ_HIGHCUT_STEPS;
}

static void highcut_at(int x)
{
    int step = (SLIDER_X1 - SLIDER_X0) / EQ_HIGHCUT_STEPS;
    highcut_to((x - SLIDER_X0 + step / 2) / step);
}

static void set_activate(int i)
{
    if (i < 0 || i >= ui_set_count(app.set_page))
        return;
    const SetItem *it = ui_set_item(app.set_page, i);
    if (it->kind == SI_PAGE)
        set_open_page(it->id);
    else if (ui_choice_count(it->id) > 0)
        choice_open(i);             // its choices, under it
    else
        set_change(it->id);
}

// ------------------------------------------------------------------ touch

static struct {
    bool down;
    int x0, y0, x, y;
    uint32_t start;
    bool moved, held;
} tp;

static void tab_tap(int x)
{
    for (int i = 0; i < TAB_COUNT; i++)
    {
        if (x < tab_x[i] || x >= tab_x[i + 1])
            continue;
        bool has_filter = (i == TAB_ARTIST && app.artist >= 0) || (i == TAB_ALBUM && app.album != LIB_NONE);
        if (has_filter && x >= tab_x[i + 1] - 18)
        {
            // the × clears this filter
            if (i == TAB_ARTIST)
                app.artist = -1;
            else
                app.album = LIB_NONE;
            browse_to(app.tab, 0);
            return;
        }
        browse_to((Tab)i, 0);
        return;
    }
}

static void scroll_to_y(int y)
{
    int rows = list_rows();
    int max_scroll = app.n_items > rows ? app.n_items - rows : 0;
    int h = rows * ROW_H;
    int s = (y - list_y()) * (max_scroll + 1) / h;
    if (s < 0) s = 0;
    if (s > max_scroll) s = max_scroll;
    app.scroll = s;
    if (app.sel < s) app.sel = s;
    if (app.sel >= s + rows) app.sel = s + rows - 1;
    app.sel_frame = app.frame;
    app.sel_vis = (app.sel - app.scroll) * ROW_H;
    ListView v;
    if (list_view(&v) && v.id != LV_QUEUE)
        ;                           // sync_lists draws what changed
    else if (app.scroll_drag && !app.player_mode && app.tab != TAB_SEARCH)
        redraw_b = true;
    else
        redraw = true;
}

static uint32_t seek_ms_at(int x)
{
    uint32_t dur = player_duration_ms();
    if (x < 16) x = 16;
    if (x > 240) x = 240;
    return (uint32_t)((uint64_t)dur * (x - 16) / 224);
}

static int queue_row_at(int y)
{
    return app.q_scroll + (y - 20) / ROW_H;
}

static void tap_browser(int x, int y)
{
    if (app.overlay == OV_FILTER)
    {
        filter_tap(x, y);
        redraw = true;
        return;
    }
    if (app.overlay == OV_PL_ASK)
    {
        int r = y - (PLASK_Y + 20);
        pl_ask_answer(x >= PLASK_X && x < PLASK_X + PLASK_W && r >= 0 && r < ROW_H);   // Delete, else Keep
        redraw = true;
        return;
    }
    if (app.tab == TAB_SEARCH && tap_search(x, y))
    {
        redraw = true;
        return;
    }
    if (y < TAB_H)
        tab_tap(x);
    else if (y < BAR_Y && x < SCROLL_X && lib_loaded())
        activate(app.scroll + (y - LIST_Y) / ROW_H);
    else if (y >= BAR_Y)
    {
        if (x < 32) toggle_pause();
        else if (x < 64) next_song(false);
        else if (x < 100) toggle_add_mode();
        else if (x >= 104 && x < 152) slide_to(true);
        else if (x >= 160 && x < 192) open_sort_menu();
        else if (x >= 192 && x < 224) cycle_brightness();
        else if (x >= 224)
        {
            app.overlay = OV_SETTINGS;
            app.menu_sel = app.set_back_sel = app.set_back_sel2 = -1;
            app.set_page = app.set_shown = PAGE_TOP;
            app.page_t = 0;
            app.set_scroll[0] = app.set_scroll[1] = app.set_scroll[2] = 0;
            app.picking = false;
            app.pick_t = 0;
        }
    }
    redraw = true;
}

// One of a song's artists (k: which of its artist tag's values) in the
// browser: their albums, the song's one selected.
static void browse_artist_of(uint32_t t, int k)
{
    if (t == LIB_NONE)
        return;
    uint32_t ids[16];
    int n = lib_tag_ids(t, "artist", ids, 16);
    int g = k >= 0 && k < n ? lib_value_group(ids[k]) : -1;
    if (g < 0)
        g = lib_track_group(t);
    if (g < 0)
        return;
    app.artist = g;
    app.album = LIB_NONE;
    show_tab(TAB_ALBUM);
    uint32_t album = lib_track(t)->album;
    for (int i = 0; i < app.n_items; i++)
        if (app.items[i].kind == ITEM_ALBUM && app.items[i].id == album)
        {
            select_index(i);
            break;
        }
    slide_to(false);
    redraw = true;
}

// ------------------------------------------------------------------ equalizer

static void eq_apply(void)
{
    eq_set(app.set.eq_gain);
    touch_state();
    redraw = true;
}

// A profile (0: Flat): its gains are heard within half a second.
static void eq_choose(int p)
{
    if (p < 0 || p > eqp_count())
        return;
    app.set.eq_profile = (uint8_t)p;
    memcpy(app.set.eq_gain, app_eq_profile_gain(p), EQ_BANDS);
    eq_apply();
}

static void eq_band_to(int b, int v)
{
    v = v < EQ_MIN ? EQ_MIN : (v > EQ_MAX ? EQ_MAX : v);
    if (app.set.eq_gain[b] == v)
        return;
    app.set.eq_gain[b] = (int8_t)v;
    eq_apply();
}

static int eq_db_at(int y)
{
    int d = EQ_ZERO_Y - y;
    return (d >= 0 ? d + EQ_DB_PX / 2 : d - EQ_DB_PX / 2) / EQ_DB_PX;
}

static int eq_band_at(int x)
{
    if (x < (EQ_BAND_X(0) + EQ_BAND_X(1)) / 2)
        return 0;
    return x < (EQ_BAND_X(1) + EQ_BAND_X(2)) / 2 ? 1 : 2;
}

static void eq_open(void)
{
    app.overlay = OV_EQ;
    app.eq_sliders = false;
    app.eq_drag_band = app.eq_drag_from = app.eq_drag_to = -1;
    app.eq_ask = false;
}

// Save: over the chosen profile; Flat changed: a new one, named first.
static void eq_save(void)
{
    if (!app_eq_edited())
        return;
    if (app.set.eq_profile > 0)
    {
        eqp_set_gain(app.set.eq_profile - 1, app.set.eq_gain);
        eqp_save();
        redraw = true;
        return;
    }
    if (eqp_count() >= EQP_MAX)
    {
        toast("%s", txt(S_EQ_FULL));
        return;
    }
    name_start(NAME_EQ);
}

static void eq_name_done(void)
{
    if (!app.eq_name[0])
        return;
    if (app.name_for != NAME_EQ)
    {
        pl_name_done();
        return;
    }
    int i = eqp_add(app.eq_name, app.set.eq_gain);
    if (i >= 0)
    {
        eqp_save();
        app.set.eq_profile = (uint8_t)(i + 1);
        touch_state();
    }
    eq_open();                      // back to the panel
}

static void eq_ask(void)
{
    if (app.set.eq_profile == 0)
        return;
    app.eq_ask = true;
    app.eq_ask_sel = 0;
}

static void eq_delete(void)
{
    eqp_remove(app.set.eq_profile - 1);
    eqp_save();
    app.eq_ask = false;
    eq_choose(0);
}

// A saved profile put in another place: the chosen one stays chosen.
static void eq_move(int from, int to)
{
    if (from == to)
        return;
    eqp_move(from, to);
    eqp_save();
    int c = app.set.eq_profile - 1;
    if (c == from)
        c = to;
    else if (c >= 0 && from < c && to >= c)
        c--;
    else if (c >= 0 && from > c && to <= c)
        c++;
    app.set.eq_profile = (uint8_t)(c + 1);
    touch_state();
}

static void tap_eq(int x, int y)
{
    redraw = true;
    if (app.eq_ask)
    {
        int ry = y - (EQ_ASK_Y + 20);
        if (x >= EQ_ASK_X && x < EQ_ASK_X + EQ_ASK_W && ry >= 0 && ry < ROW_H)
            eq_delete();
        else
            app.eq_ask = false;     // Keep, or beside the question
        return;
    }
    if (y < 20)
    {
        if (x >= 224)
            app.overlay = OV_NONE;
    }
    else if (x < EQ_LIST_W && y < EQ_LINE_Y)
    {
        if (y < EQ_OWN_Y - 1)
            eq_choose(0);
        else if (y >= EQ_OWN_Y && (y - EQ_OWN_Y) / ROW_H < eqp_count())
            eq_choose((y - EQ_OWN_Y) / ROW_H + 1);
    }
    else if (y >= EQ_LINE_Y)
    {
        int sx, sw, dx, dw;
        ui_eq_buttons(&sx, &sw, &dx, &dw);
        if (x >= sx && x < sx + sw)
            eq_save();
        else if (x >= dx && x < dx + dw)
            eq_ask();
    }
}

// ×, B: not saved, back to where it came from
static void name_cancel(void)
{
    if (app.name_for == NAME_EQ)
        eq_open();
    else
        app.overlay = app.name_for == NAME_PL_QUEUE ? OV_QUEUE : OV_NONE;
}

static void tap_eq_name(int x, int y)
{
    if (y < 20 && x >= 224)
        name_cancel();
    else if (y >= FIELD_Y && y < FIELD_Y + 20 && x >= 228)
        app.eq_name[0] = 0;
    redraw = true;
}

// D-pad: X switches between the profiles (Up / Down) and the sliders (Left /
// Right: which, Up / Down: 1 dB); A saves, Y deletes (asks first), B closes.
static void eq_keys(uint32_t down, uint32_t rep)
{
    if (app.eq_ask)
    {
        if (rep & (KEY_UP | KEY_DOWN))
            app.eq_ask_sel ^= 1;
        if (down & KEY_A)
        {
            if (app.eq_ask_sel == 0)
                eq_delete();
            else
                app.eq_ask = false;
        }
        if (down & KEY_B)
            app.eq_ask = false;
        return;
    }
    if (down & KEY_X)
        app.eq_sliders = !app.eq_sliders;
    if (app.eq_sliders)
    {
        if ((rep & KEY_LEFT) && app.eq_band > 0)
            app.eq_band--;
        if ((rep & KEY_RIGHT) && app.eq_band < EQ_BANDS - 1)
            app.eq_band++;
        if (rep & KEY_UP)
            eq_band_to(app.eq_band, app.set.eq_gain[app.eq_band] + 1);
        if (rep & KEY_DOWN)
            eq_band_to(app.eq_band, app.set.eq_gain[app.eq_band] - 1);
    }
    else if (rep & (KEY_UP | KEY_DOWN))
        eq_choose(app.set.eq_profile + ((rep & KEY_DOWN) ? 1 : -1));
    if (down & KEY_A)
        eq_save();
    if (down & KEY_Y)
        eq_ask();
    if (down & KEY_B)
        app.overlay = OV_NONE;
}

static void tap_player(int x, int y)
{
    if (y >= PANEL_DOWN)
    {
        // a tab: back to browsing
        tab_tap(x);
        slide_to(false);
        return;
    }
    if (app.overlay == OV_INFO)
    {
        int sy = INFO_Y + INFO_RATING_ROW * 16, sx = ui_info_value_x() - 1;
        if (y < 20 && x >= 224)
            app.overlay = OV_NONE;
        else if (y >= sy - 4 && y < sy + 20 && x >= sx && x < sx + 5 * INFO_STAR_W)
        {
            // a star: that many; the last lit one again: none
            int stars = (x - sx) / INFO_STAR_W + 1;
            uint32_t t = app_current_track();
            if (t != LIB_NONE)
                rate_current(app_song_rating(t) == stars ? 0 : stars);
        }
        redraw = true;
        return;
    }
    if (app.overlay == OV_QUEUE)
    {
        if (y < 20)
        {
            if (x >= 224)
                app.overlay = OV_NONE;
            else if (x >= Q_SAVE_X - 6 && x < Q_SAVE_X + 22 && queue_count() > 0)
                name_start(NAME_PL_QUEUE);  // 💾: the queue as a playlist
        }
        else if (y < 20 + ROWS * ROW_H && x < SCROLL_X)
        {
            int i = queue_row_at(y);
            if (i < queue_count())
            {
                if (x >= 220 && i != queue_pos())
                {
                    if (app.q_sel > i)
                        app.q_sel--;        // the same song stays highlighted
                    queue_remove(i);
                    app.thumb_track = LIB_NONE;
                    touch_state();
                }
                else
                {
                    queue_choose(i);
                    app.q_sel = i;          // the D-pad goes on from the song tapped
                    app.q_vis = (i - app.q_scroll) * ROW_H;
                }
            }
        }
        redraw = true;
        return;
    }
    if (app.overlay == OV_EQ)
    {
        tap_eq(x, y);
        return;
    }
    int who = ui_player_artist_at(x, y);
    if (who >= 0)
    {
        browse_artist_of(app_current_track(), who);
        return;
    }
    int cy = 100;
    if (y >= cy - 24 && y < cy + 24)
    {
        if (x < 48) shuffle_cycle();
        else if (x < 100) previous_song();
        else if (x < 156) toggle_pause();
        else if (x < 204) next_song(false);
        else { queue_set_repeat((queue_repeat() + 1) % 3); app.thumb_track = LIB_NONE; touch_state(); }
    }
    else if (y >= 132 && y < 164)
    {
        if (x < 34) app.overlay = OV_INFO;
        else if (x < 62) eq_open();
        else if (x >= 104 && x < 152) slide_to(false);
        else if (x >= SLEEP_X0 && x < SLEEP_X1) { app.overlay = OV_SLEEP; app.menu_sel = -1; }
        else if (x >= HOLD_X0 && x < HOLD_X1) hold_toggle();
        else if (x >= HOLD_X1) { app.overlay = OV_QUEUE; app.q_sel = -1; app.q_drag_from = -1;
                             app.q_scroll = queue_pos() > 2 ? queue_pos() - 2 : 0; }
    }
    redraw = true;
}

static void tap_settings(int x, int y)
{
    if (app.picking)
    {
        if (app.pick_t == TAB_TICKS)
            pick_tap(x, y);
        return;
    }
    if (app.lang_open)
    {
        if (app.lang_t == TAB_TICKS)
            lang_tap(x, y);
        return;
    }
    if (y < 20)
    {
        if (x >= 224)
            app.overlay = OV_NONE;
        else if (x >= LAUNCH_X - 8 && app.set.launch_button && app.paths.launcher[0])
            launch_start();             // 🚀
        else if (x < 112)
            set_back();                 // ‹
    }
    else if (ui_set_row_at(app.set_page, y) >= 0)
    {
        by_stylus = true;
        set_activate(ui_set_row_at(app.set_page, y));
        by_stylus = false;
    }
    redraw = true;
}

// The button under the stylus, to light it up.
static int button_at(int x, int y)
{
    if (app.overlay == OV_EQ && !app.eq_ask && app_panel_offset() == PANEL_DOWN && y >= EQ_LINE_Y
        && y < PANEL_DOWN)
    {
        int sx, sw, dx, dw;
        ui_eq_buttons(&sx, &sw, &dx, &dw);
        if (x >= sx && x < sx + sw) return BTN_EQ_SAVE;
        if (x >= dx && x < dx + dw) return BTN_EQ_DELETE;
    }
    if (app.overlay != OV_NONE)
        return BTN_NONE;
    int oy = app_panel_offset();
    if (oy == 0 && y >= BAR_Y)
    {
        if (x < 32) return BTN_PLAY;
        if (x < 64) return BTN_NEXT;
        if (x < 100) return BTN_ADD;
        if (x >= 104 && x < 152) return BTN_DOWN;
        if (x >= 160 && x < 192) return BTN_SORT;
        if (x >= 192 && x < 224) return BTN_BRIGHT;
        if (x >= 224) return BTN_SETTINGS;
        return BTN_NONE;
    }
    if (oy == PANEL_DOWN && y < PANEL_DOWN)
    {
        if (y >= 76 && y < 124)
        {
            if (x < 48) return BTN_SHUFFLE;
            if (x < 100) return BTN_PREV;
            if (x < 156) return BTN_PPLAY;
            if (x < 204) return BTN_PNEXT;
            return BTN_REPEAT;
        }
        if (y >= 132 && y < 164)
        {
            if (x < 34) return BTN_INFO;
            if (x < 62) return BTN_EQ;
            if (x >= 104 && x < 152) return BTN_UP;
            if (x >= SLEEP_X0 && x < SLEEP_X1) return BTN_SLEEP;
            if (x >= HOLD_X0 && x < HOLD_X1) return BTN_HOLD;
            if (x >= HOLD_X1) return BTN_QUEUE;
        }
    }
    return BTN_NONE;
}

// Light a button briefly (for the buttons that keys also press).
static void flash(int id)
{
    app.press_id = id;
    app.press_down = false;
    app.press_until = app.frame + 6;
    redraw_b = true;            // (the buttons are on the bottom screen)
}

static int fdrag_from;              // filter choices: where the stylus started scrolling them

static int *set_scroll_now(void)
{
    return &app.set_scroll[ui_page_depth(app.set_page)];
}

static int set_max_scroll_now(void)
{
    return app.picking ? ui_pick_max_scroll() : ui_set_max_scroll(app.set_page);
}

// The settings page's (or the picker's) scroll bar at y: like the lists',
// a row at a time.
static void set_scroll_to_y(int y)
{
    int max = set_max_scroll_now(), steps = (max + SET_H - 1) / SET_H;
    int s = (y - 20) * (steps + 1) / (SCREEN_H - 20);
    s = s < 0 ? 0 : (s > steps ? steps : s);
    *(app.picking ? &app.pick_scroll : set_scroll_now()) = s * SET_H < max ? s * SET_H : max;
    redraw = true;
}

// The settings page (or the picker) is in place, not sliding.
static bool settings_still(void)
{
    if (app.lang_open || app.lang_t)
        return false;               // the language page: no scroll bar
    if (app.picking || app.pick_t)
        return app.picking && app.pick_t == TAB_TICKS;
    return app.page_t == (app.set_page != PAGE_TOP && app.set_page == app.set_shown ? TAB_TICKS : 0);
}

static void touch_down(int x, int y)
{
    app.press_id = button_at(x, y);
    app.press_down = app.press_id != BTN_NONE;
    tp = (typeof(tp)){ true, x, y, x, y, ticks, false, false };
    int oy = app_panel_offset();
    if (kb_ready() && y >= KB_Y)
    {
        kb_touch_down(x, y);
        tp.held = true;             // keys are handled on their own, not as taps
        mark_key(app.key_down);     // lit (⌫ deleting: the query asks for more)
        return;
    }
    Dropdown dd;
    bool dd_on = ui_dropdown(dd_open(), &dd);
    fdrag_from = dd_on && dd.scroll ? *dd.scroll : *fpage_scroll();
    if (dd_on)
    {
        // a dropdown: its scroll bar follows the stylus; the rest is a tap or a drag
        if (ui_dd_at(&dd, x, y) == DD_AT_BAR)
        {
            app.dd_bar_drag = true;
            dd_scroll_to_y(y);
            tp.held = true;         // not a tap
        }
    }
    else if (app.overlay == OV_SETTINGS && x >= SCROLL_X && y >= 20 && settings_still() && set_max_scroll_now() > 0)
    {
        // a page longer than the screen: its scroll bar, like the lists'
        app.set_bar_drag = true;
        set_scroll_to_y(y);
        tp.held = true;             // not a tap
    }
    else if (app.overlay == OV_NONE && oy == 0 && x >= SCROLL_X && y >= list_y() && y < BAR_Y && app.n_items > list_rows()
        && !(app.tab == TAB_SEARCH && app.kb_up))
    {
        app.scroll_drag = true;
        scroll_to_y(y);
    }
    else if (app.overlay == OV_NONE && oy == PANEL_DOWN && y >= 30 && y < 60 && player_path() != NULL)
    {
        // the knob grows and follows the stylus: the bar and the times only (app_tick_all)
        app.seek_drag = true;
        app.seek_preview_ms = seek_ms_at(x);
        return;
    }
    else if (app.overlay == OV_QUEUE && oy == PANEL_DOWN && x >= SCROLL_X && y >= 20 && y < 20 + ROWS * ROW_H)
    {
        int max = queue_count() > ROWS ? queue_count() - ROWS : 0;
        app.q_scroll = (y - 20) * (max + 1) / (ROWS * ROW_H);
        tp.held = true;     // not a tap
    }
    else if (app.overlay == OV_SETTINGS && app.set_page == PAGE_THEME && app.page_t == TAB_TICKS && y >= 20
             && theme_touch(x, y, true))
        tp.held = true;
    else if (app.overlay == OV_SETTINGS && app.page_t == TAB_TICKS && !app.picking && ui_set_row_at(app.set_page, y) >= 0
             && ui_set_item(app.set_page, ui_set_row_at(app.set_page, y))->kind == SI_SLIDER)
    {
        // the slider: where the stylus is, then follows it
        app.slider_drag = true;
        highcut_at(x);
        tp.held = true;
    }
    else if (app.overlay == OV_EQ && oy == PANEL_DOWN && !app.eq_ask && x > EQ_LIST_W && y >= 20 && y < EQ_LINE_Y)
    {
        // a slider: where the stylus is, then follows it
        app.eq_drag_band = eq_band_at(x);
        eq_band_to(app.eq_drag_band, eq_db_at(y));
        tp.held = true;
    }
    redraw = true;
}

static void touch_move_on(int x, int y);

// The stylus held: drawn again only for what it changed. Held still, or
// moving without dragging anything: nothing. Everything it does is on the
// bottom screen, except the keyboard (the search on top) and the colors.
static void touch_move(int x, int y)
{
    bool moved = tp.moved, held = tp.held, pressed = app.press_down;
    int press_id = app.press_id;
    Overlay ov = app.overlay;
    bool still = x == tp.x && y == tp.y;
    ListView lv;
    bool full = redraw;
    redraw = false;
    touch_move_on(x, y);
    bool any = redraw;
    redraw = full;
    if (kb_pressing || app.theme_drag != CP_NONE)
        redraw |= any;
    else if (list_view(&lv) && lv.bar && (app.scroll_drag || (lv.id == LV_QUEUE && tp.x0 >= SCROLL_X))
             && tp.held == held && app.press_down == pressed && app.press_id == press_id && app.overlay == ov)
        ;                           // a list's scroll bar dragged: sync_lists draws what changed
    else if (app.seek_drag && app.press_down == pressed && app.press_id == press_id && app.overlay == ov)
        ;                           // the seek knob dragged: the bar and the times (app_tick_all)
    else if (any && (tp.moved != moved || tp.held != held || app.press_down != pressed || app.press_id != press_id
                     || app.overlay != ov || (tp.moved && !still)))
        redraw_b = true;
}

static void touch_move_on(int x, int y)
{
    tp.x = x;
    tp.y = y;
    if (abs(x - tp.x0) > TAP_SLOP || abs(y - tp.y0) > TAP_SLOP)
    {
        tp.moved = true;
        app.press_down = false;
        app.press_id = BTN_NONE;    // slid off: no tap, no light
    }
    if (kb_pressing)
    {
        int was = app.key_down, acc = app.acc_key, sel = app.acc_sel;
        Overlay ov = app.overlay;
        kb_touch_move(x, y);
        if (app.acc_key != acc || app.acc_sel != sel || app.overlay != ov)
            redraw = true;          // a letter's other forms, the input methods' list
        else if (app.key_down != was)
        {
            mark_key(was);          // slid onto another key: those two
            mark_key(app.key_down);
        }
        return;
    }
    Dropdown dd;
    if (tp.moved && !app.dd_bar_drag && ui_dropdown(dd_open(), &dd) && dd.scroll)
    {
        // drag the options
        int max = dd.n > dd.rows ? dd.n - dd.rows : 0;
        int s = fdrag_from + (tp.y0 - y) / DD_ROW;
        *dd.scroll = s < 0 ? 0 : (s > max ? max : s);
        redraw = true;
        return;
    }
    if (app.overlay == OV_FILTER && app.fpage >= 0 && tp.moved)
    {
        // drag the choices
        int n = fpage_count();
        int max = n > FMENU_ROWS ? n - FMENU_ROWS : 0;
        int s = fdrag_from + (tp.y0 - y) / 16;
        *fpage_scroll() = s < 0 ? 0 : (s > max ? max : s);
        redraw = true;
        return;
    }
    if (app.scroll_drag)
        scroll_to_y(y);
    else if (app.set_bar_drag)
        set_scroll_to_y(y);
    else if (app.seek_drag)
        app.seek_preview_ms = seek_ms_at(x);
    else if (app.dd_bar_drag)
        dd_scroll_to_y(y);
    else if (app.theme_drag != CP_NONE)
        theme_touch(x, y, false);
    else if (app.eq_drag_band >= 0)
        eq_band_to(app.eq_drag_band, eq_db_at(y));
    else if (app.slider_drag)
        highcut_at(x);
    else if (app.eq_drag_from >= 0)
    {
        int to = y < EQ_OWN_Y ? 0 : (y - EQ_OWN_Y) / ROW_H;
        app.eq_drag_to = to >= eqp_count() ? eqp_count() - 1 : to;
    }
    else if (app.q_drag_from >= 0)
    {
        int to = queue_row_at(y < 20 ? 20 : y);
        if (y < 28 && app.q_scroll > 0) app.q_scroll--;
        if (y > 20 + ROWS * ROW_H - 8 && app.q_scroll + ROWS < queue_count()) app.q_scroll++;
        if (to >= queue_count()) to = queue_count() - 1;
        if (to < 0) to = 0;
        app.q_drag_to = to;
    }
    else if (app.pl_drag_from >= 0)
    {
        int rows = list_rows();
        if (y < list_y() + 8 && app.scroll > 1)
            app.scroll--;
        if (y >= list_y() + rows * ROW_H - 8 && app.scroll + rows < app.n_items)
            app.scroll++;
        int to = app.scroll + (y < list_y() ? 0 : (y - list_y()) / ROW_H);
        app.pl_drag_to = to < 1 ? 1 : (to >= app.n_items ? app.n_items - 1 : to);    // below ‹
    }
    else if (app.overlay == OV_QUEUE && x >= SCROLL_X)
    {
        int max = queue_count() > ROWS ? queue_count() - ROWS : 0;
        int s = (y - 20) * (max + 1) / (ROWS * ROW_H);
        app.q_scroll = s < 0 ? 0 : (s > max ? max : s);
    }
    else if (!tp.moved && !tp.held && ticks - tp.start >= HOLD_TICKS)
    {
        tp.held = true;
        int oy = app_panel_offset();
        if (oy == 0 && app.overlay == OV_NONE && tp.y0 >= list_y() && tp.y0 < BAR_Y && tp.x0 < SCROLL_X
            && !(app.tab == TAB_SEARCH && app.kb_up))
        {
            int i = app.scroll + (tp.y0 - list_y()) / ROW_H;
            if (pl_draggable(i))
            {
                // a playlist's song: lifted; moved, it goes to another place, let go, its menu
                select_index(i);
                app.pl_drag_from = app.pl_drag_to = i;
            }
            else
                open_row_menu(i);
        }
        else if (oy == PANEL_DOWN && app.overlay == OV_QUEUE && tp.y0 >= 20 && tp.y0 < 20 + ROWS * ROW_H)
        {
            int i = queue_row_at(tp.y0);
            if (i < queue_count())
                app.q_drag_from = app.q_drag_to = i;
        }
        else if (oy == PANEL_DOWN && app.overlay == OV_EQ && !app.eq_ask && tp.x0 < EQ_LIST_W
                 && tp.y0 >= EQ_OWN_Y && (tp.y0 - EQ_OWN_Y) / ROW_H < eqp_count())
            app.eq_drag_from = app.eq_drag_to = (tp.y0 - EQ_OWN_Y) / ROW_H;     // Flat stays on top
    }
    redraw = true;
}

static void touch_up(void)
{
    tp.down = false;
    app.theme_drag = CP_NONE;
    if (app.press_down)
    {
        app.press_down = false;
        app.press_until = app.frame + 6;    // stays lit a moment after the tap
    }
    if (kb_pressing)
    {
        kb_touch_up();
        return;
    }
    if (app.scroll_drag)
        app.scroll_drag = false;
    else if (app.set_bar_drag)
        app.set_bar_drag = false;
    else if (app.dd_bar_drag)
        app.dd_bar_drag = false;
    else if (app.seek_drag)
    {
        app.seek_drag = false;
        player_seek_ms(app.seek_preview_ms);
        touch_state();
        return;                     // (the knob shrinks where it was let go: the bar only)
    }
    else if (app.q_drag_from >= 0)
    {
        // the highlighted song stays highlighted where it is now
        int from = app.q_drag_from, to = app.q_drag_to;
        if (app.q_sel == from)
            app.q_sel = to;
        else if (app.q_sel >= 0 && from < app.q_sel && app.q_sel <= to)
            app.q_sel--;
        else if (app.q_sel >= 0 && to <= app.q_sel && app.q_sel < from)
            app.q_sel++;
        queue_move(app.q_drag_from, app.q_drag_to);
        app.q_drag_from = app.q_drag_to = -1;
        app.thumb_track = LIB_NONE;
        touch_state();
    }
    else if (app.pl_drag_from >= 0)
    {
        int from = app.pl_drag_from, to = app.pl_drag_to;
        app.pl_drag_from = app.pl_drag_to = -1;
        if (to != from)
        {
            pl_move(app.pl, from - 1, to - 1);      // the row above the songs is ‹
            refresh_list();
            select_index(to);
            app.sel_vis = (app.sel - app.scroll) * ROW_H;
        }
        else
            open_row_menu(from);
    }
    else if (app.eq_drag_band >= 0)
        app.eq_drag_band = -1;
    else if (app.slider_drag)
        app.slider_drag = false;
    else if (app.eq_drag_from >= 0)
    {
        eq_move(app.eq_drag_from, app.eq_drag_to);
        app.eq_drag_from = app.eq_drag_to = -1;
    }
    else if (!tp.held && !tp.moved)
    {
        int oy = app_panel_offset();
        if (dd_open() != DD_NONE)
            dd_tap(dd_open(), tp.x0, tp.y0);
        else if (app.overlay == OV_LANG)
            lang_tap(tp.x0, tp.y0);
        else if (app.overlay == OV_SETTINGS)
            tap_settings(tp.x0, tp.y0);
        else if (app.overlay == OV_EQ_NAME)
            tap_eq_name(tp.x0, tp.y0);
        else if (oy == 0)
            tap_browser(tp.x0, tp.y0);
        else if (oy == PANEL_DOWN)
            tap_player(tp.x0, tp.y0);
    }
    redraw = true;
}

// ------------------------------------------------------------------ keys

static int dpad_step(uint32_t held_ticks)
{
    // holding the D-pad speeds up scrolling
    if (held_ticks > 150) return 9;
    if (held_ticks > 60) return 3;
    return 1;
}

static void menu_keys(uint32_t rep, uint32_t down, int count, void (*choose)(int))
{
    app.menu_sel = sel_step(app.menu_sel, count, rep);
    if (down & KEY_A) choose(app.menu_sel);
    if (down & KEY_B) app.overlay = OV_NONE;
}

// The D-pad and buttons on a settings page.
static void settings_keys(uint32_t down, uint32_t rep)
{
    if (dd_open() != DD_NONE)
    {
        dd_keys(dd_open(), rep, down);      // Presets, the flags, a setting's choices
        return;
    }
    if (app.set_page == PAGE_THEME)
    {
        // The D-pad goes through the page: Up / Down the colours, Pride and
        // Presets, A opens the flags or the presets, B or Left go back. The
        // circle is for the stylus.
        if ((down & KEY_A) && app.theme_sel == THEME_SEL_PRIDE)
            pride_open(true);
        else if ((down & KEY_A) && app.theme_sel == THEME_SEL_PRESETS)
            presets_open(true);
        else if (down & (KEY_B | KEY_LEFT))
            set_back();
        else if (rep & (KEY_UP | KEY_DOWN))
            theme_select(sel_step(app.theme_sel, THEME_SEL_PRESETS + 1, rep));
    }
    else if (app.menu_sel >= 0 && app.menu_sel < ui_set_count(app.set_page)
             && ui_set_item(app.set_page, app.menu_sel)->kind == SI_SLIDER && (rep & (KEY_LEFT | KEY_RIGHT)))
        highcut_to(highcut_pos() + ((rep & KEY_RIGHT) ? 1 : -1));     // the slider: Left reaches lower
    else if (app.set_page != PAGE_TOP && (down & (KEY_B | KEY_LEFT)))
        set_back();
    else if (ui_set_count(app.set_page) > 0)
    {
        int top, bot;
        set_rows_in_sight(&top, &bot);
        if ((down & KEY_RIGHT) && app.menu_sel >= 0
            && ui_set_item(app.set_page, app.menu_sel)->kind == SI_PAGE)
            set_activate(app.menu_sel);
        else if (sel_into_sight(&app.menu_sel, top, bot, rep))
            menu_keys(rep & ~(KEY_UP | KEY_DOWN), down, ui_set_count(app.set_page), set_activate);
        else
            menu_keys(rep, down, ui_set_count(app.set_page), set_activate);
    }
}

// START: pause. With Settings › Misc › Hold START, held for a second it
// starts the launcher instead: a short press pauses when it's let go.
static void start_key(uint32_t down, uint32_t held)
{
    static bool pressed, used, hinted;
    static uint32_t since;
    if (down & KEY_START)
    {
        if (!(app.set.launch_hold && app.paths.launcher[0]))
        {
            toggle_pause();
            flash(app.player_mode ? BTN_PPLAY : BTN_PLAY);
            return;
        }
        pressed = true;
        used = hinted = false;
        since = ticks;
    }
    if (!pressed)
        return;
    if (!(held & KEY_START))
    {
        pressed = false;
        if (!used)
        {
            toggle_pause();
            flash(app.player_mode ? BTN_PPLAY : BTN_PLAY);
        }
    }
    else if (!used && ticks - since >= HOLD_START)
    {
        used = true;
        launch_start();
    }
    else if (!used && !hinted && ticks - since >= HOLD_START / 3)
    {
        hinted = true;
        toast("%s", txt(S_KEEP_HOLDING));     // short: it shows for only 2/3 s
    }
}

// SELECT: between the player and the list. With Settings › Misc › Debug
// screen, held for 3/4 s it puts the debug screen on the top screen, then on
// the bottom one, then away: a short press then acts when it's let go.
// Returns `down` with SELECT where it acts.
// The measurements and what the app is doing to a file (debug.h), said in
// a toast and in the debug screen's title.
static void moving_parts(int moving[2], int own[2])
{
    UiRect r[UI_MOVING_MAX];
    for (int s = 0; s < 2; s++)
    {
        moving[s] = ui_moving((Screen)s, r, UI_MOVING_MAX);
        own[s] = ui_moving_own((Screen)s);
    }
}

static void debug_save_now(void)
{
    int moving[2], own[2];
    moving_parts(moving, own);
    char name[64];
    if (debug_saving())
        return;                     // (one at a time)
    if (debug_save_start(name, sizeof(name), moving, own))
        debug_note("saving", UINT32_MAX);
    else
    {
        toast("%s", txt(S_DEBUG_NOT_SAVED));
        debug_note("not saved", perf.vblanks_total + 180);     // 3 s
    }
}

// The debug data, a bit each frame in the time left (debug_save_start), then it says so.
static void debug_save_tick(void)
{
    if (!debug_saving())
        return;
    int r = debug_save_step(frame_deadline);
    if (r == 1)
        return;
    toast("%s", txt(r == 0 ? S_DEBUG_SAVED : S_DEBUG_NOT_SAVED));
    debug_note(r == 0 ? "saved" : "not saved", perf.vblanks_total + 180);     // 3 s
}

static void bench_start_now(void);

static uint32_t select_key(uint32_t down, uint32_t held)
{
    static bool pressed, used;
    static uint32_t since;
    if (!app.set.debug_screen)
    {
        pressed = false;
        return down;
    }
    if (down & KEY_SELECT)
    {
        pressed = true;
        used = false;
        since = ticks;
    }
    down &= ~KEY_SELECT;
    if (!pressed)
        return down;
    if ((down & KEY_A) && !used)
    {
        // SELECT + A: the measurements to a file (SELECT then does nothing else)
        used = true;
        down &= ~KEY_A;
        debug_save_now();
        return down;
    }
    if ((down & KEY_Y) && !used)
    {
        // SELECT + Y: the benchmark, once the keys are let go (bench.h)
        used = true;
        down &= ~KEY_Y;
        if (!debug_saving())
            bench_start_now();
        return down;
    }
    if (!(held & KEY_SELECT))
    {
        pressed = false;
        if (!used)
            down |= KEY_SELECT;
    }
    else if (!used && ticks - since >= HOLD_SELECT)
    {
        used = true;
        app.debug_at = (app.debug_at + 1) % 3;
        debug_invalidate();
        redraw = true;
    }
    return down;
}

// Draws a screen: all of it (n = 0), or only the n parts where things move
// and nothing else changed (the screen's drawing cut to each). Only their
// rows go to the screen.
static bool draw_screen(Screen s, int n, const UiRect *part)
{
    Canvas *c = gfx_canvas(s);
    if (n == 0)
    {
        c->rows_only = false;       // (whole: copied whole, whatever was marked before)
        return s == SCREEN_TOP ? ui_draw_top() : ui_draw_bottom();
    }
    for (int i = 0; i < n; i++)
        gfx_area(c, part[i].x0, part[i].y0, part[i].x1, part[i].y1);
    bool anim = false;
    for (int i = 0; i < n; i++)
    {
        ui_again = i > 0;
        gfx_limit(c, part[i].x0, part[i].y0, part[i].x1, part[i].y1);
        anim |= s == SCREEN_TOP ? ui_draw_top() : ui_draw_bottom();
        gfx_unlimit(c);
    }
    ui_again = false;
    return anim;
}

static uint32_t vert_since;

// The song playing changed (from queue position `was`) with the queue open:
// the view follows it if it was in sight, or if L / R or a tap changed it
// (`asked`), keeping 2 rows around it like when the queue opens; the
// selection goes along to it if it was on the one before, or if asked.
static void queue_follow(int was, bool asked)
{
    int pos = queue_pos(), n = queue_count();
    if (app.overlay != OV_QUEUE || pos < 0 || pos == was)
        return;
    bool in_sight = was >= app.q_scroll && was < app.q_scroll + ROWS;
    if (app.q_sel >= 0 && (asked || app.q_sel == was))
        app.q_sel = pos;
    if (asked || in_sight)
    {
        int lo = pos - (ROWS - 3), hi = pos - 2, max = n > ROWS ? n - ROWS : 0;
        if (app.q_scroll < lo)
            app.q_scroll = lo;
        if (app.q_scroll > hi)
            app.q_scroll = hi;
        app.q_scroll = app.q_scroll > max ? max : (app.q_scroll < 0 ? 0 : app.q_scroll);
    }
    if (app.q_sel >= 0)
        app.q_vis = (app.q_sel - app.q_scroll) * ROW_H;     // (there at once: no glide across the list)
    redraw_b = true;
}

static void handle_keys(uint32_t down, uint32_t rep, uint32_t held)
{
    down = select_key(down, held);
    int pos_was = queue_pos();
    if ((down & KEY_L) && app_can_prev()) { previous_song(); if (app.player_mode) flash(BTN_PREV); }
    if ((down & KEY_R) && app_can_next()) { next_song(false); flash(app.player_mode ? BTN_PNEXT : BTN_NEXT); }
    queue_follow(pos_was, true);
    start_key(down, held);
    // (held SELECT, START repeat: nothing to draw; the stylus and the lid
    // draw what they change themselves: touch_..., handle_lid)
    uint32_t keys = (down | (rep & ~(KEY_SELECT | KEY_START))) & ~(KEY_TOUCH | KEY_LID);
    // Left / Right in the browser's lists: another tab (browse_to asks for
    // what changes: not the top screen)
    if (!app.player_mode && app.tab != TAB_SEARCH && app.overlay == OV_NONE && app.ov_vis == OV_NONE
        && app.slide == 0)
        keys &= ~(KEY_LEFT | KEY_RIGHT);
    ListView lv;
    if (keys & ~(KEY_UP | KEY_DOWN))
        redraw = true;
    else if (keys && list_view(&lv))
        ;                           // Up / Down in a list: sync_lists draws what changed
    else if (keys && (app.player_mode || app.tab == TAB_SEARCH))
        redraw = true;              // the player, the search (its results can be on top)
    else if (keys)
        redraw_b = true;            // a menu, a page: the bottom screen

    if (!(held & (KEY_UP | KEY_DOWN)))
        vert_since = ticks;
    int step = dpad_step(ticks - vert_since);

    switch (app.overlay)
    {
    case OV_LANG:
        lang_keys(rep, down);
        return;
    case OV_SETTINGS:
    {
        int sel_was = app.menu_sel, page_was = app.set_page;
        if (app.picking)
        {
            if (app.pick_t == TAB_TICKS)
                pick_keys(rep, down);
            return;
        }
        if (app.lang_open)
        {
            if (app.lang_t == TAB_TICKS)
                lang_keys(rep, down);
            return;
        }
        settings_keys(down, rep);
        // the highlighted row stays in sight on a page longer than the screen
        if (app.overlay == OV_SETTINGS && !app.picking && !app.choice_open && app.set_page == page_was
            && app.menu_sel != sel_was
            && app.menu_sel >= 0 && app.menu_sel < ui_set_count(app.set_page))
            keep_in_view(set_scroll_now(), ui_set_row_y(app.set_page, app.menu_sel) - SET_Y,
                         ui_set_row_h(app.set_page, app.menu_sel), ui_set_max_scroll(app.set_page));
        return;
    }
    case OV_SORT:
    case OV_ROWMENU:
    case OV_PL_ADD:
    case OV_IM:
    case OV_SLEEP:
        dd_keys(dd_open(), rep, down);
        return;
    case OV_PL_ASK:
        if (rep & (KEY_UP | KEY_DOWN)) app.eq_ask_sel ^= 1;
        if (down & KEY_A) pl_ask_answer(app.eq_ask_sel == 0);
        if (down & KEY_B) pl_ask_answer(false);
        return;
    case OV_FILTER:
    {
        int count = fpage_count();
        if ((rep & (KEY_UP | KEY_DOWN)) && count > 0)
        {
            int top = app.fpage >= 0 ? *fpage_scroll() : 0;
            int bot = app.fpage >= 0 && top + FMENU_ROWS < count ? top + FMENU_ROWS - 1 : count - 1;
            if (sel_into_sight(&app.menu_sel, top, bot, rep))
                ;
            else
                app.menu_sel = sel_step(app.menu_sel, count, rep);
            filter_scroll_to_sel();
        }
        if ((down & (KEY_A | KEY_RIGHT)) && app.menu_sel >= 0)
        {
            // Right goes into a page (not "Search in", not a choice)
            bool into = app.fpage < 0 ? app.menu_sel != FM_IN : app.fpage == F_TAGS;
            if ((down & KEY_A) || into)
                filter_pick(app.menu_sel);
        }
        if (down & (KEY_B | KEY_LEFT))
            filter_back();
        return;
    }
    case OV_INFO:
    {
        uint32_t t = app_current_track();
        if (t != LIB_NONE && (rep & (KEY_LEFT | KEY_RIGHT)))
            rate_current(app_song_rating(t) + ((rep & KEY_RIGHT) ? 1 : -1));
        if (down & (KEY_B | KEY_X)) app.overlay = OV_NONE;
        return;
    }
    case OV_EQ:
        eq_keys(down, rep);
        return;
    case OV_EQ_NAME:
        if (down & KEY_B)
            name_cancel();          // not saved
        if (down & KEY_A)
            eq_name_done();
        return;
    case OV_QUEUE:
    {
        int n = queue_count();
        if (app.q_sel >= n) app.q_sel = n - 1;      // songs were removed
        // only keys move the selection and the view: the scroll bar's
        // position stays when it's let go, and Up / Down go on from there
        if ((rep & (KEY_UP | KEY_DOWN)) || (down & (KEY_A | KEY_X)))
        {
            if (app.q_sel < 0) app.q_sel = queue_pos() < 0 ? 0 : queue_pos();
            int bot = app.q_scroll + ROWS < n ? app.q_scroll + ROWS - 1 : n - 1;
            if (sel_into_sight(&app.q_sel, app.q_scroll, bot, rep))
                ;
            else if (rep & KEY_UP)
                app.q_sel -= step;
            else if (rep & KEY_DOWN)
                app.q_sel += step;
            if (app.q_sel >= n) app.q_sel = n - 1;
            if (app.q_sel < 0) app.q_sel = 0;
            if (rep & (KEY_UP | KEY_DOWN))
            {
                if (app.q_sel < app.q_scroll) app.q_scroll = app.q_sel;
                if (app.q_sel >= app.q_scroll + ROWS) app.q_scroll = app.q_sel - ROWS + 1;
            }
        }
        if ((down & KEY_A) && n) queue_choose(app.q_sel);
        if ((down & KEY_X) && n && app.q_sel != queue_pos()) { queue_remove(app.q_sel); touch_state(); }
        if (down & (KEY_B | KEY_Y)) app.overlay = OV_NONE;
        return;
    }
    default:
        break;
    }

    if (app.player_mode)
    {
        if (rep & KEY_LEFT) { player_seek_seconds(-10); touch_state(); }
        if (rep & KEY_RIGHT) { player_seek_seconds(10); touch_state(); }
        if (down & KEY_A) toggle_pause();
        if (down & KEY_X) app.overlay = OV_INFO;
        if (down & KEY_Y) { app.overlay = OV_QUEUE; app.q_sel = -1; app.q_drag_from = -1;
                            app.q_scroll = queue_pos() > 2 ? queue_pos() - 2 : 0; }
        if (down & (KEY_B | KEY_SELECT)) slide_to(false);
        return;
    }
    if (app.tab == TAB_SEARCH)
    {
        // while typing the first press shows the highlight; header rows are stepped over
        if (rep & (KEY_UP | KEY_DOWN))
        {
            if (app.kb_up && !app.sel_on)
                app.sel_on = true;
            else
                search_step((rep & KEY_UP) ? -step : step);
        }
        if ((down & KEY_LEFT) && app.overlay == OV_NONE) browse_to(TAB_FOLDER, 0);
        if (down & KEY_A)
        {
            if (app.kb_up && !app.sel_on)
                app.sel_on = app.n_items > 0;
            else
                activate(app.sel);
        }
        if ((down & KEY_Y) && !app.kb_up) open_row_menu(app.sel);
        if ((down & KEY_X) && !app.kb_up) toggle_add_mode();
        if (down & KEY_B)
        {
            if (app.kb_up) kb_lower();
            else slide_to(true);
        }
        if (down & KEY_SELECT) slide_to(true);
        return;
    }
    if (rep & KEY_UP) select_index(app.sel - step);
    if (rep & KEY_DOWN) select_index(app.sel + step);
    // left / right: the tab next to this one (no wrapping at the ends)
    if ((down & KEY_LEFT) && app.tab > TAB_ARTIST) browse_to(app.tab - 1, 0);
    if ((down & KEY_RIGHT) && app.tab < TAB_SEARCH) browse_to(app.tab + 1, 0);
    if (down & KEY_A) activate(app.sel);
    if (down & KEY_Y) open_row_menu(app.sel);
    if (down & KEY_X) toggle_add_mode();
    // B and SELECT: to the player and back (Left / Right do the tabs)
    if (down & (KEY_B | KEY_SELECT)) slide_to(true);
}

static void handle_lid(uint32_t held, uint32_t down)
{
    if (held & KEY_LID)
    {
        if (!lid_closed)
        {
            lid_closed = true;
            lid_fade = 0;
            if (app.set.pause_on_lid && player_state() == PLAYER_PLAYING)
            {
                player_toggle_pause();
                paused_by_lid = true;
            }
            save_at = ticks;    // the DS may be switched off while closed
        }
        // fade to black first, so a screen that keeps showing its last frame
        // shows black when the lid opens again; then the light goes off
        if (lid_fade <= LID_OUT)
        {
            lid_fade++;
            if (lid_fade <= LID_OUT)
                setBrightness(3, -16 * lid_fade / LID_OUT);
            if (lid_fade == LID_OUT)
            {
                // and then really black: both screens filled and shown, so the
                // last frame is black whatever the display keeps
                ui_slides_stop();
                for (int s = 0; s < 2; s++)
                    gfx_fill(gfx_canvas((Screen)s), 0, 0, SCREEN_W, SCREEN_H, COLOR(0, 0, 0));
                gfx_present();
                debug_invalidate();     // (it draws what stays only once: all of it again)
            }
            else if (lid_fade == LID_OUT + 1)
                powerOff(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM);   // a frame later
        }
        if (app.set.lr_skip_lid)
        {
            if (down & KEY_L) previous_song();
            if (down & KEY_R) next_song(false);
        }
        return;
    }
    if (lid_closed)
    {
        lid_closed = false;
        setBrightness(3, -16);
        lid_fade_in = 0;
        powerOn(PM_BACKLIGHT_TOP | PM_BACKLIGHT_BOTTOM);
        redraw = true;      // the screens were filled black: draw them again
        if (paused_by_lid && player_state() == PLAYER_PAUSED)
            player_toggle_pause();
        paused_by_lid = false;
        redraw = true;
    }
}

// ------------------------------------------------------------------ state

static void save_now(void)
{
    uint32_t t0 = perf_ticks();
    Resume r;
    memset(&r, 0, sizeof(r));
    uint32_t cur = app_current_track();
    if (cur != LIB_NONE)
        snprintf(r.path, sizeof(r.path), "%s", lib_path(cur));
    r.pos_ms = player_position_ms();
    r.album_queue = app.album_queue;
    state_save(&app.set, &app.theme, &r);
    if (launcher_bl_pending)
        launcher_brightness_save();
    last_save = ticks;
    save_at = 0;
    perf_save(perf_ticks() - t0);
}

// ---- starting the launcher (Settings › Misc): the music and the screens
// fade out, everything is saved, then Pico Loader starts the .nds (boot.c).

static void launch_start(void)
{
    struct stat st;
    if (app.launch_t)
        return;
    if (!app.paths.launcher[0] || stat(app.paths.launcher, &st) != 0)
    {
        toast("%s", txt(app.paths.launcher[0] ? S_NO_LAUNCHER : S_PICK_LAUNCHER_FIRST));    // deleted, or none yet
        return;
    }
    if (!boot_ready())
    {
        toast("%s", txt(S_NO_PICO));
        return;
    }
    toast("%s", txt(S_LAUNCHING));
    player_fade_out(LAUNCH_FADE);
    app.launch_t = 1;
}

static void launch_tick(uint32_t elapsed)
{
    if (!app.launch_t)
        return;
    app.launch_t += (int)elapsed;
    int t = app.launch_t > LAUNCH_FADE ? LAUNCH_FADE : app.launch_t;
    setBrightness(3, -16 * t / LAUNCH_FADE);
    if (app.launch_t <= LAUNCH_FADE + 1)
        return;                         // a frame in black first
    if (player_state() == PLAYER_PLAYING)
        player_toggle_pause();          // silent already: where it was, for next time
    save_now();
    stats_save();
    boot_nds(app.paths.launcher);
    // still here: it couldn't start; the app comes back as it was (VRAM had other things in it)
    ui_slides_stop();
    app.launch_t = 0;
    player_fade_out(0);
    lid_fade_in = 0;
    toast("%s", txt(S_BOOT_FAILED));
    redraw = true;
}

// ---- the brightness: the DS's own, as it was in its menu

// What the ARM7 found the DS at (2..5), 0 if it can't say (not a DS Lite).
static int ds_backlight(void)
{
#ifdef ARM9
    for (int i = 0; i < 10 && !fifoCheckValue32(FIFO_START_BACKLIGHT); i++)
        swiWaitForVBlank();         // it says so at its start
    return fifoCheckValue32(FIFO_START_BACKLIGHT) ? (int)fifoGetValue32(FIFO_START_BACKLIGHT) : 0;
#else
    extern int sim_start_backlight;     // hostsim.c
    return sim_start_backlight;
#endif
}

// Carried over: the brightness set in the DS's menu; the one last set here
// only if the DS can't say. The button changes it while the app runs.
static void start_backlight(int ds_level)
{
    if (ds_level >= 2 && ds_level <= 5)
        app.set.brightness = (uint8_t)ds_level;
    systemSetBacklightLevel(app.set.brightness);
}

// ---- the first start: which language (each in its own; the DS's own
// language, from its settings, highlighted)

static bool first_start;            // no state.bin yet: the language is asked first

static int firmware_lang(void)
{
#ifdef ARM9
    switch (PersonalData->language)
    {
    case 2: return LANG_FR_FR;
    case 3: return LANG_DE_DE;
    default: break;
    }
#endif
    return LANG_EN;
}

// Settings › Regional › Language: the first start's page, sliding in like a
// page; the highlight shows each language until one is chosen (B: as it was).
static void lang_page_open(void)
{
    app.lang_back_sel = app.menu_sel;
    app.lang_open = true;
    app.menu_sel = lang_index(app.set.lang);
    app.menu_vis = app.menu_sel * LANG_ROW_H;
    redraw = true;
}

static void lang_page_close(void)
{
    app.lang_open = false;
    i18n_lang = app.set.lang;
    app.menu_sel = app.lang_back_sel;
    redraw = true;
}

static void lang_choose(int lang)
{
    if (lang < 0 || lang >= LANG_COUNT)
        return;
    app.set.lang = i18n_lang = (uint8_t)lang;
    if (app.lang_open)
    {
        lang_page_close();          // back on Regional, in the new language
        touch_state();
        return;
    }
    app.overlay = OV_NONE;
    save_now();                     // asked once: from now on state.bin is there
    redraw = true;
}

static void lang_keys(uint32_t rep, uint32_t down)
{
    if (app.lang_open && (down & (KEY_B | KEY_LEFT)))
    {
        lang_page_close();
        return;
    }
    // menu_sel: the row, as listed (lang_order)
    app.menu_sel = sel_step(app.menu_sel, LANG_COUNT, rep);
    if (app.menu_sel >= 0)
        i18n_lang = (uint8_t)lang_order(app.menu_sel);     // the header and the hint follow the highlight
    if (down & KEY_A)
        lang_choose(lang_order(app.menu_sel));
}

static void lang_tap(int x, int y)
{
    if (app.lang_open && y < 20)
    {
        if (x >= 224)
        {
            i18n_lang = app.set.lang;   // ×: out of the settings, nothing chosen
            app.overlay = OV_NONE;
        }
        else if (x < 112)
            lang_page_close();          // ‹
        return;
    }
    if (y >= SET_Y && y < SET_Y + LANG_COUNT * LANG_ROW_H)
        lang_choose(lang_order((y - SET_Y) / LANG_ROW_H));
}

static void restore(void)
{
    Resume r;
    state_defaults(&app.set);
    bool ok = state_load(&app.set, &app.theme, &r);
    first_start = !ok;
    if (first_start)
        app.set.lang = (uint8_t)firmware_lang();
    i18n_lang = app.set.lang;
    // the equalizer as it was (a profile that's gone: Flat)
    if (app.set.eq_profile > eqp_count())
        app.set.eq_profile = 0;
    for (int b = 0; b < EQ_BANDS; b++)
        if (app.set.eq_gain[b] < EQ_MIN || app.set.eq_gain[b] > EQ_MAX)
            app.set.eq_gain[b] = 0;
    eq_set(app.set.eq_gain);
    if (app.set.highcut > EQ_HIGHCUT_STEPS)
        app.set.highcut = 0;
    app.set.dither = app.set.dither ? 1 : 0;
    eq_set_output(app.set.highcut, app.set.dither);
    palette_make(&app.theme);
    lib_group_artists(app.set.case_sensitive);
    if (!ok || !r.path[0] || !lib_loaded())
        return;
    app.album_queue = r.album_queue;
    uint32_t t = lib_find_path(r.path);
    if (t == LIB_NONE)
        return;
    // on launch: the last song at the same position, paused (or playing:
    // Settings › Playback › Play on launch)
    bool play = app.set.play_at_start;
    if (play)
        player_fade_in(START_FADE);     // the music fades in, like the screens
    if (queue_pos() >= 0 && queue_track(queue_pos()) == t)
    {
        open_pos(queue_pos(), r.pos_ms, play, SA_NONE);
        return;
    }
    queue_set(&t, 1, 0);
    open_pos(0, r.pos_ms, play, SA_NONE);
}

// ------------------------------------------------------------------ the benchmark

// What it changes (bench.h), noted when it begins and put back at its end;
// mockup mode the same (snap_take, snap_restore).
typedef struct {
    Settings set;
    Theme theme;
    Paths paths;
    bool bl_pending;
    QueueEntry *q;
    int qn, qpos, shuffle, repeat;
    bool album_queue;
    uint32_t track, pos_ms;
    PlayerState st;
    bool player_mode, kb_up;
    Tab tab;
    int artist, pl, sel, scroll, im, debug_at, sleep;
    uint32_t album, sleep_until;
    char folder[sizeof(app.folder)], query[sizeof(app.query)];
    SearchFilter sf;
} Snap;
static Snap bw;     // the benchmark's

static void bench_go(int where);
static void bench_close(void);

// What's saved, as it is now (before nothing is written for a while).
static void save_all_now(void)
{
    save_now();
    if (stats_dirty())
        stats_save();
    stats_save_at = 0;
}

// The settings, the queue, the song where it is, playing or paused, the list
// and where it is shown, noted (false: no memory for the queue).
static bool snap_take(Snap *s)
{
    Snap t;
    int n = queue_count();
    t.q = malloc((n ? n : 1) * sizeof(QueueEntry));
    if (t.q == NULL)
        return false;
    memcpy(t.q, queue_entries(), n * sizeof(QueueEntry));
    t.qn = n;
    t.qpos = queue_pos();
    t.shuffle = queue_shuffle_mode();
    t.repeat = queue_repeat();
    t.album_queue = app.album_queue;
    t.track = app_current_track();
    t.pos_ms = player_position_ms();
    t.st = player_state();
    t.set = app.set;
    t.theme = app.theme;
    t.paths = app.paths;
    t.bl_pending = launcher_bl_pending;
    t.player_mode = app.player_mode;
    t.kb_up = app.kb_up;
    t.tab = app.tab;
    t.artist = app.artist;
    t.album = app.album;
    t.pl = app.pl;
    t.sel = app.sel;
    t.scroll = app.scroll;
    t.im = app.im;
    t.debug_at = app.debug_at;
    t.sleep = app.sleep;
    t.sleep_until = app.sleep_until;
    memcpy(t.folder, app.folder, sizeof(t.folder));
    memcpy(t.query, app.query, sizeof(t.query));
    t.sf = app.sf;
    free(s->q);
    *s = t;
    return true;
}

static void snap_restore(Snap *s);

static bool bench_begin(void)
{
    // what's saved, as it is now: nothing is written while it runs
    save_all_now();
    if (!snap_take(&bw))
        return false;

    // the benchmark's own: no debug screen, no sleep timer, muted
    app.debug_at = DEBUG_OFF;
    debug_invalidate();
    if (app.sleep)
        sleep_off();
    player_mute(true);
    // songs to go through (a short queue: the first ones of the library after it)
    uint32_t cur = app_current_track();
    if (queue_count() < 8 && lib_loaded() && lib_track_count() >= 2)
    {
        static uint32_t t[64];
        int k = 0;
        if (cur != LIB_NONE)
            t[k++] = cur;
        for (uint32_t i = 0; i < lib_track_count() && k < 64; i++)
            if (i != cur)
                t[k++] = i;
        queue_set(t, k, 0);
    }
    queue_set_repeat(REPEAT_ALL);   // (always a next one)
    bench_go(TAB_ARTIST);
    return true;
}

static void bench_end(void)
{
    snap_restore(&bw);
    player_mute(false);
}

// Everything as it was noted (the library the same as then).
static void snap_restore(Snap *s)
{
    Snap t = *s;
    s->q = NULL;
    // the settings (they don't change, but if)
    if (memcmp(&app.set, &t.set, sizeof(Settings)) != 0)
    {
        bool groups = app.set.case_sensitive != t.set.case_sensitive;
        app.set = t.set;
        i18n_lang = app.set.lang;
        eq_set(app.set.eq_gain);
        eq_set_output(app.set.highcut, app.set.dither);
        systemSetBacklightLevel(app.set.brightness);
        if (groups)
            lib_group_artists(app.set.case_sensitive);
    }
    if (memcmp(&app.theme, &t.theme, sizeof(Theme)) != 0)
    {
        app.theme = t.theme;
        palette_make(&app.theme);
    }
    app.paths = t.paths;
    launcher_bl_pending = t.bl_pending;

    // the queue, the song where it was, playing or paused
    queue_restore(t.q, t.qn, t.qpos, t.shuffle, t.repeat);
    free(t.q);
    t.q = NULL;
    app.album_queue = t.album_queue;
    app.thumb_track = LIB_NONE;
    app.q_sel = -1;
    paused_by_lid = false;          // (stopped with the lid closed: it opens as it was)
    int p = queue_pos();
    if (t.track == LIB_NONE || t.st == PLAYER_IDLE || p < 0)
        player_stop();
    else
    {
        bool play = t.st == PLAYER_PLAYING;
        if (play)
            player_fade_in(START_FADE);
        open_pos(queue_track(p) == t.track ? p : t.qpos, t.pos_ms, play, SA_NONE);
    }

    // the screens: the list it showed, where it was, the player or not
    bench_close();
    app.artist = t.artist;
    app.album = t.album;
    app.pl = t.pl;
    memcpy(app.folder, t.folder, sizeof(t.folder));
    memcpy(app.query, t.query, sizeof(t.query));
    app.sf = t.sf;
    app.im = t.im;
    app.im_t = 0;
    app.kb_num = app.shift = false;
    app.player_mode = t.player_mode;
    show_tab_dir(t.tab, 0);
    app.tab_anim = 0;
    app.kb_up = t.kb_up;
    if (t.sel < app.n_items)
    {
        int rows = list_rows(), max = app.n_items > rows ? app.n_items - rows : 0;
        app.sel = t.sel;
        app.scroll = t.scroll < 0 ? 0 : (t.scroll > max ? max : t.scroll);
        app.sel_vis = (app.sel - app.scroll) * ROW_H;
    }
    slide_to(t.player_mode);
    app.debug_at = t.debug_at;
    debug_invalidate();
    app.sleep = t.sleep;
    app.sleep_until = t.sleep_until;
    // saved as it is when it began: the next save when it would have been
    save_at = 0;
    last_save = ticks;
    redraw = true;
}

// Everything closed at once, the whole library listed.
static void bench_close(void)
{
    app.overlay = OV_NONE;
    app.set_page = app.set_shown = PAGE_TOP;
    app.page_t = 0;
    app.eq_ask = false;
    if (app.add_mode)
        toggle_add_mode();
    app.artist = -1;
    app.album = LIB_NONE;
    app.folder[0] = 0;
    app.pl = PL_FOLDERS;
    // nothing searched (each run the same, whatever was searched before)
    app.query[0] = 0;
    search_filter_clear(&app.sf);
}

// Between scenes: everything closed, music playing, the browser at a tab or the player.
static void bench_go(int where)
{
    bench_close();
    // (paused by a scene, the queue's end, the lid)
    if (player_state() == PLAYER_PAUSED)
        toggle_pause();
    else if (player_state() != PLAYER_PLAYING && queue_count() > 0)
        open_pos(queue_pos() < 0 ? 0 : queue_pos(), 0, true, SA_NONE);
    if (where == BENCH_PLAYER)
    {
        if (!app.player_mode)
            slide_to(true);
        redraw = true;
        return;
    }
    if (app.player_mode)
        slide_to(false);
    if (where == TAB_SEARCH)
        im_switch(IM_ABC);
    show_tab((Tab)where);
    redraw = true;
}

static bool bench_quiet(void)
{
    int kb = app.tab == TAB_SEARCH && app.kb_up && app.tab_anim == 0 ? KB_TICKS : 0;
    return app.frame >= app.toast_until && app.slide == (app.player_mode ? SLIDE_TICKS : 0) && app.tab_anim == 0
           && app.ov_t == (app.overlay != OV_NONE ? OV_TICKS : 0) && app.sa_kind == SA_NONE && !player_starting()
           && app.kb_t == kb && app.im_t == 0;
}

static bool bench_key_at(int what, int *x, int *y)
{
    if (!kb_ready())
        return false;
    kb_load();
    for (int i = 0; i < kb_n; i++)
    {
        const Key *k = &kb_keys[i];
        bool hit = what == BENCH_KEY_IM ? k->kind == K_IM
                   : what == BENCH_KEY_BACK ? k->kind == K_BACK
                   : k->kind == K_CHAR && cp_lower(k->cp) == (uint32_t)what;
        if (hit)
        {
            *x = k->x + k->w / 2;
            *y = KB_Y + k->y + k->h / 2;
            return true;
        }
    }
    return false;
}

static void bench_near_end(uint32_t ms)
{
    uint32_t d = player_duration_ms();
    if (player_path() != NULL && d > ms + 2000)
    {
        player_seek_ms(d - ms);
        redraw = true;
    }
}

static void bench_say(int what)
{
    static const StrId say[] = { S_BENCH_SOON, S_BENCH_SAVED, S_BENCH_STOPPED, S_DEBUG_NOT_SAVED };
    toast("%s", txt(say[what]));
}

static const BenchHooks bench_hooks = {
    .begin = bench_begin,
    .end = bench_end,
    .go = bench_go,
    .quiet = bench_quiet,
    .key_at = bench_key_at,
    .near_end = bench_near_end,
    .moving = moving_parts,
    .say = bench_say,
};

static void bench_start_now(void)
{
    bench_start(&bench_hooks);
}

// ------------------------------------------------------------------ setup

static void fatal_screen(const char *line1, const char *line2)
{
    Canvas *c = gfx_canvas(SCREEN_TOP);
    gfx_fill(c, 0, 0, SCREEN_W, SCREEN_H, C_BG);
    font_draw(c, 8, 8, 240, APP_NAME, C_ACC);
    font_draw(c, 8, 40, 240, line1, C_TEXT);
    font_draw(c, 8, 56, 240, line2, C_DIM);
    font_draw(c, 8, 160, 240, txt(S_PRESS_START), C_DIM);
    gfx_fill(gfx_canvas(SCREEN_BOTTOM), 0, 0, SCREEN_W, SCREEN_H, C_BG);
    for (int f = 0;; f++)
    {
        swiWaitForVBlank();
        gfx_present();
        if (f <= LID_IN)
            setBrightness(3, -16 + 16 * f / LID_IN);    // fading in, like the app
        scanKeys();
        if (keysDown() & KEY_START)
            exit(0);
    }
}

// The music folder: the one chosen in Settings › Browsing, else /music.
static bool find_music_root(void)
{
    static const char *candidates[] = { "/music", "fat:/music", "sd:/music" };
    if (app.paths.music[0] && is_dir(app.paths.music))
    {
        snprintf(music_root, sizeof(music_root), "%s", app.paths.music);
        return true;
    }
    for (unsigned i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++)
        if (is_dir(candidates[i]))
        {
            snprintf(music_root, sizeof(music_root), "%s", candidates[i]);
            return true;
        }
    music_root[0] = 0;
    return false;
}

// The music folder's font and library (none found: the list says how to
// get music onto the card), and room in the lists for its songs.
static void load_library(void)
{
    char path[300];
    app.lib_error = LIB_ERR_NO_FOLDER;
    if (music_root[0])
    {
        snprintf(path, sizeof(path), "%s/.dsmusic/font.bin", music_root);
        font_load(path);
        snprintf(path, sizeof(path), "%s/.dsmusic/library.idx", music_root);
        lib_load(path, &app.lib_error);
    }
    // its playlists: its own, the songs are paths below it
    snprintf(path, sizeof(path), "%s/.dsmusic/playlists", music_root[0] ? music_root : "/music");
    pl_set_dir(path);
    // room for any list: in search, every artist, album and song can be a result
    item_cap = 2 * (int)lib_track_count() + (int)lib_album_count() + 8;
    tracks_cap = (int)lib_track_count() + 1;
    free(app.items);
    free(app.marks);
    free(tracks_buf);
    free(app.added);
    app.items = malloc(item_cap * sizeof(Item));
    app.marks = malloc(item_cap * sizeof(SearchMark));
    tracks_buf = malloc(tracks_cap * sizeof(uint32_t));
    app.added = calloc((lib_track_count() + 8) / 8, 1);
    app.n_items = 0;
}

// The library of the music folder dir from now on: what played stops, the
// queue is empty, the lists start over (its playlists too).
static void library_now(const char *dir)
{
    char d[sizeof(music_root)];
    snprintf(d, sizeof(d), "%s", dir);
    player_stop();
    queue_clear();
    lib_unload();
    snprintf(music_root, sizeof(music_root), "%s", d);
    load_library();
    lib_group_artists(app.set.case_sensitive);
    apply_weighting();
    ui_library_changed();
    app.artist = -1;
    app.album = LIB_NONE;
    app.folder[0] = 0;
    app.pl = PL_FOLDERS;
    app.album_queue = false;
    app.add_mode = false;
    app.thumb_track = LIB_NONE;
    app.menu_item = -1;
    app.sa_kind = SA_NONE;
    sa_captured = false;
    search_filter_clear(&app.sf);
    app.fpage = app.fkind = app.fbase = -1;
    pl_load();
}

// Another music folder (checked: it has a library.idx), right away: what
// played stops, the settings close and the lists start over at its artists.
static void music_switch(const char *dir)
{
    char d[sizeof(music_root)];
    snprintf(d, sizeof(d), "%s", dir);
    stats_save();
    snprintf(app.paths.music, sizeof(app.paths.music), "%s", d);
    paths_save(&app.paths);
    library_now(d);
    show_tab(TAB_ARTIST);
    toast(txt(S_MUSIC_NOW), path_basename(d));
    save_now();
}

// ------------------------------------------------------------------ mockup mode

// Settings › Misc › Mockup mode: a made-up library for pictures (the
// converter writes it into the music folder: .dsmusic/mockup), muted, with
// made-up ratings and plays. Nothing is saved meanwhile (a restart: as it
// was before); off, everything is as it was.
static Snap mw;
static char mock_back[sizeof(music_root)];  // the music folder to go back to

static void mock_dir(char *out, int size)
{
    snprintf(out, size, "%s/.dsmusic/mockup", music_root[0] ? music_root : "/music");
}

// Made-up ratings and plays for its songs (the same each time): the stars,
// the smart playlists and the plays on the info page aren't empty.
static void mockup_stats(void)
{
    time_t now = time(NULL);
    struct tm tm = *localtime(&now);
    int year = tm.tm_year + 1900, yday = tm.tm_yday;
    for (uint32_t t = 0; t < lib_track_count(); t++)
    {
        const char *rel = lib_path(t);
        uint32_t h = 2166136261u;
        for (const char *p = rel; *p; p++)
            h = (h ^ (uint8_t)*p) * 16777619u;
        h ^= h >> 15;
        h *= 0x2C1B3C6Du;
        h ^= h >> 12;
        static const int8_t stars[10] = { STATS_UNRATED, STATS_UNRATED, STATS_UNRATED, 2, 3, 3, 4, 4, 5, 5 };
        int years[3] = { year, year - 1, year - 2 };
        uint32_t plays[3] = { 0, 0, 0 };
        if ((h >> 4) % 6 != 0)              // a sixth never played
        {
            plays[0] = (h >> 8) % 3 ? 1 + (h >> 10) % 40 : 0;
            plays[1] = (h >> 16) % 2 ? (h >> 17) % 30 : 0;
            plays[2] = (h >> 22) % 3 == 0 ? 1 + (h >> 24) % 20 : 0;
            if (!plays[0] && !plays[1] && !plays[2])
                plays[1] = 1 + (h >> 26) % 9;
        }
        // last played: this year if it has plays then (some a while ago), else the year before
        uint32_t days = plays[0] ? (h >> 5) % (yday + 1) : yday + 1 + (h >> 5) % 365;
        stats_pretend(rel, stars[h % 10], years, plays, 3, (uint32_t)now - days * 86400u - (h >> 3) % 86400u);
    }
}

static void mockup_set(bool on)
{
    if (on == app.mockup)
        return;
    if (on)
    {
        char dir[300], idx[340];
        mock_dir(dir, sizeof(dir));
        snprintf(idx, sizeof(idx), "%s/.dsmusic/library.idx", dir);
        FILE *f = fopen(idx, "rb");
        if (!f)
        {
            toast("%s", txt(S_MOCKUP_NONE));
            return;
        }
        fclose(f);
        save_all_now();
        if (!snap_take(&mw))
            return;
        snprintf(mock_back, sizeof(mock_back), "%s", music_root);
        saves_frozen = true;
        app.mockup = true;
        player_mute(true);              // (the bars move all the same)
        library_now(dir);
        mockup_stats();
        bench_close();                  // the settings closed: the made-up library at its artists
        if (app.player_mode)
            slide_to(false);
        show_tab(TAB_ARTIST);
        toast("%s", txt(S_MOCKUP_ON));
    }
    else
    {
        library_now(mock_back);
        stats_load();                   // the real ones (the made-up ones were only in memory)
        app.mockup = false;
        snap_restore(&mw);
        player_mute(false);
        saves_frozen = false;
        toast("%s", txt(S_MOCKUP_OFF));
    }
    redraw = true;
}

static void app_init(void)
{
    paths_load(&app.paths);
    if (!music_root[0])
        find_music_root();
    load_library();
    app.fopts = malloc(FOPTS_MAX * sizeof(SearchOpt));
    app.tkeys = malloc(256 * sizeof(SearchOpt));
    search_filter_clear(&app.sf);
    app.key_down = app.acc_key = app.key_flash = -1;
    app.fpage = app.fkind = app.fbase = -1;
    app.pl = PL_FOLDERS;
    if (lib_loaded())
        pl_move_old("/_nds/alya-bangers/playlists");     // where they were kept before
    pl_load();
    app.artist = -1;
    app.album = LIB_NONE;
    app.q_drag_from = app.q_drag_to = -1;
    app.pl_drag_from = app.pl_drag_to = -1;
    app.eq_drag_band = app.eq_drag_from = app.eq_drag_to = -1;
    app.thumb_track = LIB_NONE;
    app.menu_item = -1;
    app.sa_cover = malloc(128 * 128 * 2);

    stats_load();
    eqp_load();
    ui_init();
    restore();
    apply_weighting();
    start_backlight(ds_backlight());
    show_tab(TAB_ARTIST);
    if (first_start)
    {
        // never started before: the language first
        app.overlay = OV_LANG;
        app.menu_sel = lang_index(app.set.lang);
    }
    last_save = ticks;
    // the screens fade in from black, like opening the lid
    setBrightness(3, -16);
    lid_fade_in = 0;
}

// Moves a highlight 2/5 of the way to its target per vblank; jumps further
// than far are taken at once. True while it moves.
// The progress bar: where it's drawn (app.bar_f) follows the time. When the
// time jumps (another song, a seek, a tap on the bar) it glides there instead,
// briefly, easing out, onto the time as it goes on meanwhile. A step a frame:
// what makes the time jump (opening a song, reading from where it seeks to)
// takes a long frame, which would otherwise be most of the glide. True while
// it glides.
static bool bar_tick(void)
{
    static bool had_song, drag_was;
    static uint32_t target_was, from;
    static int t = BAR_TICKS;
    bool song = player_path() != NULL;
    uint32_t pos = app.seek_drag ? app.seek_preview_ms : player_position_smooth_ms(), dur = player_duration_ms();
    uint32_t target = song && dur ? (uint32_t)(((uint64_t)(pos < dur ? pos : dur) << 20) / dur) : 0;
    uint32_t d = target > target_was ? target - target_was : target_was - target;
    // more than 2 pixels of the player's bar at once, from one song to the
    // same or another (not the first one loaded; not while the knob is
    // dragged on: it stays with the stylus)
    if (d > 2 * BAR_ONE / 224 && song && had_song && !(app.seek_drag && drag_was))
    {
        from = app.bar_f;
        t = 0;
    }
    bool gliding = t < BAR_TICKS;
    if (gliding)
    {
        t++;
        int q = 256 - (BAR_TICKS - t) * (BAR_TICKS - t) * 256 / (BAR_TICKS * BAR_TICKS);
        app.bar_f = (uint32_t)((int64_t)from + ((int64_t)target - from) * q / 256);
    }
    else
        app.bar_f = target;
    if (!song)
        t = BAR_TICKS;
    had_song = song;
    target_was = target;
    drag_was = app.seek_drag;
    return gliding;
}

static bool glide(int *v, int target, uint32_t elapsed, int far)
{
    if (*v == target)
        return false;
    for (uint32_t k = 0; k < elapsed && *v != target; k++)
    {
        int d = target - *v;
        if (d > far || d < -far)
            *v = target;
        else
            *v += d * 2 / 5 ? d * 2 / 5 : (d > 0 ? 1 : -1);
    }
    return true;
}

// One step of the app, once per vblank: input, playback, then one screen
// drawn (they take turns). Animations follow the vblank counter, so they
// keep their speed even when drawing takes longer than a frame.
// ---- low battery: a chime over the music (the DS is often closed in a
// pocket, where the red LED isn't seen), when it gets low and again every
// few minutes while it stays low, and a toast.

#define BATT_EVERY      300                 // vblanks between looks: 5 s
#define BATT_AGAIN      (5 * 60 * 60)       // the warning again after 5 minutes

static uint32_t batt_looked, batt_warned;
static bool batt_pending;                   // warned while nothing played: the chime when it does

static void battery_look(void)
{
    if (!batt_looked || ticks - batt_looked >= BATT_EVERY)
    {
        batt_looked = ticks ? ticks : 1;
        u32 lvl = getBatteryLevel();
        app.batt_level = (uint8_t)(lvl & (BATTERY_LEVEL_MASK | BATTERY_CHARGER_CONNECTED));
        bool low = !(lvl & BATTERY_CHARGER_CONNECTED) && (lvl & BATTERY_LEVEL_MASK) <= BATTERY_LEVEL_DS_LOW;
        if (low != app.batt_low)
        {
            app.batt_low = low;
            batt_pending = false;
            redraw = true;
            if (low)
                batt_warned = ticks - BATT_AGAIN;   // right away
        }
        if (low && ticks - batt_warned >= BATT_AGAIN)
        {
            batt_warned = ticks;
            toast("%s", txt(S_BATT_LOW));
            batt_pending = true;
        }
    }
    if (batt_pending && player_state() == PLAYER_PLAYING && !bench_on())
    {
        batt_pending = false;
        if (!app.set.batt_sound_off)
            player_chime();
    }
}

static void app_tick_all(void);

// Reading ahead and the equalizer beyond what's needed get what's left of a
// frame: until this tick (perf_ticks), with the copy to the screens before.
#define FAT_CACHE_PAGES 64              // the card cache: 64 pages of 4 KiB (256 KiB)
#define FRAME_BUDGET    (PERF_HZ / 1000 * 14)       // of a frame's 16.7 ms

// A frame's work, measured for the debug screen.
static void app_tick(void)
{
    uint32_t t0 = perf_ticks();
    frame_deadline = t0 - perf_spent() + FRAME_BUDGET;
    app_tick_all();
    perf_frame(vblank_count, perf_ticks() - t0, player_ring_ready());
}

static void app_tick_all(void)
{
    uint32_t now = vblank_count;
    uint32_t elapsed = now - last_vblank ? now - last_vblank : 1;
    last_vblank = now;
    ticks = now;
    player_tick(elapsed);
    battery_look();
    scanKeys();
    uint32_t down = keysDown(), rep = keysDownRepeat(), held = keysHeld();
    int bench_x, bench_y;           // the benchmark's stylus (-1: the touch screen's)
    bench_frame(&down, &rep, &held, &bench_x, &bench_y);
    perf_keys((uint16_t)(down | (held & KEY_TOUCH)));
    static int song_was = -2;
    static uint32_t track_was = LIB_NONE;
    uint32_t track_now = queue_pos() >= 0 ? queue_track(queue_pos()) : LIB_NONE;
    if (queue_pos() != song_was)
    {
        if (song_was != -2)
            perf_event(PERF_EV_SONG);
        // another song on by itself (a song's end), not the same one moved
        // (songs removed above it, it dragged)
        if (track_now != track_was)
            queue_follow(song_was, false);
        song_was = queue_pos();
    }
    track_was = track_now;

    handle_lid(held, down);
    launch_tick(elapsed);
    if (!lid_closed && !app.launch_t)
    {
        handle_keys(down, rep, held);
        if ((held & KEY_TOUCH) && app.debug_at != DEBUG_BOTTOM)     // nothing to tap under the debug screen
        {
            touchPosition t;
            touchRead(&t);
            if (bench_x >= 0)
                t.px = (u16)bench_x, t.py = (u16)bench_y;
            if (!tp.down)
                touch_down(t.px, t.py);
            else
                touch_move(t.px, t.py);
        }
        else if (tp.down)
            touch_up();
    }

    arm_next();
    // the equalizer changed in its menu (or the high cut and dither): heard soon
    player_eq_quick(app.overlay == OV_EQ || (app.overlay == OV_SETTINGS && app.set_page == PAGE_SOUND));
    // before drawing only what's needed (the lid closed: nothing is drawn)
    player_service_until(lid_closed ? frame_deadline : perf_ticks());
    if (player_next_due())
        take_next();
    else if (player_state() == PLAYER_ENDED && app.sleep == SLEEP_SONG)
    {
        // the sleep timer: the next song, paused at its start (or this one, at the end of the queue)
        int p = queue_next_pos(true);
        open_pos(p >= 0 ? p : queue_pos(), 0, false, p >= 0 ? by_layout(SA_FORWARD, SA_LIFT) : SA_NONE);
        sleep_off();
    }
    else if (player_state() == PLAYER_ENDED)
        next_song(true);
    sleep_tick();

    // (the benchmark: nothing counted or saved meanwhile, bench.h)
    if (!bench_on())
    {
        count_plays(elapsed);
        if (stats_save_at && ticks >= stats_save_at)
        {
            uint32_t t0 = perf_ticks();
            stats_save();
            perf_save(perf_ticks() - t0);
            stats_save_at = 0;
        }
        if (save_at && ticks >= save_at)
            save_now();
        else if (player_state() == PLAYER_PLAYING && ticks - last_save > SAVE_EVERY)
            save_now();
    }

    // slide between browsing and the player. What slides only on the bottom
    // screen: slid_b (drawn again there, unless the hardware moves it: ui_bottom_tick)
    bool slid_b = false;
    int target = app.player_mode ? SLIDE_TICKS : 0;
    if (app.slide != target)
    {
        int step = (int)elapsed;
        if (app.slide < target)
            app.slide = app.slide + step > target ? target : app.slide + step;
        else
            app.slide = app.slide - step < target ? target : app.slide - step;
        slid_top = true;
        slid_b = true;
    }
    if (app.tab_anim > 0)
    {
        app.tab_anim = app.tab_anim > (int)elapsed ? app.tab_anim - (int)elapsed : 0;
        slid_b = true;
    }
    // song change on the top screen
    if (app.sa_kind != SA_NONE)
    {
        int total = SA_STACK(app.sa_kind) ? SA_STACK_TICKS
                    : (app.sa_kind == SA_JUMP ? SA_PRE_TICKS : 0) + SA_TICKS;
        if (sa_fresh > 0)
            sa_fresh--;
        else
            app.sa_t += (int)elapsed;
        bool layout_left = SA_STACK(app.sa_kind) ? !browse_layout() : !app.player_mode;
        if (app.sa_t >= total || layout_left)
        {
            app.sa_kind = SA_NONE;
            redraw_t = true;    // (only the top screen shows it)
        }
    }
    // it's drawn in the moving parts of its stage, each stage's first drawing whole
    static int sa_phase = -1;
    int sa_ph = ui_song_change_phase();
    if (sa_ph != sa_phase)
    {
        sa_phase = sa_ph;
        if (sa_ph >= 0)
            redraw_t = true;
    }
    if (ui_top_tick())
        redraw_t = true;        // the background: a step of its fade
    // the record: spins up to 33 1/3 rpm while playing, spins down when paused,
    // and stands still while a new one rolls out
    if (player_state() == PLAYER_PLAYING && !SA_PLAYER(app.sa_kind))
        app.vinyl_speed = app.vinyl_speed + 9 * (int)elapsed > 256 ? 256 : app.vinyl_speed + 9 * (int)elapsed;
    else
        app.vinyl_speed = app.vinyl_speed > 15 * (int)elapsed ? app.vinyl_speed - 15 * (int)elapsed : 0;
    app.vinyl_rot = (app.vinyl_rot + 10 * (int)elapsed * app.vinyl_speed / 256) % 1080;

    // menus slide up when they open and down when they close
    static Overlay last_overlay;
    bool menu_opened = false;
    if (app.overlay != last_overlay)
    {
        if (app.overlay != OV_NONE)
        {
            app.ov_vis = app.overlay;
            app.ov_t = 0;
            menu_opened = true;
        }
        last_overlay = app.overlay;
        redraw_b = true;        // (menus are on the bottom screen only)
    }
    int ov_target = app.overlay != OV_NONE ? OV_TICKS : 0;
    if (app.ov_t != ov_target)
    {
        if (app.ov_t < ov_target)
            app.ov_t = app.ov_t + (int)elapsed > ov_target ? ov_target : app.ov_t + (int)elapsed;
        else
            app.ov_t = app.ov_t - (int)elapsed < 0 ? 0 : app.ov_t - (int)elapsed;
        slid_b = true;
    }
    if (app.ov_t == 0 && app.overlay == OV_NONE)
        app.ov_vis = OV_NONE;
    // settings pages slide in over the page they're opened from and back out
    int page_target = app.set_page != PAGE_TOP && app.set_page == app.set_shown ? TAB_TICKS : 0;
    if (app.page_t != page_target)
    {
        if (app.page_t < page_target)
            app.page_t = app.page_t + (int)elapsed > page_target ? page_target : app.page_t + (int)elapsed;
        else
            app.page_t = app.page_t - (int)elapsed < 0 ? 0 : app.page_t - (int)elapsed;
        slid_b = true;
    }
    if (app.page_t == 0 && app.set_page != PAGE_TOP && app.set_shown != app.set_page)
    {
        // back out of a page in a page (Misc › Launcher): its page is the one in place now
        app.set_shown = app.set_page;
        app.page_t = TAB_TICKS;
        redraw_b = true;
    }

    // the picker slides in over its page and back out; gone with the settings
    if (app.ov_vis != OV_SETTINGS && (app.picking || app.pick_t))
        app.picking = false, app.pick_t = 0;
    int pick_target = app.picking ? TAB_TICKS : 0;
    if (app.pick_t != pick_target)
    {
        app.pick_t += app.pick_t < pick_target ? (int)elapsed : -(int)elapsed;
        app.pick_t = app.pick_t < 0 ? 0 : (app.pick_t > TAB_TICKS ? TAB_TICKS : app.pick_t);
        slid_b = true;
    }
    // the language page the same way
    if (app.ov_vis != OV_SETTINGS && (app.lang_open || app.lang_t))
    {
        app.lang_open = false, app.lang_t = 0;
        i18n_lang = app.set.lang;
    }
    int lang_target = app.lang_open ? TAB_TICKS : 0;
    if (app.lang_t != lang_target)
    {
        app.lang_t += app.lang_t < lang_target ? (int)elapsed : -(int)elapsed;
        app.lang_t = app.lang_t < 0 ? 0 : (app.lang_t > TAB_TICKS ? TAB_TICKS : app.lang_t);
        slid_b = true;
    }
    if (!app.picking && app.pick_t == 0 && app.pick)
    {
        free(app.pick);
        free(app.pick_names);
        app.pick = NULL;
        app.pick_names = NULL;
        app.pick_n = 0;
    }

    // the preset themes rise out of their button (and are closed with the page)
    if (app.presets_open && (app.overlay != OV_SETTINGS || app.set_page != PAGE_THEME))
        app.presets_open = false;
    if (app.pride_open && (app.overlay != OV_SETTINGS || app.set_page != PAGE_THEME))
        app.pride_open = false;
    if (app.choice_open && app.overlay != OV_SETTINGS)
        app.choice_open = false;        // a setting's choices: gone with the settings
    {
        int target = app.choice_open ? OV_TICKS : 0;
        if (app.choice_t != target)
        {
            app.choice_t += app.choice_t < target ? (int)elapsed : -(int)elapsed;
            app.choice_t = app.choice_t < 0 ? 0 : (app.choice_t > OV_TICKS ? OV_TICKS : app.choice_t);
            slid_b = true;
        }
    }
    {
        int target = app.pride_open ? OV_TICKS : 0;
        if (app.pride_t != target)
        {
            app.pride_t += app.pride_t < target ? (int)elapsed : -(int)elapsed;
            app.pride_t = app.pride_t < 0 ? 0 : (app.pride_t > OV_TICKS ? OV_TICKS : app.pride_t);
            slid_b = true;
        }
    }
    {
        int target = app.presets_open ? OV_TICKS : 0;
        if (app.presets_t != target)
        {
            app.presets_t += app.presets_t < target ? (int)elapsed : -(int)elapsed;
            if (app.presets_t > OV_TICKS) app.presets_t = OV_TICKS;
            if (app.presets_t < 0) app.presets_t = 0;
            slid_b = true;
        }
    }

    // search: the keyboard comes up once the search page is in place, the
    // results move with it; while typing they come up on the top screen
    {
        int kb_target = app.tab == TAB_SEARCH && app.kb_up && app.tab_anim == 0 ? KB_TICKS : 0;
        if (app.kb_t != kb_target)
        {
            app.kb_t += app.kb_t < kb_target ? (int)elapsed : -(int)elapsed;
            if ((kb_target && app.kb_t > KB_TICKS) || (!kb_target && app.kb_t < 0))
                app.kb_t = kb_target;
            // results moving with it between the screens: both; else only the
            // keys on the bottom screen (the hardware moves them, ui_bottom_tick)
            if (app.n_items > 0 || app.sheet_t > 0)
                redraw = true;
            else
                slid_b = true;
        }
        int sheet_target = app.tab == TAB_SEARCH && app.kb_up && search_has_content() ? SHEET_TICKS : 0;
        if (app.tab == TAB_SEARCH && !app.kb_up && app.kb_t > 0)
            sheet_target = app.sheet_t;     // goes down with the keyboard
        else if (app.tab == TAB_SEARCH && !app.kb_up)
            app.sheet_t = 0;                // on the bottom screen now
        if (app.sheet_t != sheet_target)
        {
            app.sheet_t += app.sheet_t < sheet_target ? (int)elapsed : -(int)elapsed;
            if (app.sheet_t > SHEET_TICKS) app.sheet_t = SHEET_TICKS;
            if (app.sheet_t < 0) app.sheet_t = 0;
            // the keyboard up: the results only move on the top screen
            if (app.kb_t == KB_TICKS)
                redraw_t = true;
            else
                redraw = true;
        }
        // (the keys and the accents' popup: only on the bottom screen)
        if (app.im_t > 0)
        {
            app.im_t = app.im_t > (int)elapsed ? app.im_t - (int)elapsed : 0;
            redraw_b = true;
        }
        if (app.acc_key >= 0 && app.acc_t < ACC_TICKS)
        {
            app.acc_t = app.acc_t + (int)elapsed > ACC_TICKS ? ACC_TICKS : app.acc_t + (int)elapsed;
            redraw_b = true;
        }
        if (app.acc_key >= 0 && app.acc_sel >= 0)
        {
            const Key *k = &kb_keys[app.acc_key];
            int bx, by, bw;
            kb_forms_box(k, forms_count(k), &bx, &by, &bw);
            redraw_b |= glide(&app.acc_vis, bx + 2 + app.acc_sel * 25, elapsed, 1000);
        }
        int fp_target = app.fpage >= 0 && app.fpage == app.fkind ? TAB_TICKS : 0;
        if (app.fpage_t != fp_target)
        {
            app.fpage_t += app.fpage_t < fp_target ? (int)elapsed : -(int)elapsed;
            if (app.fpage_t > TAB_TICKS) app.fpage_t = TAB_TICKS;
            if (app.fpage_t < 0) app.fpage_t = 0;
            slid_b = true;
        }
        for (int k = 0; k < F_COUNT; k++)
        {
            int w = search_filter_on(&app.sf, k) ? ui_chip_full_w(k) : 0;
            if (app.chip_w[k] != w && glide(&app.chip_w[k], w, elapsed, 1000))
                redraw = true;
        }
    }

    // play <-> pause shape, seek knob size
    // (only where they are: the play buttons, the knob, as last drawn; on
    // their way in or out, drawn whole anyway)
    int pp_target = player_state() == PLAYER_PLAYING ? PP_TICKS : 0;
    if (app.pp_t != pp_target)
    {
        app.pp_t += app.pp_t < pp_target ? (int)elapsed : -(int)elapsed;
        if ((pp_target == PP_TICKS && app.pp_t > PP_TICKS) || (pp_target == 0 && app.pp_t < 0))
            app.pp_t = pp_target;
        UiRect r;
        bool any = false;
        static const int pp_ids[2] = { BTN_PLAY, BTN_PPLAY };
        for (int i = 0; i < 2; i++)
            if (ui_button_box(pp_ids[i], &r))
            {
                mark_changed(SCREEN_BOTTOM, r.x0, r.y0, r.x1, r.y1);
                any = true;
            }
        if (!any)
            redraw_b = true;
    }
    int knob_target = app.seek_drag ? KNOB_TICKS : 0;
    if (app.knob_t != knob_target)
    {
        app.knob_t += app.knob_t < knob_target ? (int)elapsed : -(int)elapsed;
        if ((knob_target && app.knob_t > KNOB_TICKS) || (!knob_target && app.knob_t < 0))
            app.knob_t = knob_target;
        UiRect knob, times;
        ui_bar_changed(SCREEN_BOTTOM, app.bar_f, app.bar_f, &knob, &times);
        mark_changed(SCREEN_BOTTOM, knob.x0, knob.y0, knob.x1, knob.y1);
    }
    // the highlights in the list, the menus and the queue glide to the selection
    // (the list's: only the rows it passes; the others: the bottom screen alone)
    ListView lv;
    bool in_list = list_view(&lv);
    if (glide(&app.sel_vis, (app.sel - app.scroll) * ROW_H, elapsed, list_rows() * ROW_H)
        && (!in_list || lv.id == LV_QUEUE))
        redraw = true;              // (a list shown: sync_lists draws its rows)
    static int menu_was = -1, q_was = -1, page_was = PAGE_TOP;
    static DdKind dd_was = DD_NONE;
    DdKind ddk = dd_open();
    Dropdown ddm;
    bool dd_on = ddk != DD_NONE && ui_dropdown(ddk, &ddm);
    int menu_target = dd_on ? (app.menu_sel - (ddm.scroll ? *ddm.scroll : 0)) * DD_ROW
                      : app.ov_vis == OV_LANG || (app.ov_vis == OV_SETTINGS && app.lang_open) ? app.menu_sel * LANG_ROW_H
                      : app.ov_vis == OV_SETTINGS && app.picking ? app.menu_sel * SET_H
                      : app.ov_vis == OV_SETTINGS
                      ? (app.menu_sel >= 0 && app.menu_sel < ui_set_count(app.set_page)
                         ? ui_set_row_y(app.set_page, app.menu_sel) - SET_Y : app.menu_sel * SET_H)
                      : (app.ov_vis == OV_FILTER ? (app.menu_sel - *fpage_scroll()) * 16 : app.menu_sel * 16);
    static int fpage_was = -1;
    static bool picking_was;
    static bool lang_was;
    bool page_changed = app.set_page != page_was || app.fpage != fpage_was || app.picking != picking_was
                        || ddk != dd_was || app.lang_open != lang_was;
    dd_was = ddk;
    lang_was = app.lang_open;
    page_was = app.set_page;
    fpage_was = app.fpage;
    picking_was = app.picking;
    if (menu_opened || page_changed || app.menu_sel < 0 || menu_was < 0)
        app.menu_vis = menu_target;         // nothing to glide from
    else
        redraw_b |= glide(&app.menu_vis, menu_target, elapsed, 1000);   // menus: the bottom screen
    menu_was = app.menu_sel;
    int q_target = (app.q_sel - app.q_scroll) * ROW_H;
    if (app.q_sel < 0 || q_was < 0)
        app.q_vis = q_target;
    else
        redraw_b |= glide(&app.q_vis, q_target, elapsed, ROWS * ROW_H) && !(in_list && lv.id == LV_QUEUE);
    q_was = app.q_sel;
    if (lid_fade_in < LID_IN && !lid_closed)
    {
        lid_fade_in++;
        setBrightness(3, -16 + 16 * lid_fade_in / LID_IN);
    }

    uint32_t prev_frame = app.frame;
    app.frame = now / 2;
    // What changes by itself, only where it is: the progress bar (from where
    // it was drawn to where it is now) and the time (on the screen that shows
    // them), the clock (the top's header, each minute); the search cursor; all
    // of it every 10 s, in case.
    static uint32_t last_f, last_sec, last_min = UINT32_MAX;
    uint32_t pos = app.seek_drag ? app.seek_preview_ms : player_position_smooth_ms();     // (the time shown)
    bar_gliding = bar_tick();
    {
        Screen s = app.player_mode ? SCREEN_BOTTOM : SCREEN_TOP;
        UiRect bar, times;
        ui_bar_changed(s, last_f, app.bar_f, &bar, &times);
        if (bar.x1 - bar.x0 > (s == SCREEN_BOTTOM ? 17 : 1))
            mark_changed(s, bar.x0, bar.y0, bar.x1, bar.y1);     // (by a pixel or more)
        if (pos / 1000 != last_sec)
            mark_changed(s, times.x0, times.y0, times.x1, times.y1);
        last_f = app.bar_f;
        last_sec = pos / 1000;
    }
    uint32_t minute = (uint32_t)(time(NULL) / 60);
    if (minute != last_min)
    {
        last_min = minute;
        mark_changed(SCREEN_TOP, 0, 0, SCREEN_W, HEADER_H);
    }
    // a button lights up and goes out again (a moment after the tap): drawn
    // again then, not all the while
    static bool was_lit;
    static int lit_id;
    bool lit_now = app.press_id != BTN_NONE && (app.press_down || app.frame < app.press_until);
    UiRect lit_r;
    if (lit_now != was_lit)
    {
        // going out (often while a menu it opened slides): just the button
        if (!lit_now && ui_button_box(lit_id, &lit_r))
            mark_changed(SCREEN_BOTTOM, lit_r.x0, lit_r.y0, lit_r.x1, lit_r.y1);
        else
            redraw_b = true;
    }
    if (lit_now)
        lit_id = app.press_id;
    was_lit = lit_now;
    {
        // a key's flash goes out: only it (with the frame it's drawn in: the
        // drawing asks app.frame < key_flash_until)
        static bool flash_was;
        bool flashing = app.frame < app.key_flash_until;
        if (flashing != flash_was)
        {
            if (app.ov_vis == OV_NONE || app.ov_vis == OV_EQ_NAME)
                mark_key(app.key_flash);
            else
                redraw = true;
        }
        flash_was = flashing;
    }
    if (app.frame / 15 != prev_frame / 15)
    {
        // the cursor blinks (the search's query, a name being typed): only
        // its box, if nothing slides
        bool naming = app.overlay == OV_EQ_NAME && app.ov_vis == OV_EQ_NAME && app.ov_t == OV_TICKS;
        bool typing = app.tab == TAB_SEARCH && app.kb_up && !app.player_mode && app.slide == 0
                      && app.ov_vis == OV_NONE && app.kb_t == KB_TICKS;
        if (naming || typing)
            mark_changed(SCREEN_BOTTOM, 4, FIELD_Y, 252, FIELD_Y + 20);
        else if (app.ov_vis == OV_EQ_NAME || (app.tab == TAB_SEARCH && app.kb_up))
            redraw = true;
    }
    static bool every_10s[2];
    if (app.frame / 300 != prev_frame / 300)
    {
        redraw = true;
        every_10s[0] = every_10s[1] = true;
    }
    {
        // what's shown, for the measurements
        ListView v;
        int list = list_view(&v) ? (int)v.id : 0;
        bool sliding = (app.slide > 0 && app.slide < SLIDE_TICKS) || app.tab_anim > 0
                       || (app.ov_t > 0 && app.ov_t < OV_TICKS) || (app.kb_t > 0 && app.kb_t < KB_TICKS);
        perf_view(DEBUG_VIEW(app.player_mode ? 1 : 0, app.ov_vis, app.tab, list, app.debug_at, sliding ? 1 : 0,
                             lid_closed ? 1 : 0, app.frame < app.toast_until ? 1 : 0));
    }
    // slides on the bottom screen: the hardware moves them, else they're drawn again
    UiRect hw_part;
    int hw = ui_bottom_tick(now, &hw_part);
    if (hw & HW_ON)
        perf_event(PERF_EV_HW);
    if (hw & HW_DRAW)
    {
        redraw_b = true;
        bottom_first = true;    // with the layer: it shows with the next copy to the screens
    }
    // this frame went to drawing what comes in: the screens' drawing waits a
    // frame (what's under it shows as it is till then)
    bool hw_begun = hw & HW_LATER;
    if (hw_part.y1 > hw_part.y0)
        mark_changed(SCREEN_BOTTOM, hw_part.x0, hw_part.y0, hw_part.x1, hw_part.y1);
    if (slid_b && !(hw & HW_ON))
        redraw_b = true;
    if (lid_closed)
        return;
    update_thumb();

    sync_lists();
    static bool anim_top = true, anim_bottom = true, dirty_top = true, dirty_bottom = true, top_turn = true;
    if (redraw)
    {
        dirty_top = dirty_bottom = true;
        redraw = false;
    }
    if (redraw_t)
    {
        dirty_top = true;
        redraw_t = false;
    }
    if (redraw_b)
    {
        dirty_bottom = true;
        redraw_b = false;
    }
    // Only scrolling text, the record or the visualizer moving: just their
    // parts, and only when they have moved on; with what changed by itself.
    static uint32_t frame_drawn[2];
    UiRect parts[2][UI_MOVING_MAX + CHANGED_MAX];
    int n_parts[2];
    bool moving[2];
    for (int k = 0; k < 2; k++)
    {
        n_parts[k] = ui_moving((Screen)k, parts[k], UI_MOVING_MAX);
        moving[k] = n_parts[k] > 0 && app.frame != frame_drawn[k];
        for (int i = 0; i < changed_n[k]; i++)
            parts[k][n_parts[k]++] = changed[k][i];
    }
    bool need_top = !hw_begun && (dirty_top || slid_top || anim_top || moving[SCREEN_TOP] || changed_n[SCREEN_TOP]);
    bool need_bottom = !hw_begun && (dirty_bottom || anim_bottom || moving[SCREEN_BOTTOM] || changed_n[SCREEN_BOTTOM]);
    static uint32_t debug_drawn;
    if (app.debug_at == DEBUG_TOP)
        need_top = !hw_begun && now - debug_drawn >= DEBUG_EVERY;  // it changes little from frame to frame
    else if (app.debug_at == DEBUG_BOTTOM)
        need_bottom = !hw_begun && now - debug_drawn >= DEBUG_EVERY;
    // the screens take turns; but while the hardware slides something on the
    // bottom screen, what's drawn there (under it) goes first, and its few
    // parts (the tabs' highlight) are drawn each frame. The same for the
    // progress bar's screen while it glides (in parts: then both are drawn,
    // the other one when it's its turn).
    bool top_drawn = false, top_extra = false;
    bool glide_top = bar_gliding && !app.player_mode, glide_bottom = bar_gliding && app.player_mode;
    bool bottom_urgent = need_bottom && (bottom_first || ((hw & HW_ON) && (dirty_bottom || anim_bottom)));
    if (need_top && !top_turn && need_bottom && glide_top && !dirty_top && !anim_top && !bottom_urgent)
        top_extra = true;
    if (need_top && (top_turn || !need_bottom || top_extra) && !bottom_urgent)
    {
        top_drawn = true;
        uint32_t t0 = perf_ticks();
        bool part = !dirty_top && !slid_top && !anim_top && app.debug_at != DEBUG_TOP;
        // the browser and the player sliding: all of the top screen moves
        // but the clock's strip (unless it changed: then all of it)
        bool below_clock = !dirty_top && (slid_top || anim_top) && app.slide > 0 && app.slide < SLIDE_TICKS
                           && app.debug_at != DEBUG_TOP && moved[SCREEN_TOP].y1 <= moved[SCREEN_TOP].y0;
        for (int i = 0; i < changed_n[SCREEN_TOP] && below_clock; i++)
            below_clock = changed[SCREEN_TOP][i].y0 >= HEADER_H;
        if (below_clock)
        {
            part = true;
            n_parts[SCREEN_TOP] = 1;
            parts[SCREEN_TOP][0] = (UiRect){ 0, HEADER_H, SCREEN_W, SCREEN_H };
        }
        perf_draw(SCREEN_TOP, part ? n_parts[SCREEN_TOP] : 0,
                  (dirty_top || slid_top ? PERF_WHY_ASKED : 0) | (anim_top ? PERF_WHY_ANIM : 0)
                      | (every_10s[0] ? PERF_WHY_10S : 0) | (app.debug_at == DEBUG_TOP ? PERF_WHY_DEBUG : 0));
        if (!part)
            every_10s[0] = false;
        if (part && moved[SCREEN_TOP].y1 > moved[SCREEN_TOP].y0)
            gfx_area(gfx_canvas(SCREEN_TOP), moved[SCREEN_TOP].x0, moved[SCREEN_TOP].y0, moved[SCREEN_TOP].x1,
                     moved[SCREEN_TOP].y1);                     // rows moved (sync_lists)
        moved[SCREEN_TOP] = (UiRect){ 0, 0, 0, 0 };
        anim_top = draw_screen(SCREEN_TOP, part ? n_parts[SCREEN_TOP] : 0, parts[SCREEN_TOP]);
        if (!part)
            lists_drawn_whole(SCREEN_TOP);
        perf_add(PERF_TOP, perf_ticks() - t0);
        if (app.debug_at == DEBUG_TOP)
            debug_drawn = now;
        frame_drawn[SCREEN_TOP] = app.frame;
        changed_n[SCREEN_TOP] = 0;
        dirty_top = slid_top = false;
        top_turn = false;           // (drawn besides: the bottom's, drawn next, gives it back)
    }
    if (need_bottom && (!top_drawn || top_extra || (((hw & HW_ON) || glide_bottom) && !dirty_bottom && !anim_bottom)))
    {
        uint32_t t0 = perf_ticks();
        bool part = !dirty_bottom && !anim_bottom && app.debug_at != DEBUG_BOTTOM;
        perf_draw(SCREEN_BOTTOM, part ? n_parts[SCREEN_BOTTOM] : 0,
                  (dirty_bottom ? PERF_WHY_ASKED : 0) | (anim_bottom ? PERF_WHY_ANIM : 0)
                      | (every_10s[1] ? PERF_WHY_10S : 0) | (app.debug_at == DEBUG_BOTTOM ? PERF_WHY_DEBUG : 0));
        if (!part)
            every_10s[1] = false;
        if (part && moved[SCREEN_BOTTOM].y1 > moved[SCREEN_BOTTOM].y0)
            gfx_area(gfx_canvas(SCREEN_BOTTOM), moved[SCREEN_BOTTOM].x0, moved[SCREEN_BOTTOM].y0,
                     moved[SCREEN_BOTTOM].x1, moved[SCREEN_BOTTOM].y1);     // rows moved (sync_lists)
        moved[SCREEN_BOTTOM] = (UiRect){ 0, 0, 0, 0 };
        anim_bottom = draw_screen(SCREEN_BOTTOM, part ? n_parts[SCREEN_BOTTOM] : 0, parts[SCREEN_BOTTOM]);
        if (!part)
            lists_drawn_whole(SCREEN_BOTTOM);
        perf_add(PERF_BOTTOM, perf_ticks() - t0);
        if (app.debug_at == DEBUG_BOTTOM)
            debug_drawn = now;
        frame_drawn[SCREEN_BOTTOM] = app.frame;
        changed_n[SCREEN_BOTTOM] = 0;
        dirty_bottom = false;
        top_turn = true;
        bottom_first = false;
    }
    player_service_until(frame_deadline);   // what's left of the frame: reading ahead, the equalizer
    debug_save_tick();                      // and then of that, saving the debug data
    // and of that: the next song's cover read ahead (as much as the card
    // reads in the time left, a millisecond to spare), the library's names
    // folded for the search, the smart lists counted after a play, a few at a time
    for (;;)
    {
        int32_t left = (int32_t)(frame_deadline - perf_ticks());
        if (left <= (int32_t)(PERF_HZ / 500))
            break;
        if (player_next_cover_step((uint32_t)(left - (int32_t)(PERF_HZ / 1000))))
            continue;
        if (!search_index_step(8) && !smart_step(32))
            break;
    }
}

#ifndef DSPLAYER_NO_MAIN
static void on_vblank(void)
{
    vblank_count++;
    gfx_vblank(vblank_count);   // a slide on the bottom screen moves on
}
#endif

#ifndef DSPLAYER_NO_MAIN
int main(int argc, char **argv)
{
    defaultExceptionHandler();
    palette_make(&theme_default);
    // the sound hardware (ARM7 side) reads the ring buffers from main RAM: give
    // it priority, so copying whole screens around can't make it wait
    REG_EXMEMCNT |= ARM7_MAIN_RAM_PRIORITY;
    setBrightness(3, -16);      // black until the first frame is ready, then it fades in
    gfx_init();
    player_init();
    keysSetRepeat(15, 4);
    disableSleep();
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);

    // The card's folders and its FAT kept in RAM (only those: the music is read
    // past this cache): opening a song finds its way through /music/<folder>/
    // without reading big folders again, sector by sector. fatInitDefault()
    // keeps 20 KiB, less than one big folder: a song opened in 60 to 110 ms,
    // twice a skip (the song, then the next one's cover for Next).
    if (!fatInit(FAT_CACHE_PAGES, true))
        fatal_screen(txt(S_NO_SD), txt(S_DLDI));
    app_init();         // no music folder: it starts all the same, the list says what to do

    while (1)
    {
        swiWaitForVBlank();
        if (!lid_closed)
        {
            uint32_t t0 = perf_ticks();
            perf_copied(gfx_present());
            perf_add(PERF_COPY, perf_ticks() - t0);
        }
        app_tick();
    }
}
#endif
