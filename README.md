# Plain Player

A bare video and song player for Windows and Linux. Double-click a file and it plays. One menu, one optional list, one row of controls.

It is a small window around the [mpv](https://mpv.io) engine.

## Keys

| Key | What it does |
| --- | --- |
| Space | pause |
| Left, Right | skip 10 seconds |
| P, N | previous, next |
| L | loop: list, one, off |
| S | shuffle |
| F | full screen |
| Ctrl+O | open |
| Ctrl+L | show the list |
| Ctrl+S | save the list |
| Delete | take a file off the list (the file itself stays) |
| Esc | close |

## The list

- Drag one file or several to sort them. Missing files are red.
- Save a list as text (one path per line) or JSON (`{"files": [...]}`), and load either.
- Shuffle ticks each file it plays by itself and starts a new round when all are ticked. Files you pick yourself get no tick.
- Opened without a file, the player goes back to the last track at the same time, paused.

## What the Windows setup changes

It installs for the current Windows user only, with no admin rights: the files go in `%LOCALAPPDATA%\Programs\Plain Player`, with a Start menu shortcut and registry entries under `HKEY_CURRENT_USER`. The list is kept in `%APPDATA%\Plain Player`. To remove it: Settings > Apps > Plain Player > Uninstall.

## Linux

For Ubuntu 24.04 or later, Linux Mint 22 and Debian 12 or later, on a 64-bit PC (amd64). Download [plain-player_1.4_amd64.deb](https://github.com/gbutiri/plain-player/raw/main/linux/plain-player_1.4_amd64.deb), then:

```
sudo apt install ~/Downloads/plain-player_1.4_amd64.deb
```

Then right-click a video, choose Open With, pick Plain Player and make it the default. To remove it:

```
sudo apt remove plain-player
```

The list is kept in `~/.local/share/plain-player`, the last place in `~/.config/plain-player`.

## Build for Linux

`source/linux/player.cpp` is the whole Linux program (Qt 6 and libmpv). On Ubuntu or Debian this builds it and packs the .deb:

```
sudo apt install g++ pkg-config qt6-base-dev libmpv-dev python3-pil
bash source/linux/build.sh <output folder>
```

## Build for Windows

`source/player.cpp` is the whole Windows program. It needs mingw-w64, NSIS and the libmpv development package from [shinchiro's builds](https://sourceforge.net/projects/mpv-player-windows/files/libmpv/). Version 1.4 uses `mpv-dev-x86_64-20261108-git-55d3feb45c.7z`.

```
source/build.sh <libmpv folder> <output folder>
makensis -DENGINE=<libmpv folder> -DAPP=<output folder> -DD3D=<d3dcompiler_43.dll> "-DOUT=Plain Player Setup.exe" source/setup.nsi
```

`source/msix.py` packs the same files for the Microsoft Store (Python with Pillow).

`source/icon.py` draws the icon (Python with Pillow).

Never wait for mpv on the window's thread. mpv needs that thread to remove its picture, and the player freezes. Use only the async calls.

## License

GNU General Public License, version 2 or later. See [LICENSE](LICENSE).
