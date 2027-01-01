package main

import (
	"encoding/binary"
	"math"
	"strconv"
)

// Sync (next to Mono): a microphone track that hears the same voice as another one, only later - the raw mic and the same mic through
// processing, a second mic across the desk - is taken that much earlier, in what's played and in what's exported. The engine compares the
// tracks when a clip is opened (micLags in export.h; nothing is offered unless it's certain, and never for clocks that drift apart); the
// file itself isn't touched, and pressing it again puts the track back.

// mics18: what the engine found in a clip: how late each of its audio tracks is, in microseconds, in the file's order
type mics18 struct {
	P string `json:"p"`
	L []int  `json:"l"`
}

const maxMics18 = 64

// micLate18: how late a track of a clip is (0: nothing to offer). Asked for the first time, the engine is told to look
func (a *appUI) micLate18(path string, track, tracks int) int {
	st := a.u.eng.st
	st.mu.Lock()
	l, known := st.mics[path]
	st.mu.Unlock()
	if !known {
		if a.micAsked != path && tracks > 1 {
			a.micAsked = path
			a.u.eng.Send("micsync", path)
		}
		return 0
	}
	if len(l) != tracks || track >= len(l) {
		return 0
	}
	return l[track]
}

// syncTip18: what the button says
func syncTip18(us int, on bool) string {
	ms := strconv.FormatFloat(math.Round(float64(us)/100)/10, 'f', -1, 64)
	if on {
		return "Lined up: this track plays and exports " + ms + " ms earlier, together with the other mic. Press again for as recorded. The clip itself isn't changed."
	}
	return "This mic hears the same voice as another one, " + ms + " ms later. Press to line it up, in playback and exports. The clip itself isn't changed."
}

// monoMix18: one sound for both ears out of a track's two sides, as the engine makes it (MonoMixer in audiodec.h): each side by how much it
// has to say over the last two seconds, so a mic that's on the left alone isn't halved
type monoMix18 struct {
	l, r, w float64
	on      bool
}

func (m *monoMix18) run(b []byte, stride, n int) { // n frames of 16-bit stereo, stride bytes apart
	at := func(i int) (float64, float64) {
		return float64(int16(binary.LittleEndian.Uint16(b[i*stride:]))) / 32768, float64(int16(binary.LittleEndian.Uint16(b[i*stride+2:]))) / 32768
	}
	for from := 0; from < n; from += 480 {
		k := min(480, n-from)
		var sl, sr float64
		for i := from; i < from+k; i++ {
			l, r := at(i)
			sl, sr = sl+l*l, sr+r*r
		}
		sl, sr = sl/float64(k), sr/float64(k)
		if !m.on {
			m.on, m.l, m.r, m.w = true, sl, sr, .5
			if sl+sr <= 1e-9 {
				m.on = false
			}
		} else if sl+sr > 1e-9 {
			f := math.Min(1, float64(k)/96000)
			m.l, m.r = m.l+f*(sl-m.l), m.r+f*(sr-m.r)
		}
		w := .5
		if m.l > 0 || m.r > 0 {
			w = m.l / (m.l + m.r + 1e-18)
		}
		was := m.w
		if was == 0 && !m.on {
			was = .5
		}
		for i := from; i < from+k; i++ {
			g := was + (w-was)*float64(i-from+1)/float64(k)
			l, r := at(i)
			v := uint16(int16(math.Round(clampF((g*l+(1-g)*r)*32768, -32768, 32767))))
			binary.LittleEndian.PutUint16(b[i*stride:], v)
			binary.LittleEndian.PutUint16(b[i*stride+2:], v)
		}
		m.w = w
	}
}
