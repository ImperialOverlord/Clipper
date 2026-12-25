package main

import (
	"bytes"
	"context"
	"io"
	"math"
	"sync"
	"time"
)

// watchWheel: the wheel over the open video (true: used)
func (a *appUI) watchWheel(e event) bool {
	v, u := &a.watch, a.u
	if v.path == "" || u.page != pageLibrary && !v.clips || v.view.w <= 0 || !v.view.has(e.x, e.y) || a.cfgOpen() || u.dialog != nil {
		return false
	}
	v.zoom.wheel(e.d, (e.x-v.view.x)/v.view.w, (e.y-v.view.y)/v.view.h)
	u.mx, u.my = e.x, e.y
	u.busy, u.changed = true, true
	return true
}

// watchZoom: this frame's zoom and drag; true when the video was dragged (its release isn't a click)
func (a *appUI) watchZoom() {
	v, u := &a.watch, a.u
	z := &v.zoom
	if z.step(math.Min(u.dt, .05)) {
		u.busy = true
	}
	if !u.pressed("watch:video") {
		z.grab = false
		return
	}
	if !z.grab {
		z.grab, z.moved, z.gx, z.gy = true, false, u.mx, u.my
		return
	}
	dx, dy := u.mx-z.gx, u.my-z.gy
	if z.level() <= 1 || !z.moved && math.Hypot(dx, dy) < 4*u.s {
		return
	}
	if v.view.w > 0 && (dx != 0 || dy != 0) {
		z.moved = true
		z.drag(dx/v.view.w, dy/v.view.h)
		z.gx, z.gy = u.mx, u.my
		u.changed = true
	}
}

// ---- speed
func (a *appUI) watchSpeed(x float64) {
	v := &a.watch
	if v.speed == x || x <= 0 {
		return
	}
	v.speed = x
	a.u.changed = true
	p := v.run
	if p == nil {
		return
	}
	p.clk.set(x)
	p.mu.Lock()
	fps, div := p.fps, p.div
	p.mu.Unlock()
	if !v.paused && div > 0 && divide488(fps, x) != div { // (a very fast clip: more or fewer of its frames from here on)
		a.seekWatch(p.clk.at(time.Now()), false)
	}
}

// ---- one frame back or forward (Q / E). The frames round the current one are decoded once and kept, so every press after
// the first shows at once; one FFmpeg stays open for going forward, earlier frames are fetched a run at a time.
type step488 struct {
	mu         sync.Mutex
	wake       *sync.Cond
	ctx        context.Context
	stop       context.CancelFunc
	path       string
	w, h, size int
	fps        float64
	frames     map[int][]byte
	want       int
	keep       int // frames kept at most
	head       int // the next frame the open FFmpeg gives; -1: none
	gen        int // which one it is
	last       int // the clip's last frame (once known), else -1
	back       bool
	ui         func()
}

func newStep488(path string, w, h int, fps float64, at int, ui func()) *step488 {
	ctx, stop := context.WithCancel(context.Background())
	s := &step488{ctx: ctx, stop: stop, path: path, w: w, h: h, size: w * h * 3 / 2, fps: fps, frames: map[int][]byte{}, want: at, head: -1, last: -1, ui: ui}
	s.keep = clampI((192<<20)/s.size, 12, 90)
	s.wake = sync.NewCond(&s.mu)
	context.AfterFunc(ctx, func() { s.mu.Lock(); s.wake.Broadcast(); s.mu.Unlock() })
	s.mu.Lock()
	s.plan()
	s.mu.Unlock()
	return s
}

// put (locked): a decoded frame; the ones farthest from the current one make room
func (s *step488) put(i int, b []byte) {
	s.frames[i] = b
	for len(s.frames) > s.keep {
		far, d := -1, -1
		for k := range s.frames {
			if e := absI(k - s.want); e > d {
				far, d = k, e
			}
		}
		delete(s.frames, far)
	}
}

// plan (locked): starts whatever is needed for the current frame and the ones round it
func (s *step488) plan() {
	ahead := s.keep / 3
	if _, ok := s.frames[s.want]; !ok && !s.back && (s.head < 0 || s.want < s.head || s.want > s.head+ahead*2) && (s.last < 0 || s.want <= s.last) {
		from := max(0, s.want-4)
		s.head = from
		s.gen++
		gen := s.gen
		go func() { defer caught48("stepping"); s.forward(from, gen) }()
	}
	s.wake.Broadcast()
	lo := s.want
	for lo > 0 && s.frames[lo] != nil {
		lo--
	}
	if s.frames[s.want] != nil && !s.back && s.frames[lo] == nil && s.want-lo < 6 {
		s.back = true
		go func() { defer caught48("stepping"); s.behind(max(0, lo-ahead+1), lo+1) }()
	}
}

// read: frames [from, to) (to < 0: on to the end) through f, which says whether to go on
func (s *step488) read(from, to int, f func(i int, b []byte) bool) {
	for _, hw := range []bool{true, false} {
		// (just before the frame's own time, so it's the first one out whatever the container's rounding)
		args := inputWatch482(s.path, max(0, (float64(from)-.2)/s.fps))
		if hw {
			args = append([]string{"-hwaccel", "d3d11va"}, args...)
		}
		args = append(args, "-map", "0:v:0", "-an", "-sn", "-dn", "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2", "-pix_fmt", "nv12", "-f", "rawvideo", "-fps_mode", "cfr", "-r", dec48(s.fps))
		if to >= 0 {
			args = append(args, "-frames:v", itoa(to-from))
		}
		ctx, stop := context.WithCancel(s.ctx)
		cmd := tool48(ctx, "ffmpeg", append(args, "pipe:1")...)
		rd, err := framePipe483(cmd, s.size)
		if err != nil {
			stop()
			return
		}
		i := from
		for to < 0 || i < to {
			b := make([]byte, s.size)
			if _, err := io.ReadFull(rd, b); err != nil {
				break
			}
			if !f(i, b) {
				i++
				break
			}
			i++
		}
		stop()
		rd.Close()
		cmd.Wait()
		if i > from || s.ctx.Err() != nil {
			return
		}
	}
}
func (s *step488) forward(from, gen int) {
	end := from
	s.read(from, -1, func(i int, b []byte) bool {
		s.mu.Lock()
		defer s.mu.Unlock()
		if s.gen != gen { // (another one took over)
			return false
		}
		s.head, end = i+1, i+1
		s.put(i, b)
		s.ui()
		for s.gen == gen && s.ctx.Err() == nil && i >= s.want+s.keep/3 {
			s.wake.Wait()
		}
		return s.gen == gen && s.ctx.Err() == nil
	})
	s.mu.Lock()
	if s.gen == gen && s.ctx.Err() == nil { // the end of the clip
		s.last = max(0, end-1)
		s.head = -1
		s.want = min(s.want, s.last)
	}
	s.mu.Unlock()
	s.ui()
}
func (s *step488) behind(from, to int) {
	s.read(from, to, func(i int, b []byte) bool {
		s.mu.Lock()
		s.put(i, b)
		s.mu.Unlock()
		return s.ctx.Err() == nil
	})
	s.mu.Lock()
	s.back = false
	s.plan()
	s.mu.Unlock()
	s.ui()
}

// move: d frames on; the frame if it's there already
func (s *step488) move(d int, variable bool) (int, []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	old := s.frames[s.want]
	s.want = max(0, s.want+d)
	if s.last >= 0 {
		s.want = min(s.want, s.last)
	}
	// a clip with gaps repeats a frame across each one: a step goes to the next picture, not to its copy
	for n := 0; variable && old != nil && d != 0 && n < 12 && s.want > 0 && (s.last < 0 || s.want < s.last); n++ {
		b := s.frames[s.want]
		if b == nil || !bytes.Equal(b, old) {
			break
		}
		s.want += d
	}
	s.plan()
	return s.want, s.frames[s.want]
}
func (s *step488) now() (int, []byte) {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.want, s.frames[s.want]
}

// frameOf488: the number of the frame shown at pos
func frameOf488(pos, fps float64) int { return max(0, int(math.Ceil(pos*fps-.05))) }

// stepReady: frames round the current one start decoding (when playback is paused), so the first Q or E is quick too
func (a *appUI) stepReady() bool {
	v := &a.watch
	p := v.run
	v.stepUsed = time.Now()
	if v.step != nil {
		return true
	}
	if p == nil {
		return false
	}
	p.mu.Lock()
	w, h, fps := p.frame.W, p.frame.H, p.fps
	p.mu.Unlock()
	if w < 2 || fps <= 0 {
		return false
	}
	v.step = newStep488(v.path, w, h, fps, frameOf488(v.pos, fps), a.wake482())
	return true
}
func (a *appUI) stepDrop() {
	if v := &a.watch; v.step != nil {
		v.step.stop()
		v.step, v.stepping = nil, false
	}
}

// frameStep488: Q and E. Playing: it pauses there first.
func (a *appUI) frameStep488(d int) {
	v := &a.watch
	if v.drag || v.run == nil {
		return
	}
	if !v.paused {
		v.run.mu.Lock()
		v.pos = v.run.pos // (exactly what's on screen)
		v.run.cancel()
		v.run.mu.Unlock()
		a.pauseWatch()
	}
	if !a.stepReady() {
		return
	}
	v.run.mu.Lock()
	variable := v.run.variable
	v.run.mu.Unlock()
	v.stepUsed = time.Now()
	v.step.move(d, variable)
	v.stepping = true
	a.stepShow()
	a.u.changed = true
}

// stepShow: the frame Q / E asked for goes on screen as soon as it's decoded
func (a *appUI) stepShow() {
	v := &a.watch
	if !v.stepping || v.step == nil {
		return
	}
	i, b := v.step.now()
	v.pos = clampF(float64(i)/v.step.fps, 0, max(0, v.duration))
	if b == nil {
		return
	}
	v.stepping = false
	old := v.run
	old.mu.Lock()
	p := &watchRun482{levels: old.levels, initialMute: old.initialMute, fps: old.fps, variable: old.variable, duration: old.duration, pos: v.pos, done: true, audioFail: old.audioFail,
		cancel: func() {}, clk: old.clk, bars: old.bars, frame: Frame{Seq: old.frame.Seq + 1, W: v.step.w, H: v.step.h, Pix: b}}
	old.mu.Unlock()
	v.run = p
}
