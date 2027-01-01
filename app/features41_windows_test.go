package main

import (
	"slices"
	"strings"
	"testing"
)

func TestLibraryRetry41(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageLibrary
	u.eng.st.ctl[IDL_DELETE] = Ctl{I: IDL_DELETE, E: 1, C: "b"}
	u.eng.st.lib.Items[0].Sel = 1
	u.frame(c, .016)
	want := func(s string) {
		t.Helper()
		for len(u.eng.out) > 0 {
			if strings.TrimSpace(<-u.eng.out) == s {
				return
			}
		}
		t.Fatal("missing", s)
	}
	offer := func(token string) {
		u.eng.captureMessage([]byte(`{"confirm":"` + token + `","message":"Remove clip?","action":"Recycle"}`))
	}
	for i := 0; i < 8; i++ {
		id := IDL_DELETE
		switch i % 4 {
		case 0:
			u.events = []event{{k: evKey, vk: 0x2e}}
			u.frame(c, .016)
		case 1:
			press36(t, u, c, "c"+itoa(id))
		default:
			e := point32(t, u, "lib:1", evDown)
			e.btn = 2
			u.events = []event{e}
			u.frame(c, .016)
			u.frame(c, .32)
			row := slices.Index(u.pop.opts, "Move to Recycle Bin...")
			if i%4 == 3 {
				id = IDL_DELNOW
				row = slices.Index(u.pop.opts, "Delete permanently...")
			}
			press36(t, u, c, "pop:"+itoa(row))
			u.frame(c, .55)
		}
		want("click\t" + itoa(id))
		if i == 1 {
			u.edit = &textEdit{id: "search"}
		}
		if i == 2 {
			offer("unanswered")
		}
		token := "test-" + itoa(i)
		offer(token)
		u.frame(c, .016)
		if u.dialog == nil || u.dialog.token != token {
			t.Fatal("prompt", i)
		}
		answer := "no"
		if i >= 4 {
			answer = "yes"
		}
		press36(t, u, c, "files:"+answer)
		want("confirm\t" + token + "\t" + answer)
		if u.dialog != nil {
			t.Fatal("still open", i)
		}
	}
}
func TestMenuMotion41(t *testing.T) {
	u, c := fixture36(t)
	u.page = pageSettings
	u.set.Glass.Motion = 0
	u.frame(c, .016)
	press36(t, u, c, "cue0")
	u.frame(c, .4)
	p := u.pop
	page := u.scroll["settings"].pos
	wheel := func(delta float64) {
		u.events = []event{{k: evWheel, x: p.box.cx(), y: p.box.cy(), d: delta}}
		u.frame(c, .005)
	}
	for _, hz := range []int{60, 144, 360} {
		wheel(-1)
		for i := 0; i < hz/10; i++ {
			prev := p.scrollPos
			u.frame(c, 1/float64(hz))
			if p.scrollPos <= prev || p.scrollPos >= 3 {
				t.Fatal(hz, i, p.scrollPos)
			}
		}
		u.frame(c, .25)
		if p.scrollPos != 3 || page != u.scroll["settings"].pos {
			t.Fatal(hz, "settling")
		}
		wheel(1)
		u.frame(c, .25)
		if p.scrollPos != 0 {
			t.Fatal(hz, "reverse")
		}
	}
	for i := 0; i < 12; i++ {
		wheel(-.125)
	}
	if p.scrollPos <= 0 || p.scrollPos >= p.scroll {
		t.Fatal("continuous input did not advance smoothly")
	}
	wheel(20)
	u.frame(c, .25)
	u.set.Glass.Motion = -1
	wheel(-1)
	if p.scrollPos != 3 {
		t.Fatal("instant")
	}
}
