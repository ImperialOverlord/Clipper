// 1.48 Game Capture: per game (op "gamesrc <mode> <pid>"), while that game's window is in front, capture takes only the
// game - mode 1 its window (Windows Graphics Capture, nothing loaded into the game), mode 2 its frames straight from its
// Present / SwapBuffers (hook48.dll, loaded into the game: Direct3D 11 and OpenGL). Out of front: the screen as chosen.
#pragma once
#include "hook48.h"
#include "hook48_dll.h"
#include <aclapi.h>   // hook48_dll[], hook48_dll_len (made at build time from hook48/hook48.cpp)

static std::atomic<int> g_gsMode{0};
static std::atomic<uint32_t> g_gsPid{0};
static std::atomic<int> g_gsActive{0};   // what capture takes now: 0 the screen, 1 the game's window, 2 its hook, 3 the hook loading (shown in the app)

struct HookConn48 {
    HANDLE map = nullptr; Hook48Hdr* hdr = nullptr;
    std::atomic<int> state{0};          // 0 not loaded, 1 loading, 2 loaded, 3 failed
    std::wstring err;
};
static std::mutex g_hookM;
static std::map<uint32_t, std::shared_ptr<HookConn48>> g_hooks;

static std::wstring hookDllPath48() {
    wchar_t b[MAX_PATH]{}; DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH);
    std::wstring d = n && n < MAX_PATH ? std::wstring(b) : std::wstring(L".");
    d += L"\\Clipper"; CreateDirectoryW(d.c_str(), nullptr);
    uint32_t h = 2166136261u; for (unsigned i = 0; i < hook48_dll_len; i++) h = (h ^ hook48_dll[i]) * 16777619u;   // (a new build: a new name - the old may still be loaded in a game)
    wchar_t nm[64]; swprintf(nm, 64, L"\\hook48_%08x.dll", h);
    const std::wstring p = d + nm;
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fa) && fa.nFileSizeLow == hook48_dll_len) return p;
    const std::wstring tmp = p + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return L"";
    DWORD w = 0; const bool ok = WriteFile(f, hook48_dll, hook48_dll_len, &w, nullptr) && w == hook48_dll_len;
    CloseHandle(f);
    if (!ok || !MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp.c_str()); return L""; }
    // (store and sandboxed games run in an app container: they can load the hook only if app packages may read it - as OBS does)
    typedef BOOL(WINAPI * Sid_t)(LPCWSTR, PSID*); typedef DWORD(WINAPI * GetSec_t)(LPCWSTR, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID*, PSID*, PACL*, PACL*, PSECURITY_DESCRIPTOR*);
    typedef DWORD(WINAPI * SetAcl_t)(ULONG, PEXPLICIT_ACCESS_W, PACL, PACL*); typedef DWORD(WINAPI * SetSec_t)(LPWSTR, SE_OBJECT_TYPE, SECURITY_INFORMATION, PSID, PSID, PACL, PACL);
    HMODULE adv = LoadLibraryW(L"advapi32.dll");
    Sid_t toSid = (Sid_t)(void*)GetProcAddress(adv, "ConvertStringSidToSidW"); GetSec_t getSec = (GetSec_t)(void*)GetProcAddress(adv, "GetNamedSecurityInfoW");
    SetAcl_t setAcl = (SetAcl_t)(void*)GetProcAddress(adv, "SetEntriesInAclW"); SetSec_t setSec = (SetSec_t)(void*)GetProcAddress(adv, "SetNamedSecurityInfoW");
    PACL old = nullptr, acl = nullptr; PSECURITY_DESCRIPTOR sd = nullptr; PSID s1 = nullptr, s2 = nullptr;
    if (toSid && getSec && setAcl && setSec && toSid(L"S-1-15-2-1", &s1) && toSid(L"S-1-15-2-2", &s2) &&
        getSec(p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &old, nullptr, &sd) == ERROR_SUCCESS) {
        EXPLICIT_ACCESS_W ea[2]{};
        for (int i = 0; i < 2; i++) { ea[i].grfAccessPermissions = GENERIC_READ | GENERIC_EXECUTE; ea[i].grfAccessMode = GRANT_ACCESS; ea[i].grfInheritance = NO_INHERITANCE;
            ea[i].Trustee.TrusteeForm = TRUSTEE_IS_SID; ea[i].Trustee.TrusteeType = TRUSTEE_IS_WELL_KNOWN_GROUP; ea[i].Trustee.ptstrName = (LPWSTR)(i ? s2 : s1); }
        if (setAcl(2, ea, old, &acl) == ERROR_SUCCESS) setSec((LPWSTR)p.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, acl, nullptr);
    }
    if (acl) LocalFree(acl); if (sd) LocalFree(sd); if (s1) LocalFree(s1); if (s2) LocalFree(s2);
    return p;
}
// load hook48.dll into the game (on its own thread: the capture loop never waits for it)
static std::shared_ptr<HookConn48> hookConn48(uint32_t pid, int fps) {
    std::shared_ptr<HookConn48> c;
    { std::lock_guard<std::mutex> l(g_hookM); auto& e = g_hooks[pid];
        if (!e) {
            e = std::make_shared<HookConn48>();
            for (auto it = g_hooks.begin(); it != g_hooks.end();) {   // (games closed since: their headers go - Windows gives a process number out again, and a crashed game's still said "loaded")
                HANDLE p = it->first == pid || it->second->state.load() == 1 ? nullptr : OpenProcess(SYNCHRONIZE, FALSE, it->first);
                const bool gone = it->first != pid && it->second->state.load() != 1 && (p ? WaitForSingleObject(p, 0) == WAIT_OBJECT_0 : GetLastError() == ERROR_INVALID_PARAMETER);
                if (p) CloseHandle(p);
                if (gone && it->second.use_count() == 1) { if (it->second->hdr) UnmapViewOfFile(it->second->hdr); if (it->second->map) CloseHandle(it->second->map); it = g_hooks.erase(it); } else ++it;
            }
        }
        c = g_hooks[pid]; }
    if (c->hdr) c->hdr->maxFps = (uint32_t)std::max(1, fps);
    int z = 0;
    if (c->hdr && c->hdr->dllAlive == 0 && c->state.load() == 2) c->state = 0;   // (unloaded meanwhile: loaded again)
    if (!c->state.compare_exchange_strong(z, 1)) return c;
    std::thread([c, pid, fps] {
        auto fail = [&](const std::wstring& e) { c->err = e; c->state = 3; fwprintf(stderr, L"Game Capture: %ls\n", e.c_str()); };
        if (!c->map) {
            wchar_t n[64]; swprintf(n, 64, L"Local\\Clipper48Hook_%lu", (unsigned long)pid);
            c->map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(Hook48Hdr), n);
            if (!c->map) return fail(L"couldn't make the shared header");
            c->hdr = (Hook48Hdr*)MapViewOfFile(c->map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Hook48Hdr));
            if (!c->hdr) return fail(L"couldn't map the shared header");
            if (c->hdr->magic == HOOK48_MAGIC && c->hdr->ver != HOOK48_VER) {        // (another version's hook in this game: told to leave - the first fields never move - and the new one goes in)
                c->hdr->active = 0; c->hdr->quit = 1;
                for (int i = 0; i < 100 && c->hdr->dllAlive; i++) Sleep(50);
                if (c->hdr->dllAlive) return fail(L"another version of Clipper is still in this game (restart the game)");
                c->hdr->magic = 0;
            }
            if (c->hdr->magic != HOOK48_MAGIC) { memset((void*)c->hdr, 0, sizeof(Hook48Hdr)); c->hdr->magic = HOOK48_MAGIC; c->hdr->ver = HOOK48_VER; }
        }
        c->hdr->enginePid = GetCurrentProcessId(); c->hdr->maxFps = (uint32_t)std::max(1, fps); c->hdr->quit = 0;
        if (c->hdr->dllAlive) { c->state = 2; return; }               // (still in from before)
        const std::wstring dll = hookDllPath48();
        if (dll.empty()) return fail(L"couldn't write hook48.dll");
        HANDLE p = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ, FALSE, pid);
        if (!p) return fail(fmt(L"the game refused access (error %lu - anti-cheat or running as administrator)", GetLastError()));
        BOOL wow = FALSE; IsWow64Process(p, &wow);
        if (wow) { CloseHandle(p); return fail(L"32-bit games aren't supported"); }
        const SIZE_T bytes = (dll.size() + 1) * sizeof(wchar_t);
        void* mem = VirtualAllocEx(p, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        HANDLE t = nullptr;
        if (mem && WriteProcessMemory(p, mem, dll.c_str(), bytes, nullptr))
            t = CreateRemoteThread(p, nullptr, 0, (LPTHREAD_START_ROUTINE)(void*)GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "LoadLibraryW"), mem, 0, nullptr);
        DWORD code = 0;
        bool done = !t;                                                // (a game still loading can take longer: its thread is reading this memory until then)
        if (t) { done = WaitForSingleObject(t, 15000) == WAIT_OBJECT_0; GetExitCodeThread(t, &code); CloseHandle(t); }
        if (mem && done) VirtualFreeEx(p, mem, 0, MEM_RELEASE);
        CloseHandle(p);
        if (!t) return fail(fmt(L"couldn't load into the game (error %lu)", GetLastError()));
        if (!done) return fail(L"the game took too long to load hook48.dll");
        if (!code) return fail(L"the game didn't load hook48.dll (blocked by anti-cheat or antivirus?)");
        for (int i = 0; i < 40 && !c->hdr->dllAlive; i++) Sleep(50);
        if (!c->hdr->dllAlive) return fail(L"hook48.dll didn't start in the game");
        c->state = 2;
    }).detach();
    return c;
}
// Clipper closing: every hook out of every game (each unhooks itself and unloads)
static void hookQuitAll48() {
    std::lock_guard<std::mutex> l(g_hookM);
    for (auto& e : g_hooks) if (e.second->hdr) { e.second->hdr->active = 0; e.second->hdr->quit = 1; }
}
