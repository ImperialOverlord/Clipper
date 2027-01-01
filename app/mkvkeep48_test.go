package main

import (
	"bytes"
	"os"
	"path/filepath"
	"testing"
)

func el48(id uint32, wide bool, body ...[]byte) []byte {
	b := bytes.Join(body, nil)
	var o []byte
	for k := 3; k >= 0; k-- {
		if c := byte(id >> (8 * k)); c != 0 || len(o) > 0 {
			o = append(o, c)
		}
	}
	if wide {
		n := len(b)
		o = append(o, 1, 0, 0, 0, byte(n>>24), byte(n>>16), byte(n>>8), byte(n))
	} else {
		o = append(o, 0x40|byte(len(b)>>8), byte(len(b)))
	}
	return append(o, b...)
}

func TestKeepAttachments48(t *testing.T) {
	dir := t.TempDir()
	head := el48(0x1A45DFA3, false, bytes.Repeat([]byte{0xEC}, 20))
	cluster := func(c byte, n int) []byte { return el48(0x1F43B675, true, bytes.Repeat([]byte{c}, n)) }
	data := el48(0x1941A469, false, el48(0x61A7, false, []byte("clipper-cursor.bin and what is in it")))
	from, to, plain := filepath.Join(dir, "a.mkv"), filepath.Join(dir, "b.mkv"), filepath.Join(dir, "c.mkv")
	os.WriteFile(from, append(append([]byte{}, head...), el48(0x18538067, true, cluster(1, 5000), cluster(2, 70000), data, el48(0x1C53BB6B, false, []byte{1, 2, 3}))...), 0o600)
	made := append(append([]byte{}, head...), el48(0x18538067, true, cluster(9, 3000), cluster(8, 400))...)
	os.WriteFile(to, made, 0o600)
	if err := keepAttachments48(from, to); err != nil {
		t.Fatal(err)
	}
	got, _ := os.ReadFile(to)
	want := append(append([]byte{}, head...), el48(0x18538067, true, cluster(9, 3000), cluster(8, 400), data)...)
	if !bytes.Equal(got, want) {
		t.Fatalf("%d bytes, want %d: the attachments behind everything else, the segment that much longer", len(got), len(want))
	}
	// nothing to keep, something that isn't a Matroska file, one cut off: the result stays as it is
	os.WriteFile(plain, made, 0o600)
	if err := keepAttachments48(plain, to); err != nil {
		t.Fatal(err)
	}
	for i, b := range [][]byte{[]byte("ftypisom, an MP4"), {}, {0}, head, append(append([]byte{}, head...), 0x18, 0x53)} {
		os.WriteFile(plain, b, 0o600)
		if keepAttachments48(plain, to) == nil {
			t.Errorf("%d: no error", i)
		}
		if keepAttachments48(from, plain) == nil {
			t.Errorf("%d: written into something else", i)
		}
	}
	if after, _ := os.ReadFile(to); !bytes.Equal(after, want) {
		t.Fatal("changed")
	}
}
