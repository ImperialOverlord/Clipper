package main

import (
	"math"
	"time"
)

// While a playhead is dragged the picture comes from the engine: each one says which moment of the clip it shows. Only one that's nearer to
// the playhead than what's showing takes its place, so the picture follows the hand and never jumps back for an instant - not to the last
// drag's picture, not to a keyframe on the way, not to where the player stood.

const peekItem18 = -7 // (engine_ipc.h: kPeekItem)

type scrub18 struct {
	on   bool
	f    *Frame  // what's shown (nil: what was there when it began)
	at   float64 // the moment that is
	from time.Time
	sent float64
	when time.Time
}

// begin: at: the moment on the screen now (+Inf: nothing is)
func (s *scrub18) begin(at float64) { *s = scrub18{on: true, at: at, from: time.Now(), sent: -1} }

func (s *scrub18) pick(f *Frame, want float64) *Frame {
	if f != nil && f != s.f && f.T > 0 && f.W > 0 && f.H > 0 {
		if at := float64(f.T-1) / 1e6; math.Abs(at-want) <= math.Abs(s.at-want)+1e-4 {
			s.f, s.at = f, at
		}
	}
	return s.f
}

// ask: the picture at t (op: the engine's command for it), at most every 8 ms and always the last one asked for
func (s *scrub18) ask(u *UI, t float64, op ...string) {
	if t == s.sent {
		return
	}
	if time.Since(s.when) < 8*time.Millisecond {
		u.busy = true
		return
	}
	s.sent, s.when = t, time.Now()
	u.eng.Send(append(op, fmtF(t, 4))...)
}

func (a *appUI) peekEnd18() {
	if a.scrub.sent >= 0 {
		a.u.eng.Send("peek", "")
	}
	a.scrub = scrub18{}
}
