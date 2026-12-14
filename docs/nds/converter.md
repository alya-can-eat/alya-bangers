# Converter

[‹ alya-bangers](../../README.md)

<table>
<tr>
<td><img src="img/converter.png" width="400" alt="alya-bangers-dsconv after the check: 33 new songs, about 150 MB more on the card, Start"></td>
<td><img src="img/converter_run.png" width="400" alt="alya-bangers-dsconv converting: 14 of 33, the progress bar, the song it just did"></td>
</tr>
</table>

alya-bangers-dsconv puts your music on the card. Same colours and font as on the DS :-)

1. Download it from the [releases](../../../../releases): the `.exe` for Windows, the `.AppImage` for Linux.
2. Double-click it.
3. Choose your music folder and the DS card (or a custom folder).
4. Convert: it checks what's new and whether it fits. Then Start.

Next time only new and changed songs get converted.

## Details:

- The first start:
  - Windows: "Windows protected your PC" shows up, because the file isn't signed. *More info*, then *Run anyway*.
  - Linux: allow executing it first (in the file's properties, or `chmod +x`).
  - NixOS: AppImages don't run as they are there. The flake is easier: `nix run github:alya-can-eat/alya-bangers?dir=platforms/nds/alya-bangers-dsconv`, or `nix profile install` it for an entry in the app launcher.
- Pre-release builds are in [GitHub Actions](../../../../actions/workflows/release.yml).
- A card that already has music from it is found by itself: the music folder you chose on the DS (Settings › Browsing), else `/music`.
- *Create music folder*: the songs go into a new `music` folder in the one you chose (the card's top, say). Off: straight into the chosen folder, for a music folder of your own (`/Musik`, say). It starts on, and off when you choose a folder that is a music folder already (converted before, or called `music`), so there's no `music/music`.
- Two files that would become the same song (like a FLAC and an Opus of it): it asks which one goes on the card and suggests the better one. The answer is remembered.
- Playlists (`.m3u`, `.m3u8`) in your music folder go onto the card for the DS app, into that music folder's own playlists, if it doesn't have one with that name yet. Songs are found by their path, also in playlists made on another computer. More in [Browsing](browsing.md#details).
- *Remove songs that are gone from the music folder*: also deletes the songs on the card you don't have anymore.
- ▸ Advanced, *Always build the library index and font again*: when everything is up to date, Start still builds them again (a few minutes, nothing gets converted). For a newer converter that puts more into the index (like the readings for search). Off again next time. The command line always builds them.
- ▸ Advanced, *Mockup library for pictures*: *Make…* writes a made-up library onto the card for the DS's mockup mode (Settings › Misc): 33 songs of 2 to 4 minutes by invented artists, covers drawn for them, a few playlists, about 750 MB. It asks first. Your music isn't touched: it goes into the music folder's `.dsmusic/mockup`, where neither the converter nor the DS's library look for songs. Made again, it's written over.
- Stop finishes the songs in progress. Next time it goes on from there.
- English, German or French, like the computer: German and French as in Switzerland with a Swiss locale (`de_CH`, `fr_CH`, also Liechtenstein), else as in Germany and France. Swiss German with a Swiss German locale (on Linux: `LANG=gsw_CH.UTF-8 alya-bangers-dsconv`).
- ⓘ (top right): the version, the licence and a link to this repo, like the DS app's About page.
- It also works on the command line, more in [alya-bangers-dsconv](../../platforms/nds/alya-bangers-dsconv/).

## SD card:

```
/music/                      <- what the converter writes
/music/.dsmusic/font.bin
/music/.dsmusic/library.idx
/music/.dsmusic/playlists/   <- its playlists (each music folder has its own)
/_nds/alya-bangers/state.bin <- written by the player
/_nds/alya-bangers/stats.bin <- ratings and plays from the DS
/_nds/alya-bangers/eq.bin    <- your equalizer profiles
/_nds/alya-bangers/paths.txt <- the launcher and the music folder, if you chose them
/_pico/                      <- Pico Loader (on the DSpico already): to start a launcher
/alya-bangers.nds            <- anywhere, start it from Pico Launcher
```

Put your music on it with the converter (above), or on the command line:

```sh
alya-bangers-dsconv ~/Music /run/media/alya/DSPICO/music
```
