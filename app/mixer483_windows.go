package main

import (
	"encoding/binary"
	"io"
	"math"
	"strings"
	"sync/atomic"
)

type levels483 struct {
	names []string
	gain  []atomic.Int32
	muted atomic.Bool
}

func newLevels483(names []string) *levels483 {
	l := &levels483{names: names, gain: make([]atomic.Int32, len(names))}
	for i := range names {
		l.gain[i].Store(100)
	}
	return l
}
func (l *levels483) snapshot() []int {
	if l == nil {
		return nil
	}
	out := make([]int, len(l.gain))
	for i := range out {
		out[i] = int(l.gain[i].Load())
	}
	return out
}

// Each track occupies two consecutive channels. Only read one waveOut
// block at a time, so a level change doesn't restart either decoder.
type mixer483 struct {
	src   io.Reader
	l     *levels483
	buf   []byte
	gains []int
	env   float64 // the limiter's level
}

// limit: several tracks together can be louder than full scale - turned down at the peak (and up again within a few tenths of a
// second), not clipped
func (m *mixer483) limit(l, r float64) (int16, int16) {
	const top = 32700
	if m.env == 0 {
		m.env = 1
	}
	if p := max(math.Abs(l), math.Abs(r)); p*m.env > top {
		m.env = top / p
	}
	e := m.env
	m.env += (1 - e) / 4800
	return int16(math.Round(l * e)), int16(math.Round(r * e))
}

func (m *mixer483) Read(dst []byte) (int, error) {
	n := len(m.l.gain)
	size := min(len(dst)&^3, 3840)
	if n == 0 || size == 0 {
		return 0, io.ErrShortBuffer
	}
	if len(m.buf) < size*n {
		m.buf = make([]byte, size*n)
	}
	if len(m.gains) != n {
		m.gains = make([]int, n)
	}
	read, e := io.ReadFull(m.src, m.buf[:size*n])
	if e == io.ErrUnexpectedEOF {
		e = io.EOF
	}
	size = read / (4 * n) * 4
	if m.l.muted.Load() {
		clear(dst[:size])
		return size, e
	}
	for j := range m.gains {
		m.gains[j] = int(m.l.gain[j].Load())
	}
	master := int(master488.Load())
	for i := 0; i < size; i += 4 {
		left, right := 0, 0
		for j, g := range m.gains {
			k := i*n + j*4
			left += int(int16(binary.LittleEndian.Uint16(m.buf[k:]))) * g
			right += int(int16(binary.LittleEndian.Uint16(m.buf[k+2:]))) * g
		}
		var x, y int16
		if n == 1 {
			x, y = loud488(left/100, master), loud488(right/100, master)
		} else { // (as the engine mixes them for an export)
			k := float64(master) / 1e4
			x, y = m.limit(float64(left)*k, float64(right)*k)
		}
		binary.LittleEndian.PutUint16(dst[i:], uint16(x))
		binary.LittleEndian.PutUint16(dst[i+2:], uint16(y))
	}
	return size, e
}

func splitAudio483(n int) []string {
	var g strings.Builder
	for i := 0; i < n; i++ {
		g.WriteString("[0:a:" + itoa(i) + "]aresample=48000:async=1:first_pts=0,aformat=sample_fmts=s16:channel_layouts=stereo,apad[a" + itoa(i) + "];")
	}
	for i := 0; i < n; i++ {
		g.WriteString("[a" + itoa(i) + "]")
	}
	g.WriteString("amerge=inputs=" + itoa(n) + "[out]")
	return []string{"-filter_complex", g.String(), "-map", "[out]"}
}
func (a *appUI) watchMixer483(c *mCanvas, r rect, l *levels483) {
	u := a.u
	s := u.s
	u.mark("watch:panel", r, newH().f(r.w, r.h).h)
	if !c.NoDraw {
		u.card(c, r.x, r.y, r.w, r.h, 16*s, 11, false)
		u.textC(c, rect{r.x, r.y + 5*s, r.w, 30 * s}, "Audio tracks", 14, textC(), true)
	}
	ctlH := 120 * s // 1.48: file size and frame rate, under the tracks
	// 1.48: the master volume, for every clip
	mh := 60 * s
	line := rect{r.x + 12*s, r.y + 38*s, r.w - 24*s, 24 * s}
	vol := int(master488.Load())
	label := itoa(vol) + "%"
	if vol == 0 {
		label = "Off"
	}
	u.mark("watch:mastername", rect{line.x, line.y, line.w, mh}, newH().s(label).f(r.w).h)
	if !c.NoDraw {
		u.textFit(c, line.x+4*s, line.cy(), line.w-64*s, "Master volume · every clip", 12.5, textC(), true)
		u.textC(c, rect{line.x + line.w - 54*s, line.y, 54 * s, line.h}, label, 12, muted(), true)
		rrFill(c, line.x+4*s, line.y+mh-5*s, line.w-8*s, 1, 0, ink(22), nil, 0)
	}
	u.slider(c, "watch:master", rect{line.x, line.y + 23*s, line.w, 28 * s}, float64(vol), 0, 200, true, "Playback, exported and shared trims of every clip · 100% is the clip as recorded", func(x float64) {
		a.setMaster488(x)
		a.watch.result = ""
	})
	a.saveMaster488()
	box := rect{r.x + 12*s, r.y + 40*s + mh, r.w - 24*s, max(20*s, r.h-48*s-ctlH-mh)}
	a.trimControls488(c, rect{box.x, box.y + box.h + 8*s, box.w, ctlH - 8*s})
	u.scrollArea(c, "watch:levels", box, func(c *mCanvas, oy float64) float64 {
		for i, name := range l.names {
			y := box.y + oy + float64(i)*58*s
			if y+58*s < box.y || y > box.y+box.h {
				continue
			}
			id := "watch:level" + itoa(i)
			line := rect{box.x, y, box.w - 10*s, 26 * s}
			value := int(l.gain[i].Load())
			label := itoa(value) + "%"
			if value == 0 {
				label = "Off"
			}
			u.mark(id+"name", line, newH().s(name, label).h)
			if !c.NoDraw {
				u.textFit(c, line.x+4*s, line.cy(), line.w-64*s, name, 12, textC(), false)
				u.textC(c, rect{line.x + line.w - 54*s, line.y, 54 * s, line.h}, label, 12, muted(), true)
			}
			u.slider(c, id, rect{line.x, y + 24*s, line.w, 28 * s}, float64(value), 0, 100, true, "Playback and trim volume · 0 turns this track off", func(x float64) {
				l.gain[i].Store(int32(math.Round(x)))
				a.watch.result = ""
				u.changed = true
			})
		}
		return float64(len(l.names)) * 58 * s
	})
}
