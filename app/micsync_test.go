package main

import (
	"slices"
	"testing"
)

// Sync goes with the clip's other edits: undo sends the engine what it was
func TestSyncState18(t *testing.T) {
	ed := EdState{ID: 7, Tr: []Track{{N: 2, Gain: 100}, {N: 3, Gain: 80, La: 37319, Mo: 1}}}
	got := stateArgs43(ed)
	if want := []string{"ed43", "state", "7", "0", "0", "3:80", "-3", "3@37319"}; !slices.Equal(got, want) {
		t.Fatal(got)
	}
	ed.Tr[1].La = 0
	if got = stateArgs43(ed); slices.Contains(got, "3@37319") {
		t.Fatal("undone, but still sent")
	}
}

// what the engine found belongs to one clip, and to its tracks as they're counted here
func TestMicLate18(t *testing.T) {
	st := newEngineState()
	st.apply([]byte(`{"mics":{"p":"C:\\a.mkv","l":[0,37319]}}`))
	a := &appUI{u: &UI{eng: &Engine{st: st}}}
	if a.micLate18(`C:\a.mkv`, 1, 2) != 37319 || a.micLate18(`C:\a.mkv`, 0, 2) != 0 || a.micLate18(`C:\a.mkv`, 1, 3) != 0 {
		t.Fatal("wrong track")
	}
}
