package main

import (
	"crypto/sha256"
	"encoding/binary"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func press36(t *testing.T, u *UI, c *mCanvas, id string) {
	t.Helper()
	p := point32(t, u, id, evDown)
	up := p
	up.k = evUp
	u.events = []event{p, up}
	u.frame(c, .016)
}
func fixture36(t *testing.T) (*UI, *mCanvas) {
	u, c := ui32(t)
	for id, v := range map[int]string{IDC_DIR: "C:\\Videos", IDC_FPS: "60", IDC_LEN: "30", IDC_CQ: "24", IDC_BR: "80", IDC_APPLY: "Apply", IDC_BROWSE: "Browse", IDC_DEVS: "", IDC_HK: "", IDC_RECKEY: "", IDC_MON: "", IDC_CAPMETHOD: "", IDC_AFMT: "", IDC_RC: "", IDC_RES: "", IDC_CODEC: "", IDC_PRESET: ""} {
		u.eng.st.ctl[id] = Ctl{I: id, E: 1, C: "e", T: v, O: []string{"Default", "Other"}}
	}
	return u, c
}
func TestGuide36(t *testing.T) {
	u, c := fixture36(t)
	if !freshSetup() {
		t.Fatal("clean profile")
	}
	dir := filepath.Dir(settingsPath())
	os.MkdirAll(dir, 0755)
	if err := os.WriteFile(filepath.Join(dir, "clipper.ini"), []byte("test"), 0600); err != nil {
		t.Fatal(err)
	}
	if freshSetup() {
		t.Fatal("legacy profile")
	}
	u.set.SetupPending = true
	u.frame(c, .016)
	if u.dialog != nil {
		t.Fatal("before update")
	}
	q := &question{id: "update", title: "Check", yes: "Update", no: "Later", answer: make(chan bool, 1)}
	u.questions <- q
	u.frame(c, .016)
	press36(t, u, c, "update:no")
	if u.dialog != nil {
		t.Fatal("setup too early")
	}
	u.startupDone.Store(true)
	u.frame(c, .016)
	press36(t, u, c, "setup:yes")
	for n := 1; n <= len(guide); n++ {
		if u.setup != n {
			t.Fatalf("step %d got %d %s", n, u.setup, u.setupError)
		}
		switch n {
		case 1:
			point32(t, u, "c"+itoa(IDC_BROWSE), evDown)
		case 2:
			press36(t, u, c, "guide:back")
			if u.setup != 1 {
				t.Fatal("back")
			}
			press36(t, u, c, "guide:next")
		case 3:
			press36(t, u, c, "guide:fps120")
			if u.ui.ctl(IDC_FPS).T != "120" {
				t.Fatal("fps")
			}
		case 5:
			press36(t, u, c, "c"+itoa(IDC_HK))
			u.events = []event{{k: evKey, vk: 'G', mods: 1}}
			u.frame(c, .016)
		case 6:
			press36(t, u, c, "rt:add")
			if u.pop == nil {
				t.Fatal("audio")
			}
			u.t += .4
			u.frame(c, .016)
			press36(t, u, c, "pop:0")
			for i := 0; i < 40; i++ {
				u.frame(c, .016)
			}
		case 8:
			press36(t, u, c, "alerts:on")
			if !u.set.ShowSave {
				t.Fatal("overlay setting")
			}
		}
		press36(t, u, c, "guide:next")
	}
	if u.setup != 0 || u.set.SetupPending || u.offerSetup() {
		t.Fatal("setup repeated")
	}
	var commands string
	for len(u.eng.out) > 0 {
		commands += <-u.eng.out
	}
	for _, cmd := range []string{"trkadd\t0", "click\t" + itoa(IDC_APPLY), "set\t" + itoa(IDC_HK)} {
		if !strings.Contains(commands, cmd) {
			t.Fatal(cmd, commands)
		}
	}
	if err := u.saveForUpdate(); err != nil {
		t.Fatal(err)
	}
	if loadSettings().SetupPending {
		t.Fatal("persisted")
	}
}
func TestConfirm36(t *testing.T) {
	u, c := fixture36(t)
	for _, yes := range []bool{false, true} {
		u.eng.captureMessage([]byte(`{"confirm":"abc","message":"Recycle file?","action":"Recycle"}`))
		u.frame(c, .016)
		id := "no"
		if yes {
			id = "yes"
		}
		press36(t, u, c, "files:"+id)
		found := false
		for len(u.eng.out) > 0 {
			if strings.TrimSpace(<-u.eng.out) == "confirm\tabc\t"+id {
				found = true
			}
		}
		if !found {
			t.Fatal("answer", id)
		}
	}
}
func TestEffects36(t *testing.T) {
	seen := map[[32]byte]bool{}
	for k := 1; k <= 3; k++ {
		for i := 1; i < len(instruments[k-1]); i++ {
			b := cueWAV(k, i)
			if len(b) < 8000 || int(binary.LittleEndian.Uint32(b[40:])) != len(b)-44 || binary.LittleEndian.Uint16(b[len(b)-2:]) != 0 {
				t.Fatal("wave", k, i)
			}
			h := sha256.Sum256(b)
			if seen[h] {
				t.Fatal("duplicate")
			}
			seen[h] = true
		}
	}
	u, c := fixture36(t)
	u.frame(c, .016)
	for p := 0; p < 6; p++ {
		x, y := alertBounds([4]int32{-1920, 0, 0, 1080}, 286, 94, p, 8)
		dx, _ := alertMotion(.1, 1, p < 3, 286)
		if (dx < 0) != (p < 3) || x >= 0 || y != []int{8, 493, 978}[p%3] {
			t.Fatal("position", p)
		}
	}
	for i := 1; i <= 3; i++ {
		u.eng.captureMessage([]byte(`{"captureEvent":` + itoa(i) + "}"))
		select {
		case got := <-u.eng.signals:
			if got != i {
				t.Fatal(got)
			}
		case <-time.After(time.Second):
			t.Fatal("event")
		}
		for _, sec := range []float64{.1, .5, 1.2} {
			drawSignal(c, 1, sec, i, u.accent)
		}
	}
}
