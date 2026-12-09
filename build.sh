#!/bin/sh
# Cross-compile from Linux with llvm-mingw (https://github.com/mstorsjo/llvm-mingw)
set -e
cd "$(dirname "$0")/src"
x86_64-w64-mingw32-windres clipper.rc -O coff -o clipper.res
x86_64-w64-mingw32-clang++ -std=c++17 -O2 -s -static -municode -mwindows -Wall -Wno-unused-variable \
  main.cpp clipper.res -o ../Clipper.exe \
  -ld3d11 -ldxgi -lole32 -luuid -lcomctl32 -lshell32 -luser32 -lgdi32 -lavrt -lwinmm -lcomdlg32 -ladvapi32 -lmfuuid -lwmcodecdspuuid -lruntimeobject
