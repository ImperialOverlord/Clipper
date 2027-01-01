package main

import (
	"strings"
	"testing"
)

// With an AMD or Intel GPU nothing that blurs is greyed out: every button that does asks first. Continue blurs, Cancel doesn't
func TestOtherGPU(t *testing.T) {
	u, c := ui32(t)
	a := u.ui
	st := u.eng.st
	st.q.Items = st.q.Items[:2]
	for id, n := range map[int]string{IDE_BLUR: "Blur now", IDE_QUEUE: "Add to queue", IDE_TRIMONLY: "Export only", IDE_PREVIEW: "Preview blur", IDC_BLEND: "Blend queue (1)", IDE_IN: "Start", IDE_OUT: "End"} {
		st.ctl[id] = Ctl{I: id, E: 1, C: "b", T: n}
	}
	for _, id := range []int{IDC_AUTO, IDC_AUTOCFG, IDC_WATCH} {
		st.ctl[id] = Ctl{I: id, E: 1, C: "k", T: "x"}
	}
	st.ctl[IDC_CFGSEL] = Ctl{I: IDC_CFGSEL, E: 1, C: "c", O: []string{"Config 1", "Config 2", "Config 3"}}
	st.ed = EdState{A: 1, ID: 1, Path: `C:\clip.mkv`, Dur: 5, R: 60, N: 300}
	st.misc.NoBlur = 1
	u.set.InlineLive = "no"
	u.page = pageClips
	u.set.Folds = map[string]bool{"more": true, "file": true}
	frames := func() {
		u.full = true
		for range 20 {
			u.frame(c, .1)
		}
	}
	at := func(id string) (hit, bool) {
		for _, h := range u.hits {
			if h.id == id {
				return h, true
			}
		}
		return hit{}, false
	}
	sent := func() (o string) {
		for {
			select {
			case l := <-u.eng.out:
				o += l + "\n"
			default:
				return
			}
		}
	}
	press := func(id string) {
		t.Helper()
		h, ok := at(id)
		if !ok {
			t.Fatal("no ", id)
		}
		x, y := h.r.cx(), h.r.cy()
		u.events = []event{{k: evMove, x: x, y: y}, {k: evDown, x: x, y: y}, {k: evUp, x: x, y: y}}
		frames()
	}
	ct := func(id int) string { return "c" + itoa(id) }
	frames()
	u.scroll["insp"].target = u.scroll["insp"].max
	frames()
	for _, id := range []string{ct(IDE_BLUR), ct(IDE_QUEUE), ct(IDC_BLEND), "export:sequence", "tpv"} {
		if h, ok := at(id); !ok || !h.hand {
			t.Error(id, " greyed out or missing")
		}
	}
	u.scroll["insp"].target = 0
	frames()
	for _, id := range []string{ct(IDC_AUTO), ct(IDC_AUTOCFG), ct(IDC_CFGSEL), "cfg:favorite", "editcfg"} {
		if h, ok := at(id); !ok || !h.hand {
			t.Error(id, " greyed out or missing")
		}
	}
	blur := "click\t" + itoa(IDE_BLUR)

	press(ct(IDE_TRIMONLY)) // a plain export has nothing to warn about
	if u.dialog != nil || !strings.Contains(sent(), "click\t"+itoa(IDE_TRIMONLY)) {
		t.Fatal("Export only asks")
	}
	for _, id := range []string{ct(IDE_BLUR), ct(IDE_QUEUE), "tpv"} { // asked, and Cancel means no
		press(id)
		if u.dialog == nil || u.dialog.title != gpuWarnTitle || strings.Contains(sent(), "click") {
			t.Fatal(id, " doesn't ask first")
		}
		press("gpu:no")
		if s := sent(); u.dialog != nil || strings.Contains(s, "click") || strings.Contains(s, "preview") || a.preview {
			t.Fatal(id, " went on after Cancel: ", s)
		}
	}
	if w := a; w.blurs(IDC_WATCH, Ctl{K: 1}) || !w.blurs(IDC_WATCH, Ctl{}) || w.blurs(IDC_BLEND, Ctl{T: "Cancel"}) {
		t.Fatal("asks at the wrong time")
	}
	st.q.Items[0].St, st.q.Items[0].Blur = 0, 1
	for range 2 { // every time
		for id, want := range map[string]string{ct(IDE_BLUR): blur, ct(IDE_QUEUE): "click\t" + itoa(IDE_QUEUE), ct(IDC_BLEND): "click\t" + itoa(IDC_BLEND), "tpv": "preview"} {
			press(id)
			if u.dialog == nil {
				t.Fatal(id, " doesn't ask")
			}
			press("gpu:yes")
			if s := sent(); u.dialog != nil || strings.Count(s, want) != 1 {
				t.Fatal(id, ": Continue doesn't: ", s)
			}
		}
	}
	u.set.InlineLive = "" // the question about live renders comes after it, as ever
	press(ct(IDE_BLUR))
	if a.askLive {
		t.Fatal("both at once")
	}
	press("gpu:yes")
	if !a.askLive {
		t.Fatal("the live question is gone")
	}
	press("live:no")
	sent()

	// an NVIDIA GPU: never
	st.misc.NoBlur = 0
	frames()
	sent()
	press(ct(IDE_BLUR))
	if u.dialog != nil || !strings.Contains(sent(), blur) {
		t.Fatal("warned with an NVIDIA GPU")
	}
}
