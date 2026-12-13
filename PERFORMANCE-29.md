# Clipper 29 performance and verification

The Windows x64 build keeps the existing recording, encoding, motion-estimation, exposure and quality settings. The changed application code is in app/ and src/interp_engine.h. AUDIT-28.md covers the previous release.

## Measurements

Windows x64, Core i5-11600KF, 12 logical processors. These are local measurements. The drag test uses a 1440 x 960 canvas at scale 1 with the default appearance, a settled floating panel and no playing preview. It drives UI.frame at a simulated 1/360 s interval. Each run measures 700 moves after warmup. Allocations are bytes allocated per frame, not retained memory.

| Measure | 28 | 29 |
| --- | ---: | ---: |
| Drag, range of three run averages | 12.85 to 13.68 ms | 2.08 to 2.25 ms |
| Allocated per drag frame | 1.36 MB | 58 KB |
| Windows executable | 34,747,392 bytes | 19,031,552 bytes |
| Balanced linear light CPU flick | 16.559 s | 14.887 s |
| Stored-value CPU flick | 16.619 s | 15.800 s |

A 360 Hz refresh has 2.78 ms available. The benchmark measures the software frame through composition. It excludes mouse hardware, OS dispatch, BitBlt, DWM presentation, scanout and live video. Averages do not bound worst-case stalls. Large panels, high DPI and concurrent workloads can still miss refreshes.

## Changes

- app/cfgwin.go and ui.go restore the clipped union of old and new panel bounds and send that area to Windows. A held header can skip identical compositions with no preview or seek controls. A changed backdrop, size change or interrupted composition forces a fresh pass. Opening, closing and resizing retain their existing animation paths.
- app/glass.go samples the floating backdrop directly, reuses the previous image storage, and shares column and row calculations. The glass shape cache records identical material spans. Dynamic scheduling distributes expensive curved edges across workers. The half-resolution drag option remains disabled.
- app/gaussian_amd64.s computes four RGB pixels together using baseline SSE2. The Gaussian reads integer taps in the original order, including replicated edges. Borders, tails and non-amd64 targets have a scalar implementation.
- app/win_windows.go lets messages interrupt the wait if DwmFlush fails. Minimizing avoids an extra forced garbage collection. app/engine_windows.go releases the shared memory handle and view across engine restarts, resets stale sequences and drops interrupted reads. After 250 idle polls, shared-memory checks back off from 1 to 8 ms until activity returns. This can delay the first preview update after a pause. Recording runs independently.
- src/interp_engine.h reuses CPU workers for the lifetime of the backend, lets the caller process rows and disables per-quad atomic path counting unless LEANSTAT is set. Both synthesis paths in interp_core.h exclude linear light from streak-copy sampling. Skipping their ten temporary NV12 planes saves 31,104,000 bytes per resident tightly packed 1080p frame in continuous linear-light mode. Actual pitch and residency vary.
- app/cmd/pack compresses the native engine during the build. Initial extraction streams to a unique temporary file, verifies the gzip checksum and byte count and then renames it. The cached engine still takes about 26 MB on disk. First launch includes decompression.

## Verification

- In app run `go test ./...` and `go test -run '^$' -bench ConfigDrag -benchtime=700x -count=3 -benchmem .`. For the baseline, copy drag_test.go into a disposable copy of the 28 app and run just the benchmark. Ten positions including repeats and offscreen movement produced the same combined pixel SHA-256 on this system, 24006982a2501f870a0beced52957310eafe4a70c9ace74defb31168ddfc03e1. The test also reconstructs the displayed image from dirty regions, checks partial updates and releases the mouse.
- The Gaussian test compares 24 size and sigma cases with a scalar reference. Preview tests replace the mapping with another using the same sequence number. Engine extraction was byte-compared to the native build and repeated after truncating the test cache. Mode tests passed.
- test/engine28.cpp passed ring wrap, exclusive creation, overrun resynchronization, startup recovery, name collision, staged clip, short scan, motion, deduplication, hard cut and output count checks.
- The CPU measurements use test/interp_flick.cpp, AUTO28=1, 640 x 360, 60 source and output fps, 1920 interpolation fps, one second of synthetic movement. A temporary harness checked finish and the 60-frame count and wrote every emitted NV12 buffer in order after timing. The two versions matched for all 20,736,000 bytes in each mode. Balanced SHA-256 was 4C9EDC268C5D70306410EA30FE6A744F1600021EB7FD7080428C326B54B6E4AE. Stored-value SHA-256 was A2C7C99E41B4269C193C2354DF7C1D3DDD756FF5D3502C74F45FFBB34E990995. Each timing is one run and includes synthetic input generation. These results do not measure hardware encoding or GPU throughput.
- The local PowerShell policy blocked direct script launch. The build used the corresponding windres, LLVM-MinGW clang++, Go pack, test and stripped Windows GUI build commands directly. Assembly vet passed. Full Go vet warns about unsafe.Pointer conversions at native Windows callbacks and mapped views, including the new mapping test. The remaining analyzers passed with the unsafeptr check disabled.
- No physical 360 Hz presentation trace, live game recording, simultaneous hardware preview/export stress test or GPU benchmark was performed. The supplied GPU kernel binaries are unchanged. Real gameplay quality and scheduling depend on the source and machine.
