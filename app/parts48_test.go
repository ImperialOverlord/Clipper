package main

import (
	"bytes"
	"io"
	"testing"
)

func TestPartsReader48(t *testing.T) {
	whole := "abcdefghijklmnopqrstuvwxyz0123456789"
	p := partsReader48{whole[:5], whole[5:6], "", whole[6:20], whole[20:]}
	if p.size() != int64(len(whole)) {
		t.Fatal("size")
	}
	for off := 0; off <= len(whole); off++ {
		for n := 0; n <= len(whole)-off+2; n++ {
			b := make([]byte, n)
			k, err := p.ReadAt(b, int64(off))
			want := whole[off:min(len(whole), off+n)]
			if k != len(want) || !bytes.Equal(b[:k], []byte(want)) || (off+n > len(whole)) != (err == io.EOF) {
				t.Fatalf("off %d n %d: %q %v", off, n, b[:k], err)
			}
		}
	}
}
