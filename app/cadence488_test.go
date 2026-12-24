package main

import (
	"math"
	"math/rand"
	"testing"
)

// viewDue488: viewDue in engine_ipc.h, as it is there
func viewDue488(t float64, last *float64, period, frame, at, every float64) int {
	steps := math.Round(period / every)
	if !(steps > 0 && period*2 >= frame*3-1e-9 && math.Abs(steps*every-period)*33 < period && math.Abs(t-at) < .5) {
		*last = 0
		return -1
	}
	if *last == 0 || t-*last > .5 {
		*last = t
		return 1
	}
	due := at + math.Round((*last+steps*every-at)/every)*every
	if t+frame <= due {
		return 0
	}
	if t-due < steps*every/2 {
		*last = due
	} else {
		*last = t
	}
	return 1
}

// The screen view keeps its rhythm whatever the clip's and the monitor's rates are, with pictures arriving unevenly, and
// shows them as soon as they can be.
func TestCadence488(t *testing.T) {
	for _, c := range []struct {
		fps, hz float64
		want    int
		repeats int     // refreshes without a new picture that may be, in a minute (-1: fewer pictures than refreshes)
		ms      float64 // from capture to being drawn, at most, on average
	}{{360, 60, 0, 80, 14}, {360, 59.94, 0, 80, 14}, {360, 60.003, 0, 80, 14}, {240, 60, 0, 80, 15}, {144, 60, 0, 80, 22}, {144, 359.98, 0, -1, 15}, {60, 59.94, 0, 40, 45}, {60, 60.01, 0, 40, 45}, {360, 359.98, 0, 2000, 18}, {240, 144, 0, 1700, 17}, {360, 144, 60, -1, 13}, {360, 60, 30, -1, 15}, {1000, 239.76, 0, 800, 14}} {
		r := rand.New(rand.NewSource(1))
		rate := float64(previewRate488(c.want, int(math.Round(c.hz*1000)))) / 1000
		var k cadence488
		var all []turn488
		due, last, period, frame := 0.0, 0.0, 1/rate, 1/c.fps
		aim, slot, locked := 0.0, 0, false
		next, repeats, shown, skipped, was, delay := 0, 0, 0, 0, uint32(0), 0.0
		keep := min(max(4+int(rate)/30, 5), 8)
		for v := 0; v < int(61*c.hz); v++ {
			now := float64(v)/c.hz + .0003 + r.Float64()*.0006 // (drawn a little before the refresh, unevenly)
			for ; float64(slot)*frame < now; slot++ {
				at := float64(slot) * frame
				locked = false
				if rate < c.fps*.985 {
					d := viewDue488(at, &last, period, frame, aim, 1/c.hz)
					if locked = d >= 0; d == 0 {
						continue
					}
					if d < 0 {
						if due != 0 && at < due-period/4 {
							continue
						}
						if due != 0 && at-due < period {
							due += period
						} else {
							due = at + period
						}
					}
				}
				late := frame/2 + .003 + r.Float64()*.003 + r.Float64()*frame
				if r.Intn(100) == 0 { // (now and then a slow one)
					late += r.Float64() * .03
				}
				done := at + late
				if len(all) > 0 {
					done = math.Max(done, all[len(all)-1].done+.0002)
				}
				all = append(all, turn488{uint32(len(all) + 1), at, done})
			}
			for next < len(all) && all[next].done <= now {
				next++
			}
			aim = now + 1/c.hz - k.lead()
			i := k.pick(now, 1/c.hz, all[max(0, next-keep):next], locked)
			if now < 1 {
				continue
			}
			if i < 0 {
				repeats++
				continue
			}
			s := all[max(0, next-keep)+i]
			if was != 0 {
				if s.n <= was {
					t.Fatal("went back")
				}
				skipped += int(s.n - was - 1)
			}
			delay += now - s.t
			shown++
			was = s.n
		}
		ms := delay / float64(shown) * 1000
		t.Logf("%4g fps on %g Hz, preview %g: %.2f a second, %d repeats, %d skipped, %.1f ms from capture to drawn", c.fps, c.hz, rate, float64(shown)/60, repeats, skipped, ms)
		if c.repeats >= 0 && (repeats > c.repeats || skipped > c.repeats) || ms > c.ms {
			t.Errorf("%g fps on %g Hz: %d repeats, %d skipped, %.1f ms", c.fps, c.hz, repeats, skipped, ms)
		}
		if want := math.Min(rate, c.fps); math.Abs(float64(shown)/60-want) > want*.17 {
			t.Errorf("%g fps on %g Hz shows %.1f a second, not %.1f", c.fps, c.hz, float64(shown)/60, want)
		}
	}
	for _, c := range [][3]int{{0, 59940, 59940}, {60, 59940, 59940}, {144, 359980, 144000}, {144, 60000, 60000}, {75, 60000, 60000}, {30, 60000, 30000}, {0, 0, 60000}} {
		if got := previewRate488(c[0], c[1]); got != c[2] {
			t.Error(c, got)
		}
	}
}

// Whatever happens to the monitor, the delay or the engine's timing, an older picture never comes back.
func TestCadenceNeverBack488(t *testing.T) {
	r := rand.New(rand.NewSource(2))
	var k cadence488
	var shots []turn488
	now, hz, slow, last := 0.0, 59.94, 0.005, uint32(0)
	for i := 1; now < 120; i++ {
		if r.Intn(200) == 0 {
			hz = []float64{59.94, 144, 359.98, 30}[r.Intn(4)]
		}
		if r.Intn(100) == 0 {
			slow = .003 + r.Float64()*.06
		}
		for len(shots) == 0 || shots[len(shots)-1].t+1/hz+slow < now {
			at := now - slow
			if len(shots) > 0 {
				at = math.Max(shots[len(shots)-1].t+1/hz, now-.3)
			}
			shots = append(shots, turn488{uint32(i*10 + len(shots)%7), at, at + slow})
			if n := len(shots); n > 1 && shots[n-1].n <= shots[n-2].n {
				shots[n-1].n = shots[n-2].n + 1
			}
		}
		if len(shots) > 6 {
			shots = append([]turn488(nil), shots[len(shots)-6:]...)
		}
		if j := k.pick(now, 1/hz, shots, r.Intn(2) == 0); j >= 0 {
			if shots[j].n <= last {
				t.Fatal("went back from", last, "to", shots[j].n, "at", now)
			}
			last = shots[j].n
		}
		now += 1/hz + r.Float64()*.001
	}
	if last == 0 {
		t.Fatal("nothing shown")
	}
}
