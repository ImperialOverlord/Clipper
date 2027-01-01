package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"mime/multipart"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

const shareURL = "https://catbox.moe/user/api.php"
const pomfURL = "https://pomf.lain.la/upload.php"
const shareTip = "Public original file. Catbox through 200 MB, Pomf above that up to 1 GiB. Anyone with the link can download it."
const shareLimit = 1 << 30
const catboxLimit = 200_000_000

var videoName = regexp.MustCompile(`^[a-zA-Z0-9_-]+\.[a-zA-Z0-9]+$`)

type uploadReader struct {
	io.Reader
	read, total int64
	progress    func(int)
	alive       func() // something moved
}

func (p *uploadReader) Read(b []byte) (int, error) {
	n, err := p.Reader.Read(b)
	if p.alive != nil {
		p.alive()
	}
	old := p.read * 100 / p.total
	p.read += int64(n)
	if pct := p.read * 100 / p.total; pct != old && p.progress != nil {
		p.progress(int(pct))
	}
	return n, err
}

// Stream the file with a known Content-Length. Only the multipart headers
// and trailer are buffered. The local path and filename stay on this PC.
func (v *sharing) uploadClip(ctx context.Context, path string, progress func(int)) (string, error) {
	return v.tries(ctx, func() (string, error) { return uploadTo(ctx, path, progress, nil, v.pomfAll.Load(), !v.legacy.Load()) })
}

var uploadPause = 4 * time.Second

// tries: an upload whose connection broke starts over, twice at most
func (v *sharing) tries(ctx context.Context, send func() (string, error)) (string, error) {
	for try := 1; ; try++ {
		link, err := send()
		var cut cutOff
		if err == nil || !errors.As(err, &cut) || try == 3 || ctx.Err() != nil {
			return link, err
		}
		v.mu.Lock()
		v.notice = "The connection broke. Uploading again…"
		v.percent = 0
		v.mu.Unlock()
		select {
		case <-ctx.Done():
			return "", err
		case <-time.After(time.Duration(try) * uploadPause):
		}
	}
}
func (u *UI) shareInfo() string {
	if !u.set.LegacyLinks {
		return "Public SAVEDLY link. Anyone with the link can view or download. Removed after 7 days without traffic."
	}
	if u.set.PomfAll {
		return "Public original file on Pomf up to 1 GiB. Anyone with the link can download it."
	}
	return shareTip
}
func uploadTo(ctx context.Context, path string, progress func(int), transport http.RoundTripper, pomfAll, savedly bool) (string, error) {
	ext := strings.ToLower(filepath.Ext(path))
	switch ext {
	case ".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", ".ts", ".wmv":
	default:
		return "", errors.New("Unsupported video format")
	}
	f, err := os.Open(path)
	if err != nil {
		return "", errors.New("Cannot open the clip")
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil || !st.Mode().IsRegular() || st.Size() < 1 {
		return "", errors.New("Clip is empty or unavailable")
	}
	if savedly {
		return savedUpload(ctx, f, st.Size(), ext, progress, transport)
	}
	if st.Size() > shareLimit {
		return "", errors.New("Public links support files up to 1 GiB")
	}
	var buf bytes.Buffer
	m := multipart.NewWriter(&buf)
	pomf := pomfAll || st.Size() > catboxLimit
	endpoint, field, host := shareURL, "fileToUpload", "Catbox"
	if pomf {
		endpoint, field, host = pomfURL, "files[]", "Pomf"
	} else if err = m.WriteField("reqtype", "fileupload"); err != nil {
		return "", err
	}
	if _, err = m.CreateFormFile(field, "clip"+ext); err != nil {
		return "", err
	}
	n := buf.Len()
	if err = m.Close(); err != nil {
		return "", err
	}
	b := buf.Bytes()
	ctx, alive, stop := stalled(ctx, 5*time.Minute) // (after the last byte the host takes its time to answer)
	defer stop()
	req, err := http.NewRequestWithContext(ctx, "POST", endpoint, io.MultiReader(bytes.NewReader(b[:n]), &uploadReader{Reader: io.LimitReader(f, st.Size()), total: st.Size(), progress: progress, alive: alive}, bytes.NewReader(b[n:])))
	if err != nil {
		return "", err
	}
	req.ContentLength = int64(len(b)) + st.Size()
	req.Header.Set("Content-Type", m.FormDataContentType())
	req.Header.Set("User-Agent", "Clipper/34")
	client := http.Client{Transport: transport, Timeout: 60 * time.Minute, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	res, err := client.Do(req)
	if err != nil {
		return "", cutOff(host + " upload interrupted. Check the connection")
	}
	defer res.Body.Close()
	if res.StatusCode != 200 {
		return "", fmt.Errorf(host+" upload failed (HTTP %d)", res.StatusCode)
	}
	data, err := io.ReadAll(io.LimitReader(res.Body, 8193))
	if err != nil || len(data) > 8192 {
		return "", errors.New("Incomplete " + host + " response")
	}
	link := strings.TrimSpace(string(data))
	if pomf {
		var reply struct {
			Success bool
			Files   []struct {
				URL  string
				Size json.Number
			}
		}
		if json.Unmarshal(data, &reply) != nil || !reply.Success || len(reply.Files) != 1 {
			return "", errors.New("Pomf declined the upload")
		}
		file := reply.Files[0]
		if size, err := file.Size.Int64(); file.Size != "" && (err != nil || size != st.Size()) {
			return "", errors.New("Pomf reported a different file size")
		}
		link = file.URL
	}
	u, err := url.Parse(link)
	if err == nil {
		name := filepath.Base(u.Path)
		prefix := "https://files.catbox.moe/"
		if pomf {
			switch u.Host {
			case "pomf2.lain.la", "pomf.lain.la", "a.pomf.lain.la":
				prefix = "https://" + u.Host + "/f/"
			default:
				return "", errors.New("Unexpected Pomf file host")
			}
		}
		if link == prefix+name && videoName.MatchString(name) && strings.EqualFold(filepath.Ext(name), ext) {
			return link, nil
		}
	}
	return "", errors.New(host + " did not return a direct video link")
}

type shareJob struct {
	mb     int
	origin string
	path   string
	auto   bool
}
type sharing struct {
	send                  func(context.Context, string, func(int)) (string, error)
	copy                  func(uintptr, string) bool
	auto, pomfAll, legacy atomic.Bool
	hwnd                  atomic.Uintptr
	mu                    sync.Mutex
	queue                 []shareJob
	current, notice, last string
	percent               int
	rate                  string
	automatic             bool
	origin                string
	serial                uint64
}

func (v *sharing) busy() bool {
	v.mu.Lock()
	defer v.mu.Unlock()
	return v.current != "" || len(v.queue) > 0
}

func (e *Engine) share(path string, auto bool) {
	origin := "share:clip"
	if auto {
		origin = "share:auto"
	}
	e.shareAt(path, origin)
}
func (e *Engine) shareAt(path, origin string) { e.shareSized486(path, origin, 0) }
func (e *Engine) shareSized486(path, origin string, mb int) {
	auto := origin == "share:auto"
	v := &e.links
	if path == "" || auto && !v.auto.Load() {
		return
	}
	v.mu.Lock()
	defer v.mu.Unlock()
	if v.current == path {
		return
	}
	for _, j := range v.queue {
		if j.path == path {
			return
		}
	}
	v.queue = append(v.queue, shareJob{mb, origin, path, auto})
	if v.current == "" && len(v.queue) == 1 {
		loop48("uploads", e.shareLoop)
	}
}
func (e *Engine) shareLoop() {
	v := &e.links
	for {
		v.mu.Lock()
		v.current = ""
		if len(v.queue) == 0 {
			v.mu.Unlock()
			return
		}
		j := v.queue[0]
		v.queue = v.queue[1:]
		if j.auto && !v.auto.Load() {
			v.mu.Unlock()
			continue
		}
		v.current = j.path
		v.origin = j.origin
		v.serial++
		v.percent, v.automatic = 0, j.auto
		v.rate = ""
		v.notice = "Uploading " + filepath.Base(j.path)
		v.mu.Unlock()
		if e.wake != nil {
			e.wake()
		}
		var size int64
		if st, err := os.Stat(j.path); err == nil {
			size = st.Size()
		}
		start := time.Now()
		link, err := v.sendJob485(context.Background(), j, func(p int) {
			v.mu.Lock()
			active := v.current == j.path
			if active {
				v.percent = p
				if elapsed := time.Since(start).Seconds(); elapsed >= .1 && size > 0 {
					v.rate = fmt.Sprintf(" · %.1f Mbps", float64(size)*8*float64(p)/1e8/elapsed)
				}
			}
			v.mu.Unlock()
			if active && e.wake != nil {
				e.wake()
			}
		})
		msg := "Public link copied"
		if strings.HasPrefix(link, "https://savedly.net/f/") {
			msg = "Link copied. Expires after 7 inactive days"
		}
		if err != nil {
			msg = err.Error()
		} else if !v.copy(v.hwnd.Load(), link) {
			msg = "Clipboard busy. Copy the last link from Export"
		}
		v.mu.Lock()
		if err == nil {
			v.last = link
			msg += fmt.Sprintf(" in %.1f s", time.Since(start).Seconds()) + v.rate
		}
		v.notice = msg + " - " + filepath.Base(j.path)
		v.current = ""
		done := len(v.queue) == 0
		v.mu.Unlock()
		if e.wake != nil {
			e.wake()
		}
		if done {
			return
		}
	}
}
func sharePath(it QItem) string {
	if it.St == 2 {
		return it.Out
	}
	if it.St == 1 {
		return ""
	}
	return it.Path
}
func selectedClip(q QState) string {
	if len(q.Sel) == 1 {
		for _, it := range q.Items {
			if it.ID == q.Sel[0] {
				return sharePath(it)
			}
		}
	}
	return ""
}
func selectedLibrary(lib LibState) string {
	var path string
	for _, it := range lib.Items {
		if it.Sel == 1 {
			if path != "" {
				return ""
			}
			path = it.P
		}
	}
	return path
}

// linkState: what a link's button says now, and whether it can be pressed. id: which button it is (an upload shows on the one that began it)
type linkState struct {
	label, tip string
	can, show  bool
	pct        int
}

func (u *UI) linkState(id, path string) (l linkState) {
	v := &u.eng.links
	v.mu.Lock()
	current, pct, origin, rate := v.current, v.percent, v.origin, v.rate
	queued := slices.ContainsFunc(v.queue, func(j shareJob) bool { return j.path == path })
	v.mu.Unlock()
	l = linkState{label: "Create link", tip: u.shareInfo() + " File " + filepath.Base(path), show: current != "" && origin == id, pct: pct}
	if id == "share:library" || id == "watch:share" {
		l.tip = "Upload a public 60 FPS copy and copy the link"
	}
	switch {
	case l.show && pct == 100:
		l.label = "Finalizing…"
	case l.show:
		l.label = itoa(pct) + "%"
	case queued:
		l.label = "Queued"
	}
	if l.show {
		l.tip = filepath.Base(current) + " · " + itoa(pct) + "%" + rate
	}
	l.can = path != "" && !l.show && current != path && !queued
	return l
}

func (u *UI) linkButton(c *mCanvas, id string, r rect, path string) {
	l := u.linkState(id, path)
	if u.btn(c, id, r, l.label, stGlass, l.can, l.tip) {
		u.eng.shareSized486(path, id, u.ui.shareLimit486())
	}
	if l.show {
		u.uploadBar(c, id, r, l.pct)
	}
}
func (u *UI) uploadBar(c *mCanvas, id string, r rect, pct int) {
	s := u.s
	b := rect{r.x + 9*s, r.y + r.h - 5*s, r.w - 18*s, 3 * s}
	v := &u.eng.links
	v.mu.Lock()
	serial := v.serial
	v.mu.Unlock()
	if u.rec && u.ui.uploadSerial != serial {
		delete(u.ui.progs, "upload")
		u.ui.uploadSerial = serial
	}
	pos, _ := u.ui.smoothProg("upload", float64(pct)/100, true)
	u.mark(id+":progress", b, newH().f(pos, u.t).h)
	u.progressTrack(c, b, pos, true)
}
