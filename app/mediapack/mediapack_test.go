package mediapack

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"io"
	"math/rand"
	"os"
	"strings"
	"testing"
	"time"
)

func TestCalls(t *testing.T) {
	r := rand.New(rand.NewSource(1))
	for k := 0; k < 3000; k++ {
		b := make([]byte, r.Intn(400))
		for i := range b {
			b[i] = []byte{0xE8, 0xE9, 0, 0xFF, 1, byte(r.Intn(256))}[r.Intn(6)]
		}
		was := append([]byte(nil), b...)
		Calls(b, true)
		Calls(b, false)
		if !bytes.Equal(b, was) {
			t.Fatal("not the same back")
		}
	}
}

func parts(t *testing.T) []byte {
	var b []byte
	for i := 0; i < 2; i++ {
		p, err := os.ReadFile("../media48.part" + string(rune('0'+i)))
		if err != nil {
			t.Skip(err)
		}
		b = append(b, p...)
	}
	return b
}

// both tools come back as they were made
func TestUnpack(t *testing.T) {
	b := parts(t)
	var f [2][]byte
	at := time.Now()
	if err := Unpack(bytes.NewReader(b), func(i, n int) []byte { f[i] = make([]byte, n); return f[i] }); err != nil {
		t.Fatal(err)
	}
	t.Log(time.Since(at))
	for i, want := range []string{"ED8F66CB877087A96F5BBB40A2944F0E764F2AD8870D5CB647360D912E62BC07", "DF0199F606FAA88E9AD192732A7C3987ACFB647663534C297772E17730611A08"} {
		if h := sha256.Sum256(f[i]); strings.ToUpper(hex.EncodeToString(h[:])) != want {
			t.Error("file", i, "isn't what was packed")
		}
	}
}

// damaged and cut data: an error or wrong bytes (the caller has the checksum), never a crash
func TestDamaged(t *testing.T) {
	b := parts(t)
	r := rand.New(rand.NewSource(2))
	for k := 0; k < 60; k++ {
		q := append([]byte(nil), b[:200000]...)
		binary.LittleEndian.PutUint64(q, uint64(1+r.Intn(3<<20)))
		binary.LittleEndian.PutUint64(q[8:], uint64(r.Intn(3<<20)))
		for i := r.Intn(4); i >= 0; i-- {
			q[32+r.Intn(20000)] ^= byte(1 + r.Intn(255))
		}
		if k%3 == 0 {
			q = q[:r.Intn(len(q))]
		}
		Unpack(io.LimitReader(bytes.NewReader(q), 1<<30), func(i, n int) []byte { return make([]byte, n) })
	}
}
