# Buttons

[‹ alya-bangers](../../README.md)

Everything works by touch. The buttons do the same:

| Button | Browsing | Player |
|---|---|---|
| Up / Down | move (faster when held) | |
| Left / Right | tab to the left / right | −10 s / +10 s |
| A | open / play | play / pause |
| B | the player (search: keyboard away) | back to browsing |
| X | add-to-queue mode | song info |
| Y | row menu | queue |
| SELECT | player | back to browsing |
| START | play / pause | play / pause |
| L / R | previous / next song (L restarts the song after 3 s; nothing before the first or after the last song, unless repeating) | same |

- In menus: Up/Down, A chooses, B closes.
- In the equalizer: X switches between the profiles (Up/Down) and the sliders (Left/Right: which one, Up/Down: 1 dB). A saves, Y deletes, B closes.
- On the high cut's slider (Settings › Sound): Left/Right move it, B goes back.
- Menus slide up when they open and down when they close, buttons light up when tapped, and play and pause morph into each other.
- START held for a second starts another launcher, if that's on in Settings › Misc (a short press still pauses, when you let go). More in [Settings](settings.md#details).
- Up/Down stop at the first and the last row everywhere (lists, the queue, menus, settings pages, the file picker, filters), they don't go round.
- After scrolling by touch (a scroll bar, a menu's options dragged), Up/Down go on from what's shown: if the highlighted row is out of sight, the first press highlights the row in sight nearest to it, and the view stays. In the queue, with nothing highlighted yet, that's the song playing, or the row in sight nearest to it.
- In the queue, L/R change songs and the queue follows: the song playing stays in sight (with 2 rows around it) and the highlight goes with it, so Up/Down go on from there. A song tapped plays and is highlighted too. When a song ends by itself, the queue follows only if the song playing was in sight, and the highlight only if it was on it.

> [!NOTE]
> If the SD card is ever too slow, a red "drops: N" shows up at the top. If you see that on a real DS, please open an issue!

## The debug screen:

With the debug screen on in Settings › Misc (it's off by default), SELECT does more, in browsing and in the player alike:

| Button | What it does |
|---|---|
| SELECT held | the debug screen on the top screen, on the bottom one, away (a short press then acts when let go) |
| SELECT + A | its measurements saved to a file (`/_nds/alya-bangers/debug/`) |
| SELECT + Y | the benchmark, about 2 min, once you let go (any key, a tap or the lid stops it) |

More in [Debug screen and benchmark](debug.md).
