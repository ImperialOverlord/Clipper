package main

import (
	"math"
	"testing"
)

// The buttons at the foot of the Clips panel: the queue's row opens and shuts over them and they stay where they are - nothing ever jumps or
// goes one way and back - and nothing moves for what changed while the window was away.
func TestClipButtonsNeverJump(t *testing.T) {
	u, c, _ := qualityUI(t)
	st := u.eng.st
	for _, b := range []Ctl{{I: IDC_BLEND, T: "Blend queue"}, {I: IDC_COPYRES, E: 1, T: "Copy"}, {I: IDC_OPEN, E: 1, T: "Show in folder"}, {I: IDC_RESOLVE, E: 1, T: "To DaVinci"},
		{I: IDC_QREMOVE, E: 1, T: "Remove"}, {I: IDC_QCLEAR, E: 1, T: "Clear done"}, {I: IDC_BLENDKEEP, E: 1, T: "Keep progress"}} {
		b.C = "b"
		st.ctl[b.I] = b
	}
	st.q = QState{Sel: []int{1}, Items: []QItem{{ID: 1, Path: `C:\a.mkv`, St: 2}, {ID: 2, Path: `C:\b.mkv`, St: 5}}}
	at := func(id string) (rect, bool) {
		for _, h := range u.prevHits {
			if h.id == id {
				return h.r, true
			}
		}
		return rect{}, false
	}
	watch := []string{"c" + itoa(IDC_QREMOVE), "share:clip", "c" + itoa(IDC_OPEN), "c" + itoa(IDC_COPYRES), "c" + itoa(IDE_BLUR), "c" + itoa(IDC_BLEND)}
	run := func(what string, most float64) {
		was := map[string]rect{}
		for _, id := range watch {
			if r, ok := at(id); ok {
				was[id] = r
			}
		}
		dir := map[string]float64{}
		for i := 0; i < 90; i++ {
			u.frame(c, 1./144)
			for _, id := range watch {
				r, ok := at(id)
				if p, had := was[id]; ok && had {
					d := r.y - p.y
					if math.Abs(d) > most {
						t.Fatalf("%s: %s jumped %.1f px in frame %d", what, id, d, i)
					}
					if d*dir[id] < -.01 {
						t.Fatalf("%s: %s went one way and then back (frame %d: %.2f)", what, id, i, d)
					}
					if math.Abs(d) > .05 {
						dir[id] = d
					}
				}
				if delete(was, id); ok {
					was[id] = r
				}
			}
		}
	}
	for i := 0; i < 200; i++ {
		u.frame(c, 1./144)
	}
	if _, ok := at("c" + itoa(IDC_BLEND)); ok {
		t.Fatal("a queue with nothing in it has its button")
	}
	set := func(id, e int, txt string) {
		k := st.ctl[id]
		k.E, k.T = e, txt
		st.ctl[id] = k
	}
	run("still", 0)
	set(IDC_BLEND, 1, "Blend queue  (1)")
	run("a clip queued", 9)
	if _, ok := at("c" + itoa(IDC_BLEND)); !ok {
		t.Fatal("no Blend queue")
	}
	glidePic48(c, "acts_all")
	set(IDC_BLEND, 1, "Cancel")
	run("a blur running", 9)
	if _, ok := at("c" + itoa(IDC_BLENDKEEP)); !ok {
		t.Fatal("no Keep progress")
	}
	set(IDC_BLEND, 0, "Blend queue")
	run("a blur done", 9)
	st.q.Sel = nil
	for i := 0; i < 12; i++ {
		u.frame(c, 1./144)
	}
	glidePic48(c, "acts_mid")
	run("nothing picked", 12)
	if _, ok := at("c" + itoa(IDC_QREMOVE)); ok {
		t.Fatal("still there with nothing picked")
	}
	for _, h := range u.prevHits {
		if h.id == "share:clip" && h.hand {
			t.Fatal("a link of nothing")
		}
	}
	st.q.Sel = []int{1}
	run("picked", 12)
	for _, id := range watch[:5] {
		if _, ok := at(id); !ok {
			t.Fatal("missing", id)
		}
	}
	// back from the tray, with a different list: all in place in the first frame, nothing slides
	st.q.Sel = nil
	set(IDC_BLEND, 1, "Blend queue  (3)")
	u.reshown = true
	u.frame(c, 1./144)
	u.frame(c, 1./144)
	run("back from the tray", 0)
}

// A picture of another clip is never shown as this one's: the last blur's final frame, a removed clip's
func TestPicturesOfOtherClips(t *testing.T) {
	e := &Engine{}
	e.frameHook = func(slot, w, h int) *Frame { return &Frame{Seq: 9, W: 2, H: 2, Item: 4, Pix: make([]byte, 16)} }
	for i := 0; i < 3; i++ {
		if e.FrameOf(i, 4, 10, 10) == nil || e.FrameOf(i, 5, 10, 10) != nil || e.FrameOf(i, 0, 10, 10) != nil {
			t.Fatal(i)
		}
	}
}
