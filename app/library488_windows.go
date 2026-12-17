package main

import (
	"context"
	"io"
	"math"
	"os"
	"sort"
	"strconv"
	"strings"
	"sync"
	"sync/atomic"
	"time"
)

// 1.48.8 Library player: export choices under the audio tracks, playback on the clip's own output device, and seeks
// that don't probe the file again.

func (u *UI) trimFPS488() int {
	if u.set.TrimFPSOff {
		return 0
	}
	if u.set.TrimFPS <= 0 {
		return 60
	}
	return u.set.TrimFPS
}

// trimControls488: Custom file size and Custom FPS (on, 60, by default) for Export trim and Share trim
func (a *appUI) trimControls488(c *mCanvas, r rect) {
	u, s := a.u, a.u.s
	if a.shareMB == 0 {
		a.shareMB = 25
	}
	y := r.y
	u.mark("watch:ctl", rect{r.x, y, r.w, 20 * s}, newH().f(r.w).h)
	if !c.NoDraw {
		rrFill(c, r.x, y, r.w, 1, 0, ink(30), nil, 0)
	}
	y += 10 * s
	sw := r.w - 76*s
	if u.toggle(c, "watch:size:on", rect{r.x, y, sw, 32 * s}, "Custom file size", a.limitShare, true, "Export trim and Share trim fit about this many MB") {
		a.limitShare = !a.limitShare
		a.watch.result = ""
		u.changed = true
	}
	u.placeholder = "MB"
	u.textBox(c, "watch:size:mb", rect{r.x + sw + 6*s, y, 70 * s, 32 * s}, itoa(a.shareMB), true, a.limitShare, "Size in MB (1 to 1000)", func(v string) {
		n, err := strconv.Atoi(strings.TrimSpace(v))
		if err != nil || n < 1 || n > 1000 {
			u.say("Choose 1 to 1000 MB")
			return
		}
		a.shareMB = n
		a.watch.result = ""
		u.changed = true
	})
	y += 40 * s
	on := !u.set.TrimFPSOff
	if u.toggle(c, "watch:fps:on", rect{r.x, y, sw, 32 * s}, "Custom FPS", on, true, "Export trim and Share trim at this frame rate. Off keeps the video's own.") {
		u.set.TrimFPSOff = on
		u.save()
		a.watch.result = ""
		u.changed = true
	}
	u.placeholder = "FPS"
	u.textBox(c, "watch:fps", rect{r.x + sw + 6*s, y, 70 * s, 32 * s}, itoa(u.trimFPS488()), true, on, "Frames per second (1 to 360)", func(v string) {
		n, err := strconv.Atoi(strings.TrimSpace(v))
		if err != nil || n < 1 || n > 360 {
			u.say("Choose 1 to 360 FPS")
			return
		}
		u.set.TrimFPS = n
		u.save()
		a.watch.result = ""
		u.changed = true
	})
	u.placeholder = ""
}

// ---- seeks reuse what the file was found to hold (a probe took a fifth of a second per click)
type probed488 struct {
	mod     time.Time
	size    int64
	w, h, n int
	dur     float64
	meta    details483
}

var probeCache488 sync.Map

func probeWatchCached488(ctx context.Context, path string, meta *details483) (int, int, float64, int, error) {
	fi, err := os.Stat(path)
	if err == nil {
		if v, ok := probeCache488.Load(path); ok {
			if p := v.(probed488); p.mod.Equal(fi.ModTime()) && p.size == fi.Size() {
				*meta = p.meta
				return p.w, p.h, p.dur, p.n, nil
			}
		}
	}
	w, h, dur, n, err := probeWatch482(ctx, path, meta)
	if err == nil && fi != nil {
		probeCache488.Store(path, probed488{fi.ModTime(), fi.Size(), w, h, n, dur, *meta})
	}
	return w, h, dur, n, err
}

// catchUp488: on its first read, skips the sound already due by the picture's clock (s16 stereo, 48 kHz)
type catchUp488 struct {
	src     io.Reader
	clock   *atomic.Int64
	started bool
}

func (c *catchUp488) Read(b []byte) (int, error) {
	if !c.started {
		c.started = true
		if t0 := c.clock.Load(); t0 != 0 {
			if late := time.Since(time.Unix(0, t0)); late > 20*time.Millisecond {
				if _, err := io.CopyN(io.Discard, c.src, int64(late.Seconds()*48000)*4); err != nil {
					return 0, err
				}
			}
		}
	}
	return c.src.Read(b)
}

// ---- keyframes: a seek that starts on one shows its picture at once (one between would be decoded to first)
var keys488 sync.Map // path -> []float64 (sorted), looked up once per file in the background

func keyframes488(path string) {
	if _, ok := keys488.LoadOrStore(path, []float64(nil)); ok {
		return
	}
	go func() {
		ctx, cancel := context.WithTimeout(context.Background(), 20*time.Second)
		defer cancel()
		out, err := tool48(ctx, "ffprobe", "-v", "error", "-protocol_whitelist", "file", "-select_streams", "v:0", "-show_entries", "packet=pts_time,flags", "-of", "csv=p=0", path).Output()
		if err != nil {
			keys488.Delete(path)
			return
		}
		var ks []float64
		for _, line := range strings.Split(string(out), "\n") {
			t, flags, ok := strings.Cut(strings.TrimSpace(line), ",")
			if ok && strings.HasPrefix(flags, "K") {
				if v, e := strconv.ParseFloat(t, 64); e == nil {
					ks = append(ks, v)
				}
			}
		}
		sort.Float64s(ks)
		keys488.Store(path, ks)
	}()
}

// snapKey488: the nearest keyframe to t within a second (and inside the trim), else t itself
func snapKey488(path string, t, lo, hi float64) float64 {
	v, ok := keys488.Load(path)
	if !ok {
		return t
	}
	best := t
	d := 1.0
	for _, k := range v.([]float64) {
		if k >= lo && k < hi-.05 && math.Abs(k-t) < d {
			best, d = k+.0005, math.Abs(k-t)
		}
	}
	return best
}
