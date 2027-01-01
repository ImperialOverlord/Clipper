//go:build !windows

package main

import (
	"fmt"
	"testing"
	"time"
)

// A clip's picture is made once: kept for the next time its page opens and for the next start, its length with it; another one that comes for the
// same clip changes nothing; a file that has changed is looked at anew
func TestThumbsKept18(t *testing.T) {
	t.Setenv("LOCALAPPDATA", t.TempDir())
	st := newEngineState()
	lib := func(st *EngineState, gen int, items ...LibItem) {
		st.mu.Lock()
		st.keepThumbs(st.lib.Items, items)
		st.lib = LibState{A: 1, Gen: gen, Items: items}
		st.mu.Unlock()
	}
	a := LibItem{X: 0, P: `C:\a.mkv`, Z: 10, M: 20}
	lib(st, 1, a)
	th := synthThumb(64, 36, 1)
	th.D = 12.5
	st.mu.Lock()
	st.thumbs[0] = th
	st.keep18(0, th)
	st.mu.Unlock()
	for end := time.Now().Add(5 * time.Second); loadThumb18(keyOf18(a)) == nil; time.Sleep(5 * time.Millisecond) {
		if time.Now().After(end) {
			t.Fatal("not saved")
		}
	}
	lib(st, 2) // (another page: the list goes)
	a.X = 4
	lib(st, 3, a)
	if st.thumbs[4] != th {
		t.Error("gone with the page")
	}
	next := newEngineState() // (the next start)
	b := a
	b.X, b.P, b.M = 5, `C:\b.mkv`, 21
	changed := a
	changed.X, changed.Z = 6, 11
	lib(next, 1, a, b, changed)
	done := make(chan bool, 1)
	next.mu.Lock()
	next.look18([]fileKey18{keyOf18(a), keyOf18(b), keyOf18(changed)}, func() { done <- true })
	next.mu.Unlock()
	<-done
	got := next.Thumb(4)
	if got == nil || got.D != 12.5 || got.W != 64 || got.H != 36 || next.Thumb(5) != nil || next.Thumb(6) != nil {
		t.Fatal("next start: ", got, next.Thumb(5), next.Thumb(6))
	}
	off := 0
	for i := range got.Pix {
		off += max(int(got.Pix[i])-int(th.Pix[i]), int(th.Pix[i])-int(got.Pix[i]))
	}
	if off/len(got.Pix) > 6 {
		t.Error("another picture: ", off/len(got.Pix))
	}
}

// While a picture comes in, the selected card's colour stays what it is: it was laid on twice
func TestThumbInSteady18(t *testing.T) {
	u, c, run := pageUI18(t, pageLibrary, 1400, 900)
	var it LibItem
	for _, q := range u.eng.st.lib.Items {
		if q.Sel == 1 {
			it = q
		}
	}
	r, ok := hitOf(u, "lib:"+itoa(it.X))
	if !ok {
		t.Fatal("no selected card")
	}
	at := func() string {
		o := (int(r.y+r.h-4)*c.W + int(r.x+r.w*.8)) * 4
		return fmt.Sprint(c.Pix[o : o+3])
	}
	run(60)
	was := at()
	th := u.eng.st.thumbs[it.X]
	delete(u.eng.st.thumbs, it.X)
	run(60)
	u.eng.st.thumbs[it.X] = th
	for i := range 40 {
		run(1)
		if is := at(); is != was {
			t.Fatal("frame ", i, ": ", is, " not ", was)
		}
	}
}
