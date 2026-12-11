"""A made-up library for pictures: invented artists, albums and titles, songs
that look like music to the DS's visualizer, covers drawn here, a few
playlists and nothing of anyone's real music.

It goes into the music folder's data folder, <music>/.dsmusic/mockup, a music
folder of its own (its index and font in its own .dsmusic): the DS app's
Settings > Misc > Mockup mode switches to it for a while. Neither the
converter nor the DS's library ever look in there for songs.

The names are the ones of the README's pictures (tests/demo/make_demo_card.py),
the songs 2 to 4 minutes long, made at the DS's rate (nothing resampled).
"""

from __future__ import annotations

import io
import math
import os
import random
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

from .constants import BLOCK_FRAMES, DATA_DIR, HEADER_SIZE, OUT_EXT, SAMPLE_RATE
from .cover import convert_cover
from .dsa import DsaWriter, encode_tags
from .index import build_library_files
from .playlists import playlists_dir

MOCKUP_DIR = "mockup"           # in the music folder's DATA_DIR
RATE = SAMPLE_RATE


def mockup_root(music: Path) -> Path:
    """Where the mockup library goes for this music folder (what the DS looks for)."""
    return music / DATA_DIR / MOCKUP_DIR


# ------------------------------------------------------------- the songs ----

@dataclass
class Song:
    rel: str                    # path below the mockup folder, with .dsa
    tags: dict[str, list[str]]
    secs: int
    seed: int
    cover: str                  # a name in COVERS


def _album(out: list, artist, name, year, genre, titles, seed, cover):
    for i, t in enumerate(titles):
        s = seed + 25 * i
        out.append(Song(f"{artist}/{name}/{i + 1:02d} {t}{OUT_EXT}",
                        {"title": [t], "artist": [artist], "album": [name], "albumartist": [artist],
                         "date": [str(year)], "tracknumber": [str(i + 1)], "genre": [genre]},
                        120 + (s * 37) % 121, s, cover))


def songs() -> list[Song]:
    """The whole library, every name made up."""
    out: list[Song] = []
    _album(out, "Nightglass", "Afterglow Arcade", 2023, "Synthwave",
           ["Neon Rain", "Glass Hearts", "Midnight Tram", "Static Bloom", "Velvet Signal", "Lantern Code",
            "Paper Satellites", "Slow Comet"], 220, "arcade")
    _album(out, "Nightglass", "Night Shift EP", 2021, "Synthwave", ["Afterhours", "Window Seat", "Last Light Home"],
           260, "city")
    _album(out, "Mira Kestrel", "Coastline Tapes", 2021, "Dream Pop",
           ["Saltwater Radio", "Harbor Lights", "Low Tide Waltz", "Seafoam Letters", "Lighthouse Keeper"], 300, "coast")
    _album(out, "Polar Moth", "Frostbyte", 2019, "Ambient", ["Snowfield", "Thermal", "Aurora Loop", "Quiet Hours"],
           180, "frost")
    _album(out, "Sölve", "Orbit", 2024, "Indie", ["Solstice", "Gravity Well", "Satellite Hearts"], 330, "orbit")
    _album(out, "Ribbon Atlas", "Small Hours", 2022, "Lo-fi", ["Kettle Steam", "Rainy Platform", "Soft Static"], 240,
           "rain")
    for rel, title, artist, genre, seed, cover in [
            ("月影ノ鈴 - 星屑レター", "星屑レター", "月影ノ鈴", "J-Pop", 350, "stardust"),
            ("月影ノ鈴 - ハナビラ", "ハナビラ", "月影ノ鈴", "J-Pop", 370, "petals"),
            ("林星月 - 夏夜", "夏夜", "林星月", "C-Pop", 390, "fireflies"),
            ("林星月 - Starlight Café", "Starlight Café", "林星月", "C-Pop", 410, "cafe"),
            ("Витражи - Вишнёвый свет", "Вишнёвый свет", "Витражи", "Indie", 430, "glass"),
            ("Витражи - Зимний вокзал", "Зимний вокзал", "Витражи", "Indie", 450, "station")]:
        out.append(Song(f"Singles/{rel}{OUT_EXT}", {"title": [title], "artist": [artist], "genre": [genre],
                                                    "date": ["2022"]}, 120 + (seed * 37) % 121, seed, cover))
    # two artists on one song
    out.append(Song(f"Singles/Nightglass, Mira Kestrel - Two Lights{OUT_EXT}",
                    {"title": ["Two Lights"], "artist": ["Nightglass", "Mira Kestrel"], "genre": ["Synthwave"],
                     "date": ["2024"]}, 205, 280, "two"))
    return out


PLAYLISTS = [
    ("Night Drive", ["Neon Rain", "Midnight Tram", "Afterhours", "Two Lights", "Velvet Signal", "Last Light Home",
                     "Slow Comet"]),
    ("Rainy Mornings", ["Kettle Steam", "Rainy Platform", "Low Tide Waltz", "Quiet Hours", "Soft Static",
                        "Seafoam Letters"]),
    ("Favourites", ["Glass Hearts", "Saltwater Radio", "星屑レター", "Satellite Hearts", "Вишнёвый свет",
                    "Starlight Café", "Aurora Loop"]),
]


def existing_size(music: Path) -> int:
    """Bytes an earlier mockup library takes (written over)."""
    total = 0
    for dirpath, _, filenames in os.walk(mockup_root(music)):
        for fn in filenames:
            try:
                total += (Path(dirpath) / fn).stat().st_size
            except OSError:
                pass
    return total


def size_estimate() -> int:
    """Bytes the mockup library takes on the card (about)."""
    total = 0
    for s in songs():
        blocks = -(-int(s.secs * RATE) // BLOCK_FRAMES)
        total += HEADER_SIZE + 48 * 1024 + blocks * BLOCK_FRAMES * 4
    return total + 2 * 1024 * 1024        # the index and font


# ------------------------------------------------------------- the sound ----
# Drums, bass, chords and a melody (calmer for Ambient and Lo-fi), the same
# every time: muted on the DS, but its visualizer shows them like music.

PROG = [(0, (0, 3, 7)), (8, (0, 4, 7)), (3, (0, 4, 7)), (10, (0, 4, 7))]   # i - VI - III - VII
PENTA = [0, 3, 5, 7, 10, 12, 15]


def _env(m, attack, decay=None, release=0.02):
    t = np.arange(m, dtype=np.float32) / RATE
    e = np.minimum(1.0, t / max(attack, 1e-4)).astype(np.float32)
    if decay:
        e *= np.exp(-t / decay).astype(np.float32)
    r = min(m, int(release * RATE))
    if r > 1:
        e[-r:] *= np.linspace(1.0, 0.0, r, dtype=np.float32)
    return e


def _tone(f, m, harmonics, vibrato=0.0):
    t = np.arange(m, dtype=np.float64) / RATE
    ph = 2 * np.pi * f * t
    if vibrato:
        ph += vibrato * np.sin(2 * np.pi * 5.5 * t)
    w = np.zeros(m, dtype=np.float32)
    for k, a in harmonics:
        if f * k < RATE * 0.45:
            w += np.float32(a) * np.sin(k * ph).astype(np.float32)
    return w


def _hp(x):
    return np.diff(x, prepend=np.float32(0)).astype(np.float32)


def _mtof(n):
    return 440.0 * 2 ** ((n - 69) / 12)


def synth(secs: float, seed: int, genre: str = "") -> np.ndarray:
    """Stereo float32 (n, 2), peak 0.85."""
    rnd = np.random.default_rng(seed)
    n = int(secs * RATE)
    out = np.zeros((n, 2), dtype=np.float32)
    style = {"Ambient": "ambient", "Lo-fi": "lofi", "Dream Pop": "dream"}.get(genre, "beat")
    bpm = {"ambient": 66, "lofi": 82, "dream": 92}.get(style, 104 + seed % 24)
    beat = 60.0 / bpm
    root = 40 + seed % 9
    eighth = beat / 2
    cache: dict = {}

    def add(start, sig, pan=0.0):
        a = int(start * RATE)
        if a >= n:
            return
        sig = sig[: n - a]
        out[a:a + len(sig), 0] += sig * np.float32(1 - max(pan, 0.0))
        out[a:a + len(sig), 1] += sig * np.float32(1 + min(pan, 0.0))

    def held(key, make):
        # the same chord tones every 4 bars: made once
        if key not in cache:
            cache[key] = make()
        return cache[key]

    saw = [(k, 1.0 / k) for k in range(1, 9)]
    square = [(k, 1.0 / k) for k in (1, 3, 5, 7, 9)]
    bars = int(secs / (4 * beat)) + 1
    for bar in range(bars):
        t0 = bar * 4 * beat
        off, tri = PROG[bar % 4]
        chord_root = root + off
        m = int(4 * beat * RATE)
        for i, iv in enumerate(tri + (12,)):
            f = _mtof(chord_root + 12 + iv) * (1.003 if i % 2 else 0.997)
            amp = 0.05 if style != "ambient" else 0.07
            att = 0.25 if style != "ambient" else 1.2
            add(t0, held(("pad", bar % 4, i), lambda: amp * _tone(f, m, saw) * _env(m, att, release=0.3)),
                pan=(i - 1.5) * 0.3)
        if style == "ambient":
            for k in range(3):
                nt = chord_root + 36 + PENTA[rnd.integers(len(PENTA))]
                mm = int(2.5 * RATE)
                add(t0 + k * 1.3 * beat + rnd.uniform(0, 0.3),
                    held(("bell", nt), lambda: 0.06 * _tone(_mtof(nt), mm, [(1, 1), (2.76, 0.4), (5.4, 0.2)])
                         * _env(mm, 0.005, 0.7)), pan=rnd.uniform(-0.6, 0.6))
            mm = int(4 * beat * RATE)
            wind = np.convolve(rnd.standard_normal(mm).astype(np.float32), np.ones(24, np.float32) / 24, "same")
            add(t0, 0.05 * wind * (0.6 + 0.4 * np.sin(np.linspace(0, np.pi, mm, dtype=np.float32))))
            continue
        for e in range(8):
            if style == "lofi" and e % 2:
                continue
            nt = chord_root - 12 + (7 if e == 6 and rnd.random() < 0.5 else 0)
            mm = int(eighth * RATE * (2 if style == "lofi" else 1))
            add(t0 + e * eighth, held(("bass", nt, mm), lambda: 0.22 * _tone(_mtof(nt), mm, saw[:5])
                                      * _env(mm, 0.004, 0.22)))
        for b in range(4):
            tb = t0 + b * beat

            def kick():
                mm = int(0.35 * RATE)
                tt = np.arange(mm) / RATE
                f = 48 + 90 * np.exp(-tt / 0.035)
                return (0.55 * np.sin(2 * np.pi * np.cumsum(f) / RATE) * np.exp(-tt / 0.16)).astype(np.float32)
            if style != "dream" or b in (0, 2):
                add(tb, held("kick", kick))
            if b in (1, 3):
                mm = int(0.25 * RATE)
                tt = (np.arange(mm) / RATE).astype(np.float32)
                sn = 0.22 * _hp(rnd.standard_normal(mm).astype(np.float32)) * np.exp(-tt / 0.08) + \
                    0.18 * np.sin(2 * np.pi * 185 * tt) * np.exp(-tt / 0.05)
                add(tb, sn * np.float32(0.6 if style == "lofi" else 1.0))
            for h in range(2):
                swing = 0.06 * beat if (style == "lofi" and h) else 0.0
                mm = int(0.08 * RATE)
                open_hat = h == 1 and b == 3 and rnd.random() < 0.5
                hat = _hp(_hp(rnd.standard_normal(mm if not open_hat else mm * 3).astype(np.float32)))
                tt = (np.arange(len(hat)) / RATE).astype(np.float32)
                hat *= np.exp(-tt / (0.025 if not open_hat else 0.09))
                add(tb + h * eighth + swing, np.float32(0.035 if style == "lofi" else 0.05) * hat, pan=0.3)
        if style in ("beat", "dream") and bar % 8 >= 2:
            for e in range(8):
                if rnd.random() < 0.35:
                    continue
                nt = root + 24 + PENTA[rnd.integers(len(PENTA))]
                ln = 2 if rnd.random() < 0.3 else 1
                mm = int(eighth * ln * RATE)
                add(t0 + e * eighth, held(("mel", nt, ln), lambda: 0.09 * _tone(_mtof(nt), mm, square, vibrato=0.4)
                                          * _env(mm, 0.01, 0.35)), pan=-0.2)
        if style == "lofi" and bar % 2:
            for e in (1, 4, 6):
                nt = chord_root + 24 + tri[e % 3]
                mm = int(beat * RATE)
                add(t0 + e * eighth, held(("keys", nt), lambda: 0.07 * _tone(_mtof(nt), mm, [(1, 1), (2, 0.3), (3, 0.1)])
                                          * _env(mm, 0.003, 0.4)), pan=0.25)
    if style == "lofi":
        out += np.float32(0.004) * rnd.standard_normal((n, 2)).astype(np.float32)
    fade = int(0.5 * RATE)
    out[:fade] *= np.linspace(0, 1, fade, dtype=np.float32)[:, None]
    out[-fade:] *= np.linspace(1, 0, fade, dtype=np.float32)[:, None]
    # mastered loud like real music: a soft limiter, then the peak at 0.85
    out *= np.float32(2.2 / max(1e-9, float(np.abs(out).max())))
    np.tanh(out, out=out)
    out *= np.float32(0.85 / math.tanh(2.2))
    return out


# ------------------------------------------------------------ the covers ----

S = 512


def _grad(top, bottom):
    im = Image.new("RGB", (S, S))
    d = ImageDraw.Draw(im)
    for y in range(S):
        t = y / (S - 1)
        d.line([(0, y), (S, y)], fill=tuple(int(a + (b - a) * t) for a, b in zip(top, bottom)))
    return im, d


def _glow(im, xy, r, color, blur=24):
    lay = Image.new("RGB", im.size, (0, 0, 0))
    ImageDraw.Draw(lay).ellipse([xy[0] - r, xy[1] - r, xy[0] + r, xy[1] + r], fill=color)
    lay = lay.filter(ImageFilter.GaussianBlur(blur))
    return Image.fromarray(np.minimum(255, np.asarray(im, np.int32) + np.asarray(lay, np.int32)).astype(np.uint8))


def cover_arcade():
    """A sun going down behind a grid."""
    im, d = _grad((24, 8, 52), (236, 82, 136))
    cx, cy, r = 256, 250, 120
    for y in range(cy - r, cy + 1):
        w = int(math.sqrt(max(0, r * r - (y - cy) ** 2)))
        if (cy - y) % 22 < 22 - (cy - y) // 10 or y < cy - 70:
            t = (y - (cy - r)) / r
            d.line([(cx - w, y), (cx + w, y)], fill=(255, int(220 - 120 * t), int(90 + 40 * t)))
    d.rectangle([0, 250, S, S], fill=(20, 6, 40))
    for i in range(-12, 13):
        d.line([(256 + i * 20, 250), (256 + i * 120, S)], fill=(255, 70, 190), width=2)
    y, step = 254, 6
    while y < S:
        d.line([(0, y), (S, y)], fill=(255, 70, 190), width=2)
        step *= 1.35
        y += int(step)
    return im


def cover_city():
    """Windows lit late, a moon."""
    im, d = _grad((10, 14, 40), (40, 30, 80))
    im = _glow(im, (390, 110), 46, (120, 120, 150), 30)
    d = ImageDraw.Draw(im)
    d.ellipse([350, 70, 430, 150], fill=(245, 240, 220))
    rnd = random.Random(5)
    x = 0
    while x < S:
        w, h = rnd.randrange(50, 100), rnd.randrange(140, 330)
        d.rectangle([x, S - h, x + w, S], fill=(14, 12, 30))
        for wy in range(S - h + 14, S - 10, 18):
            for wx in range(x + 8, x + w - 10, 14):
                if rnd.random() < 0.35:
                    d.rectangle([wx, wy, wx + 6, wy + 8], fill=rnd.choice([(255, 205, 120), (255, 170, 90), (180, 210, 255)]))
        x += w + rnd.randrange(0, 6)
    return im


def cover_coast():
    """A lighthouse at dusk."""
    im, d = _grad((250, 170, 160), (120, 150, 210))
    d.rectangle([0, 330, S, S], fill=(60, 90, 150))
    for y in range(340, S, 14):
        d.line([(0, y), (S, y)], fill=(90, 125, 185), width=2)
    d.polygon([(300, 330), (340, 330), (332, 170), (308, 170)], fill=(245, 240, 235))
    for y in (205, 260, 305):
        d.rectangle([304, y, 336, y + 14], fill=(200, 70, 80))
    d.rectangle([302, 150, 338, 172], fill=(60, 50, 70))
    d.polygon([(320, 160), (0, 60), (0, 140)], fill=(255, 240, 200))
    d.polygon([(320, 160), (S, 110), (S, 170)], fill=(255, 240, 200))
    im = Image.blend(im, im.filter(ImageFilter.GaussianBlur(3)), 0.5)
    return _glow(im, (320, 160), 30, (255, 230, 170), 18)


def cover_frost():
    """Snow crystals on deep blue."""
    rnd = random.Random(7)
    im, d = _grad((10, 20, 60), (30, 70, 150))
    for _ in range(140):
        x, y, r = rnd.randrange(S), rnd.randrange(S), rnd.choice((1, 1, 2))
        d.ellipse([x - r, y - r, x + r, y + r], fill=(200, 225, 255))
    for cx, cy, s in ((256, 240, 150), (110, 400, 50), (420, 120, 40)):
        for k in range(6):
            a = k * math.pi / 3
            ex, ey = cx + s * math.cos(a), cy + s * math.sin(a)
            d.line([(cx, cy), (ex, ey)], fill=(225, 240, 255), width=max(2, s // 25))
            for f in (0.45, 0.7):
                bx, by = cx + s * f * math.cos(a), cy + s * f * math.sin(a)
                for side in (-1, 1):
                    b = a + side * math.pi / 4
                    d.line([(bx, by), (bx + s * 0.22 * math.cos(b), by + s * 0.22 * math.sin(b))],
                           fill=(225, 240, 255), width=max(2, s // 30))
    return im


def cover_orbit():
    """Rings round a warm sun."""
    im = Image.new("RGB", (S, S), (24, 12, 30))
    d = ImageDraw.Draw(im)
    for r in range(260, 0, -4):
        t = r / 260
        d.ellipse([256 - r, 256 - r, 256 + r, 256 + r],
                  fill=(int(24 + 60 * (1 - t)), int(12 + 20 * (1 - t)), int(30 + 40 * (1 - t))))
    for r, w in ((210, 3), (165, 2), (120, 2)):
        d.ellipse([256 - r, 256 - r * 0.45, 256 + r, 256 + r * 0.45], outline=(250, 190, 140), width=w)
    d.ellipse([206, 206, 306, 306], fill=(255, 170, 110))
    d.ellipse([226, 222, 266, 262], fill=(255, 215, 170))
    for a, r in ((0.6, 210), (2.4, 165), (4.4, 120)):
        x, y = 256 + r * math.cos(a), 256 + r * 0.45 * math.sin(a)
        d.ellipse([x - 9, y - 9, x + 9, y + 9], fill=(255, 235, 220))
    return im


def cover_rain():
    """Rain on a window, a lamp behind it."""
    im, d = _grad((40, 46, 60), (70, 62, 70))
    im = _glow(im, (170, 300), 90, (150, 100, 40), 60)
    d = ImageDraw.Draw(im)
    rnd = random.Random(11)
    for _ in range(220):
        x, y, ln = rnd.randrange(S), rnd.randrange(S), rnd.randrange(10, 40)
        d.line([(x, y), (x - 3, y + ln)], fill=(150, 165, 190), width=2)
    for _ in range(40):
        x, y, r = rnd.randrange(S), rnd.randrange(S), rnd.randrange(3, 8)
        d.ellipse([x - r, y - r, x + r, y + r], outline=(190, 200, 220), width=2)
    d.rectangle([250, 0, 262, S], fill=(30, 28, 36))
    d.rectangle([0, 250, S, 262], fill=(30, 28, 36))
    return im


def cover_stardust():
    """A swirl of stardust."""
    im, d = _grad((14, 10, 50), (60, 30, 100))
    rnd = random.Random(3)
    for i in range(700):
        a = i * 0.21
        r = 8 + i * 0.33 + rnd.uniform(-10, 10)
        x, y = 256 + r * math.cos(a), 256 + r * math.sin(a) * 0.8
        s = rnd.choice((1, 1, 2, 3))
        c = rnd.choice([(255, 240, 200), (200, 220, 255), (255, 190, 230)])
        d.ellipse([x - s, y - s, x + s, y + s], fill=c)
    return _glow(im, (256, 256), 40, (120, 80, 160), 40)


def cover_petals():
    """Petals falling on pink."""
    im, _ = _grad((252, 214, 226), (236, 150, 182))
    rnd = random.Random(9)
    for _ in range(60):
        w, h = rnd.randrange(18, 40), rnd.randrange(10, 22)
        p = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        ImageDraw.Draw(p).ellipse([0, 0, w - 1, h - 1], fill=rnd.choice([(255, 250, 252, 230), (255, 196, 214, 230),
                                                                        (250, 170, 196, 230)]))
        p = p.rotate(rnd.randrange(360), expand=True)
        im.paste(p, (rnd.randrange(-20, S), rnd.randrange(-20, S)), p)
    return im


def cover_fireflies():
    """Fireflies over a field at night."""
    im, d = _grad((8, 16, 34), (18, 40, 44))
    d.polygon([(0, 380), (130, 350), (300, 372), (S, 340), (S, S), (0, S)], fill=(10, 30, 24))
    rnd = random.Random(13)
    flies = [(rnd.randrange(20, S - 20), rnd.randrange(150, 470), rnd.randrange(4, 8)) for _ in range(36)]
    for x, y, r in flies:
        im = _glow(im, (x, y), r * 2, (200, 190, 70), 10)
    d = ImageDraw.Draw(im)
    for x, y, r in flies:
        d.ellipse([x - r // 2, y - r // 2, x + r // 2, y + r // 2], fill=(255, 250, 170))
    return im


def cover_cafe():
    """A cup under the stars."""
    im, d = _grad((50, 30, 34), (110, 66, 50))
    rnd = random.Random(17)
    for _ in range(60):
        x, y = rnd.randrange(S), rnd.randrange(0, 200)
        d.ellipse([x - 2, y - 2, x + 2, y + 2], fill=(255, 230, 190))
    d.rounded_rectangle([150, 250, 330, 420], 30, fill=(240, 226, 210))
    d.ellipse([310, 290, 390, 370], outline=(240, 226, 210), width=16)
    d.ellipse([110, 405, 370, 450], fill=(220, 200, 180))
    for k in range(3):
        x = 200 + k * 40
        d.arc([x - 20, 150, x + 20, 240], 100, 260, fill=(230, 210, 200), width=5)
    return im


def cover_glass():
    """Stained glass in cherry reds."""
    rnd = random.Random(19)
    pts = [(rnd.randrange(S), rnd.randrange(S)) for _ in range(26)]
    cols = [rnd.choice([(170, 20, 50), (220, 60, 80), (120, 10, 40), (250, 120, 130), (90, 20, 60), (240, 180, 120)])
            for _ in pts]
    yy, xx = np.mgrid[0:S, 0:S]
    d2 = np.stack([(xx - px) ** 2 + (yy - py) ** 2 for px, py in pts])
    near = d2.argmin(0)
    srt = np.sort(d2, 0)
    edge = np.sqrt(srt[1]) - np.sqrt(srt[0]) < 5
    img = np.array(cols, np.uint8)[near]
    img[edge] = (30, 16, 24)
    return Image.fromarray(img)


def cover_station():
    """A lamp on a snowy platform."""
    im, d = _grad((70, 90, 120), (190, 200, 215))
    d.rectangle([0, 380, S, S], fill=(225, 230, 240))
    d.rectangle([0, 372, S, 382], fill=(60, 66, 80))
    d.rectangle([250, 140, 262, 380], fill=(40, 44, 56))
    d.polygon([(228, 140), (284, 140), (272, 118), (240, 118)], fill=(40, 44, 56))
    im = _glow(im, (256, 150), 24, (255, 220, 140), 22)
    d = ImageDraw.Draw(im)
    rnd = random.Random(23)
    for _ in range(260):
        x, y, r = rnd.randrange(S), rnd.randrange(S), rnd.choice((1, 2, 2, 3))
        d.ellipse([x - r, y - r, x + r, y + r], fill=(245, 248, 255))
    return im


def cover_two():
    """Two lights."""
    im = Image.new("RGB", (S, S), (12, 10, 24))
    im = _glow(im, (200, 256), 110, (230, 70, 150), 40)
    return _glow(im, (320, 256), 110, (60, 170, 230), 40)


COVERS: dict[str, Callable[[], Image.Image]] = {
    "arcade": cover_arcade, "city": cover_city, "coast": cover_coast, "frost": cover_frost, "orbit": cover_orbit,
    "rain": cover_rain, "stardust": cover_stardust, "petals": cover_petals, "fireflies": cover_fireflies,
    "cafe": cover_cafe, "glass": cover_glass, "station": cover_station, "two": cover_two,
}


def cover_data(name: str) -> tuple[bytes, bytes]:
    """The cover and thumbnail as the DS shows them."""
    buf = io.BytesIO()
    COVERS[name]().save(buf, "PNG")
    return convert_cover(buf.getvalue())


# --------------------------------------------------------------- writing ----

def make(music: Path, say: Callable[[int, int, str], None] = lambda done, total, name: None,
         stop: Callable[[], bool] = lambda: False, library: list[Song] | None = None) -> int:
    """Writes the mockup library for the music folder music. say(done, total,
    the song) after each song; stop() is asked between songs. Returns the
    songs written (fewer: stopped, the index not built then). library: other
    songs than songs() (the screen test's few short ones)."""
    root = mockup_root(music)
    all_songs = songs() if library is None else library
    covers: dict[str, tuple[bytes, bytes]] = {}
    for i, s in enumerate(all_songs):
        if stop():
            return i
        if s.cover not in covers:
            covers[s.cover] = cover_data(s.cover)
        cover, thumb = covers[s.cover]
        dest = root / s.rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        tags = dict(s.tags, **{"~source": ["made up (mockup library)"], "~cover": ["made up"]})
        tag_bytes, _ = encode_tags(tags)
        x = synth(s.secs, s.seed, s.tags.get("genre", [""])[0])
        tmp = dest.with_name(dest.name + ".tmp")
        with tmp.open("wb", buffering=1 << 20) as f:
            w = DsaWriter(f, 2, tag_bytes, cover, thumb, {}, s.seed)
            step = 8 * BLOCK_FRAMES
            for a in range(0, len(x), step):
                w.write(x[a:a + step])
            w.close()
            f.flush()
            os.fsync(f.fileno())
        os.replace(tmp, dest)
        say(i + 1, len(all_songs), s.rel)
    # what's there of an earlier one and isn't any more (the names or folders
    # changed), and the folders that are empty then
    wanted = {s.rel for s in all_songs}
    for dirpath, dirnames, filenames in os.walk(root, topdown=False):
        here = Path(dirpath)
        if here != root and DATA_DIR in here.relative_to(root).parts:
            continue
        for fn in filenames:
            rel = (here / fn).relative_to(root).as_posix()
            if fn.endswith(OUT_EXT) and rel not in wanted:
                (here / fn).unlink()
        if here != root and not any(here.iterdir()):
            here.rmdir()
    build_library_files(root)
    # its playlists (each music folder has its own; the mockup's are only these)
    pl_dir = playlists_dir(root)
    pl_dir.mkdir(parents=True, exist_ok=True)
    by_title = {s.tags["title"][0]: s.rel for s in all_songs}
    for name, titles in PLAYLISTS:
        rels = [by_title[t] for t in titles if t in by_title]
        if not rels:
            continue
        tmp = pl_dir / (name + ".m3u.new")
        tmp.write_text("#EXTM3U\n#PLAYLIST:" + name + "\n" + "".join(r + "\n" for r in rels),
                       encoding="utf-8", newline="\n")
        os.replace(tmp, pl_dir / (name + ".m3u"))
    return len(all_songs)
