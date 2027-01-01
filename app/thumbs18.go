package main

// The library's pictures are made once. They stay in memory for the clips seen lately, by their files, and on the disk for the next start: a page
// that's opened again has them at once instead of reading every clip anew. A file that has changed is another file.

import (
	"bytes"
	"crypto/sha256"
	"encoding/binary"
	"encoding/hex"
	"image"
	"image/jpeg"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"sync"
)

type fileKey18 struct {
	p    string
	z, m int64
}

func keyOf18(it LibItem) fileKey18 { return fileKey18{it.P, it.Z, it.M} }

const thumbFiles18 = 3000 // as many are kept on the disk (some 15 KB each)

func thumbDir18() string {
	d := os.Getenv("LOCALAPPDATA")
	if d == "" {
		return ""
	}
	return filepath.Join(d, "Clipper", "cache", "thumbs")
}

func (k fileKey18) file() string {
	h := sha256.Sum256([]byte(strings.ToLower(k.p) + "|" + i64(k.z) + "|" + i64(k.m)))
	return filepath.Join(thumbDir18(), hex.EncodeToString(h[:12])+".jpg")
}

func i64(v int64) string { return string(binary.BigEndian.AppendUint64(nil, uint64(v))) }

// keep18: a picture just made: for later, and for the next start. (st.mu held)
func (st *EngineState) keep18(x int, th *Thumb) {
	for i := range st.lib.Items {
		if it := &st.lib.Items[i]; it.X == x {
			k := keyOf18(*it)
			st.hold18(k, th)
			delete(st.looked18, k)
			if thumbDir18() != "" {
				job48("thumbnail", func() { saveThumb18(k, th) })
			}
			return
		}
	}
}

// hold18: no more of them than what's kept beside the ones in view; the ones seen longest ago go first. (st.mu held)
func (st *EngineState) hold18(k fileKey18, th *Thumb) {
	if st.kept18 == nil {
		st.kept18 = map[fileKey18]*Thumb{}
	}
	st.kept18[k] = th
	total := 0
	for _, t := range st.kept18 {
		total += len(t.Pix)
	}
	for total > keepThumbBytes && len(st.kept18) > 1 {
		var old fileKey18
		at := math.MaxInt
		for q, t := range st.kept18 {
			if q != k && t.seen < at {
				old, at = q, t.seen
			}
		}
		total -= len(st.kept18[old].Pix)
		delete(st.kept18, old)
	}
}

// look18: these clips' pictures, from the disk; what isn't there is asked of the engine after that. (st.mu held)
func (st *EngineState) look18(ks []fileKey18, wake func()) {
	if len(ks) == 0 {
		return
	}
	if st.looked18 == nil || len(st.looked18) > 20000 {
		st.looked18 = map[fileKey18]bool{}
	}
	for _, k := range ks {
		st.looked18[k] = true
	}
	job48("thumbnails", func() {
		got := make([]*Thumb, len(ks))
		if thumbDir18() != "" {
			for i, k := range ks {
				got[i] = loadThumb18(k)
			}
		}
		st.mu.Lock()
		at := map[fileKey18]int{}
		for _, it := range st.lib.Items {
			at[keyOf18(it)] = it.X
		}
		for i, th := range got {
			x, ok := at[ks[i]]
			if th == nil || !ok || st.thumbs[x] != nil || st.thumbBytes+len(th.Pix) > mostThumbBytes {
				continue
			}
			th.seen = st.thumbTurn
			st.thumbs[x] = th
			st.thumbBytes += len(th.Pix)
			st.hold18(ks[i], th)
			delete(st.looked18, ks[i]) // (let go of for others, it's found here again)
		}
		st.viewport = "" // (the next frame asks for the rest)
		st.mu.Unlock()
		st.gen.Add(1)
		if wake != nil {
			wake()
		}
	})
}

var thinned18 sync.Once

func saveThumb18(k fileKey18, th *Thumb) {
	img := image.NewRGBA(image.Rect(0, 0, th.W, th.H))
	for i := 0; i+3 < len(img.Pix) && i+3 < len(th.Pix); i += 4 {
		img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = th.Pix[i+2], th.Pix[i+1], th.Pix[i], 255
	}
	var b bytes.Buffer
	binary.Write(&b, binary.LittleEndian, th.D)
	if jpeg.Encode(&b, img, &jpeg.Options{Quality: 90}) != nil || os.MkdirAll(thumbDir18(), 0o755) != nil {
		return
	}
	f := k.file()
	if os.WriteFile(f+".new", b.Bytes(), 0o644) != nil || os.Rename(f+".new", f) != nil {
		os.Remove(f + ".new")
	}
	thinned18.Do(func() {
		l, err := os.ReadDir(thumbDir18())
		if err != nil || len(l) <= thumbFiles18 {
			return
		}
		type one struct {
			name string
			at   int64
		}
		var all []one
		for _, e := range l {
			if in, err := e.Info(); err == nil {
				all = append(all, one{e.Name(), in.ModTime().UnixNano()})
			}
		}
		sort.Slice(all, func(i, j int) bool { return all[i].at < all[j].at })
		for _, o := range all[:max(0, len(all)-thumbFiles18*3/4)] {
			os.Remove(filepath.Join(thumbDir18(), o.name))
		}
	})
}

func loadThumb18(k fileKey18) *Thumb {
	b, err := os.ReadFile(k.file())
	if err != nil || len(b) < 16 || len(b) > 4<<20 {
		return nil
	}
	c, err := jpeg.DecodeConfig(bytes.NewReader(b[8:]))
	if err != nil || c.Width < 2 || c.Height < 2 || c.Width > 2048 || c.Height > 2048 {
		return nil
	}
	img, err := jpeg.Decode(bytes.NewReader(b[8:]))
	if err != nil {
		return nil
	}
	y, ok := img.(*image.YCbCr)
	d := math.Float64frombits(binary.LittleEndian.Uint64(b))
	if !ok || math.IsNaN(d) || d < 0 || d > 1e7 {
		return nil
	}
	th := &Thumb{W: c.Width, H: c.Height, Pix: make([]byte, c.Width*c.Height*4), D: d}
	for j := range th.H {
		for i := range th.W {
			r, g, bl, _ := y.YCbCrAt(i, j).RGBA()
			o := (j*th.W + i) * 4
			th.Pix[o], th.Pix[o+1], th.Pix[o+2], th.Pix[o+3] = byte(bl>>8), byte(g>>8), byte(r>>8), 255
		}
	}
	return th
}
