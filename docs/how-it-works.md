# How playback works

[‹ alya-bangers](../README.md)

In short: the PC converts the music once, so the DS only has to read it from the card and hand it to its sound chip. That leaves time for the screens, the effects and the equalizer.

The rest is technical stuff, in case you're curious :-D

- The ARM9 reads the card, the ARM7 drives the sound hardware. (The messages between them are in `common/include/ipc.h`.)
- The card's folders and its FAT are kept in a cache of 256 KiB (`fatInit`; the music is read past it). Opening a song walks /music/<folder>/… from the top, reading each folder until the name: with BlocksDS's default 20 KiB, less than one big folder, every open read them again sector by sector, 60 to 110 ms in a library played shuffled, twice a skip (the song, and the one after it for Next's cover).
- Two hardware channels (left panned left, right panned right) loop over a ring of 8 blocks each (1 s).
  - The channel timer is `0x10000 - 512`, so they play at 16756991 / 512 = 32728.5 Hz. That's exactly the DS mixer's rate.
- An ARM7 timer with the /1024 prescaler ticks once per sample (same crystal, 33513982 / 1024 Hz) and interrupts after every 4096 samples. The ARM9 then loads the next block into the slot that just finished.
  - A `.dsa` block holds all left samples, then all right samples, so each half is read straight from the card into its ring.
- Playback comes before drawing, but what can wait fills the time a frame has left:
  - A frame has 16.7 ms. After the copy to the screens, the keys and the drawing, reading ahead and the equalizer get what's left of 14 ms (the rest is margin).
  - A block is read in steps of 4 KiB (about 2 ms each on a DSpico, 9 ms for a whole stereo block), planned when the block starts: reads straight into the ring, or into a buffer for parts of blocks, copies, silence.
  - While 4 or more blocks (0.5 s) are ready ahead, a step runs only if the frame still has the time for it, after what the equalizer is owed in it, so a block is spread over a few frames. How long a step takes is an average of the last ones, a slow one (the card still busy after a write, 8 ms and more) counting as twice the usual at most. With only the last one, a single slow step kept any step from fitting into a frame until the ring was down to 4 and had to be read at once.
  - When fewer are ready, it reads everything that's missing at once, however long drawing has to wait.
  - A start (a song, a resume, a seek) is made ready over a few frames: the first 4 blocks read and 3 of them equalized (about 100 ms of work on a DSpico), at least 8 ms of it each frame before drawing (the equalizer's usual share then), the rest in the time the frame has left; then the hardware starts. All at once, it was a frame of 120 to 170 ms on every song change and seek. Skipping through songs, a start that isn't ready yet is dropped: only the last song's is done. Meanwhile the song counts as playing, at its start.
- Drawing: both screens are drawn into buffers in RAM, and what changed is copied to the screens at the next vblank.
  - A whole screen takes about 14 to 22 ms on a DS Lite (debug screen), more than a frame. So it's drawn again whole only when something on it changed or an animation runs.
  - What moves by itself has its own part of the screen: scrolling text (a long title, the highlighted row), the record and the visualizer. If nothing else changed, only those parts are drawn again (the screen's drawing, cut to each; whatever lies outside is skipped before any work) and only they are copied to the screen (a narrow one a row piece at a time: in the player about a quarter of its rows).
  - Scrolling text moves in place: a whole drawing keeps what's under it, then only that comes back and the text is drawn over it where it has moved to; while it waits at its start, nothing. Only if nothing was drawn over the text after it (checked at the end of the drawing, a menu open over it, say); else its part is drawn the usual way, cut to it. Up to 16 at once on a screen (4 as wide as the screen, 12 narrow ones: the queue's numbers). Whether something was drawn over the text is told by a sum of its box's pixels, two running sums: with "% 65521" per pixel (two library calls each in Thumb code, the ARM9 has no divide) that took about 6 ms for a line as wide as the screen, twice in every whole drawing.
  - The record turning: only its five light marks move, so only the pixels on their radii are drawn again, in place (about 1'300 around the whole record, the part left of the cover a few hundred). The visualizer measures its 20 bands 15 times a second; its part is just the background under the bars and the bars, drawn only when measured again.
  - The lists (the browser's, the search results on either screen, the queue): moving the highlight draws only the rows it passes. Scrolling moves the rows' pixels and draws only the rows that came in, the scroll bar and the highlight's rows (the stripes belong to the rows and move with them). A jump of a page or more or a toast: the screen whole. While typing (a search, a name), the cursor's blink draws only its box, and a key lit, held and let go only the key (what it typed asks for the rest: the query, the results). A button's light going out a moment after the tap draws only the button (often while the menu it opened slides).
  - The same for what changes by itself: the progress bar and the time (on the screen that shows them), the clock (each minute). Everything is drawn whole again every 10 s, in case.
    - The progress bar: only from where it was drawn to where it is now (with the knob around it), a pixel or more on; the times under it when the seconds change. Its glide on a jump in the time is drawn the same way: a step per frame, not per vblank (what makes the time jump, opening a song or reading from where it seeks to, takes a long frame, which would be most of the glide), and its screen drawn every frame meanwhile, not taking turns with the other one.
  - A song change on the top screen: in the player it goes in four stages (a jump's song sliding over Next, the old cover leaving, the new one growing into the middle, its record rolling out), each drawn whole once at its start, then only its moving parts each frame (half the screen or less). In browse mode, the covers and their texts. The new song's background is made a slice a frame on its own, not as part of drawing (that drew the top screen whole every frame meanwhile, even in browse mode, where it doesn't show), and fades in in three steps: the screen is drawn whole at each step, not each frame. A skip in the player now draws the top screen whole about 8 times instead of about 40. Its clock starts after the frame it began in (the song opened: its tags and cover read), so it isn't seen starting partway in.
  - The top screen's background isn't drawn where an opaque cover goes over it anyway (a third of the screen in the player): the cover in its place, the one underneath on the browser's stack, the bigger of the two in a song change.
  - While the browser slides down or up, the player's background fades in from the plain color (or out to it) in quarters, and the top screen is drawn whole every frame. The first quarter is just the plain color. (Mixing each quarter once and copying it after didn't pay: on the DS the top screen is drawn about every other frame then, so every drawing was a new quarter, mixed whole.)
  - Text fading in or out (a song change) is mixed with what's under it right in the glyph drawing, not a function call per pixel.
  - Slides on the bottom screen are moved by the hardware: the bottom screen has a second layer over it (two screens wide), and what slides is drawn into it once, when it starts (or, going out, it's the screen as it showed then). Then only the layer's position changes, set by the vblank interrupt at every vblank, so it moves at 60 frames a second even while a frame takes longer. Meanwhile the screen's own drawing leaves it out: only what's under it (and what changes there, the time, the title) is drawn. At its end the screen is drawn whole once and the layer goes. That's the browser going down and up, the menus in the player (queue, info, equalizer), the settings, the equalizer's name and the languages over everything, the lists sliding sideways, the settings' pages pushing each other out (the picker, the languages too) and the dropdowns (sort, a row's menu, Add to playlist, the sleep timer, a setting's choices, Presets, Pride), and the search's keyboard coming up and going down when no results move with it between the screens (then the top screen isn't drawn again either; the benchmark: it drew the bottom whole every frame, 21 ms, and the top every other). A slide used to draw the bottom screen whole every frame (16 to 31 ms each), now about twice. When something else moves on the bottom screen at the same time, or a toast shows, it's drawn the usual way. Scrolling text in what slides waits till the end.
    - Its start: the frame it begins draws only what slides into the layer. Coming in (a menu, the browser, choices out of their button), what's under it is still on the screen as it was, so it's drawn whole a frame later. A settings page pushing another out: the one on the screen is taken from the screen into the layer, only the new one is drawn (that was 43 to 99 ms for both).
    - Meanwhile the bottom screen's own few parts (the time, the title, the tabs' highlight) are drawn each frame, after the top screen, not every other frame.
    - The tab bar's pink fading to gray as the browser goes down (and back): in 8 steps, so its strip is drawn again 8 times, not every frame.
    - The bottom screen is now on the DS's main graphics engine (its canvas in VRAM A, the layer in B and D), the top screen on the other one (VRAM C). Only rows inside a window show the layer (the menus rise from behind the tabs).
    - Animations of the bottom screen alone (menus, lists, settings pages) no longer draw the top screen too. A lit button is drawn again when it goes out, not every frame while it's lit.
  - The ARM7 (and with it the sound hardware) has priority on main RAM, so copying whole screens can't make the sound wait.
- Seek restarts the stream at a block boundary (0.125 s steps).
- Lists and search, quick on a library of a thousand and a half songs (the benchmark, Settings › Misc):
  - The whole lists (all artists, albums, songs) are kept as last sorted and only copied while the library, the artists' grouping and the sort stay the same (sorting a thousand songs took 20 to 30 ms each time a tab came in). A folder's subfolders are found by their names' hash.
  - The search looks at the library's names folded once (each name's base letters, where its words start, which character each letter came from, which letters it has at all), folded a few at a time in the frames' spare time after it starts (about 200 KiB); folding each name at each keystroke took 140 to 180 ms. A name without one of the typed letters is skipped at once. The songs come by title already, so the results only need putting in order of how well they match. Typed with an accent ("gö": exactly ö), it searches the long way.
  - The smart lists are counted again after each play counted, a few songs at a time in the frames' spare time (the rest at once if the folders' tab comes in before), with each song's key in the play counts made once for the library (not its path hashed each time; the folders' tab took 150 ms the first time).
- Gapless: the next song in the queue is opened while this one plays (half a second after it began, so skipping through songs doesn't open each one's next too; right away when it's near its end, or when it went on into it by itself). Where this one ends, in the middle of a block, the next one's first sample follows in the same block, and on from there; the hardware never stops.
  - The next one's blocks then lie across the ring's: each ring block takes the end of one of its blocks and the start of the next. Its blocks are still read whole and in order, into a buffer of their own first, so the card gets whole sectors into word-aligned memory (the DLDI driver reads anything else a sector at a time). Mono songs are copied into both rings, so mono and stereo follow each other too.
  - When the blocks reported played reach it, the app takes it over: the queue, the title, the cover, the play count. ReplayGain's volume changes then, up to 0.125 s into the new song.
  - Once its start is in the ring (the last second of the song before), it stays the next one; a change of the queue after that comes after it.
  - A song shorter than a second: the one after it can only be opened once it plays, by then the ring is full of silence after it, so there's a short pause.
  - Skipping to it (R, Next) takes it as it is, open already, not looked up in its folders again (10 to 40 ms on the DS).
  - Its small picture under "Next" on the top screen is read from it as it's opened (not opened a second time for that in the song change's frame; skipping on, not at all). The seek knob dragged, growing and shrinking, and the play / pause morph draw only their places.
- Pause and resume fade (15 ms each), so they don't click:
  - Pause: the ARM7 turns the channels' volume down step by step, counting samples on the same timer, then stops and reports the exact sample.
  - Resume: the stream starts at that block's beginning, silent up to that sample, and fades in from there. Nothing is heard twice.
- Equalizer:
  - Runs on the samples in the ring, in place, over all that's read ahead (7 blocks, 0.9 s), in the frames' spare time. A slide or a song change takes the frames' time; with that much done ahead it needs none of it while they run (the benchmark: it took 6 ms of each frame of a slide, always staying only 4 blocks ahead). While its menu is open (or Settings › Sound), it stays 4 blocks (0.5 s) ahead, so a change is heard within half a second without reading anything again; outside them within a second.
  - Biquads (RBJ Audio EQ Cookbook) with 32-bit coefficients from `arm9/source/eq_tables.h`, samples carried with 12 extra bits, 64-bit sums.
  - The inner loop runs from ITCM in ARM mode, on a buffer in DTCM: one multiply-accumulate (SMLAL) per term, two samples a turn. `test_eq` checks it sample for sample against the same arithmetic written plainly. Bands at 0 dB are skipped, so Flat costs nothing. Measured on a DS Lite (debug screen): 2 bands, the high cut and dither took about 200 ms a second, 20 % of the ARM9, before the loop was made about a quarter quicker.
  - The work is spread: in the time a frame has left after drawing; fewer than 3 blocks done ahead, at least 640 frames a vblank whatever the time (playback needs 548, about 4 ms), never a whole block (25 ms) at once. Only if fewer than 2 blocks are equalized does it do all that's missing at once.
  - The loudest point of the curve (+0.25 dB) is worked out when a slider moves, and the input is turned down by that much.

<img src="img/sound.png" width="256" align="right" alt="Settings › Sound: the high cut at 15.0 kHz, no mirrors below 17.0 kHz; Dither on">

- High cut and dither (Settings › Sound):
  - The DS plays 10 bits (PWM at 32.768 kHz, see GBATEK). The hardware just cuts off the lower 6 bits and holds every sample until the next one.
  - Holding mirrors very high sounds to 32.7 kHz minus their frequency (15 kHz also shows up at 17.7 kHz). The cut adds distortion that folds back down as tones that aren't in the music. That's the harsh sound on cymbals.
  - High cut: a 4th-order elliptic low-pass (0.1 dB ripple, at least 40 dB down), two more biquads after the bands. Its edge goes from 12.0 to 15.5 kHz in 0.5 kHz steps. What's left above the edge only mirrors above 16.8 to 18.7 kHz (the line under the slider).
  - While the high cut is on, the input is turned down 1 dB. Steep filters overshoot a bit, on loud masters about +1 dB.
  - Dither: TPDF dither and 3rd-order noise shaping round to 10 bits before the hardware does, so its cut changes nothing. The error becomes an even hiss, pushed away from around 3.5 kHz (where hearing is most sensitive) to the top.
  - On a very quiet 12 kHz tone the distortion that folds back drops from −33 dB to −54 dB with dither (`test_eq`).
  - They run in the same pass as the equalizer. High cut about 7 %, dither about 2 % of the ARM9 (counted, not measured on the DS yet). Off costs nothing.

<br clear="right">

### state.bin:

- The settings, the theme, the song and position, the queue, then a check value (CRC-32).
- Saved 2 s after a change and every 30 s while playing. When the queue is the same as in the file, only the header and the check value at the end are written, in place (a few sectors instead of the whole queue, no clusters freed and taken again); when nothing changed, nothing is written.

### stats.bin:

- 16-byte header: `ABST`, version 1, header size, record count, record size
- 24-byte records, sorted by key:
  - key: FNV-1a 64 of the song's path below `/music`
  - plays
  - Unix time of the last play
  - rating: 0 = none, 1 to 5 stars, 6 = rated with no stars
- Then a check value: CRC-32 of the header XOR CRC-32 of the records.
- It's written to `stats.new` first and then renamed, so a save that gets cut short never loses the old one.
