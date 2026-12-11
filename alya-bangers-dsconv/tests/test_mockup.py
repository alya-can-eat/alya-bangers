"""The made-up library for pictures (Advanced › Mockup library, and the DS's
Settings › Misc › Mockup mode)."""

import os
from pathlib import Path

import numpy as np
import pytest

from alya_bangers_dsconv import mockup
from alya_bangers_dsconv.constants import DATA_DIR, SAMPLE_RATE
from alya_bangers_dsconv.convert import _scan_outputs
from alya_bangers_dsconv.dsa import open_dsa
from alya_bangers_dsconv.index import build_library_files, read_index


def small(monkeypatch, secs=3):
    """The library's first songs only, short (the whole one: 33 songs, about 750 MB)."""
    ss = mockup.songs()
    picked = [s for s in ss if s.cover == "arcade"][:2] + [s for s in ss if s.cover == "frost"][:1] + [s for s in ss if s.cover == "two"]
    for s in picked:
        s.secs = secs
    monkeypatch.setattr(mockup, "songs", lambda: [mockup.Song(s.rel, dict(s.tags), s.secs, s.seed, s.cover)
                                                  for s in picked])
    monkeypatch.setattr(mockup, "PLAYLISTS", [("Night Drive", [picked[0].tags["title"][0], "Two Lights", "Not There"])])
    return picked


def test_the_whole_library():
    ss = mockup.songs()
    assert len(ss) == 33 and len({s.rel for s in ss}) == 33
    # 2 to 4 minutes each, every one with a cover drawn here
    assert all(120 <= s.secs <= 240 for s in ss) and {s.cover for s in ss} == set(mockup.COVERS)
    assert 600e6 < mockup.size_estimate() < 1000e6
    # the playlists' songs are in it
    titles = {s.tags["title"][0] for s in ss}
    assert all(t in titles for _, ts in mockup.PLAYLISTS for t in ts)
    # several artists on one song, like the README's library
    assert any(len(s.tags["artist"]) == 2 for s in ss)


def test_covers_are_ds_pictures():
    for name in mockup.COVERS:
        cover, thumb = mockup.cover_data(name)
        assert len(cover) == 128 * 128 * 2 and len(thumb) == 32 * 32 * 2, name
        px = np.frombuffer(cover, "<u2")
        assert (px & 0x8000).all() and len(np.unique(px)) > 50, name     # opaque, not flat


def test_a_song_is_music_like():
    x = mockup.synth(6, 220, "Synthwave")
    assert x.shape == (int(6 * SAMPLE_RATE), 2) and x.dtype == np.float32
    assert 0.8 < np.abs(x).max() <= 0.85 + 1e-6
    # the same every time
    assert np.array_equal(x, mockup.synth(6, 220, "Synthwave"))


def test_make_writes_a_music_folder_of_its_own(tmp_path, monkeypatch):
    picked = small(monkeypatch)
    music = tmp_path / "card" / "music"
    music.mkdir(parents=True)
    said = []
    n = mockup.make(music, say=lambda d, t, rel: said.append((d, t, rel)))
    root = music / DATA_DIR / "mockup"
    assert n == len(picked) and said[-1] == (len(picked), len(picked), picked[-1].rel)
    for s in picked:
        f = open_dsa(root / s.rel)
        assert f.header["flags"] & 1 and abs(f.header["duration_ms"] - 3000) < 5
        assert f.tags["title"] == s.tags["title"] and f.tags["artist"] == s.tags["artist"]
    idx = read_index((root / DATA_DIR / "library.idx").read_bytes())
    assert len(idx["tracks"]) == len(picked)
    assert (root / DATA_DIR / "font.bin").exists()
    pl = (root / DATA_DIR / "playlists" / "Night Drive.m3u").read_text(encoding="utf-8").splitlines()
    assert pl[:2] == ["#EXTM3U", "#PLAYLIST:Night Drive"] and pl[2] == picked[0].rel and len(pl) == 4
    # the music folder's own library never sees it
    assert _scan_outputs(music)[0] == []
    build_library_files(music)
    assert read_index((music / DATA_DIR / "library.idx").read_bytes())["tracks"] == []
    # the artists' folders right in it
    assert sorted(p.name for p in root.iterdir()) == sorted({s.rel.split("/")[0] for s in picked} | {DATA_DIR})
    # made again: written over, nothing left of names or folders it doesn't
    # have any more (an earlier one had its albums in a Bandcamp folder)
    stray = root / "Bandcamp" / "Nightglass" / "Afterglow Arcade" / "01 Neon Rain.dsa"
    stray.parent.mkdir(parents=True)
    stray.write_bytes(b"x")
    assert mockup.make(music) == len(picked) and not (root / "Bandcamp").exists()
    assert (root / DATA_DIR / "library.idx").exists() and (root / DATA_DIR / "playlists" / "Night Drive.m3u").exists()
    assert not [p for p in root.rglob("*.tmp")]
    assert mockup.existing_size(music) > len(picked) * 3 * SAMPLE_RATE * 4


def test_make_stops_between_songs(tmp_path, monkeypatch):
    small(monkeypatch)
    music = tmp_path / "music"
    calls = []
    n = mockup.make(music, stop=lambda: calls.append(1) or len(calls) > 2)
    assert n == 2 and not (music / DATA_DIR / "mockup" / DATA_DIR / "library.idx").exists()


def test_the_windows_button(monkeypatch, tmp_path):
    pytest.importorskip("PySide6.QtWidgets")
    os.environ.setdefault("QT_QPA_PLATFORM", "offscreen")
    from PySide6.QtCore import QSettings
    from alya_bangers_dsconv import gui
    import time
    QSettings.setDefaultFormat(QSettings.IniFormat)
    QSettings.setPath(QSettings.IniFormat, QSettings.UserScope, str(tmp_path / "settings"))
    app = gui.make_app()
    small(monkeypatch)
    w = gui.Window()
    w.show()
    # no card yet: says so
    w.src, w.card = None, None
    w._options_changed()
    w._mockup()
    assert w.status.text() == gui.T["mock_pick"] and w.state == "idle"
    # asked first; "Cancel": nothing
    card = tmp_path / "card" / "music"
    card.mkdir(parents=True)
    w.card = card
    asked = []

    def exec_(answer):
        def f(self):
            asked.append(self.windowTitle())
            self.answer = answer
            return 0
        return f
    monkeypatch.setattr(gui.Ask, "exec", exec_(1))
    w._mockup()
    assert asked == [gui.T["mock_title"]] and w.state == "idle" and not (card / DATA_DIR).exists()
    # "Make it": written, the progress shown, then where to find it on the DS
    monkeypatch.setattr(gui.Ask, "exec", exec_(0))
    w._mockup()
    assert w.state == "running" and not w.mock_btn.isEnabled() and not w.src_btn.isEnabled()
    end = time.monotonic() + 120
    while w.state != "idle":
        assert time.monotonic() < end
        app.processEvents()
        time.sleep(0.01)
    assert w.status.text() == gui.T["mock_done"] and gui.T["mock_ds"] in w.status2.text()
    assert (card / DATA_DIR / "mockup" / DATA_DIR / "library.idx").exists() and w.mock_btn.isEnabled()
    # not enough room: says so before asking
    asked.clear()
    monkeypatch.setattr(gui, "free_space", lambda p: 1000)
    monkeypatch.setattr(mockup, "existing_size", lambda m: 0)
    w._mockup()
    assert asked == [] and "doesn't fit" in w.status.text()
    w.close()
