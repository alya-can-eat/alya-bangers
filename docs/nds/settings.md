# Settings and themes

[‹ alya-bangers](../../README.md)

<img src="img/theme.webp" width="256" align="right" alt="Dragging the accent round the colour ring: the whole app follows; then the presets">

⋮ in the bottom bar opens the settings.

- Playback: what happens when you switch on or close the lid, and a sound when the battery gets low
- Sound: two settings for very high sounds (cymbals, hi-hats) that can sound harsh on the DS
- Browsing and Player: small choices for the lists and the player
- Theme: your own colours, a pride flag for the play button
- Regional: English, German, French or Swiss German, the keyboard, the time and date format
- About: version and licence
- Misc: start another launcher from here (Pico Launcher, TWiLight Menu++, …), the [debug screen](debug.md) for measuring, and a mockup mode with a made-up library for taking pictures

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
    - How both work is under [How it works](how-it-works.md#equalizer-high-cut-and-dither).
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
  - Misc: another launcher, one tap or one button away, the debug screen and mockup mode
    - Launcher ›: its own page (it slides in over Misc, ‹ or B go back)
      - .nds file: the launcher to start. Tap it and choose it in the file picker (folders first, then the `.nds` files; ‹ or B go up a folder, *No launcher* takes it away).
      - 🚀 in Settings (off by default): a 🚀 in the header of every settings page starts it.
      - Hold START: start it (off by default): START held for a second starts it. A short press still pauses, when you let go.
      - Starting: the music and the screens fade out, the song and its position are saved (alya-bangers plays it on from there next time), then the launcher starts.
      - It needs [Pico Loader](https://github.com/LNH-team/pico-loader) on the card in `/_pico` (`picoLoader9.bin`, `picoLoader7.bin`). The DSpico has it, other cards that Pico Loader supports can get it. Without it, a toast says so.
      - Only a `.nds` file, no flashcart menus like `_DS_MENU.DAT`. Together with alya-bangers as `_picoboot.nds` on the DSpico: the music player first, the games one hold of START away.
    - Debug screen (off by default): numbers on how the app runs on your DS, its measurements saved to a file, and a benchmark. All of it in [Debug screen and benchmark](debug.md).
    - Mockup mode (off): to show the app in pictures without your own music. It switches to a made-up library: invented artists, albums and songs with covers, a few playlists, made-up ratings and plays. The converter makes it (▸ Advanced, *Mockup library for pictures*, see [the converter](converter.md)); without it a toast says so.
      - The songs play muted, the visualizer moves all the same.
      - Nothing is saved while it's on: not the queue, not ratings, plays, playlists or settings. The music folder can't be changed meanwhile.
      - Off again: your library, the queue, the song where it was (playing or paused), the list and the settings as they were. Turning the DS off does the same: it starts as before.
