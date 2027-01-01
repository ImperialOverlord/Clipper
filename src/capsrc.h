// How the screen is read, moment by moment.
//
// Windows has two ways to read a screen, and each has a place where it must not be used:
//  - Graphics Capture keeps every update with its time, but while ANY of its sessions is open, Windows draws the pointer itself instead of
//    leaving it to the graphics card. A game whose driver owns the screen (exclusive fullscreen) isn't drawn by Windows at all: its picture
//    stops coming, and the pointer - which now only Windows would draw - is gone from the player's own screen.
//  - Desktop Duplication leaves the pointer to the graphics card and reads such a screen too. From Windows 11 24H2 on, with two or more
//    screens side by side, it loses a screen that a driver owns again and again, with hardly a picture in between.
// So: no Graphics Capture session while the program in front fills its screen, whichever screen that is (CapPolicy); and where Desktop
// Duplication can't read the owned screen either, the game's window is made one pixel taller (FullFix) - the driver then lets go of the
// screen, and Windows still treats the game as fullscreen.
//
// Everything that decides is plain arithmetic on what was seen (no Windows calls), so it can be checked without a game.
#pragma once
#include <algorithm>
#include <cstdint>
#include <vector>

struct CapPolicy {
    int64_t f = 1;                                                      // clock ticks a second
    bool wgc = true;                                                    // Graphics Capture is the chosen method (and runs here)
    // ---- what the last look saw
    bool full = false, owned = false;                                   // the program in front fills its screen; a driver owns that screen
    int64_t fullAt = INT64_MIN / 2;                                     // when it last did
    int64_t dupUntil = 0, dupNotUntil = 0;                              // Desktop Duplication until then (Graphics Capture had gone quiet) / not before then (it can't be had)
    void see(int64_t now, bool fills, bool own) { full = fills || own; owned = own; if (full) fullAt = now; }
    // Desktop Duplication now? (Back to Graphics Capture a second after the last fullscreen moment: tabbing in and out changes nothing over.)
    bool dup(int64_t now) const {
        if (!wgc || owned) return true;                                 // (nothing else reads an owned screen, and the pointer would go)
        if (now < dupNotUntil) return false;
        return full || now - fullAt < f || now < dupUntil;
    }
    // ---- Desktop Duplication's own ups and downs
    int lost = 0; int64_t lostAt = 0, next = 0, failAt = 0;             // losses in a row without a picture; the first of them; the next try; since when it can't be opened
    int tries = 0;
    void picture() { lost = 0; tries = 0; failAt = 0; }
    void loss(int64_t now) { if (!lost++) lostAt = now; retry(now); }   // (a mode change, a fullscreen switch, a lock screen)
    void opened() { failAt = 0; }
    void failed(int64_t now) { if (!failAt) failAt = now; retry(now); }
    // at once, then a little later each time, up to ten times a second: a screen changing its mode is back within a few tries
    void retry(int64_t now) { next = now + (tries ? std::min<int64_t>(f / 10, (f / 250) << std::min(tries, 6)) : 0); tries++; }
    bool may(int64_t now) const { return now >= next; }
    // it comes back and is gone again, over and over: this screen can't be read as it is
    bool stuck(int64_t now) const { return lost >= 4 && now - lostAt > f * 2 / 5; }
};

// A source that has gone quiet: a still picture - or one that stopped. Told apart by what else is known, never by looking at the pixels:
// the player is at the controls, and a source that is opened afresh starts with the picture as it is.
struct QuietWatch {
    int64_t f = 1, heard = 0, every = 0; int n = 0;
    void start(int64_t freq, int64_t now) { f = freq; heard = now; every = 2 * f; n = 0; }
    void sound(int64_t now) { heard = now; if (++n > 2) every = 2 * f; }
    // time to open it afresh? inputAgo: ticks since the last key press or mouse movement. In fullscreen a second is long; on the desktop a
    // still screen is common, so it's asked less and less often there
    bool ask(int64_t now, int64_t inputAgo, bool fullscreen) {
        if (inputAgo > f * 3 / 2 || now - heard <= (fullscreen ? std::min(every, f * 3 / 2) : every)) return false;
        heard = now; n = 0; every = std::min(every * 2, 60 * f); return true;
    }
};

// Where a window can grow by one pixel without anything showing on another screen.
struct CapBox { int l = 0, t = 0, r = 0, b = 0; bool operator==(const CapBox& o) const { return l == o.l && t == o.t && r == o.r && b == o.b; } };
static inline bool capGrow(const CapBox& win, const CapBox& mon, const std::vector<CapBox>& all, CapBox& out) {
    if (!(win == mon)) return false;                                    // (only a window that is exactly its screen: anything else isn't owned for its size)
    auto free = [&](const CapBox& s) { for (const auto& m : all) if (s.l < m.r && s.r > m.l && s.t < m.b && s.b > m.t) return false; return true; };
    const CapBox side[4] = {{win.l, win.b, win.r, win.b + 1}, {win.l, win.t - 1, win.r, win.t}, {win.r, win.t, win.r + 1, win.b}, {win.l - 1, win.t, win.l, win.b}};   // below, above, right, left
    for (const auto& s : side) if (free(s)) { out = {std::min(win.l, s.l), std::min(win.t, s.t), std::max(win.r, s.r), std::max(win.b, s.b)}; return true; }
    return false;
}
// One game's window made a pixel taller, for as long as it helps. A game that puts itself back is left alone after the third time, and one
// that it doesn't help gets its size back.
struct FullFix {
    int64_t f = 1; uint64_t win = 0; CapBox was, big; int64_t at = 0; int refused = 0; bool on = false, given = false; uint64_t never = 0;
    enum Do { Nothing, Grow, Restore };
    // stuck: the screen can't be read; box: the window now; pic: a picture came since the last look
    Do step(int64_t now, uint64_t w, const CapBox& box, const CapBox& mon, const std::vector<CapBox>& all, bool stuck, bool pic) {
        if (on && w != win) { on = given = false; }                     // (another window in front: the last one keeps what it has until capture ends - see list)
        if (!on) {
            if (!stuck || !w || w == never) return Nothing;
            if (w != win) refused = 0;
            CapBox b; if (!capGrow(box, mon, all, b)) return Nothing;
            win = w; was = box; big = b; at = now; on = true; given = false; return Grow;
        }
        if (box == big) {
            if (pic) given = true;
            if (!given && now - at > 3 * f) { on = false; never = win; return Restore; }   // (it didn't help)
            return Nothing;
        }
        if (now - at < f / 2) return Nothing;                           // (asked for a moment ago)
        on = false;
        if (now - at > 3 * f) refused = 0;                              // (it had been fine with it: tabbed out and in, or its own settings)
        else if (box == was && ++refused >= 3) never = win;             // (it wants its own size: so be it)
        return Nothing;
    }
};

// Which frames a game hands over (hook48.dll): one for each frame of the recording and no more, told by the recording's own clock - so none is
// taken twice and none is missed between two clocks that drift against each other.
struct SlotPick {
    int64_t last = -1, lastT = INT64_MIN / 2;                           // the recorded frame the last one was for, and when it came
    // the recorded frame this one is for; -1: not needed. t: now, t0: the recording's start
    int64_t need(int64_t t, int64_t t0, int64_t fps, int64_t freq) const {
        const int64_t d = t - t0; if (d < 0 || fps <= 0) return -1;
        const int64_t at = d / freq * fps + d % freq * fps / freq;      // (in two parts: weeks of ticks times 1000 fps still fit)
        if (at + 8 < last || at > last + 64 * fps) return at;           // (another recording's clock)
        // a game at the recording's own rate: its frames can sit right on the borders, and one that comes a moment before its border still gets
        // the place after it (only then: otherwise every frame from there on would be filed one early)
        const int64_t k = at == last && d % freq * fps % freq * 4 >= freq * 3 && (t - lastT) * fps * 4 >= freq * 3 ? at + 1 : at;
        return k > last ? k : -1;
    }
    int64_t take(int64_t t, int64_t t0, int64_t fps, int64_t freq) { const int64_t k = need(t, t0, fps, freq); if (k >= 0) { last = k; lastT = t; } return k; }
};
