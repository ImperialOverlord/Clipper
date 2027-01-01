package main

// Settings: Ultimate Windows Utility, for people who don't get enough fps. Its newest release's .exe is fetched from GitHub into Downloads,
// checked against what the release says it is, and left there: you start it yourself.

import (
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"time"
)

const uwuRepo = "ImperialOverlord/UltimateWindowsUtility"

var uwu struct {
	sync.Mutex
	busy      bool
	part      float64 // how much of it is here (0..1)
	say, path string  // what happened last; the file, once it's here
}

type ghAsset struct {
	Name   string `json:"name"`
	URL    string `json:"browser_download_url"`
	Size   int64  `json:"size"`
	Digest string `json:"digest"` // "sha256:..." (GitHub fills it for newer uploads)
}

type ghRelease struct {
	TagName string    `json:"tag_name"`
	Name    string    `json:"name"`
	Assets  []ghAsset `json:"assets"`
}

var errNotOut18 = errors.New("not out")

// uwuAsset: the release's app among its files: the .exe named like it, never its recovery tool
func uwuAsset(as []ghAsset) (best ghAsset, ok bool) {
	top := 0
	for _, a := range as {
		n := strings.ToLower(a.Name)
		if !strings.HasSuffix(n, ".exe") || strings.Contains(n, "recovery") || strings.ContainsAny(a.Name, `\/:`) || !filepath.IsLocal(a.Name) {
			continue
		}
		plain := strings.NewReplacer(" ", "", "-", "", "_", "", ".", "").Replace(strings.TrimSuffix(n, ".exe"))
		score := 1
		switch {
		case plain == "ultimatewindowsutility":
			score = 3
		case strings.HasPrefix(plain, "ultimatewindowsutility"), strings.HasPrefix(plain, "uwu"):
			score = 2
		}
		if score > top {
			best, top = a, score
		}
	}
	return best, top > 0
}

// getUWU: the newest release's .exe, whole and unchanged, in dir. api and host: GitHub's (a test has its own). had: it was there already
func getUWU(cli *http.Client, api, host, dir string, progress func(float64)) (path string, had bool, err error) {
	req, err := http.NewRequest("GET", api+"/repos/"+uwuRepo+"/releases/latest", nil)
	if err != nil {
		return "", false, err
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("User-Agent", "Clipper-updater")
	res, err := cli.Do(req)
	if err != nil {
		return "", false, errors.New("Couldn't reach GitHub. Check your internet connection.")
	}
	var rel ghRelease
	bad := json.NewDecoder(res.Body).Decode(&rel)
	res.Body.Close()
	switch {
	case res.StatusCode == http.StatusNotFound:
		return "", false, errNotOut18
	case res.StatusCode == http.StatusForbidden || res.StatusCode == http.StatusTooManyRequests:
		return "", false, errors.New("GitHub is busy right now. Try again in a few minutes.")
	case res.StatusCode != http.StatusOK || bad != nil:
		return "", false, fmt.Errorf("GitHub answered %d. Try again later.", res.StatusCode)
	}
	as, ok := uwuAsset(rel.Assets)
	if !ok {
		return "", false, errNotOut18
	}
	if at, e := url.Parse(as.URL); e != nil || at.Scheme+"://"+at.Host != host || !strings.HasPrefix(strings.ToLower(at.Path), strings.ToLower("/"+uwuRepo+"/releases/download/")) {
		return "", false, errors.New("That release's file isn't on its own page, so it wasn't downloaded.")
	}
	want := strings.TrimPrefix(strings.ToLower(as.Digest), "sha256:")
	target := filepath.Join(dir, as.Name)
	if st, e := os.Stat(target); e == nil { // (an older one, or something else by that name, is left alone)
		if sum, e := fileSHA(target); e == nil && want != "" && sum == want {
			return target, true, nil
		}
		base := strings.TrimSuffix(as.Name, filepath.Ext(as.Name))
		for n := 2; st != nil; n++ {
			target = filepath.Join(dir, fmt.Sprintf("%s (%d).exe", base, n))
			if _, e := os.Lstat(target); e != nil {
				break
			}
		}
	}
	part := target + ".part"
	defer os.Remove(part)
	sum, err := fetchFile(&http.Client{}, as.URL, part, as.Size, time.Minute, 2*time.Second, func(got, size int64) {
		if size > 0 {
			progress(float64(got) / float64(size))
		}
	})
	if err != nil {
		return "", false, errors.New("The download was cut off. Try again.")
	}
	if want != "" && sum != want {
		return "", false, errors.New("The download isn't what the release says it is, so it was deleted. Try again.")
	}
	if f, e := os.Open(part); e == nil {
		var mz [2]byte
		f.Read(mz[:])
		f.Close()
		if string(mz[:]) != "MZ" {
			return "", false, errors.New("That release's file isn't a Windows app, so it was deleted.")
		}
	}
	if err = os.Rename(part, target); err != nil {
		return "", false, errors.New("Couldn't save it in " + dir + ".")
	}
	return target, false, nil
}

func (u *UI) fetchUWU() {
	uwu.Lock()
	defer uwu.Unlock()
	if uwu.busy {
		return
	}
	uwu.busy, uwu.part, uwu.say, uwu.path = true, 0, "", ""
	wake := func() {
		if u.eng.wake != nil {
			u.eng.wake()
		}
	}
	job48("ultimate windows utility", func() {
		var last time.Time
		path, had, err := getUWU(&http.Client{Timeout: 30 * time.Second}, "https://api.github.com", "https://github.com", downloads18(), func(p float64) {
			if time.Since(last) < 50*time.Millisecond {
				return
			}
			last = time.Now()
			uwu.Lock()
			uwu.part = p
			uwu.Unlock()
			wake()
		})
		uwu.Lock()
		uwu.busy, uwu.path = false, path
		switch {
		case errors.Is(err, errNotOut18):
			uwu.say = "It isn't out yet. It will be here as soon as it is."
		case err != nil:
			uwu.say = err.Error()
		case had:
			uwu.say = "You have the newest one already: " + filepath.Base(path) + " in Downloads."
		default:
			uwu.say = filepath.Base(path) + " is in your Downloads folder. Open it to start."
		}
		uwu.Unlock()
		wake()
	})
}

// uwuCard: in Settings
func (u *UI) uwuCard(c *mCanvas, x, y, w float64) float64 {
	s, top := u.s, y
	uwu.Lock()
	busy, part, say, path := uwu.busy, uwu.part, uwu.say, uwu.path
	uwu.Unlock()
	y += u.para(c, "set:uwu:what", x, y, w, "Try Ultimate Windows Utility to optimize your Windows 11 PC.", 13, muted()) + 10*s
	label := "Download"
	if busy {
		label = "Checking…"
		if part > 0 {
			label = "Downloading  " + itoa(int(part*100)) + "%"
		}
	}
	bw := w
	if path != "" && !busy {
		bw = (w - 8*s) / 2
		if u.btn(c, "set:uwu:show", rect{x + bw + 8*s, y, bw, 36 * s}, "Show in folder", stGlass, u.openFolder != nil, path) {
			u.openFolder(filepath.Dir(path))
		}
	}
	if u.btn(c, "set:uwu", rect{x, y, bw, 36 * s}, label, stPrimary, !busy, "Gets the newest release's .exe from github.com/"+uwuRepo+" into your Downloads folder.") {
		u.fetchUWU()
	}
	if k := u.ease("set:uwu:part", b2f(busy && part > 0), 14); k > .01 {
		bar := rect{x + 14*s, y + 31*s, (bw - 28*s), 3 * s}
		p := u.slideTo("set:uwu:at", "", part, false)
		u.mark("set:uwu:bar", bar, newH().f(k, p).h)
		if !c.NoDraw {
			c.fill([][]mPt{roundRect(bar.x, bar.y, math.Max(bar.h, bar.w*clampF(p, 0, 1)), bar.h, bar.h/2)}, solid(withA(u.accent, .9*k)))
		}
	}
	y += 46 * s
	if say != "" && !busy {
		y += u.para(c, "set:uwu:say", x, y, w, say, 12, muted()) + 6*s
	}
	return y - top
}
