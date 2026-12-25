// 1.48 Game Capture (hook): what the engine and hook48.dll (loaded into the game) share.
// "Local\Clipper48Hook_<game pid>": this header, made by the engine before it loads the DLL into the game.
// "Local\Clipper48HookPx_<game pid>_<pxGen>": OpenGL frames, made by the DLL (HK_RING w*h*4 BGRA buffers, top row first).
#pragma once
#include <stdint.h>
#define HOOK48_MAGIC 0x48434C50u   // "PLCH"
#define HOOK48_VER 2
enum { HK_WAIT = 0, HK_OK = 1, HK_UNSUPPORTED = 2, HK_ERROR = 3 };
enum { HK_D3D11 = 1, HK_GL = 2 };
// The shared textures are used in turn. Nothing locks them (a lock would let Clipper hold up the game), so a picture is safe to read
// only until the game comes round to it again: with two that was one frame - under 3 ms at 360 fps, less than a busy card takes to
// start Clipper's copy, and then the top of a recorded picture was from a later frame than its bottom. Four: three frames.
enum { HK_RING = 4 };
#pragma pack(push, 8)
struct Hook48Hdr {
    uint32_t magic, ver;
    // engine -> DLL
    volatile long active;      // frames wanted now (the game is in front, Game Capture chosen)
    volatile long quit;        // unhook and unload
    uint32_t enginePid;        // the DLL unhooks itself when this process ends
    uint32_t maxFps;           // frames handed over at most this often
    // DLL -> engine
    volatile long dllAlive;    // the DLL's hooks are in
    volatile long status;      // HK_*
    char msg[120];
    volatile long seq;         // +1 per frame handed over
    volatile long writes;      // +1 as each frame's write begins (a reader that saw this move twice read a torn frame)
    uint32_t kind;             // HK_D3D11 | HK_GL
    uint32_t w, h, fmt;        // fmt: DXGI_FORMAT of the shared textures (D3D11), 87 (B8G8R8A8) for OpenGL
    uint32_t cur;              // the buffer / texture holding the newest frame
    uint32_t pxGen;            // OpenGL: the pixel mapping's generation (in its name)
    uint64_t handle[HK_RING];  // D3D11: the shared textures (legacy shared handles)
    int64_t qpc;               // when the newest frame was presented
    uint32_t winW, winH;       // the game window's client size (for the pointer)
};
#pragma pack(pop)
