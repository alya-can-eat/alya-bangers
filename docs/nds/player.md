# Player

[‹ alya-bangers](../../README.md)

<img src="img/player.webp" width="256" align="right" alt="Next song and back: covers slide over their records">

The cover of the song on a turning record, with a visualizer.

- ⮟ in the bottom bar opens the player.
- Buttons: seek bar, shuffle, previous, play/pause, next, repeat, ⓘ song info, the sleep timer, hold, ☰ queue, ⮝ back to browsing
- Previous on the first song and Next on the last are faint and do nothing (with repeat on they go round).
- On a song change the title at the top of the bottom screen fades out and the new one fades in, scrolling (if it's long) from its start. The times under the bar fade with it: how far in on the left, the length (or what's left) on the right.
- When the time jumps (another song, a seek with Left / Right or the stylus), the seek bar glides there in 10 frames (about a sixth of a second) instead of jumping. Dragging the knob, it stays under the stylus.
- One song goes into the next without a gap (live albums, DJ mixes): see [How it works](how-it-works.md#gapless).
- ⓘ: give the song stars.
- ☰: the queue. Jump to a song, remove it or move it.
- The slider button next to ⓘ: the equalizer (Bass, Mid, Treble), with your own profiles.
- Close the lid and the music keeps playing. L/R change songs, unless hold (the lock with L R in it) is on: then the DS can go in a pocket.
- Switched on again, it's back at the same song.

<br clear="right">

<table>
<tr>
<td><img src="img/info.png" width="256" alt="Song info with four stars"></td>
<td><img src="img/queue.png" width="256" alt="The queue with four songs"></td>
</tr>
<tr>
<td align="center">ⓘ song info: rate it</td>
<td align="center">☰ the queue</td>
</tr>
<tr>
<td><img src="img/eq.png" width="256" alt="The equalizer: Flat and two saved profiles on the left, Headphones chosen; Bass, Mid and Treble sliders on the right, Treble being dragged to +5; Save lit"></td>
<td><img src="img/two_artists.png" width="256" alt="A song by two artists in the player"></td>
</tr>
<tr>
<td align="center">the equalizer, Treble being dragged</td>
<td align="center">two artists, each tappable</td>
</tr>
</table>

## Details:

- ⮟ in the bar: the browser slides down until only the tabs are left.
  - Seek bar (drag it), repeat (off, all, one)
- Top screen:
  - The cover in front of its record, turning at 33⅓ rpm. The record shows left of the cover and a little below it, in the cover's shadow.
  - Visualizer, the next song, time and date
  - The background is the cover, blurred and darkened. It fades in once the covers settle. A very dark cover gets a lighter background so it doesn't melt into it. (How it's made: [How it works](how-it-works.md#drawing-the-screens).)
- When the song changes:
  - The cover slides off over its record, the next one grows out of the Next spot and its record rolls out from behind it, dropping into place. Going back plays it backwards. "Next" fades out with the name under it before the cover sets off, and back in with the next one's.
  - In browse mode the covers behave like a stack, in list order.
  - The texts fade and scroll from their start for every song.
- Paused: the record spins down and the bars of the visualizer fall.
- Tap the artist at the start of the top line for their albums.
- Songs without a cover get a built-in picture: the moonlit beach.
- Rating and plays (ⓘ):
  - Tap a star to give the song that many. Tap the last lit one again for none. Left / Right work too.
  - A song counts as played after half of it or 4 minutes of listening, once per listen.
  - Your rating from the DS wins over the one in the file's tags. Plays add up.
  - Saved in `/_nds/alya-bangers/stats.bin`, the plays also per year (for *Most played › 2026* and so on). Plays from before that count for the year a song was last played.
- Queue (☰): tap a song to jump to it (one before the song playing: the song change runs back; the song playing itself: it just plays on), × removes it, hold and drag to move it. 💾 saves it as a playlist.
  - A number of three digits or more doesn't fit its column: it scrolls there with the same wait and speed as long titles, but the other way: it rests right-aligned on its last digits (what tells the numbers apart), then moves right, the first digits coming in from the left (all such numbers together; the track numbers of an album too).
- Equalizer (the slider button next to ⓘ, lit while it changes the sound):
  - 3 bands, each −12 to +12 dB: Bass (shelf at 120 Hz), Mid (peak at 1 kHz), Treble (shelf at 5 kHz)
  - Drag a slider or tap where it should go. You hear it within half a second.
  - Tap a profile to use it. *Flat* is always on top and changes nothing.
  - Save: on one of your profiles it saves over it, on Flat it asks for a name (the search keyboard). Up to 7 profiles.
  - Hold a profile and drag it to move it. Delete asks first.
  - Boosting turns everything down by the same amount first, so nothing clips.
  - Saved in `/_nds/alya-bangers/eq.bin`, the chosen one in `state.bin`.
- Shuffle (🔀) goes round: off, songs, albums (a record at its bottom left). Albums only when some album has more than one song in the queue; otherwise off and songs.
  - By album: each album's songs together in their order, the albums in random order. The album playing plays to its end first. A song without an album is one of its own. Albums play gaplessly as they are.
  - Turned off: the list's own order again, on the same song.
- Shuffle by rating (Settings › Player), for shuffling songs:
  - Every star doubles the chance of a song coming next (unrated counts as 3 stars). So 5 stars come up 4× as often as unrated ones.
  - A short queue still plays every song once per round, the good ones just come earlier.
- Lid closed: the screens fade to dark and the music keeps playing (pausing instead: Settings › Playback). L/R change songs, unless hold is on.
- Sleep timer (the crescent, left of hold): *Off*, 15, 30, 45, 60 or 90 minutes, or *End of this song*.
  - While it runs, the crescent is lit, in the player and next to the time on the top screen.
  - The last 30 seconds fade out, then the music pauses; where it stopped is kept, so it plays on from there next time.
  - *End of this song*: the next song isn't played into; it waits, paused at its start.
- Hold (the lock with L R in it, left of ☰): L/R change no songs while the lid is closed, so nothing skips in a pocket. Closed and lit while it's on, open while it's off; a toast says which.
- Switching on loads the last song at the same position, paused. With *Play on launch* it keeps playing, fading in over 1.5 s. The screens fade in from black, like when you open the lid.
