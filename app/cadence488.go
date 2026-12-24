package main

import (
	"math"
	"sort"
)

// turn488: one picture of the screen view: its number, when its frame was captured and when it was ready (seconds)
type turn488 struct {
	n       uint32
	t, done float64
}

// cadence488 decides which picture each refresh of the monitor shows. Normally the engine takes them just in time for each
// refresh (viewDue in engine_ipc.h, from what lead says), so it's simply the newest: nothing is held back. When the capture's
// own rate is about the monitor's there's nothing to choose from: then they're shown by the time they were captured, one for
// one; the two clocks drift past each other, and only when they're a whole picture apart is one skipped or shown twice.
type cadence488 struct {
	cur, seen uint32
	delay, q  float64 // how long nearly all of them take to arrive, and the time from one to the next
	prev      float64 // the last one's time
	late      [96]float64
	n         int
	turn      float64
}

// lead: how long before it's shown a frame has to be captured
func (k *cadence488) lead() float64 { return k.delay }

// pick: the picture to show now (its place in shots, which are oldest first), -1: what's on screen stays
func (k *cadence488) pick(now, refresh float64, shots []turn488, locked bool) int {
	if len(shots) == 0 {
		return -1
	}
	if int32(shots[len(shots)-1].n-k.seen) < 0 { // (the engine started again)
		*k = cadence488{}
	}
	for _, s := range shots {
		if int32(s.n-k.seen) <= 0 && k.seen != 0 {
			continue
		}
		if gap := s.t - k.prev; k.seen != 0 && gap > 0 && gap < .1 {
			if k.q == 0 {
				k.q = gap
			}
			k.q += (gap - k.q) * .05
		}
		k.seen, k.prev = s.n, s.t
		k.late[k.n%len(k.late)] = math.Min(s.done-s.t, .1)
		k.n++
	}
	// nearly all arrive within this; waiting for the slowest would hold every one of them back
	if now-k.turn > .2 && k.n > 0 {
		k.turn = now
		l := append([]float64(nil), k.late[:min(k.n, len(k.late))]...)
		sort.Float64s(l)
		if need := l[len(l)*24/25] + .0005; k.delay == 0 || need > k.delay+.0004 || need < k.delay-.0012 {
			k.delay = need
		}
	}
	newest := len(shots) - 1
	if !locked && k.q > 0 && math.Abs(refresh-k.q) < .04*refresh && k.cur != 0 {
		at := now - k.delay
		for i, s := range shots {
			if s.n != k.cur+1 {
				continue
			}
			switch m := at - s.t; {
			case m < 0:
				return -1
			case m <= math.Max(1.2*k.q, k.q+.002):
				k.cur = s.n
				return i
			}
		}
		for newest >= 0 && shots[newest].t > at {
			newest--
		}
	}
	for locked && newest > 0 && shots[newest].t > now-k.delay+refresh/2 { // (one that came early is for the next refresh)
		newest--
	}
	if newest < 0 || k.cur != 0 && int32(shots[newest].n-k.cur) <= 0 { // (never back to an older one)
		return -1
	}
	k.cur = shots[newest].n
	return newest
}

// previewRate488: the screen view's pictures a second, in thousandths: want (0: as the monitor), never more than the
// monitor (mon, in thousandths) shows. The engine never makes more than the capture's own frame rate either.
func previewRate488(want, mon int) int {
	if mon <= 0 {
		mon = 60000
	}
	if want <= 0 || want*1000 >= mon || math.Abs(float64(want*1000-mon)) < float64(mon)*.01 {
		return mon
	}
	return want * 1000
}
