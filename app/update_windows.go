//go:build windows

package main

import (
	"encoding/json"
	"fmt"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

// ---- Settings > Check for updates: the newest release's .exe from GitHub. Already the same file: "up to date". Else it's
// downloaded next to this one, Clipper closes (the engine saves anything in flight first), the new one opens, and the old one
// is deleted if you said so. No version numbers: the release's file itself is compared with this one (SHA-256).
const updRepo = "ImperialOverlord/Clipper"

var (
	updBusy atomic.Bool
	updMu   sync.Mutex
	updText string
)

func updMsg() string { updMu.Lock(); defer updMu.Unlock(); return updText }

func setUpd(u *UI, s string) {
	updMu.Lock()
	updText = s
	updMu.Unlock()
	if u.eng != nil && u.eng.wake != nil {
		u.eng.wake()
	}
}

func unusedUpdatePath(path, tag string) string {
	stem := strings.TrimSuffix(path, filepath.Ext(path))
	for n := 1; ; n++ {
		label := tag
		if n > 1 {
			label += fmt.Sprintf(" %d", n)
		}
		candidate := stem + " (" + label + ").exe"
		if _, err := os.Lstat(candidate); err != nil {
			return candidate
		}
	}
}

func psQuote(s string) string { return "'" + strings.ReplaceAll(s, "'", "''") + "'" }

func checkUpdate(u *UI)        { runUpdate(u, false) }
func startupUpdateCheck(u *UI) { time.Sleep(4 * time.Second); runUpdate(u, true) }
func runUpdate(u *UI, startup bool) {
	if !updBusy.CompareAndSwap(false, true) {
		if startup {
			u.startupDone.Store(true)
		}
		return
	}
	job48("update", func() {
		defer func() {
			if startup {
				u.startupDone.Store(true)
			}
			updBusy.Store(false)
			if u.eng.wake != nil {
				u.eng.wake()
			}
		}()
		fail := func(f string, a ...any) { setUpd(u, "Update: "+fmt.Sprintf(f, a...)) }
		setUpd(u, "Checking for the newest release...")
		self, err := os.Executable()
		if err == nil {
			if p, e := filepath.EvalSymlinks(self); e == nil {
				self = p
			}
		}
		if err != nil {
			fail("can't find Clipper's own file (%v).", err)
			return
		}
		cli := &http.Client{Timeout: 30 * time.Second}
		req, _ := http.NewRequest("GET", "https://api.github.com/repos/"+updRepo+"/releases/latest", nil)
		req.Header.Set("Accept", "application/vnd.github+json")
		req.Header.Set("User-Agent", "Clipper-updater")
		resp, err := cli.Do(req)
		if err != nil {
			fail("couldn't reach GitHub (%v).", err)
			return
		}
		var rel ghRelease
		err = json.NewDecoder(resp.Body).Decode(&rel)
		resp.Body.Close()
		if resp.StatusCode != 200 || err != nil {
			fail("GitHub answered %d - no release found.", resp.StatusCode)
			return
		}
		ai := -1
		for i, a := range rel.Assets { // the release's .exe (one named like Clipper first)
			if strings.HasSuffix(strings.ToLower(a.Name), ".exe") && (ai < 0 || strings.Contains(strings.ToLower(a.Name), "clipper")) {
				ai = i
			}
		}
		if ai < 0 {
			fail("the newest release has no .exe.")
			return
		}
		as := rel.Assets[ai]
		relName := rel.Name
		if relName == "" {
			relName = rel.TagName
		}
		if olderRelease(rel.TagName, appVersion) || olderRelease(relName, appVersion) {
			setUpd(u, "Clipper is up to date ("+appVersion+").")
			return
		}
		cur, err := fileSHA(self)
		if err != nil {
			fail("can't read Clipper's own file (%v).", err)
			return
		}
		if d := strings.TrimPrefix(strings.ToLower(as.Digest), "sha256:"); d != "" && d == cur {
			setUpd(u, "Clipper is up to date ("+relName+").")
			return
		}
		if startup && as.Digest == "" {
			if st, err := os.Stat(self); err != nil || as.Size <= 0 || st.Size() == as.Size {
				return
			}
		}
		if !u.askUpdate(question{id: "update", title: "Update Clipper?", body: uReleaseLabel(relName) + " is available on GitHub. Clipper will download it and restart. Your theme and Liquid Glass settings will carry over.", no: "Not now", yes: "Download update"}) {
			setUpd(u, "Update postponed.")
			return
		}
		if filepath.Base(as.Name) != as.Name || !filepath.IsLocal(as.Name) {
			fail("invalid release filename")
			return
		}
		// download next to this file (same drive: the swap is a rename), checking it arrived whole
		dir := filepath.Dir(self)
		part := filepath.Join(dir, ".clipper-update.part")
		os.Remove(part)
		var last time.Time
		sum, err := fetchFile(&http.Client{}, as.URL, part, as.Size, time.Minute, 2*time.Second, func(got, size int64) {
			if size > 0 && time.Since(last) > 200*time.Millisecond {
				last = time.Now()
				setUpd(u, fmt.Sprintf("Downloading %s... %d%%", relName, got*100/size))
			}
		})
		if err != nil {
			fail("the download failed (%v).", err)
			return
		}
		if st, err := os.Stat(part); err != nil || st.Size() < 1<<20 {
			os.Remove(part)
			fail("that release's file isn't Clipper.")
			return
		}
		if d := strings.TrimPrefix(strings.ToLower(as.Digest), "sha256:"); d != "" && d != sum {
			os.Remove(part)
			fail("the download doesn't match the release's checksum - not used.")
			return
		}
		if sum == cur {
			os.Remove(part)
			setUpd(u, "Clipper is up to date ("+relName+").")
			return
		}
		// put it in place: the release's file name; if that's this very file, this one is renamed out of the way first
		// (a running .exe can be renamed, not overwritten)
		target := filepath.Join(dir, as.Name)
		old := self
		if strings.EqualFold(target, self) {
			old = unusedUpdatePath(self, "old")
			if err := os.Rename(self, old); err != nil {
				os.Remove(part)
				fail("can't replace Clipper.exe (%v).", err)
				return
			}
		} else if _, e := os.Stat(target); e == nil {
			target = unusedUpdatePath(target, "new")
		}
		if err = os.Rename(part, target); err != nil {
			if old != self {
				os.Rename(old, self) // put the old one back
			}
			os.Remove(part)
			fail("can't place the new version (%v).", err)
			return
		}
		del := u.askUpdate(question{id: "old", title: "Delete the old version?", body: filepath.Base(target) + " is ready. Clipper will restart either way.\nOld file: " + filepath.Base(old), no: "Keep old file", yes: "Delete old file"})
		// once this Clipper has fully closed: open the new one, then (if asked) delete the old one
		ps := "Wait-Process -Id " + fmt.Sprint(os.Getpid()) + " -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 400; $new = Start-Process -PassThru -ErrorAction Stop -FilePath " + psQuote(target)
		if del {
			ps += "; Start-Sleep -Seconds 2; if (!$new.HasExited) { Remove-Item -LiteralPath " + psQuote(old) + " -Force -ErrorAction SilentlyContinue }"
		}
		cmd := exec.Command("powershell.exe", "-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-Command", ps)
		cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000} // CREATE_NO_WINDOW
		if err := cmd.Start(); err != nil {
			fail("couldn't start the new version (%v) - it's at %s.", err, target)
			return
		}
		setUpd(u, "Closing to open the new version...")
		if w := theWin; w != nil {
			trayRemove(w.hwnd)
			pShowWindow.Call(w.hwnd, 0)
		}
		u.eng.quit.Store(true)
		u.eng.Send("quit")
		for i := 0; i < 1200 && u.eng.running(); i++ { // (the engine saves anything in flight first)
			time.Sleep(50 * time.Millisecond)
		}
		shutdownWeb48()
		killHelpers48()
		os.Exit(0)
	})
}

func uReleaseLabel(s string) string {
	if s = strings.Join(strings.Fields(s), " "); s == "" || len(s) > 80 {
		return "A new Clipper release"
	}
	return s
}

var (
	pKnownFolder   = shell32.NewProc("SHGetKnownFolderPath")
	pCoTaskMemFree = syscall.NewLazyDLL("ole32.dll").NewProc("CoTaskMemFree")
)

// downloads18: the Downloads folder, wherever it is
func downloads18() string {
	id := syscall.GUID{Data1: 0x374DE290, Data2: 0x123F, Data3: 0x4565, Data4: [8]byte{0x91, 0x64, 0x39, 0xC4, 0x92, 0x5E, 0x46, 0x7B}}
	var p *uint16
	r, _, _ := pKnownFolder.Call(uintptr(unsafe.Pointer(&id)), 0, 0, uintptr(unsafe.Pointer(&p)))
	if p != nil {
		defer pCoTaskMemFree.Call(uintptr(unsafe.Pointer(p)))
	}
	if r == 0 && p != nil {
		if d := syscall.UTF16ToString(unsafe.Slice(p, wlen18(p))); d != "" {
			return d
		}
	}
	home, _ := os.UserHomeDir()
	return filepath.Join(home, "Downloads")
}

func wlen18(p *uint16) int {
	n := 0
	for q := p; *q != 0; q = (*uint16)(unsafe.Add(unsafe.Pointer(q), 2)) {
		n++
	}
	return n
}
