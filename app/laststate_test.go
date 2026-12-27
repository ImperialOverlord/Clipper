package main

import (
	"os"
	"path/filepath"
	"strconv"
	"testing"
)

// The page shown before the engine has answered: only ever last time's own, whole and of these settings; and nothing on it that goes by
// a place in a list can be picked until the engine's list is there.
func TestLastState17(t *testing.T) {
	d := t.TempDir()
	t.Setenv("LOCALAPPDATA", d)
	t.Setenv("APPDATA", d)
	ini := filepath.Join(d, "Clipper", "clipper.ini")
	os.MkdirAll(filepath.Dir(ini), 0o755)
	os.WriteFile(ini, []byte("[clipper]\nfps=60\n"), 0o644)
	st := newEngineState()
	if st.loadLast() {
		t.Fatal("something out of nothing")
	}
	st.saveLast()
	if _, err := os.Stat(lastStatePath()); err == nil {
		t.Fatal("an empty page was kept")
	}
	st.apply([]byte(`{"hello":1,"ctl":[{"i":` + strconv.Itoa(IDC_MON) + `,"e":1,"o":["one","two"]},{"i":` + strconv.Itoa(IDC_STATUS) + `,"t":"Recording"}],"baseDir":"C:\\V"}`))
	st.saveLast()
	whole, err := os.ReadFile(lastStatePath())
	if err != nil {
		t.Fatal(err)
	}
	b := newEngineState()
	if !b.loadLast() || len(b.ctl[IDC_MON].O) != 2 || b.ctl[IDC_STATUS].T != "" || b.baseDir != `C:\V` {
		t.Fatalf("not as it was: %+v", b.ctl)
	}
	if ok, _ := b.Ready(); !ok {
		t.Fatal("not shown")
	}
	held := [][]string{{"trkadd", "1"}, {"set", strconv.Itoa(IDC_MON), "1"}, {"lsel", "3"}, {"qact", "0"}}
	for _, f := range held {
		if !b.notYet(f...) {
			t.Error("went out by last time's list:", f)
		}
	}
	if b.notYet("set", strconv.Itoa(IDC_FPS), "60") || b.notYet("click", "1") {
		t.Error("held back for no reason")
	}
	b.apply([]byte(`{"hello":1}`))
	b.apply([]byte(`{"ctl":[{"i":` + strconv.Itoa(IDC_MON) + `}],"q":{},"lib":{"gen":1}}`))
	for _, f := range held {
		if b.notYet(f...) {
			t.Error("still held back:", f)
		}
	}
	// damaged, cut off, empty, of other settings
	for _, n := range []int{0, 10, 32, 40, len(whole) / 2, len(whole) - 1} {
		os.WriteFile(lastStatePath(), whole[:n], 0o644)
		if newEngineState().loadLast() {
			t.Error("a file cut off at", n, "was used")
		}
	}
	for i := 0; i < len(whole); i += 7 {
		x := append([]byte(nil), whole...)
		x[i] ^= 0x41
		os.WriteFile(lastStatePath(), x, 0o644)
		if newEngineState().loadLast() {
			t.Fatal("a damaged file was used, byte", i)
		}
	}
	os.WriteFile(lastStatePath(), whole, 0o644)
	os.WriteFile(ini, []byte("[clipper]\nfps=120\n"), 0o644)
	if newEngineState().loadLast() {
		t.Error("used though the settings have changed since")
	}
}
