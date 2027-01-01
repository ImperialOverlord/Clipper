package main

import (
	"encoding/base64"
	"encoding/json"
	"strings"
	"testing"
)

func TestClipName18(t *testing.T) {
	for in, want := range map[string][2]string{
		"Recording_2026-12-09_22-10-03":        {"Dec 9, 22:10", ""},
		"2026-12-09_22-10-03":                  {"Dec 9, 22:10", ""},
		"Minecraft_2026-01-02_05-06-07":        {"Minecraft", "Jan 2, 05:06"},
		"Minecraft 2026-01-02_05-06-07 - Blur": {"Minecraft Blur", "Jan 2, 05:06"},
		"R6 ace clutch":                        {"R6 ace clutch", ""},
		"run 2026-13-40_05-06-07":              {"run 2026-13-40_05-06-07", ""},
		"":                                     {"", ""},
	} {
		if a, b := clipName18(in); a != want[0] || b != want[1] {
			t.Errorf("%q: %q, %q", in, a, b)
		}
	}
}

// The pictures of the clips in the strip: asked for once by what's in view, kept under the clip's number, gone with the clip
func TestStripPictures(t *testing.T) {
	u, c := ui32(t)
	u.page = pageClips
	asked := func() (n int, last string) {
		for len(u.eng.out) > 0 {
			if s := strings.TrimSpace(<-u.eng.out); strings.HasPrefix(s, "shots\t") {
				n, last = n+1, s
			}
		}
		return
	}
	for range 5 {
		u.frame(c, .016)
	}
	n, last := asked()
	if n != 1 || !strings.HasPrefix(last, "shots\t12\t11\t") || strings.Contains(last, "\t1\t") {
		t.Fatal("asked ", n, " times: ", last)
	}
	raw := base64.StdEncoding.EncodeToString(make([]byte, 16*8*3/2))
	msg, _ := json.Marshal(map[string]any{"thumb": map[string]any{"x": -12, "w": 16, "h": 8, "d": raw}})
	u.eng.st.apply(msg)
	if th := u.eng.st.shot(12); th == nil || th.W != 16 || len(u.eng.st.thumbs) != 0 {
		t.Fatal("not kept")
	}
	for range 40 {
		u.frame(c, .016)
	}
	if n, _ := asked(); n != 0 || u.ui.strip.pics[12] == nil {
		t.Fatal("asked again, or not shown ", n)
	}
	u.eng.st.hellos++ // (a new engine knows nothing of it)
	u.frame(c, .016)
	if n, last := asked(); n != 1 || strings.Contains(last, "\t12") {
		t.Fatal("a new engine: ", n, last)
	}
	u.eng.st.q.Items = u.eng.st.q.Items[:11]
	u.frame(c, .016)
	if u.eng.st.shot(12) != nil || len(u.ui.strip.pics) != 0 {
		t.Fatal("the picture of a clip that's gone")
	}
}

// The panel's folds: each remembers by itself, the others stay as they are
func TestFolds18(t *testing.T) {
	u, c := ui32(t)
	u.page = pageClips
	u.eng.st.ed = EdState{A: 1, ID: 1, Path: "clip.mp4", N: 10, Dur: 1, Tr: []Track{{N: 2, Name: "Speakers", Gain: 100, Dc: 1}}}
	run := func() {
		for range 40 {
			u.frame(c, .016)
		}
	}
	press := func(id string) {
		t.Helper()
		e := point32(t, u, id, evDown)
		up := e
		up.k = evUp
		u.events = []event{e, up}
		run()
	}
	has := func(id string) bool { _, ok := hitOf(u, id); return ok }
	run()
	if !has("level:1:2") || has("filename:1") || has("export:sequence") {
		t.Fatal("not as it comes")
	}
	press("fold:file")
	press("fold:sound")
	if has("level:1:2") || !has("filename:1") {
		t.Fatal("not turned over")
	}
	b, _ := json.Marshal(u.set)
	var s Settings
	json.Unmarshal(b, &s)
	if s.Folds["sound"] || !s.Folds["file"] || len(s.Folds) != 2 {
		t.Fatal("not kept: ", s.Folds)
	}
}
