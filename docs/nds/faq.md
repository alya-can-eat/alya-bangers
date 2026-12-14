# FAQ

[‹ alya-bangers](../../README.md)

**What do I need?**

A DS or DS Lite with a flashcart and its SD card, and a PC with Windows or Linux for the [converter](converter.md).

**Does it work with my flashcart and SD card?**

It's tested with the DSpico. Other flashcarts read the card with their own driver (DLDI), and cards differ in speed. If the card is ever too slow for the music, a red "drops: N" shows up at the top: please open an issue! The [debug screen](debug.md) measures how fast your card reads. Starting another launcher from the settings needs [Pico Loader](https://github.com/LNH-team/pico-loader) on the card (the DSpico has it).

**Which formats work?**

FLAC, Opus, MP3, AAC/M4A, Vorbis, WAV, AIFF and WavPack, with their tags and covers. The converter does it all, no other tools needed.

**Can MP3s just be copied onto the card?**

No, alya-bangers only plays converted songs. MoonShell plays MP3 straight from the card, if that's what you need.

**Why does the music get converted first?**

So the DS doesn't have to do it while playing. MP3, FLAC or Opus would keep the DS busy decoding all the time. The converted songs are ready to play as they are, so there's more power left for the screens, features and effects, the battery lasts longer, and it sounds better. More in [How it works](how-it-works.md).

**Does everything get converted again every time?**

No, only new and changed songs. See [Converter](converter.md).

**How much fits on the card?**

The converted songs are big, about 30 MB for a 4 minute song:

| Card | Songs (about 4 min each) | Hours |
|---|---|---|
| 32 GB | about 1'000 | about 65 |
| 64 GB | about 2'000 | about 135 |
| 128 GB | about 4'000 | about 270 |

**Can I try it without a DS?**

In melonDS, see [Testing in melonDS](../../platforms/nds/DEVELOPMENT.md#testing-in-melonds). An emulator isn't a real DS though: its timing and SD speed are different.

**Where are my ratings, plays and settings kept?**

On the card, in `/_nds/alya-bangers/`: `stats.bin` (ratings and plays), `state.bin` (the settings, the song and the queue), `eq.bin` (your equalizer profiles). Your playlists are in the music folder's `.dsmusic/playlists/`. Converting your music again leaves them alone. All the files are in [Converter › SD card](converter.md#sd-card).
