package main

import (
	"image"
	"image/png"
	"os"
	"strings"
	"testing"
)

func TestModes(t *testing.T) {
	for _, simple := range []bool{false, true} {
		for _, only := range []bool{false, true} {
			set := defaultSettings()
			set.ClipOnly = only
			set.Noob = simple
			e := newEngine(nil)
			e.st.up = true
			u := newUI(e, set)
			ids, names, _, tips := u.ui.navPages()
			if (names[0] == "Home") != (simple || only) {
				t.Fatal(names)
			}
			for i, id := range ids {
				if only && (id == pageLive || names[i] == "Clips") {
					t.Fatal(names)
				}
				if !strings.Contains(tips[i], "Ctrl+"+itoa(i+1)) {
					t.Fatal(tips)
				}
			}
			if simple {
				u.page = ids[0]
				u.W, u.H = 1280, 960
				u.fontR = loadFont("C:/Windows/Fonts/segoeui.ttf")
				u.fontB = u.fontR
				for _, id := range []int{IDC_FPS, IDC_LEN, IDC_APPLY, IDC_DEVS, IDC_CLIP} {
					e.st.ctl[id] = Ctl{I: id, E: 1, V: 1, T: "60", O: []string{"Speakers"}}
				}
				c := newCanvas(u.W, u.H, make([]byte, u.W*u.H*4))
				u.layout(c)
				u.layout(c)
				if path := os.Getenv("CLIPPER_HOME_RENDER"); path != "" && only {
					e.st.ctl[IDC_DIR] = Ctl{T: "Videos / Clips"}
					e.st.ctl[IDC_RECSTATE] = Ctl{T: "Clipping 60 fps, last 60 s"}
					e.st.misc.Clip = 1
					for i := 0; i < 4; i++ {
						u.full = true
						u.frame(c, 0.016)
					}
					img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
					for i := 0; i < len(c.Pix); i += 4 {
						img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
					}
					f, err := os.Create(path)
					if err != nil {
						t.Fatal(err)
					}
					defer f.Close()
					if err = png.Encode(f, img); err != nil {
						t.Fatal(err)
					}
				}
				found := map[string]bool{}
				for _, hit := range u.hits {
					found[hit.id] = true
				}
				for _, name := range []string{"easy:save", "easy:record", "rt:add", "c" + itoa(IDC_FPS), "c" + itoa(IDC_LEN), "c" + itoa(IDC_APPLY)} {
					if !found[name] {
						t.Fatalf("missing %s, got %v", name, found)
					}
				}
				if found["c"+itoa(IDC_BR)] || found["editcfg"] {
					t.Fatal("advanced controls on Home")
				}
			}
		}
	}
}
