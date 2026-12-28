#!/bin/bash
# build.sh <folder of the unpacked libmpv dev package> <output folder>
set -e
cd "$(dirname "$0")"
T=x86_64-w64-mingw32
$T-windres -c 65001 player.rc -O coff -o "$2/player.res"
$T-g++-posix -O2 -Wall -municode -mwindows -static -s -I"$1/include" player.cpp "$2/player.res" "$1/libmpv.dll.a" \
  -lcomctl32 -lcomdlg32 -lshell32 -lole32 -luuid -lgdi32 -lgdiplus -ladvapi32 -o "$2/PlainPlayer.exe"
rm "$2/player.res"
