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
	late  []atomic.Int32 // Sync: how much earlier a track is taken (microseconds)
	mono  []atomic.Bool
	muted atomic.Bool
}

func newLevels483(names []string) *levels483 {
	l := &levels483{names: names, gain: make([]atomic.Int32, len(names)), late: make([]atomic.Int32, len(names)), mono: make([]atomic.Bool, len(names))}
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

// how18: what else is done to the tracks (nil: nothing): for a trim, and to see that they changed since the last one
func (l *levels483) how18() []int {
	if l == nil {
		return nil
	}
	out, any := make([]int, 2*len(l.gain)), false
	for i := range l.gain {
		out[2*i], out[2*i+1] = int(l.late[i].Load()), int(b2f(l.mono[i].Load()))
		any = any || out[2*i] != 0 || out[2*i+1] != 0
	}
	if !any {
		return nil
	}
	return out
}

// Each track occupies two consecutive channels. Only read one waveOut
// block at a time, so a level change doesn't restart either decoder.
type mixer483 struct {
	src    io.Reader
	l      *levels483
	buf    []byte // from the next frame to be heard on: more than that where a track is taken earlier (Sync)
	have   int
	end    error
	gains  []int
	mono   []monoMix18
	master int     // the volume of a trim being made (0: the one that's set, as it's moved)
	env    float64 // the limiter's level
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
	if len(m.gains) != n {
		m.gains, m.mono = make([]int, n), make([]monoMix18, n)
	}
	ahead := 0
	for j := range m.l.late {
		ahead = max(ahead, lateFrames18(int(m.l.late[j].Load())))
	}
	if want := (size/4 + ahead) * 4 * n; m.have < want && m.end == nil {
		if len(m.buf) < want {
			m.buf = append(make([]byte, 0, want), m.buf[:m.have]...)[:want]
		}
		read, e := io.ReadFull(m.src, m.buf[m.have:want])
		if e == io.ErrUnexpectedEOF {
			e = io.EOF
		}
		read = read / (4 * n) * 4 * n
		for j := range m.mono {
			if m.l.mono[j].Load() {
				m.mono[j].run(m.buf[m.have+4*j:], 4*n, read/(4*n))
			}
		}
		m.have += read
		m.end = e
	}
	var e error
	if size/4*4*n >= m.have {
		size, e = m.have/(4*n)*4, m.end
	}
	defer func() { m.have = copy(m.buf, m.buf[size*n:m.have]) }()
	if m.l.muted.Load() {
		clear(dst[:size])
		return size, e
	}
	for j := range m.gains {
		m.gains[j] = int(m.l.gain[j].Load())
	}
	master := m.master
	if master == 0 {
		master = int(master488.Load())
	}
	late := make([]int, n)
	for j := range late {
		late[j] = lateFrames18(int(m.l.late[j].Load())) * 4 * n
	}
	for i := 0; i < size; i += 4 {
		left, right := 0, 0
		for j, g := range m.gains {
			k := i*n + j*4 + late[j]
			if k+4 > m.have {
				continue
			}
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

func lateFrames18(us int) int { return int(math.Round(float64(clampI(us, 0, 1000000)) * .048)) }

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
	in := u.ease("watch:levels#in", b2f(len(l.names) > 0), 14) // (the clip's been read: they come in)
	u.mark("watch:levelsin", box, newH().f(in).h)
	u.scrollArea(c, "watch:levels", box, func(c *mCanvas, oy float64) float64 {
		defer func(o float64) { c.Alpha = o }(c.Alpha)
		c.Alpha *= in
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
			bw := 50 * s
			b := rect{line.x + line.w - bw, y + 27*s, bw, 22 * s}
			mono := l.mono[i].Load()
			if u.btn(c, "watch:mono"+itoa(i), b, "Mono", map[bool]int{true: stOn, false: stQuiet}[mono], value > 0, "The same sound in both ears, in playback and exported trims.") {
				l.mono[i].Store(!mono)
				a.watch.result = ""
			}
			on := int(l.late[i].Load())
			found := a.micLate18(a.watch.path, i, len(l.names))
			if show := u.ease(id+"#sync", b2f(on > 0 || found > 0), 14); show > .01 {
				sb := rect{b.x - (bw + 6*s), b.y, bw, b.h}
				if u.btn(c, "watch:sync"+itoa(i), sb, "Sync", map[bool]int{true: stOn, false: stGlass}[on > 0], value > 0, syncTip18(max(on, found), on > 0)) {
					if on > 0 {
						l.late[i].Store(0)
					} else {
						l.late[i].Store(int32(found))
					}
					a.watch.result = ""
				}
				bw += (bw + 6*s) * show
			}
			u.slider(c, id, rect{line.x, y + 24*s, line.w - bw - 8*s, 28 * s}, float64(value), 0, 100, true, "Playback and trim volume · 0 turns this track off", func(x float64) {
				l.gain[i].Store(int32(math.Round(x)))
				a.watch.result = ""
				u.changed = true
			})
		}
		return float64(len(l.names)) * 58 * s
	})
}
