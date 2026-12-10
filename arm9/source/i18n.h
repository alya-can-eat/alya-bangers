// SPDX-License-Identifier: GPL-3.0-or-later
//
// The interface in English and German: every text the player shows comes
// from one table, txt(S_...) gives it in the language chosen in Settings.

#ifndef DSPLAYER_I18N_H__
#define DSPLAYER_I18N_H__

#include <stdint.h>

// Saved by number (state.bin): new ones go at the end. lang_order() is the
// order they're shown in; the variants (Germany's German, France's French)
// take what they don't say themselves from the Swiss ones (i18n_base).
enum { LANG_EN, LANG_DE_CH, LANG_FR_CH, LANG_GSW, LANG_DE_DE, LANG_FR_FR, LANG_COUNT };

typedef enum {
    S_NONE,
    // browser
    S_NO_ARTIST, S_TAB_ARTIST, S_TAB_ALBUM, S_TAB_TITLE,
    S_SORT_NAME_UP, S_SORT_NAME_DOWN, S_SORT_YEAR_UP, S_SORT_YEAR_DOWN, S_SORT_TRACK,
    S_SORT_ARTISTS, S_SORT_ALBUMS, S_SORT_SONGS, S_SORT_FOLDERS,
    S_PLAY_NOW, S_PLAY_NEXT, S_ADD_QUEUE,
    S_LIB_MISSING, S_LIB_DAMAGED, S_LIB_TOO_BIG, S_LIB_VERSION, S_LIB_NO_FOLDER, S_RUN_DSCONV, S_PICK_MUSIC_HINT, S_PICK_MUSIC_WHERE,
    // top screen
    S_SUN, S_MON, S_TUE, S_WED, S_THU, S_FRI, S_SAT,
    S_DROPS,
    S_NOTHING_1, S_NOTHING_2, S_NOTHING_PLAYING, S_NEXT,
    // song info and queue
    S_SONG_INFO,
    S_INFO_TITLE, S_INFO_ARTIST, S_INFO_ALBUM, S_INFO_TRACK, S_INFO_YEAR, S_INFO_GENRE,
    S_INFO_RATING, S_INFO_PLAYS, S_INFO_FORMAT,
    S_QUEUE_ONE, S_QUEUE_N,
    // equalizer
    S_EQ, S_EQ_FLAT, S_EQ_BASS, S_EQ_MID, S_EQ_TREBLE, S_EQ_EDITED, S_EQ_SAVE, S_EQ_DELETE,
    S_EQ_KEEP, S_EQ_ASK, S_EQ_NEW, S_EQ_NAME, S_EQ_OK, S_EQ_FULL,
    // settings: Sound
    S_SOUND, S_HIGHCUT, S_HIGHCUT_CLEAN, S_HIGHCUT_OFF, S_DITHER,
    // toasts
    S_CANT_PLAY, S_QUEUE_FULL, S_PLAYS_NEXT, S_ADDED, S_N_PLAY_NEXT, S_N_ADDED,
    S_PL_ADDED, S_PL_N_ADDED, S_PL_ALREADY, S_PL_FULL, S_PL_TOO_MANY, S_PL_REMOVED, S_PL_EXISTS, S_BATT_LOW,
    S_PICK_LAUNCHER_FIRST, S_NO_LAUNCHER, S_NO_PICO, S_LAUNCHING, S_BOOT_FAILED, S_KEEP_HOLDING, S_NO_LIBRARY_THERE, S_MUSIC_NOW,
    // why a song can't be played (after S_CANT_PLAY)
    S_ERR_OPEN, S_ERR_SHORT, S_ERR_NOT_DSA, S_ERR_HEADER, S_ERR_VERSION, S_ERR_AUDIO,
    S_ERR_INCONSISTENT, S_ERR_BLOCK,
    // settings
    S_SETTINGS, S_PLAYBACK, S_BROWSING, S_PLAYER, S_THEME, S_REGIONAL, S_ABOUT,
    S_REPLAYGAIN, S_PLAY_AT_START, S_PAUSE_LID, S_LR_LID, S_CASE, S_SCROLL_ALL,
    S_TIME_RIGHT, S_COVER_BG, S_SHUFFLE_W, S_LANGUAGE, S_KEYBOARD, S_CLOCK, S_DATE,
    S_PLAYLISTS, S_ADD_TO_PL, S_PL_REMOVE, S_PL_NEW, S_PL_SAVE_QUEUE, S_PL_RENAME, S_SORT_PL_ORDER,
    S_BATT_SOUND, S_MISC, S_MUSIC_FOLDER, S_LAUNCHER, S_LAUNCH_BUTTON, S_LAUNCH_HOLD, S_PICK_USE,
    S_PICK_NONE, S_PICK_TOP, S_PICK_CLEAR, S_PICK_NO_DIRS, S_LANG_LATER,
    S_OFF, S_RG_TRACK, S_RG_ALBUM, S_AUTO, S_LEFT, S_LENGTH,
    S_LATER_PAGE, S_LATER,
    S_EDITION, S_TAGLINE, S_LICENCE, S_FREE, S_GLYPHS,
    S_ACCENT, S_BACKGROUND, S_TEXT, S_PRESETS, S_PRESET_ULTRAVIOLET, S_PRESET_MIDNIGHT_ROSE,
    // the play button's pride flags, in the order of pride.h
    S_PRIDE, S_PRIDE_WHERE, S_PRIDE_NONE,
    S_FLAG_RAINBOW, S_FLAG_PROGRESS, S_FLAG_LESBIAN, S_FLAG_GAY, S_FLAG_BI, S_FLAG_PAN, S_FLAG_ASEXUAL, S_FLAG_TRANS, S_FLAG_NONBINARY,
    S_FLAG_AGENDER, S_FLAG_AROMANTIC, S_FLAG_INTERSEX, S_FLAG_GENDERFLUID, S_FLAG_GENDERQUEER, S_FLAG_AROACE, S_FLAG_DEMISEXUAL, S_FLAG_DEMIGENDER,
    S_FLAG_POLYSEXUAL, S_FLAG_OMNISEXUAL, S_FLAG_BIGENDER, S_FLAG_DEMIBOY, S_FLAG_DEMIGIRL, S_FLAG_ALLY,
    // search
    S_SEARCH_HINT, S_SEC_ARTISTS, S_SEC_ALBUMS, S_SEC_SONGS, S_NO_RESULTS,
    S_FILTER, S_ADD_FILTER, S_SEARCH_IN, S_TAGS, S_N_TAGS, S_PLAYED, S_FOLDER,
    S_IN_ALL, S_ONLY_ARTISTS, S_ONLY_ALBUMS, S_ONLY_SONGS,
    S_UNRATED, S_NO_YEAR, S_DECADE, S_PLAYED_NEVER, S_PLAYED_ONCE, S_PLAYED_10,
    S_SPACE, S_INPUT, S_IM_LATIN, S_IM_JAPANESE, S_IM_PINYIN, S_IM_CYRILLIC,
    // can't start
    S_PRESS_START, S_NO_SD, S_DLDI,
    // the player's Hold button: L/R locked while the lid is closed (unlocked: S_LR_LID)
    S_LR_HOLD,
    // the smart playlists, in SmartKind's order (smart.h); %d: the year
    S_SMART_TOP, S_SMART_MOST, S_SMART_RECENT, S_SMART_FORGOTTEN, S_SMART_NEVER, S_SMART_ALL_TIME,
    // the sleep timer: its title, a choice, minutes, the toasts
    S_SLEEP, S_SLEEP_SONG, S_MINUTES, S_SLEEP_IN, S_SLEEP_AFTER, S_SLEEP_OFF,
    // Settings › Misc: the debug screen, the toast when it's turned on
    S_DEBUG_SCREEN, S_DEBUG_HINT,
    // SELECT + A: the measurements saved to a file, or not
    S_DEBUG_SAVED, S_DEBUG_NOT_SAVED,
    // SELECT + Y: the benchmark (bench.h) starts, is saved, was stopped
    S_BENCH_SOON, S_BENCH_SAVED, S_BENCH_STOPPED,
    // Settings › Misc › Launcher: the row with the .nds
    S_LAUNCHER_NDS,
    // Settings › Misc › Mockup mode: the row, the toasts on and off, none on
    // the card (the converter makes it), what can't be changed meanwhile
    S_MOCKUP, S_MOCKUP_ON, S_MOCKUP_OFF, S_MOCKUP_NONE, S_MOCKUP_NOT_NOW,
    S_COUNT
} StrId;

extern uint8_t i18n_lang;          // LANG_...

const char *txt(StrId id);
const char *txt_in(int lang, StrId id);
const char *lang_name(int lang);   // each in its own language: "English", "Deutsch (Schweiz)", …
const char *lang_short(int lang);  // shorter, for Settings › Regional's row: "Deutsch (CH)", …
int lang_order(int i);             // the i-th language as they're listed
int lang_index(int lang);          // and back: where it is listed
int i18n_base(int lang);           // the language whose texts a variant starts from (itself if none)
StrId i18n_missing(int lang);      // the first text the language lacks (S_NONE: none)
const char *i18n_own(int lang, StrId id);   // the language's own text (a variant: NULL where it takes its base's)

#endif
