package main

import (
	"encoding/json"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"syscall"
	"unsafe"
)

var windowProcess = user32.NewProc("GetWindowThreadProcessId")
var queryPath = kernel32.NewProc("QueryFullProcessImageNameW")
var openGame = kernel32.NewProc("OpenProcess")
var diskFree = kernel32.NewProc("GetDiskFreeSpaceExW")
var exitCode48 = kernel32.NewProc("GetExitCodeProcess")

var pSetWinEventHook488 = user32.NewProc("SetWinEventHook")
var pGetClassName488 = user32.NewProc("GetClassNameW")
var fgHookFn488 func()
var fgHookCB488 = syscall.NewCallback(func(hook, event, hwnd, obj, child, thread, at uintptr) uintptr {
	if fgHookFn488 != nil {
		fgHookFn488()
	}
	return 0
})

// fgHook488 (1.48): f runs the moment another window comes to the front (EVENT_SYSTEM_FOREGROUND, delivered through this
// thread's message loop) - a game's settings apply at once instead of at the next poll
func fgHook488(f func()) { // (nil: no longer)
	fgHookFn488 = f
	if fgHook != 0 {
		user32.NewProc("UnhookWinEvent").Call(fgHook)
		fgHook = 0
	}
	if f != nil {
		fgHook, _, _ = pSetWinEventHook488.Call(3, 3, 0, fgHookCB488, 0, 0, 0) // WINEVENT_OUTOFCONTEXT
	}
}

var fgHook uintptr

func init() {
	runningGames48 = func(names map[string]bool) map[uint32]string {
		out := map[uint32]string{}
		if len(names) == 0 {
			return out
		}
		snap, err := syscall.CreateToolhelp32Snapshot(syscall.TH32CS_SNAPPROCESS, 0)
		if err != nil {
			return out
		}
		defer syscall.CloseHandle(snap)
		var pe syscall.ProcessEntry32
		pe.Size = uint32(unsafe.Sizeof(pe))
		for err = syscall.Process32First(snap, &pe); err == nil; err = syscall.Process32Next(snap, &pe) {
			if !lowName48(names, pe.ExeFile[:]) {
				continue
			}
			exe := syscall.UTF16ToString(pe.ExeFile[:])
			out[pe.ProcessID] = exe // (a protected game won't tell its path: its program's name finds its profile)
			h, _, _ := openGame.Call(0x1000, 0, uintptr(pe.ProcessID))
			if h == 0 {
				continue
			}
			var buf [1024]uint16
			n := uint32(len(buf))
			if ok, _, _ := queryPath.Call(h, 0, uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&n))); ok != 0 {
				out[pe.ProcessID] = syscall.UTF16ToString(buf[:n])
			}
			syscall.CloseHandle(syscall.Handle(h))
		}
		return out
	}
	procFacts18 = procFacts18w
	foregroundPID48 = func() uint32 {
		hwnd, _, _ := pGetForeground2.Call()
		if hwnd == 0 {
			return 0
		}
		var id uint32
		windowProcess.Call(hwnd, uintptr(unsafe.Pointer(&id)))
		return id
	}
	processAlive48 = func(pid uint32) bool {
		h, _, err := openGame.Call(0x1000, 0, uintptr(pid)) // PROCESS_QUERY_LIMITED_INFORMATION
		if h == 0 {
			// 1.48: a protected game (anti-cheat) refuses even this - it's running all the same. Taking that as closed
			// dropped the game's lock while it ran: capture switched settings, and clips were joined in the work folder.
			return err == syscall.ERROR_ACCESS_DENIED
		}
		defer syscall.CloseHandle(syscall.Handle(h))
		var code uint32
		r, _, _ := exitCode48.Call(h, uintptr(unsafe.Pointer(&code)))
		return r != 0 && code == 259 // STILL_ACTIVE
	}
	chooseGameFile = pickLocal
	foregroundPath = func() string {
		hwnd, _, _ := pGetForeground2.Call()
		// 1.48: a clip is made for whatever is in front when it's saved - Clipper's own window or the taskbar (a clip saved
		// by clicking, tabbed out) is the desktop; only the instant between two windows (none in front) keeps the last one
		if hwnd == 0 {
			return fgKeep488
		}
		if theWin != nil && hwnd == theWin.hwnd {
			return ""
		}
		var cls [64]uint16 // the alt-tab switcher and the like, in front for an instant: the last one stays
		if n, _, _ := pGetClassName488.Call(hwnd, uintptr(unsafe.Pointer(&cls[0])), 64); n > 0 {
			switch syscall.UTF16ToString(cls[:n]) {
			case "MultitaskingViewFrame", "XamlExplorerHostIslandWindow", "ForegroundStaging", "TaskSwitcherWnd", "TaskSwitcherOverlayWnd":
				return fgKeep488
			}
		}
		var id uint32
		windowProcess.Call(hwnd, uintptr(unsafe.Pointer(&id)))
		if id == 0 {
			return ""
		}
		if id == uint32(os.Getpid()) {
			return ""
		}
		h, _, _ := openGame.Call(0x1000, 0, uintptr(id))
		if h == 0 {
			return ""
		}
		defer syscall.CloseHandle(syscall.Handle(h))
		var buf [1024]uint16
		n := uint32(len(buf))
		if ok, _, _ := queryPath.Call(h, 0, uintptr(unsafe.Pointer(&buf[0])), uintptr(unsafe.Pointer(&n))); ok == 0 {
			return ""
		}
		return syscall.UTF16ToString(buf[:n])
	}
	spaceLeft = func(dir string) int64 {
		for ; dir != ""; dir = filepath.Dir(dir) {
			p, err := syscall.UTF16PtrFromString(dir)
			if err != nil {
				return -1
			}
			var free uint64
			if ok, _, _ := diskFree.Call(uintptr(unsafe.Pointer(p)), uintptr(unsafe.Pointer(&free)), 0, 0); ok != 0 {
				return int64(free)
			}
			if filepath.Dir(dir) == dir {
				break
			}
		}
		return -1
	}
	scanLibrary = scanWindowsGames
}

var manifestKV = regexp.MustCompile("(?im)\"(path|installdir|name)\"\\s+\"([^\"]+)\"")

func smallManifest(path string) []byte {
	if f, err := os.Stat(path); err == nil && f.Mode().IsRegular() && f.Size() < 4<<20 {
		b, _ := os.ReadFile(path)
		return b
	}
	return nil
}
func robloxGames48() []gameProfile {
	var out []gameProfile
	for _, base := range []string{os.Getenv("LOCALAPPDATA"), os.Getenv("ProgramFiles"), os.Getenv("ProgramFiles(x86)")} {
		if !filepath.IsAbs(base) {
			continue
		}
		root := filepath.Join(base, "Roblox", "Versions")
		entries, _ := os.ReadDir(root)
		var latest int64
		var path string
		for _, d := range entries {
			if !d.IsDir() {
				continue
			}
			exe := filepath.Join(root, d.Name(), "RobloxPlayerBeta.exe")
			if f, e := os.Stat(exe); e == nil && f.Mode().IsRegular() && (path == "" || f.ModTime().UnixNano() > latest) {
				latest = f.ModTime().UnixNano()
				path = exe
			}
		}
		if path != "" {
			out = append(out, gameProfile{Match: path, Folder: "Roblox"})
		}
	}
	return out
}

func scanWindowsGames() []gameProfile {
	out := robloxGames48()
	add := func(path, name string) {
		if !filepath.IsAbs(path) || name == "" {
			return
		}
		path = filepath.Clean(path)
		if fi, err := os.Stat(path); err != nil || !fi.IsDir() {
			return
		}
		out = append(out, gameProfile{Match: path, Folder: safeGameName(name), Tree: true})
	}
	steam := filepath.Join(os.Getenv("ProgramFiles(x86)"), "Steam")
	var k syscall.Handle
	if syscall.RegOpenKeyEx(syscall.HKEY_CURRENT_USER, syscall.StringToUTF16Ptr("Software\\Valve\\Steam"), 0, syscall.KEY_READ, &k) == nil {
		var buf [1024]uint16
		n := uint32(len(buf) * 2)
		if syscall.RegQueryValueEx(k, syscall.StringToUTF16Ptr("SteamPath"), nil, nil, (*byte)(unsafe.Pointer(&buf[0])), &n) == nil {
			steam = syscall.UTF16ToString(buf[:])
		}
		syscall.RegCloseKey(k)
	}
	roots := map[string]bool{filepath.Clean(steam): true}
	for _, kv := range manifestKV.FindAllSubmatch(smallManifest(filepath.Join(steam, "steamapps", "libraryfolders.vdf")), -1) {
		if string(kv[1]) == "path" {
			roots[filepath.Clean(strings.ReplaceAll(string(kv[2]), "\\\\", "\\"))] = true
		}
	}
	for root := range roots {
		files, _ := filepath.Glob(filepath.Join(root, "steamapps", "appmanifest_*.acf"))
		for _, file := range files {
			v := map[string]string{}
			for _, kv := range manifestKV.FindAllSubmatch(smallManifest(file), -1) {
				v[string(kv[1])] = string(kv[2])
			}
			if filepath.IsLocal(v["installdir"]) && v["installdir"] != "." {
				add(filepath.Join(root, "steamapps", "common", v["installdir"]), v["name"])
			}
		}
	}
	epic, _ := filepath.Glob(filepath.Join(os.Getenv("ProgramData"), "Epic", "EpicGamesLauncher", "Data", "Manifests", "*.item"))
	for _, file := range epic {
		var v struct{ DisplayName, InstallLocation, LaunchExecutable string }
		if json.Unmarshal(smallManifest(file), &v) == nil && v.LaunchExecutable != "" {
			add(v.InstallLocation, v.DisplayName)
		}
	}
	for _, root := range []string{filepath.Join(os.Getenv("ProgramFiles"), "EA Games"), filepath.Join(os.Getenv("ProgramFiles(x86)"), "Ubisoft", "Ubisoft Game Launcher", "games"), filepath.Join(os.Getenv("SystemDrive")+"\\", "Riot Games"), filepath.Join(os.Getenv("SystemDrive")+"\\", "XboxGames")} {
		dirs, _ := os.ReadDir(root)
		for _, d := range dirs {
			if d.IsDir() && d.Name() != "Riot Client" && !strings.HasPrefix(d.Name(), ".") {
				add(filepath.Join(root, d.Name()), d.Name())
			}
		}
	}
	return out
}

// lowName48: is this file name (any case) in names? Asked for every running program, so without making a string of each
func lowName48(names map[string]bool, w []uint16) bool {
	var b [260]byte
	for i, c := range w {
		switch {
		case c == 0:
			return names[string(b[:i])]
		case c >= 0x80 || i >= len(b):
			return names[strings.ToLower(syscall.UTF16ToString(w))]
		case c >= 'A' && c <= 'Z':
			c += 'a' - 'A'
		}
		b[i] = byte(c)
	}
	return false
}
