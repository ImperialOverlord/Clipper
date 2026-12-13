#!/bin/sh
# Cross-compile from Linux with llvm-mingw (https://github.com/mstorsjo/llvm-mingw)
set -e
cd "$(dirname "$0")/src"
x86_64-w64-mingw32-windres clipper.rc -O coff -o clipper.res
x86_64-w64-mingw32-clang++ -std=c++17 -O2 -s -static -municode -mwindows -Wall -Wno-unused-variable \
  main.cpp clipper.res -o ../ClipperEngine.exe \
  -ld3d11 -ldxgi -lole32 -luuid -lcomctl32 -lshell32 -luser32 -lgdi32 -lavrt -lwinmm -lcomdlg32 -ladvapi32 -lmfuuid -lwmcodecdspuuid -lruntimeobject

# The app (Go 1.24+, pure Go): ClipperEngine.exe is carried inside it as its engine
if command -v go >/dev/null 2>&1; then
  cd ..
  mkdir -p app/engine && cp ClipperEngine.exe app/engine/ClipperEngine.exe
  (cd app && x86_64-w64-mingw32-windres app.rc -O coff -o rsrc_windows_amd64.syso && \
   go run ./cmd/pack && GOOS=windows GOARCH=amd64 go build -trimpath -ldflags "-s -w -H windowsgui" -o ../Clipper.exe .)
fi
