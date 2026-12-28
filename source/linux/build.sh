#!/bin/bash
# Builds Plain Player for Linux and packs it as a .deb.
# Needs: g++, pkg-config, qt6-base-dev, libmpv-dev, python3-pil.
# bash build.sh <output folder>
set -e
here=$(cd "$(dirname "$0")" && pwd); out=$(mkdir -p "$1" && cd "$1" && pwd); version=1.4
root=$out/deb; share=$root/usr/share
mkdir -p "$root/DEBIAN" "$root/usr/bin" "$share/applications" "$share/doc/plain-player"
python3 - "$here/../plainplayer.ico" "$share/icons/hicolor" "$out" <<'P'
import os, sys
from PIL import Image
for s in (16, 24, 32, 48, 64, 128, 256):
    i = Image.open(sys.argv[1]); i.size = (s, s); i.load()
    d = f'{sys.argv[2]}/{s}x{s}/apps'; os.makedirs(d, exist_ok=True)
    i.convert('RGBA').save(d + '/plain-player.png')
    if s == 256: i.convert('RGBA').save(sys.argv[3] + '/plain-player.png')
P
printf '<RCC><qresource prefix="/"><file>plain-player.png</file></qresource></RCC>' > "$out/app.qrc"
$(pkg-config --variable=libexecdir Qt6Core 2>/dev/null || echo /usr/lib/qt6/libexec)/rcc "$out/app.qrc" -o "$out/app.cpp"
g++ -std=c++20 -O2 -Wall -fPIC -s "$here/player.cpp" "$out/app.cpp" -o "$root/usr/bin/plain-player" \
    $(pkg-config --cflags --libs Qt6Widgets Qt6OpenGLWidgets Qt6DBus mpv)

cat > "$share/applications/plain-player.desktop" <<'P'
[Desktop Entry]
Type=Application
Name=Plain Player
GenericName=Video and song player
Comment=Plays a video or a song. Nothing else.
Exec=plain-player %F
Icon=plain-player
StartupWMClass=plain-player
Categories=AudioVideo;Audio;Video;Player;Qt;
MimeType=video/mp4;video/x-matroska;video/webm;video/quicktime;video/x-msvideo;video/vnd.avi;video/mpeg;video/x-ms-wmv;video/x-flv;video/ogg;video/3gpp;video/mp2t;video/x-m4v;audio/mpeg;audio/flac;audio/x-flac;audio/x-wav;audio/vnd.wave;audio/ogg;audio/x-vorbis+ogg;audio/x-opus+ogg;audio/mp4;audio/x-m4a;audio/aac;audio/x-ms-wma;audio/x-aiff;audio/webm;
P

cat > "$share/doc/plain-player/copyright" <<'P'
Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/
Upstream-Name: Plain Player
Source: https://github.com/gbutiri/plain-player

Files: *
Copyright: 2026 gbutiri
License: GPL-2+
 This program is free software; you can redistribute it and/or modify it
 under the terms of the GNU General Public License as published by the
 Free Software Foundation; either version 2 of the License, or (at your
 option) any later version.
 .
 On Debian systems, the full text is in /usr/share/common-licenses/GPL-2.
P

# The names without t64 fit Debian 12 as well as Ubuntu 24.04 and later.
cat > "$root/DEBIAN/control" <<P
Package: plain-player
Version: $version
Architecture: $(dpkg --print-architecture)
Maintainer: gbutiri <6015141+gbutiri@users.noreply.github.com>
Installed-Size: $(du -sk "$root/usr" | cut -f1)
Depends: libc6 (>= 2.34), libgcc-s1, libstdc++6 (>= 12), libmpv2, libqt6core6 (>= 6.4), libqt6dbus6 (>= 6.4), libqt6gui6 (>= 6.4), libqt6openglwidgets6 (>= 6.4), libqt6widgets6 (>= 6.4)
Recommends: qt6-gtk-platformtheme, qt6-qpa-plugins, qt6-wayland
Section: video
Priority: optional
Homepage: https://github.com/gbutiri/plain-player
Description: bare video and song player
 Double-click a video or a song and it plays. One menu, one optional list,
 one row of controls. It is a small window around the mpv engine.
P
find "$root" -type d -exec chmod 755 {} +; find "$root" -type f -exec chmod 644 {} +; chmod 755 "$root/usr/bin/plain-player"
dpkg-deb --root-owner-group -b "$root" "$out/plain-player_${version}_$(dpkg --print-architecture).deb"
