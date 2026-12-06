# Settings and themes

[‹ alya-bangers](../README.md)

<img src="img/theme.webp" width="256" align="right" alt="Dragging the accent round the colour ring: the whole app follows; then the presets">

⋮ in the bottom bar opens the settings.

- Playback: what happens when you switch on or close the lid, and a sound when the battery gets low
- Sound: two settings for very high sounds (cymbals, hi-hats) that can sound harsh on the DS
- Browsing and Player: small choices for the lists and the player
- Theme: your own colours, a pride flag for the play button
- Regional: English, German, French or Swiss German, the keyboard, the time and date format
- About: version and licence
- Misc: start another launcher from here (Pico Launcher, TWiLight Menu++, …)

The very first start asks for the language, with the DS's own one highlighted (German and French as in Germany and France: the DS doesn't know Switzerland). Every page has an icon, so you can find the language without being able to read it: the globe (🌐).

<br clear="right">

<table>
<tr>
<td><img src="img/settings.png" width="256" alt="The settings, each page with its icon"></td>
<td><img src="img/presets.png" width="256" alt="The theme presets: Ultraviolet and Midnight Rose"></td>
</tr>
<tr>
<td align="center">settings</td>
<td align="center">theme presets</td>
</tr>
<tr>
<td><img src="img/pride.png" width="256" alt="The player's play button as the intersex-inclusive Progress flag"></td>
<td><img src="img/german_search.png" width="256" alt="Search in German: Künstler, Alben, Titel"></td>
</tr>
<tr>
<td align="center">Pride: a flag on the play button</td>
<td align="center">auf Deutsch</td>
</tr>
</table>

## Details:

- Settings (⋮): the pages slide in from the right. ‹, B or Left go back, A or Right open one. A page longer than the screen gets a scroll bar on the right, like the lists; the D-pad keeps the highlight in sight (after the scroll bar, it goes on from what's shown).
- A setting with a few choices (ReplayGain, time on the right, keyboard, time, date) opens them in a list under its row, like the other menus; the one in use is marked ●. Tap one, or Up / Down and A; B or a tap beside it closes it.
- Language opens the page of the very first start instead, sliding in like a page: the highlight shows each language before you choose it, ● marks the one in use, B or ‹ go back without changing it.
- The globe (🌐) leads to Regional, then Language.
- Pages:
  - Playback: ReplayGain, play on launch, pause when the lid closes, low battery sound (L/R with the lid closed: hold, in the player)
    - Low battery sound (on by default): when the battery gets low (the red LED), a short two-note chime plays over the music, then again every 5 minutes while it stays low. Not on the charger. A toast says it too, and 🪫 shows next to the date. Paused, the chime waits until the music plays again. Turning the setting on plays it once, so you know it.
  - Sound: for the harsh sound very high parts (cymbals, hi-hats) can get on the DS. Both off by default, try what helps with your headphones.
    - High cut: a steep filter on the very highs. The slider's right end is off, the further left the lower it cuts (15.5 down to 12.0 kHz). The line under it says below what nothing gets mirrored.
    - Dither (10 bits): the DS's rounding becomes a quiet hiss instead of a harsh edge.
    - How both work is under [How playback works](how-it-works.md).
  - Browsing: case-sensitive names, scroll all long rows, the music folder
    - Music folder: where the converted music is (`/music` if you haven't chosen one). Tap it, go to the folder, then *Use this folder*. That row is only lit where there is converted music (a `.dsmusic` folder with `library.idx` in it). The new music loads right away: what played stops, the settings close and show its artists. Each music folder has its own playlists. The folder is kept in `/_nds/alya-bangers/paths.txt`.
  - Player: time on the right (length or time left), cover background, shuffle by rating
  - Theme:
    - The app's three colours (accent, background, text) on a colour triangle. The ring picks the hue, the triangle how strong and bright it is.
    - Every other colour is mixed from these three, and the whole app changes while you drag.
    - The D-pad goes through the page: Up / Down the three colours, Pride and Presets, A opens the flags or the presets, B or Left go back. The circle is for the stylus.
    - Presets: *Ultraviolet* (the default) and *Midnight Rose* (the first theme). They always show in their own fixed colours, so you can get back even if you made your theme unreadable xD
    - Pride: a flag for the player's play button instead of the accent colour. Rainbow, Progress (intersex-inclusive), lesbian, gay, bi, pan, asexual, trans, non-binary, agender, aromantic, intersex, genderfluid, genderqueer, aroace, demisexual, demigender, polysexual, omnisexual, bigender, demiboy, demigirl and the ally flag.
    - The play/pause symbol: on the accent colour it's cut out of it, in the background colour. If your background is too close to your accent for that, it takes the text colour (or black or white). On a flag it's white with a dark edge, so it shows on every stripe.
  - Regional: the language (English; German as in Germany or Switzerland, with ß and „…“ or ss and «…»; French as in France or Switzerland, with « … » ? or «…»?; Swiss German as spoken in the Aargau), the search keyboard (QWERTY, QWERTZ or AZERTY), the time (24 h or 12 h with am/pm) and the date (27.11.2026, 2026-11-27 or 11/27/2026)
  - About: name, version and edition, licence, where the code lives
  - Misc: another launcher, one tap or one button away, and the debug screen
    - Launcher ›: its own page (it slides in over Misc, ‹ or B go back)
      - .nds file: the launcher to start. Tap it and choose it in the file picker (folders first, then the `.nds` files; ‹ or B go up a folder, *No launcher* takes it away).
      - 🚀 in Settings (off by default): a 🚀 in the header of every settings page starts it.
      - Hold START: start it (off by default): START held for a second starts it. A short press still pauses, when you let go.
      - Starting: the music and the screens fade out, the song and its position are saved (alya-bangers plays it on from there next time), then the launcher starts.
      - It needs [Pico Loader](https://github.com/LNH-team/pico-loader) on the card in `/_pico` (`picoLoader9.bin`, `picoLoader7.bin`). The DSpico has it, other cards that Pico Loader supports can get it. Without it, a toast says so.
      - Only a `.nds` file, no flashcart menus like `_DS_MENU.DAT`. Together with alya-bangers as `_picoboot.nds` on the DSpico: the music player first, the games one hold of START away.
    - Debug screen (off by default): SELECT held for 3/4 s shows it on the top screen, held again on the bottom screen, a third time it goes away. A short press still switches between the list and the player, when you let go. On top, the bottom screen works as always, so you can watch the numbers while you use the app. On the bottom, the top screen shows as always (to measure the player's top screen: cover, record, visualizer), taps do nothing and the buttons work. Turning the setting off hides it too. In English only, in a small pixel font. The lagometer moves 15 times a second, the numbers once a second, and only what changed is drawn, so it costs little itself:
      - frame: the average time a frame takes and the longest one in the last second, how much of the ARM9's time that is (CPU). A frame has 16.7 ms (one vblank at 59.8 Hz); a longer one shows in red.
      - missed: vblanks without a frame in the last second (the screens and the keys skipped one) and since the start, how often the top and the bottom screen were drawn per second.
      - the lagometer: the last 240 frames (4 s), oldest on the left, each a bar of its parts (2 px per ms). The dashed line is 16.7 ms, a red mark on top a frame that came late.
      - the parts, with their colours in the lagometer and their average per frame. The screen it's on isn't drawn as usual meanwhile, so its part is the debug screen alone: SD (reading the songs), EQ (the equalizer, high cut and dither), top and bottom (drawing the screens), copy (the drawn screens to the display) and rest (keys, lists, the queue, saving, opening songs except their reads).
      - card: the read speed while reading (MB/s), what was read in the last second (kB/s), reads per second.
      - block: the time to read the last 125 ms of music into the ring / the longest so far (red above 50 ms), reads that failed.
      - open: the time to open the last song (its file, header, tags and cover, the first blocks) / the longest so far. save: writing what's kept (the state every 30 s while playing, the play counts) / the longest so far.
      - total: read since the start, reads, seeks.
      - ring: the blocks ready ahead of the one playing (of 8, 1 s), the lowest in the last second (red below 3), dropouts since the start (the card was too slow and a block played again).
      - song: playing or paused, position and length, the rate, stereo or mono.
      - next: the next song for gapless playback (none, opened, already in the ring), the equalizer, high cut and dither.
      - queue, library: the position in the queue, shuffle and repeat, songs and albums.
      - heap: memory used and free. power: the battery level the DS reports (0 to 15), charging, the brightness. DLDI: the card's driver.
    - SELECT + A (the debug screen on in the settings, shown or not): the measurements go to a text file in `/_nds/alya-bangers/debug/`, named by the date and time (`2026-12-03_15-04-22.txt`, about 170 kB). It's written a little each frame, in the time the frame has left after reading the music ahead and the equalizer, so the music and the app go on; that takes about a second (longer while the screens are busy), the debug screen's title says "saving" meanwhile. Then a toast says so, and the title "saved" for 3 s. What's in it is how things stood when you pressed the buttons. Nothing else happens, so what you're doing goes on as it was. In the file:
      - now: what's shown, the moving parts of the screens, the song (path, position, rate), the queue, the equalizer and the settings, the library, memory, the card, the battery.
      - the last second and since the start: what the debug screen shows.
      - the last 1'800 frames (30 s), one line each, oldest first (comma-separated): its parts in ms, missed vblanks, how each screen was drawn (not, in parts, whole and why), pixels copied to the screens, blocks of music ready, what was read and equalized, keys pressed, what happened (another song, a block read, saved, a play counted, a list's rows moved, the hardware sliding something on the bottom screen) and what was shown.
    - SELECT + Y (the debug screen on in the settings): the benchmark. Once you let go of the keys, a toast says to keep your hands off, and the app goes through itself for about 2 minutes, the music playing muted: the browser and the player and the way between them, song changes (one at a time and skipping 8 in a row, with the keys and by touch, in the player and the list), a song ending into the next one, seeking (keys, held, taps on the bar, the knob dragged), the queue, song info, equalizer and sleep timer menus, the lid closed and opened, the songs list scrolled (Down and Up held, the scroll bar dragged), the tabs (keys and touch), into an artist and an album, the row and sort menus, each settings page, the search (the keyboard, typing, deleting, kana, pinyin, cyrillic, results). Before each of the 38 scenes the app is put where it starts, with nothing searched, and waits until nothing moves; then the scene is measured frame by frame, with its own key presses and taps.
      - Each scene goes to a text file in `/_nds/alya-bangers/debug/` as soon as it's done (`bench-2026-12-06_15-04-22.txt`, about 600 kB): how much its frames took on average and at most, late frames and missed vblanks, each part (card, equalizer, top, bottom, copying, the rest), how often each screen was drawn whole and in parts, what was read, the blocks of music ready at the lowest, dropouts, the longest a song took to open and to read its tags and cover, each search (how long, how many rows, from scratch or from what the query before found); then its frames one by one, as in the debug data. At the start what's going on (as in the debug data, with the search index: ready and its size, being made, or no memory for it), at the end a table of all scenes.
      - Nothing you have changes: what's to be saved is saved when it begins, and nothing is written meanwhile (the state, play counts and ratings, equalizer profiles, playlists, `paths.txt`; no plays are counted). At the end the settings, the queue (shuffle and repeat too), the song where it was, playing or paused, the sleep timer, the debug screen, the list, the tab and the row, the player or the list are as they were; menus that were open are closed. A toast says it's saved.
      - Any key, a tap or closing the lid stops it at once, the same way (what's measured so far is in the file, the toast says it stopped). Not while debug data is being saved.
