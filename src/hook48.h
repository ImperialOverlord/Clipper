// Game Capture (hook): what the engine and hook48.dll (loaded into the game) share.
// "Local\Clipper48Hook_<game pid>": this header, made by the engine before it loads the DLL into the game.
#pragma once
#include <stdint.h>
#define HOOK48_MAGIC 0x48434C50u   // "PLCH"
#define HOOK48_VER 3
enum { HK_WAIT = 0, HK_OK = 1, HK_UNSUPPORTED = 2, HK_ERROR = 3 };
enum { HK_D3D11 = 1 };
// The shared textures are used in turn. The game never waits for Clipper: a texture that's being read (busy) or whose last picture isn't
// finished is passed over, and if none is left the frame isn't taken. Clipper reads a picture only once the graphics card has finished it
// (fence), so it's never torn and never an older one. (HK_RING: the most; ring: how many this picture size gets.)
enum { HK_RING = 8 };
#pragma pack(push, 8)
struct Hook48Frame { volatile int64_t slot; int64_t qpc; uint64_t fence; volatile long busy; uint32_t pad; };   // the recorded frame it's for, when it was shown, the fence's value once it's finished; Clipper is reading it
struct Hook48Hdr {
    uint32_t magic, ver;
    // engine -> DLL
    volatile long active;      // frames wanted now (the game is in front, Game Capture chosen)
    volatile long quit;        // unhook and unload
    uint32_t enginePid;        // the DLL unhooks itself when this process ends
    uint32_t maxFps;           // the recording's frame rate: one frame handed over for each of its frames
    // DLL -> engine
    volatile long dllAlive;    // the DLL's hooks are in
    volatile long status;      // HK_*
    char msg[120];
    volatile long seq;         // +1 per frame handed over
    volatile long writes;      // +1 as each frame's write begins
    uint32_t kind;             // HK_D3D11
    uint32_t w, h, fmt;        // fmt: DXGI_FORMAT of the shared textures
    uint32_t cur;              // the texture holding the newest frame
    uint32_t pxGen;
    uint64_t handle[HK_RING];  // the shared textures
    int64_t qpc;               // when the newest frame was presented
    uint32_t winW, winH;       // the game window's client size (for the pointer)
    // ---- 3 (1.8)
    int64_t t0;                // engine: when the recording's first frame is
    uint32_t flags;            // (free)
    uint32_t wnd;              // engine: the window in front (window handles have 32 meaningful bits): a second window's frames aren't taken
    volatile long gen;         // DLL: +1 when the textures were made afresh. Windows gives a handle's number out again: without this, Clipper
                               // went on reading textures that were gone after the game changed its size
    uint32_t ring;             // DLL: how many textures
    uint32_t nt;               // DLL: their handles belong to the game's process (Direct3D 12's): copied over before they're opened
    uint32_t flip;             // DLL: rows bottom-up (OpenGL's own order, not turned over in the game)
    uint64_t fenceHandle;      // DLL: the fence, a handle of the game's process; 0: none
    Hook48Frame f[HK_RING];
    volatile long taken;       // DLL: frames handed over, and the time the game's thread spent on them (1/10 us each, all together)
    volatile int64_t spent;
    volatile long missed;      // DLL: frames not taken because no texture was free
    volatile int64_t at;       // engine: the recorded frame it's at. Frames for later ones haven't been looked at yet: written over only if there's no other texture
};
#pragma pack(pop)
