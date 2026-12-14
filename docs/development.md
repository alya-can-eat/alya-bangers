# Development

[‹ alya-bangers](../README.md)

Where things are and making releases. Building the DS app yourself, adding a language and testing: [Developing the DS app](../platforms/nds/DEVELOPMENT.md).

## Where things are:

```
README.md, LICENSE, LICENSES/          the project
docs/                                  its pages: this one, the licences
  nds/                                   the DS app's pages: using it, the converter, how it works, debug
platforms/nds/                         everything of the Nintendo DS app:
  DEVELOPMENT.md                         building it, adding a language, testing, inside the code
  arm9/, arm7/, common/                  its code (the two processors, the messages between them)
  Makefile*, build.sh, icon.gif          building it
  tests/host/                            its tests on the PC
  tests/card/, tests/demo/               made-up music libraries: for the tests and the README's pictures
  tools/                                 what makes its tables, font and pictures
  alya-bangers-dsconv/                   the converter, which makes the DS's files
```

Another platform would get its own folder next to `nds/`, with its own code, build and tests, and its own converter or converter output (the DS's files are made for the DS: its sample rate, its colours, its memory), and its pages next to `docs/nds/`. Code moves out of a platform's folder only once two platforms really share it.

## Releasing:

Between releases the version is the next one with "pre" in front: `pre-1.2` on the DS, `1.2.dev0` for the converter (its window shows `pre-1.2` too).

1. Change the version (e.g. `pre-1.2` and `1.2.dev0` both become `1.2`) in `platforms/nds/`:
   - `arm9/source/app.h` (`APP_VERSION`, shown on the About page)
   - `alya-bangers-dsconv/src/alya_bangers_dsconv/constants.py`, `alya-bangers-dsconv/pyproject.toml`, `alya-bangers-dsconv/flake.nix` and the package's entry in `alya-bangers-dsconv/uv.lock` (the converter's window and file names)
   - the window's pictures, which show it: `alya-bangers-dsconv/tools/window_pictures.py` (how to run it is at its top)
2. Commit that and push a tag with the same version: `git tag 1.2 && git push origin 1.2`. Make the tag with git, not on GitHub's release page: there it only comes when the release is published, and the workflow then can't make its draft (a release with that name is there already).
3. `.github/workflows/release.yml` then builds:
   - `alya-bangers.nds`, with `platforms/nds/build.sh` in the BlocksDS container (in the release as `alya-bangers-1.2.nds`)
   - the converter's `.exe` and AppImage with `platforms/nds/alya-bangers-dsconv/packaging/build.py`, which also tries both (converts a song, opens the window)
   - and puts all three into a draft release.
4. Try that `.nds` on the DS, give the release a title, then publish it.
5. Set the next pre-version (`pre-1.3`, `1.3.dev0`), so builds in between don't look like the release. The window's pictures stay on the release, the version people download.

> [!NOTE]
> The tag alone doesn't change the version inside the files: without step 1 the About page still says the old one.

Started by hand ([Actions › release](../../../actions/workflows/release.yml) › Run workflow) it only makes the three files, without a release. Those are the pre-release builds.
