# x64 UCRT LLVM-MinGW and Go 1.24+ on PATH. Reuses the supplied PTX, HIP and Go resources.
$ErrorActionPreference = 'Stop'
Push-Location -LiteralPath $PSScriptRoot
try {
    New-Item -ItemType Directory -Force app/engine | Out-Null
    Set-Location src
    windres clipper.rc -O coff -o clipper.res
    if ($LASTEXITCODE) { throw 'Resource compilation failed' }
    x86_64-w64-mingw32-clang++ -D_USE_MATH_DEFINES -std=c++17 -O2 -s -static -municode -mwindows main.cpp clipper.res -o ../app/engine/ClipperEngine.exe -ld3d11 -ldxgi -lole32 -luuid -lcomctl32 -lshell32 -luser32 -lgdi32 -lavrt -lwinmm -lcomdlg32 -ladvapi32 -lmfuuid -lwmcodecdspuuid -lruntimeobject
    if ($LASTEXITCODE) { throw 'Engine compilation failed' }
    Set-Location ../app
    windres app.rc -O coff -o rsrc_windows_amd64.syso
    if ($LASTEXITCODE) { throw 'App resource compilation failed' }
    go run ./cmd/pack
    if ($LASTEXITCODE) { throw 'Engine packaging failed' }
    go test ./...
    if ($LASTEXITCODE) { throw 'UI tests failed' }
    go build -trimpath -ldflags '-s -w -H windowsgui' -o ../Clipper.exe .
    if ($LASTEXITCODE) { throw 'UI build failed' }
} finally {
    Pop-Location
}
