# Debug screen and benchmark

[‹ alya-bangers](../../README.md)

For measuring how alya-bangers runs on your DS: how long the frames take, how fast the card reads, how much music is ready. It's off by default: turn it on in Settings › Misc › Debug screen.

| Buttons | What they do |
|---|---|
| SELECT held | the debug screen on the top screen, on the bottom one, away (a short press then acts when let go) |
| SELECT + A | its measurements saved to a file (`/_nds/alya-bangers/debug/`) |
| SELECT + Y | the benchmark, about 2 min, once you let go (any key, a tap or the lid stops it) |

## The debug screen:

SELECT held for 3/4 s shows it on the top screen, held again on the bottom screen, a third time it goes away. A short press still switches between the list and the player, when you let go. On top, the bottom screen works as always, so you can watch the numbers while you use the app. On the bottom, the top screen shows as always (to measure the player's top screen: cover, record, visualizer), taps do nothing and the buttons work. Turning the setting off hides it too. In English only, in a small pixel font. The lagometer moves 15 times a second, the numbers once a second, and only what changed is drawn, so it costs little itself:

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

## Saving the measurements (SELECT + A):

It needs the debug screen on in the settings (shown or not). The measurements go to a text file in `/_nds/alya-bangers/debug/`, named by the date and time (`2026-12-03_15-04-22.txt`, about 170 kB). It's written a little each frame, in the time the frame has left after reading the music ahead and the equalizer, so the music and the app go on; that takes about a second (longer while the screens are busy), the debug screen's title says "saving" meanwhile. Then a toast says so, and the title "saved" for 3 s. What's in it is how things stood when you pressed the buttons. Nothing else happens, so what you're doing goes on as it was. In the file:

- now: what's shown, the moving parts of the screens, the song (path, position, rate), the queue, the equalizer and the settings, the library, memory, the card, the battery.
- the last second and since the start: what the debug screen shows.
- the last 1'800 frames (30 s), one line each, oldest first (comma-separated): its parts in ms, missed vblanks, how each screen was drawn (not, in parts, whole and why), pixels copied to the screens, blocks of music ready, what was read and equalized, keys pressed, what happened (another song, a block read, saved, a play counted, a list's rows moved, the hardware sliding something on the bottom screen) and what was shown.

## The benchmark (SELECT + Y):

It needs the debug screen on in the settings. Once you let go of the keys, a toast says to keep your hands off, and the app goes through itself for about 2 minutes, the music playing muted: the browser and the player and the way between them, song changes (one at a time and skipping 8 in a row, with the keys and by touch, in the player and the list), a song ending into the next one, seeking (keys, held, taps on the bar, the knob dragged), the queue, song info, equalizer and sleep timer menus, the lid closed and opened, the songs list scrolled (Down and Up held, the scroll bar dragged), the tabs (keys and touch), into an artist and an album, the row and sort menus, each settings page, the search (the keyboard, typing, deleting, kana, pinyin, cyrillic, results). Before each of the 38 scenes the app is put where it starts, with nothing searched, and waits until nothing moves; then the scene is measured frame by frame, with its own key presses and taps.

- Each scene goes to a text file in `/_nds/alya-bangers/debug/` as soon as it's done (`bench-2026-12-06_15-04-22.txt`, about 600 kB): how much its frames took on average and at most, late frames and missed vblanks, each part (card, equalizer, top, bottom, copying, the rest), how often each screen was drawn whole and in parts, what was read, the blocks of music ready at the lowest, dropouts, the longest a song took to open and to read its tags and cover, each search (how long, how many rows, from scratch or from what the query before found); then its frames one by one, as in the debug data. At the start what's going on (as in the debug data, with the search index: ready and its size, being made, or no memory for it), at the end a table of all scenes.
- Nothing you have changes: what's to be saved is saved when it begins, and nothing is written meanwhile (the state, play counts and ratings, equalizer profiles, playlists, `paths.txt`; no plays are counted). At the end the settings, the queue (shuffle and repeat too), the song where it was, playing or paused, the sleep timer, the debug screen, the list, the tab and the row, the player or the list are as they were; menus that were open are closed. A toast says it's saved.
- Any key, a tap or closing the lid stops it at once, the same way (what's measured so far is in the file, the toast says it stopped). Not while debug data is being saved.
