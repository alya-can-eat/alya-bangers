# Development

[‹ alya-bangers](../README.md)

For building it yourself, adding a language, testing and making releases; at the end, a few things inside the code.

## Where things are:

```
README.md, LICENSE, LICENSES/, docs/   the project
tests/card/, tests/demo/               made-up music libraries: for the tests and the README's pictures
platforms/nds/                         everything of the Nintendo DS app:
  arm9/, arm7/, common/                  its code (the two processors, the messages between them)
  Makefile*, build.sh, icon.gif          building it
  tests/host/                            its tests on the PC
  tools/                                 what makes its tables, font and pictures
  alya-bangers-dsconv/                   the converter, which makes the DS's files
```

Paths below that start with `arm9/`, `arm7/`, `common/`, `tests/host/`, `tools/` or `alya-bangers-dsconv/` are in `platforms/nds/`.

Another platform would get its own folder next to `nds/`, with its own code, build and tests, and its own converter or converter output (the DS's files are made for the DS: its sample rate, its colours, its memory). Code moves out of a platform's folder only once two platforms really share it.

## Building:

With the official BlocksDS container. You need Podman or Docker for it.

> [!TIP]
> On NixOS add `virtualisation.podman.enable = true;` to your configuration.

```sh
platforms/nds/build.sh
```

This makes `platforms/nds/alya-bangers.nds`. The first run downloads the image, which is about 430 MB. Its BlocksDS version is fixed in `build.sh` (2.0.1): a newer one can change how fast the app runs, so change it on purpose and run [the benchmark](debug.md#the-benchmark-select--y) again. 2.0.2 made every card read on the DSpico take about a frame.

GitHub Actions builds it the same way for the releases (see [Releasing](#releasing)).

## Testing in melonDS:

You can try it in melonDS before using the real card. melonDS is in nixpkgs (`nix-shell -p melonDS`).

1. Convert some music into a test folder: choose `/tmp/dscard` as the card in the converter, or `alya-bangers-dsconv ~/Music/some-album /tmp/dscard/music`
2. In melonDS's emulator settings (DLDI section): enable DLDI, set the folder to sync the SD image with to `/tmp/dscard` and turn that sync on.
3. *File → Open ROM*: `platforms/nds/alya-bangers.nds`

> [!WARNING]
> An emulator is not a real DS! Timing and SD speed are different, so the final test always has to be on the DS Lite.

## Adding a language:

The DS app speaks English, German, French and Swiss German, the converter too; German and French each as in Germany/France and as in Switzerland. Another language is welcome, from someone who speaks it well:

1. `arm9/source/i18n.h`: add it at the end of the list (`…, LANG_DE_DE, LANG_FR_FR`, before `LANG_COUNT`): the settings save the language by its number.
2. `arm9/source/i18n.c`: copy the `en` table, translate every text, add the table to `tables`, its name in its own language to `lang_name` and `lang_short` (the short one sits beside "Language" in Settings), and its place in the list to `order`. Keep `%s`, `%d` and the like as they are. A variant of a language (as `de_de` of the Swiss `de`) only has the texts that differ, and `i18n_base` names the one it takes the rest from. A letter is 8 px wide and the screen 256 px, so short words help.
3. `arm9/source/search.c`: the tag names (`tag_names`), one more column (not for a variant).
4. Letters the built-in font doesn't have yet: add them to `UI` in `tools/gen_builtin_font.py` and run it (the command is at its top).
5. The converter: one more entry in `TEXTS` in `alya-bangers-dsconv/src/alya_bangers_dsconv/gui.py` (a variant: `{**TEXTS[…], …}` with what differs), and in `lang_of()` below it.
6. Run the tests ([Tests on the PC](#tests-on-the-pc)). They say which texts are missing or don't fit, and warn about toasts that would scroll.

## Tests on the PC:

`tests/host` compiles the ARM9 code for the PC against a mock libnds and a simulated ARM7 that "plays" the ring buffers.

```sh
python3 tests/card/make_test_card.py /tmp/testcard   # the test library, made up
cd platforms/nds/tests/host
make test_player && ./test_player "/tmp/testcard/card/music/CD/Track 01.dsa"   # checks the audio sample by sample
./test_player --gapless /tmp/testcard/gapless/a.dsa /tmp/testcard/gapless/b.dsa /tmp/testcard/gapless/c.dsa   # one song into the next, sample by sample
# (both run everything twice: whole blocks at once, then in steps with blocks half loaded between calls)
make test_eq && ./test_eq   # the equalizer, high cut and dither: sample for sample the plain way, against exact references, curves, no clipping
make screens-run CARD=/tmp/testcard/card/music   # clicks through the UI, checks it, screenshots in shots/
```

- The screen test expects exactly this made-up library (its artists, albums and counts).
- The test library also has a mockup library (Settings › Misc › Mockup mode), six short songs of the converter's (`alya_bangers_dsconv/mockup.py`). Mockup mode and the benchmark both note the app's state and put it back (`snap_take`, `snap_restore` in `main.c`) and freeze the saves (`saves_frozen`); the benchmark leaves them frozen when mockup mode is on.
- `make_test_card.py` needs ffmpeg and the converter's Python dependencies.
- The converter's own tests: `cd platforms/nds/alya-bangers-dsconv && nix develop -c pytest` (the window's tests run offscreen).
- The tests need a gcc that can build 32-bit programs (`-m32`), e.g. `nix-shell -p gcc_multi`.
- The screen test also draws screens in German, French and Swiss German and checks that every text exists in every language and fits its place, and that German and French as in Germany and France write ß, „…“, « … » and " ?" where the Swiss write ss, «…» and "?" (what doesn't fit is named with its line in `screens.c`). All texts of the interface are in `arm9/source/i18n.c`, one table per language.
- Slides moved by the hardware (the bottom screen's second layer) are checked frame by frame against drawing them the usual way: the screen test puts the layer over the canvas as the DS would show it (`gfx_bottom_seen`) and compares that pixel for pixel with the bottom screen drawn whole without the layer (`ui_bottom_usual`); also that the layer is where the next frame has it between frames, and that the screen is drawn whole only a few times. `HW_DIFF=1` prints where they differ. The screen test calls the vblank interrupt and copies to the screens each frame like the DS, so the screenshots show what slides too.
- Drawing only parts of a screen (the moving parts, what changed, the list's rows moved when it scrolls) is checked against drawing it whole: the screen test compares them pixel for pixel. Whatever draws mark first where (`gfx_area`), or the canvas is copied whole; something new over a list or the player has to say so where the lists' and the player's parts are worked out (`list_view`, `sync_lists`, `draw_top`), or it's only right again after the next whole drawing (every 10 s).
- The debug screen (`debug.c`, numbers from `perf.c`) runs in the screen test too, with the PC's times; `13z_debug_lagometer` shows the lagometer with made-up DS-like times. The real numbers only come from the DS.
- Toasts (the short messages at the bottom) have to be readable at once: without a name in them they must fit their box (212 px), and one that would scroll even with a short name filled in ("Night bus") prints a warning. Only "Can't play …" may scroll, with the file's name and why.

## Releasing:

Between releases the version is the next one with "pre" in front: `pre-1.2` on the DS, `1.2.dev0` for the converter (its window shows `pre-1.2` too).

1. Change the version (e.g. `pre-1.2` and `1.2.dev0` both become `1.2`) in:
   - `arm9/source/app.h` (`APP_VERSION`, shown on the About page)
   - `alya-bangers-dsconv/src/alya_bangers_dsconv/constants.py`, `alya-bangers-dsconv/pyproject.toml`, `alya-bangers-dsconv/flake.nix` and the package's entry in `alya-bangers-dsconv/uv.lock` (the converter's window and file names)
   - the window's pictures, which show it: `tools/window_pictures.py` (how to run it is at its top)
2. Commit that and push a tag with the same version: `git tag 1.2 && git push origin 1.2`. Make the tag with git, not on GitHub's release page: there it only comes when the release is published, and the workflow then can't make its draft (a release with that name is there already).
3. `.github/workflows/release.yml` then builds:
   - `alya-bangers.nds`, with `platforms/nds/build.sh` in the BlocksDS container (in the release as `alya-bangers-1.2.nds`)
   - the converter's `.exe` and AppImage with `alya-bangers-dsconv/packaging/build.py`, which also tries both (converts a song, opens the window)
   - and puts all three into a draft release.
4. Try that `.nds` on the DS, give the release a title, then publish it.
5. Set the next pre-version (`pre-1.3`, `1.3.dev0`), so builds in between don't look like the release. The window's pictures stay on the release, the version people download.

> [!NOTE]
> The tag alone doesn't change the version inside the files: without step 1 the About page still says the old one.

Started by hand ([Actions › release](../../../actions/workflows/release.yml) › Run workflow) it only makes the three files, without a release. Those are the pre-release builds.

## Inside the code:

### Menus:

Every menu is a dropdown (`Dropdown` in `arm9/source/app.h`): the sort menu, a row's menu, Add to playlist, the keyboard's input, Presets, Pride and a setting's choices. `ui_dropdown()` in `ui.c` says where a kind is and what it holds, `dd_row()` draws a row of it; drawing, the scroll bar, taps, dragging and the D-pad are the same code for all (`dd_draw`, `dd_tap`, `dd_keys` in `main.c`). A new menu: a `DdKind`, its place in `ui_dropdown()`, its rows in `dd_row()`, what choosing does in `dd_choose()`. The file and folder picker (Settings › Browsing › Music folder, Misc › Launcher › .nds file) is one too, `pick_…`.

### Measuring:

What the debug screen and the benchmark show on the DS, and how to use them, is in [Debug screen and benchmark](debug.md). Here how they're made, and their PC side.

- The benchmark (`bench.c`, SELECT + Y) is a script of scenes: each step a frame of keys and taps of its own (put in where `app_tick_all` reads the keys and the stylus), the app's side in `main.c` (`bench_begin`, `bench_end`, `bench_go`: what it notes and puts back, where a scene starts). While it runs `saves_frozen` (`util.h`) keeps the state, stats, equalizer profiles and playlists as they are. The screen test runs it through once (the file has every scene, nothing saved meanwhile, everything as it was after) and stops it with a key in the sixth scene; a new scene is a line in `script[]`.
- Where the top screen's time goes: the screen test's profile mode (`./screens CARD out profile`, built without the sanitizers) draws it whole 20 times in each state (the player, each stage of a song change, browse mode, the browser a quarter, half and three quarters of the way down) and does a real skip in each mode (and the browser up and down: `prof_slide_real`), each in its own function, for `valgrind --tool=callgrind --toggle-collect=prof_skip_real`. PC instruction counts, not DS times, but they show the hot spots. It needs the demo card's songs; with `PROF_ANY=1` it takes any card's first songs (the first with a cover) and does only the slide: drawn whole at a fifth, two, three and four fifths of the way (`prof_slide_1` .. `prof_slide_4`) and the real one.
- `./screens <card> <out> bench` runs the benchmark on any card on the PC, its file in `<out>/debug`: the PC's times say little, but under callgrind (the profiling build above) it shows where each scene's work goes, e.g. with a library as big as a real one.

### Generated stuff:

- README pictures: `tests/demo/make_demo_card.py` builds the made-up library, the screen test's demo mode (`./screens CARD out demo`) shoots the screens and films, and `tools/gen_readme_images.py` turns them into `docs/img/`. (The three commands are in the script.)
- `tools/gen_builtin_font.py`: the built-in glyphs (ASCII, UI symbols, icons, the umlauts and the keyboards' letters) from the converter's copy of Unifont
- `tools/gen_fold_tables.py`: the tables search uses to ignore accents
- `tools/gen_eq_tables.py`: the equalizer's filters for every gain, the high cut's filters and the noise shaping (needs scipy, e.g. `nix-shell -p python3Packages.scipy`)
- `tools/gen_default_cover.py`: the picture for songs without a cover
- `tools/gen_icon.py`: the icon of the `.nds` file
- `alya-bangers-dsconv/tools/build_app_icon.py`: the converter's icon, the same picture
- `alya-bangers-dsconv/tools/build_window_font.py`: the converter's font, Unifont as squares (needs fontTools)
- `alya-bangers-dsconv/tools/window_pictures.py`: the converter's pictures in the docs
