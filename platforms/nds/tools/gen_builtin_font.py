#!/usr/bin/env python3
"""Generate arm9/source/builtin_font.c: glyphs the player always has, whether
or not font.bin contains them (ASCII, the UI symbols and icons, the umlauts
of the German interface).

    python3 tools/gen_builtin_font.py alya-bangers-dsconv/src > arm9/source/builtin_font.c   (in platforms/nds)

Glyphs come from GNU Unifont (via the converter's copy); U+E000 is drawn here.
"""
import sys

sys.path.insert(0, sys.argv[1])
from alya_bangers_dsconv.index import _load_font_data  # noqa: E402

UI = (
    "…·×–‹›→↳⇅★☆●○©"   # … · × – ‹ › → ↳ ⇅ ★ ☆ ● ○ ©
    "▶⏸⏭⏮ⓘ☰⋮⮟⮝♪�"       # ▶ ⏸ ⏭ ⏮ ⓘ ☰ ⋮ ⮟ ⮝ ♪ �
    "\U0001f500\U0001f501\U0001f502\U0001f5c0\U0001f50d\U0001f506"             # 🔀 🔁 🔂 🗀 🔍 🔆
    "äöüÄÖÜ"            # the German interface
    "\U0001f50a\U0001f3a8\U0001f310\U0001f5ae\U0001f3a7"   # 🔊 🎨 🌐 🖮 🎧 settings icons (with ⓘ, U+E005, U+E006)
    "\U0001f552\U0001f4c5"     # 🕒 📅 Settings › Regional: time, date
    "\U0001f3b5\U0001f4be\U0001f589"   # 🎵 💾 🖉 playlists, the queue as one, renaming
    "\U0001faab"                 # 🪫 the battery is low
    "\U0001f525\U0001f552\U0001f4a4\u2728\U0001f4c5"   # 🔥 🕒 💤 ✨ 📅 the smart playlists (and ★)
    "\U0001f527\U0001f680\U0001f3ae✓"   # 🔧 🚀 🎮 ✓ Settings › Misc: the launcher, the file picker
    "⇧⌫拼音小゛゜ー"       # search keyboards
    "−“”„«»"            # equalizer: minus (dB), the quotes of "Delete …?" (German: „…“)
)
# the keyboards' letters, whatever the library has: hiragana, Cyrillic, held letters' forms
FORMS = "äàáâãåāæéèêëēíìîïöóòôõøōœüúùûūçčñšßžýÿ"
UI += "".join(chr(c) for c in range(0x3041, 0x3097))
UI += "".join(chr(c) for c in range(0x410, 0x450)) + "Ёё"
UI += FORMS + FORMS.upper().replace("SS", "")
QUEUE_ADD = [  # U+E000: add to queue (a list with a plus), bottom-aligned with ⏸ ⏭
    "................", "................", "................", "................",
    ".#########......", ".#########......", "................", ".#########......",
    ".#########.##...", "...........##...", ".######..######.", ".######..######.",
    "...........##...", "...........##...", "................", "................",
]
# U+E001..U+E004: brightness levels 2..5 (DS Lite): circle; sun; half full (split at 45°); full
SUNS = [
    [
        "................", "................", "................", "................",
        "................", "......###.......", ".....#...#......", "....#.....#.....",
        "....#.....#.....", "....#.....#.....", ".....#...#......", "......###.......",
        "................", "................", "................", "................",
    ],
    [
        "................", "................", ".......#........", "..#....#....#...",
        "...#.......#....", "......###.......", ".....#...#......", "....#.....#.....",
        ".##.#.....#.##..", "....#.....#.....", ".....#...#......", "......###.......",
        "...#.......#....", "..#....#....#...", ".......#........", "................",
    ],
    [
        "................", "................", ".......#........", "..#....#....#...",
        "...#.......#....", "......###.......", ".....#...#......", "....#...###.....",
        ".##.#..####.##..", "....#.#####.....", ".....#####......", "......###.......",
        "...#.......#....", "..#....#....#...", ".......#........", "................",
    ],
    [
        "................", "................", ".......#........", "..#....#....#...",
        "...#.......#....", "......###.......", ".....#####......", "....#######.....",
        ".##.#######.##..", "....#######.....", ".....#####......", "......###.......",
        "...#.......#....", "..#....#....#...", ".......#........", "................",
    ],
]

# U+E005: the Browsing settings (a list); U+E006: the Player settings (a record);
# U+E007 (below): the equalizer
LIST = [
    "................", "................", "................", ".##..##########.",
    ".##..##########.", "................", "................", ".##..##########.",
    ".##..##########.", "................", "................", ".##..##########.",
    ".##..##########.", "................", "................", "................",
]
RECORD = [
    "......####......", "....########....", "..###.########..", "..##.#########..",
    ".##.##....#####.", ".#.##.####.####.", "##.#.######.####", "####.##..##.####",
    "####.##..##.####", "####.######.####", ".####.####.####.", ".#####....#####.",
    "..############..", "..############..", "....########....", "......####......",
]

EQUALIZER = [  # U+E007: the equalizer button (three sliders)
    "................", "................", "...#....#....#..", "...#..#####..#..",
    "...#..#####..#..", "...#..#####..#..", "...#....#..#####", "...#....#..#####",
    ".#####..#..#####", ".#####..#....#..", ".#####..#....#..", "...#....#....#..",
    "...#....#....#..", "...#....#....#..", "................", "................",
]

# U+E008, U+E009: the player's Hold, a lock with L R cut into it, closed (L/R
# locked while the lid is closed) and open
def hold_lock(closed):
    shackle = [".....######.....", "....##....##....", "....#......#....", "....#......#....",
               "....#......#....", "....#......#...."]
    if not closed:
        shackle = [r[:11] + "....." if i >= 3 else r for i, r in enumerate(shackle)]   # its right side out
    body = [list("..############..") for _ in range(9)]
    letters = ((4, ["#..", "#..", "#..", "#..", "###"]), (9, ["##.", "#.#", "##.", "#.#", "#.#"]))
    for x0, pattern in letters:
        for y, row in enumerate(pattern):
            for x, c in enumerate(row):
                if c == "#":
                    body[2 + y][x0 + x] = "."
    return ["." * 16] + shackle + ["".join(r) for r in body]


base, _jp, _comb = _load_font_data()
cps = sorted(set(range(0x20, 0x7F)) | {ord(c) for c in UI})
rows = []
for cp in cps:
    h = base[cp]
    width = 8 if len(h) == 32 else 16
    rows.append((cp, width, bytes.fromhex(h)))
qa = b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in QUEUE_ADD)
rows.append((0xE000, 16, qa))
for k, bitmap in enumerate(SUNS):
    b = b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in bitmap)
    rows.append((0xE001 + k, 16, b))
for k, bitmap in enumerate((LIST, RECORD, EQUALIZER)):
    b = b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in bitmap)
    rows.append((0xE005 + k, 16, b))
for k, closed in enumerate((True, False)):
    b = b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in hold_lock(closed))
    rows.append((0xE008 + k, 16, b))
# U+E00A: the sleep timer, a filled crescent (a disc with a disc cut out of it)
moon = ["".join("#" if (x - 7) ** 2 + (y - 8) ** 2 <= 6.6 ** 2 and (x - 10.5) ** 2 + (y - 5.5) ** 2 > 5.4 ** 2
                else "." for x in range(16)) for y in range(16)]
rows.append((0xE00A, 16, b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in moon)))
# U+E00B: shuffle by album, 🔀 with a record at its bottom left, its lower
# arrow coming out of it
sh = bin(int(base[0x1F500], 16))[2:].zfill(256)
album_shuffle = []
for y in range(16):
    r = ""
    for x in range(16):
        d = (x - 3.5) ** 2 + (y - 11.5) ** 2
        r += "#" if 0.6 < d <= 11 else ("." if d <= 18 else sh[y * 16 + x].replace("0", ".").replace("1", "#"))
    album_shuffle.append(r)
rows.append((0xE00B, 16, b"".join(int(r.replace("#", "1").replace(".", "0"), 2).to_bytes(2, "big") for r in album_shuffle)))
rows.sort()

print("// Generated by tools/gen_builtin_font.py from GNU Unifont (GPL-2.0-or-later with")
print("// font embedding exception). Glyphs the player always has: ASCII, UI symbols, icons.")
print()
print('#include "builtin_font.h"')
print()
print("const BuiltinGlyph builtin_glyphs[] = {")
for cp, w, b in rows:
    print(f"    {{ 0x{cp:04X}, {w}, {{ " + ", ".join(f"0x{x:02X}" for x in b) + " } },")
print("};")
print()
print("const int builtin_glyph_count = sizeof(builtin_glyphs) / sizeof(builtin_glyphs[0]);")
