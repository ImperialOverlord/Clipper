//go:build windows

package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"fmt"
	"io"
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

type ghRelease struct {
	TagName string `json:"tag_name"`
	Name    string `json:"name"`
	Assets  []struct {
		Name   string `json:"name"`
		URL    string `json:"browser_download_url"`
		Size   int64  `json:"size"`
		Digest string `json:"digest"` // "sha256:..." (GitHub fills it for newer uploads)
	} `json:"assets"`
}

func fileSHA(p string) (string, error) {
	f, err := os.Open(p)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func askYesNo(text string) bool {
	const mbYesNo, mbIconQ, mbTopmost, mbSetFg = 0x4, 0x20, 0x40000, 0x10000
	r, _, _ := pMessageBoxW.Call(0, uintptr(unsafe.Pointer(u16(text))), uintptr(unsafe.Pointer(u16("Clipper update"))), mbYesNo|mbIconQ|mbTopmost|mbSetFg)
	return r == 6 // IDYES
}

func psQuote(s string) string { return "'" + strings.ReplaceAll(s, "'", "''") + "'" }

func checkUpdate(u *UI) {
	if !updBusy.CompareAndSwap(false, true) {
		return
	}
	go func() {
		defer updBusy.Store(false)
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
		cur, err := fileSHA(self)
		if err != nil {
			fail("can't read Clipper's own file (%v).", err)
			return
		}
		if d := strings.TrimPrefix(strings.ToLower(as.Digest), "sha256:"); d != "" && d == cur {
			setUpd(u, "Clipper is up to date ("+relName+").")
			return
		}
		// download next to this file (same drive: the swap is a rename), checking it arrived whole
		dir := filepath.Dir(self)
		part := filepath.Join(dir, ".clipper-update.part")
		os.Remove(part)
		dl := &http.Client{Timeout: 15 * time.Minute}
		req2, _ := http.NewRequest("GET", as.URL, nil)
		req2.Header.Set("User-Agent", "Clipper-updater")
		r2, err := dl.Do(req2)
		if err != nil {
			fail("download failed (%v).", err)
			return
		}
		defer r2.Body.Close()
		if r2.StatusCode != 200 {
			fail("download failed (HTTP %d).", r2.StatusCode)
			return
		}
		f, err := os.Create(part)
		if err != nil {
			fail("can't write in %s (%v).", dir, err)
			return
		}
		total := as.Size
		if total <= 0 {
			total = r2.ContentLength
		}
		var got int64
		buf := make([]byte, 1<<20)
		last := time.Time{}
		h := sha256.New()
		for {
			n, rerr := r2.Body.Read(buf)
			if n > 0 {
				if _, werr := f.Write(buf[:n]); werr != nil {
					f.Close()
					os.Remove(part)
					fail("writing the download failed (%v).", werr)
					return
				}
				h.Write(buf[:n])
				got += int64(n)
				if time.Since(last) > 200*time.Millisecond && total > 0 {
					last = time.Now()
					setUpd(u, fmt.Sprintf("Downloading %s... %d%%", relName, got*100/total))
				}
			}
			if rerr == io.EOF {
				break
			}
			if rerr != nil {
				f.Close()
				os.Remove(part)
				fail("download interrupted (%v).", rerr)
				return
			}
		}
		if err := f.Close(); err != nil {
			os.Remove(part)
			fail("saving the download failed (%v).", err)
			return
		}
		sum := hex.EncodeToString(h.Sum(nil))
		if (total > 0 && got != total) || got < 1<<20 {
			os.Remove(part)
			fail("the download came out incomplete (%d of %d bytes).", got, total)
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
			old = strings.TrimSuffix(self, filepath.Ext(self)) + " (old).exe"
			os.Remove(old)
			if err := os.Rename(self, old); err != nil {
				os.Remove(part)
				fail("can't replace Clipper.exe (%v).", err)
				return
			}
		} else if _, e := os.Stat(target); e == nil {
			target = strings.TrimSuffix(target, filepath.Ext(target)) + " (new).exe"
			os.Remove(target)
		}
		if err := os.Rename(part, target); err != nil {
			if old != self {
				os.Rename(old, self) // put the old one back
			}
			os.Remove(part)
			fail("can't place the new version (%v).", err)
			return
		}
		del := askYesNo("Clipper " + relName + " is downloaded:\n" + target + "\n\nClipper will close and open the new version.\n\nDelete the old version?\n" + old)
		// once this Clipper has fully closed: open the new one, then (if asked) delete the old one
		ps := "Wait-Process -Id " + fmt.Sprint(os.Getpid()) + " -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 400; Start-Process -FilePath " + psQuote(target)
		if del {
			ps += "; Start-Sleep -Seconds 2; Remove-Item -LiteralPath " + psQuote(old) + " -Force -ErrorAction SilentlyContinue"
		}
		cmd := exec.Command("powershell.exe", "-NoProfile", "-NonInteractive", "-WindowStyle", "Hidden", "-Command", ps)
		cmd.SysProcAttr = &syscall.SysProcAttr{HideWindow: true, CreationFlags: 0x08000000} // CREATE_NO_WINDOW
		if err := cmd.Start(); err != nil {
			fail("couldn't start the new version (%v) - it's at %s.", err, target)
			return
		}
		setUpd(u, "Closing to open the new version...")
		if w := theWin; w != nil {
			w.saveRect()
			trayRemove(w.hwnd)
			pShowWindow.Call(w.hwnd, 0)
		}
		u.eng.quit.Store(true)
		u.eng.Send("quit")
		for i := 0; i < 1200 && u.eng.running(); i++ { // (the engine saves anything in flight first)
			time.Sleep(50 * time.Millisecond)
		}
		os.Exit(0)
	}()
}

// startupUpdateCheck: once each time Clipper opens - a newer release asks whether to update (nothing is downloaded unless yes)
func startupUpdateCheck(u *UI) {
	time.Sleep(4 * time.Second) // (after the window is up and the engine started)
	self, err := os.Executable()
	if err != nil {
		return
	}
	if p, e := filepath.EvalSymlinks(self); e == nil {
		self = p
	}
	cli := &http.Client{Timeout: 15 * time.Second}
	req, _ := http.NewRequest("GET", "https://api.github.com/repos/"+updRepo+"/releases/latest", nil)
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("User-Agent", "Clipper-updater")
	resp, err := cli.Do(req)
	if err != nil {
		return // offline: quietly nothing
	}
	var rel ghRelease
	err = json.NewDecoder(resp.Body).Decode(&rel)
	resp.Body.Close()
	if resp.StatusCode != 200 || err != nil {
		return
	}
	for _, a := range rel.Assets {
		if !strings.HasSuffix(strings.ToLower(a.Name), ".exe") {
			continue
		}
		newer := false
		if d := strings.TrimPrefix(strings.ToLower(a.Digest), "sha256:"); d != "" {
			cur, e := fileSHA(self)
			newer = e == nil && d != cur
		} else if st, e := os.Stat(self); e == nil {
			newer = a.Size > 0 && a.Size != st.Size() // (no checksum on the release: a different size is a different file)
		}
		if newer {
			name := rel.Name
			if name == "" {
				name = rel.TagName
			}
			if askYesNo("A newer Clipper is available (" + name + ").\n\nUpdate now? Clipper downloads it, closes and opens the new version.") {
				checkUpdate(u)
			}
		}
		return
	}
}
