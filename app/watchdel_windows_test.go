package main

import (
	"errors"
	"os"
	"path/filepath"
	"slices"
	"testing"
	"time"
)

// deleting while watching: the clip on screen, only that one, and on to the next
func TestWatchDelete(t *testing.T) {
	u, c := fixture36(t)
	dir := t.TempDir()
	var all []string
	u.eng.st.lib.Items = nil
	for i, n := range []string{"one", "two", "three", "four", "five"} {
		p := filepath.Join(dir, n+".mkv")
		os.WriteFile(p, []byte(n), 0600)
		all = append(all, p)
		u.eng.st.lib.Items = append(u.eng.st.lib.Items, LibItem{P: p, X: i + 1, Sel: i / 4}) // (the grid has another one selected)
	}
	old := binFile
	defer func() { binFile = old }()
	var gone []string
	took := make(chan string, 64)
	binFile = func(p string) error { took <- p; return os.Remove(p) }
	a := u.ui
	u.page = pageLibrary
	u.frame(c, .016)
	settle := func() {
		t.Helper()
		for end := time.Now().Add(5 * time.Second); a.bin.busy > 0 || u.hero != nil; u.frame(c, .016) {
			if time.Now().After(end) {
				t.Fatal("not settled")
			}
			time.Sleep(2 * time.Millisecond)
		}
		for len(took) > 0 {
			gone = append(gone, <-took)
		}
		for _, p := range all {
			_, e := os.Stat(p)
			if (e != nil) != slices.Contains(gone, p) {
				t.Fatal("wrong clip", p, gone)
			}
		}
		a.bin.last = time.Time{}
		u.frame(c, .016)
	}
	is := func(path string, n int) {
		t.Helper()
		if a.watch.path != path || len(gone) != n || path != "" && a.watch.items[a.watch.index] != path {
			t.Fatal(a.watch.path, "not", path, gone)
		}
	}
	a.openWatch(all[1])
	order := slices.Clone(a.watch.items)
	if len(order) != 5 {
		t.Fatal(order)
	}
	at := a.watch.index
	for range 60 {
		u.frame(c, .016)
	}
	// two clicks in a row: one clip
	d := point32(t, u, "watch:delete", evDown)
	up := d
	up.k = evUp
	u.events = []event{d, up}
	u.frame(c, .016)
	next := order[(at+1)%5]
	if a.watch.path != next {
		t.Fatal("not on to the next", a.watch.path)
	}
	if u.hero == nil || u.hero.kind != 's' || u.hero.path != next {
		t.Fatal("it didn't slide in")
	}
	u.events = []event{d, up}
	for range 60 { // (also once the next one has slid in)
		u.frame(c, .016)
		u.events = append(u.events, d, up)
	}
	u.events = nil
	settle()
	is(next, 1)
	if gone[0] != all[1] {
		t.Fatal(gone)
	}
	// the button went down on another clip than it came up on: nothing
	p := point32(t, u, "watch:delete", evDown)
	u.events = []event{p}
	u.frame(c, .016)
	a.stepWatch(1)
	settle()
	other := a.watch.path
	p.k = evUp
	u.events = []event{p}
	u.frame(c, .016)
	settle()
	is(other, 1)
	// the key, held down: one clip
	a.stepWatch(-1)
	settle()
	u.events = []event{{k: evKey, vk: 46}, {k: evKey, vk: 46, held: true}}
	u.frame(c, .016)
	settle()
	u.events = []event{{k: evKey, vk: 46, held: true}}
	u.frame(c, .016)
	settle()
	is(other, 2)
	if gone[1] != next {
		t.Fatal(gone)
	}
	// being blurred: kept
	u.eng.st.q.Items = []QItem{{ID: 1, Path: other, St: 1}}
	a.watchDelete(other)
	is(other, 2)
	u.eng.st.q.Items = nil
	for range 30 { // (the live view of the blur goes)
		u.frame(c, .05)
	}
	settle()
	is(other, 2)
	// one that won't go: back among the clips, in its place
	before := slices.Clone(a.watch.items)
	binFile = func(string) error { return errors.New("another app has it open") }
	press36(t, u, c, "watch:delete")
	settle()
	if !slices.Equal(a.watch.items, before) || a.watch.items[a.watch.index] != a.watch.path || a.watch.path == other {
		t.Fatal(a.watch.items, before, a.watch.path)
	}
	binFile = func(p string) error { took <- p; return os.Remove(p) }
	// the last one in the list: back to the one before it; the only one: back to the Library
	for a.watch.index != len(a.watch.items)-1 {
		a.stepWatch(1)
		settle()
	}
	prev := a.watch.items[len(a.watch.items)-2]
	press36(t, u, c, "watch:delete")
	settle()
	is(prev, 3)
	for n := 4; n <= 5; n++ {
		press36(t, u, c, "watch:delete")
		settle()
	}
	is("", 5)
}

// the real thing: this file goes to the Recycle Bin, its neighbours stay, and one that's in use stays too
func TestRecycleFile(t *testing.T) {
	dir := t.TempDir()
	a, b := filepath.Join(dir, "clip [1].mkv"), filepath.Join(dir, "clip [1] é 2.mkv")
	for _, p := range []string{a, b} {
		if e := os.WriteFile(p, []byte(p), 0600); e != nil {
			t.Fatal(e)
		}
	}
	f, e := os.Open(b)
	if e != nil {
		t.Fatal(e)
	}
	go func() { time.Sleep(300 * time.Millisecond); f.Close() }()
	if e := recycleFile18(b); e != nil {
		t.Fatal(e)
	}
	if _, e := os.Stat(b); e == nil {
		t.Fatal("still there")
	}
	if got, _ := os.ReadFile(a); string(got) != a {
		t.Fatal("the other one went")
	}
	for _, p := range []string{b, dir + `\*.mkv`, "clip [1].mkv", ""} {
		if recycleFile18(p) == nil {
			t.Fatal(p)
		}
	}
	if _, e := os.Stat(a); e != nil {
		t.Fatal(e)
	}
}
