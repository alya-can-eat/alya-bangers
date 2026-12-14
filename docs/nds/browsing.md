# Browsing

[‹ alya-bangers](../../README.md)

<img src="img/browse.webp" width="256" align="right" alt="Opening an artist, an album, a song, then the player">

Find your music by artist, album, song title or folder.

- The tabs at the top: Artist · Album · Title · Folder · 🔍 (search)
- Pick an artist to see their albums, an album to see its songs.
- Tap a song to play the list it's in.
- Hold a song for *Play now*, *Play next*, *Add to queue* or *Add to playlist*.
- Your playlists are on top of the Folder tab. Playlists from your PC come along when you convert.
- Smart playlists, on top of yours, made from your ratings and plays each time you open one:
  - ★ Top rated: 5 stars, then 4, the more played first
  - 🔥 Most played: *All time* (the 50 with the most plays), then one list per year (the 50 most played in it), newest first; so the top stays short over the years
  - 🕒 Recently played: the last 50, newest first
  - 💤 Not heard in a while: played, but not in the last 60 days (the more played first, 50 at most)
  - ✨ Never played: 50 without a play, in a new order each time
  - Only the ones with songs show. They can't be changed; hold one for *Add to playlist* to keep it as a playlist of your own.
- The bar at the bottom: play/pause, next, add to queue, ⮟ the player, sort, brightness, ⋮ settings
- Japanese, Chinese, Cyrillic and Vietnamese names and even emoji show up correctly.

<br clear="right">

<table>
<tr>
<td><img src="img/playlist_add.png" width="256" alt="Holding an album, Add to playlist: New playlist, Night drive"></td>
<td><img src="img/playlist_name.png" width="256" alt="New playlist: typing its name, Night drive"></td>
</tr>
<tr>
<td align="center">hold a row › Add to playlist</td>
<td align="center">a new one: its name</td>
</tr>
<tr>
<td><img src="img/playlist_folder.png" width="256" alt="The Folder tab: Playlists on top of the folders"></td>
<td><img src="img/playlist_songs.png" width="256" alt="The playlist Night drive with its songs"></td>
</tr>
<tr>
<td align="center">Playlists on top of the Folder tab</td>
<td align="center">a playlist's songs</td>
</tr>
</table>

## Details:

- Tabs:
  - The tabs then show what you picked. Tap the name to go back to that list, the small × clears it.
  - Lists slide sideways when you switch tabs or open something, and the highlight glides from row to row.
- The add-to-queue button: turn it on, then tapping rows adds them. (An artist or album adds all of its songs.)
- Artists that only differ in case ("KIVARA", "Kivara") are one artist. You can change that in the settings.
- Several artists (several values in the artist tag, like Quod Libet writes them):
  - Shown together, and the song is listed under each of them.
  - In the player every name opens its own artist.
  - Names joined inside one value ("A x B") stay one artist.
- Playlists:
  - Hold a song, album, artist, folder or a tag in search › *Add to playlist* › *New playlist* or one you have. A song that's already in it isn't added twice.
  - Typing the name of one you have adds to that one.
  - The queue as a playlist: 💾 on the queue panel.
  - Folder tab › Playlists: tap one for its songs, tap a song to play the playlist from there.
  - Hold a song in a playlist and move it: it goes to that place. Hold and let go without moving: its menu, with *Remove*. Hold a playlist › *Rename* or *Delete* (asks first).
  - The sort button (⇅) sorts a playlist for showing (A→Z, Z→A, by year); its own order stays and comes back with *Playlist order*. Moving songs works in its own order.
  - Up to 64 playlists, 4'000 songs each.
  - From the PC: `.m3u` and `.m3u8` files in your music folder go onto the card when you convert, if the card doesn't have one with that name yet. After that the card's copy is the one that counts: what you change on the DS stays, changes on the PC don't come along.
  - Kept as `.m3u` files in the music folder's `.dsmusic/playlists/`, the songs as paths below it: each music folder (Settings › Browsing) has its own. The ones from before, in `/_nds/alya-bangers/playlists/`, move there by themselves. They stay when you convert your music again; a song that's gone stays in the file, in case it comes back.
- Brightness has 4 levels. It starts as it was set in the DS's menu (a DS Lite says so; another DS: as it was last set here).
  - Launchers keep a brightness of their own and set it when they start; there's no place all of them read. So the brightness set here also goes where the ones known keep theirs, if it's there (only that number; no file of theirs is made), and going back to one keeps it:
    - akmenu-next: `/_nds/akmenunext/backlight.ini` (it makes it once the brightness is set in it; before that it starts at its level 1)
    - Pico Launcher Enhanced: `/_pico/settings.json`, if it has a brightness saved (without, it leaves the brightness alone)
    - Another launcher that sets one: tell us where it keeps it.
- Names are drawn with the `font.bin` the converter writes.
