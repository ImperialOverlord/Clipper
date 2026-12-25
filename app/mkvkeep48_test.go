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

func TestKeyframeList48(t *testing.T) {
	u := func(id uint32, v uint32) []byte {
		return el48(id, false, []byte{byte(v >> 24), byte(v >> 16), byte(v >> 8), byte(v)})
	}
	head := el48(0x1A45DFA3, false, bytes.Repeat([]byte{0xEC}, 20))
	info := el48(0x1549A966, false, u(0x2AD7B1, 1000000))
	cluster := el48(0x1F43B675, true, bytes.Repeat([]byte{7}, 9000))
	cues := el48(0x1C53BB6B, false, el48(0xBB, false, u(0xB3, 0)), el48(0xBB, false, u(0xB3, 2000)), el48(0xBB, false, u(0xB3, 4017)))
	seek := func(at uint32) []byte {
		return el48(0x114D9B74, false, el48(0x4DBB, false, u(0x53AB, 0x1C53BB6B), u(0x53AC, at)))
	}
	want := []float64{0, 2, 4.017}
	for i, parts := range [][][]byte{
		{seek(uint32(len(seek(0)) + len(info) + 3*len(cluster))), info, cluster, cluster, cluster, cues}, // (the list found through the file's own index)
		{info, cluster, cluster, cues}, // (no index: past the pictures)
	} {
		b := append(append([]byte{}, head...), el48(0x18538067, true, parts...)...)
		got, ok := mkvKeys48(bytes.NewReader(b), int64(len(b)))
		if !ok || len(got) != 3 || got[0] != want[0] || got[1] != want[1] || got[2] != want[2] {
			t.Errorf("%d: %v %v", i, got, ok)
		}
		if _, ok := mkvKeys48(bytes.NewReader(b[:len(b)-30]), int64(len(b)-30)); ok {
			t.Errorf("%d: a list from a file cut off", i)
		}
	}
	for _, b := range [][]byte{nil, []byte("ftypisom"), head} {
		if _, ok := mkvKeys48(bytes.NewReader(b), int64(len(b))); ok {
			t.Error("a list out of nothing")
		}
	}
}
