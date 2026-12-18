package main

import (
	"image"
	"image/png"
	"os"
	"path/filepath"
	"runtime"
	"testing"
	"time"
)

func TestAlertWindow36(t *testing.T) {
	if os.Getenv("CLIPPER_OVERLAY_TEST") != "1" {
		t.SkipNow()
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	u, c := fixture36(t)
	u.frame(c, .016)
	u.set.ShowSave = true
	var a saveAlerts
	defer a.close()
	for i := 0; i < 6; i++ {
		if i == 3 {
			u.set.Theme = "liquid_blue"
			u.applyTheme()
		}
		u.set.SavePosition = i
		a.trigger(u, i%3+1, true)
		if !a.tick(u) {
			t.Fatal("create or update failed", i)
		}
		a.since = time.Now().Add(-550 * time.Millisecond)
		if !a.tick(u) {
			t.Fatal("animation failed", i)
		}
		if dir := os.Getenv("CLIPPER_SAMPLES"); dir != "" && i == 3 {
			tm := a.layer
			dst := image.NewRGBA(image.Rect(0, 0, tm.w, tm.h))
			for off := 0; off < len(tm.bits); off += 4 {
				p := tm.bits[off:]
				dst.Pix[off], dst.Pix[off+1], dst.Pix[off+2], dst.Pix[off+3] = p[2], p[1], p[0], p[3]
			}
			f, err := os.Create(filepath.Join(dir, "Alert-37.png"))
			if err != nil {
				t.Fatal(err)
			}
			if err := png.Encode(f, dst); err != nil {
				t.Fatal(err)
			}
			f.Close()
		}
		a.since = time.Now().Add(-3 * time.Second)
		if a.tick(u) || a.layer != nil {
			t.Fatal("teardown")
		}
	}
}
func TestVisual36(t *testing.T) {
	out := os.Getenv("CLIPPER_SAMPLES")
	if out == "" {
		t.SkipNow()
	}
	u, c := fixture36(t)
	for _, theme := range []string{"amoled_dark", "liquid_blue"} {
		u.set.Theme = theme
		u.applyTheme()
		u.set.ShowSave = true
		u.set.Sounds = [3]int{11, 3, 9}

		u.setup = 8
		for i := 0; i < 5; i++ {
			u.full = true
			u.frame(c, .016)
		}
		dst := image.NewRGBA(image.Rect(0, 0, 600, 500))
		for y := 0; y < 500; y++ {
			for x := 0; x < 600; x++ {
				i := ((y+230)*c.W + x + 420) * 4
				j := (y*600 + x) * 4
				dst.Pix[j], dst.Pix[j+1], dst.Pix[j+2], dst.Pix[j+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
			}
		}
		f, _ := os.Create(filepath.Join(out, theme+".png"))
		png.Encode(f, dst)
		f.Close()
	}
}
