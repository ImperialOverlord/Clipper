package main

import "testing"

// With an AMD or Intel GPU everything that blurs is greyed out and says why; trimming and plain exports still work.
func TestNoBlur488(t *testing.T) {
	u, c := fixture36(t)
	for id, n := range map[int]string{IDE_BLUR: "Blur now", IDE_QUEUE: "Add to queue", IDE_TRIMONLY: "Export only", IDE_PREVIEW: "Preview blur", IDC_BLEND: "Blend queue", IDE_IN: "Start", IDE_OUT: "End"} {
		u.eng.st.ctl[id] = Ctl{I: id, E: 1, C: "b", T: n}
	}
	for _, id := range []int{IDC_AUTO, IDC_AUTOCFG} {
		u.eng.st.ctl[id] = Ctl{I: id, E: 1, C: "k", T: "x"}
	}
	u.eng.st.ctl[IDC_CFGSEL] = Ctl{I: IDC_CFGSEL, E: 1, C: "c", O: []string{"Config 1", "Config 2", "Config 3"}}
	u.eng.st.ed = EdState{A: 1, ID: 1, Path: `C:\clip.mkv`, Dur: 5, R: 60, N: 300}
	u.page = pageClips
	u.ui.exportMore = true
	u.eng.st.ctl[IDC_BLEND] = Ctl{I: IDC_BLEND, E: 1, C: "b", T: "Blend queue (1)"}
	hits := func() map[string]hit {
		u.full = true
		for i := 0; i < 15; i++ {
			u.frame(c, .1)
		}
		m := map[string]hit{}
		for _, h := range u.hits {
			m[h.id] = h
		}
		return m
	}
	blur := []string{"c" + itoa(IDE_BLUR), "c" + itoa(IDE_QUEUE), "c" + itoa(IDC_BLEND), "c" + itoa(IDC_AUTO), "c" + itoa(IDC_AUTOCFG), "c" + itoa(IDC_CFGSEL), "cfg:favorite", "editcfg", "export:sequence", "tpv"}
	for _, off := range []int{0, 1} {
		u.eng.st.misc.NoBlur = off
		m := hits()
		for _, id := range blur {
			h, ok := m[id]
			if !ok {
				t.Fatal("missing", id)
			}
			if off == 1 && (h.hand || h.tip != noBlurTip) {
				t.Error(id, "still on, or doesn't say why:", h.hand, h.tip)
			}
			if off == 0 && (!h.hand || h.tip == noBlurTip) {
				t.Error(id, "off with a GPU that blurs")
			}
		}
		if h := m["c"+itoa(IDE_TRIMONLY)]; !h.hand || h.tip == noBlurTip {
			t.Error("Export only isn't available", off)
		}
	}

	u.eng.st.ctl[IDC_BLEND] = Ctl{I: IDC_BLEND, E: 1, C: "b", T: "Cancel"}
	if h := hits()["c"+itoa(IDC_BLEND)]; !h.hand {
		t.Error("a running export can't be cancelled")
	}
	// hovering a greyed one shows the reason
	h := hits()["c"+itoa(IDE_BLUR)]
	u.events = []event{{k: evMove, x: h.r.cx(), y: h.r.cy()}}
	u.frame(c, .1)
	if g := u.hitAt(h.r.cx(), h.r.cy()); g == nil || g.tip != noBlurTip || u.tipText != noBlurTip {
		t.Error("no hover text on a greyed button:", u.tipText)
	}
	for i := 0; i < 5; i++ {
		u.frame(c, .1)
	}
	shot488(c, "noblur")
}
