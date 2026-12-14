# alya-bangers
Music player for the Nintendo DS, DS Lite

<table>
<tr>
<td><img src="docs/nds/img/player.png" width="256" alt="The player: a moonlit cover over its record on the top screen, the controls below"></td>
<td><img src="docs/nds/img/browse.png" width="256" alt="Browsing: the artists, Nightglass selected, a song playing on the top screen"></td>
<td><img src="docs/nds/img/search.png" width="256" alt="Search: typing night on the keyboard, the results on the top screen"></td>
</tr>
</table>

*The pictures show a made-up library, the artists and songs don't exist.*

## Features:
- Browse your music by artist, album, song or folder
- Search by name or tag (genre, …), also in Japanese, Chinese and Russian
- A player with a turning record and a visualizer, gapless from song to song
- A queue you can change, playlists, and smart playlists from your ratings and plays
- Shuffle by song or by album, your best rated ones more often if you like
- Close the lid and keep listening, with a hold switch for your pocket and a sleep timer
- An equalizer with your own profiles
- Sound settings for cleaner highs
- Rate your songs, see how often you played them
- Your own colours, and pride flags for the play button
- English, German and French (each as in Germany/France and as in Switzerland) and Swiss German (Aargau)
- Start your launcher right from it (Pico Launcher, TWiLight Menu++, …)
- A converter for Windows and Linux

## Getting started:

You need a DS or DS Lite with a flashcart (tested with the DSpico), and a PC with Windows or Linux.

1. Download the `.nds` and the converter for your PC from the [releases](../../releases).
2. Copy the `.nds` onto your flashcart's SD card.
3. Open the converter, choose your music folder and the card, then Convert.
4. Start alya-bangers from your flashcart's menu.

Next time, only new and changed songs get converted.

## More:

Using it:

- [Browsing](docs/nds/browsing.md): finding your music, playlists
- [Player](docs/nds/player.md): playing, rating, the queue, the equalizer, the sleep timer
- [Search](docs/nds/search.md): searching in any language, filters
- [Settings and themes](docs/nds/settings.md): sound, colours, language, your launcher
- [Buttons](docs/nds/buttons.md): what every button does
- [Converter](docs/nds/converter.md): putting your music on the card
- [FAQ](docs/nds/faq.md): which DS and card, why convert first, how much fits

For the technical side:

- [How it works](docs/nds/how-it-works.md): the sound, gapless, the equalizer, drawing, search
- [Debug screen and benchmark](docs/nds/debug.md): measuring it on your DS
- [The converter on the command line](platforms/nds/alya-bangers-dsconv/README.md) and [its file formats](platforms/nds/alya-bangers-dsconv/FORMAT.md)
- [Developing the DS app](platforms/nds/DEVELOPMENT.md): building, testing, adding a language
- [Development](docs/development.md): where things are, releasing
- [Licences](docs/licences.md)

## Pre-release builds:

There are pre-release builds in [GitHub Actions](../../actions/workflows/release.yml): open the newest run, the files are at the bottom under *Artifacts* (`nds`, `converter-Windows`, `converter-Linux`). Downloading them needs a GitHub account, and they're kept for 90 days. They are less tested than a release. A few select pre-releases are also available from [releases](../../releases).
If you want to build it yourself, see [Building](platforms/nds/DEVELOPMENT.md#building).

## Use of AI:

> [!NOTE]
> I just wanted to listen to my music on my DS on a player I like, so I vibecoded it... Expect a huge part of this repo to be AI generated/assisted.

## Licence:

© 2026 Alya (alya-can-eat). GNU GPL v3 or later (`LICENSE`). The fonts, Makefiles and the third-party code in the `.nds` are in [Licences](docs/licences.md).

This is an unofficial homebrew project. It's not affiliated with or endorsed by Nintendo. Nintendo DS and Nintendo DS Lite are trademarks of Nintendo.
