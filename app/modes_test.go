package main

import (
	"encoding/json"
	"image"
	"image/png"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestModes(t *testing.T) {
	for _, simple := range []bool{false, true} {
		for _, only := range []bool{false, true} {
			set := defaultSettings()
			set.ClipOnly = only
			set.Noob = simple
			if simple {
				set.Page = pageRecording
			} else if only {
				set.Page = pageLive
			}
			t.Setenv("APPDATA", t.TempDir())
			if err := os.MkdirAll(filepath.Dir(settingsPath()), 0755); err != nil {
				t.Fatal(err)
			}
			raw, err := json.Marshal(set)
			if err != nil {
				t.Fatal(err)
			}
			if err = os.WriteFile(settingsPath(), raw, 0600); err != nil {
				t.Fatal(err)
			}
			set = loadSettings()
			// 1.48.8: Noob mode is gone - its users land on the Home tab
			want := pageHome // (and it opens on Home)
			if set.Noob || set.ClipOnly || set.Page != want {
				t.Fatal("migration", set.Page)
			}
			e := newEngine(nil)
			e.st.up = true
			u := newUI(e, set)
			ids, names, _, tips := u.ui.navPages()
			// 1.48.8: Home comes first either way - Noob mode's Home in place of Clips, else its own tab beside Clips
			if names[0] != "Home" || len(names) < 2 || names[1] != "Clips" {
				t.Fatal(names)
			}
			for i, id := range ids {
				if set.ClipOnly && (id == pageLive || names[i] == "Clips") {
					t.Fatal(names)
				}
				if !strings.Contains(tips[i], "Ctrl+"+itoa(i+1)) {
					t.Fatal(tips)
				}
			}
			if set.ClipOnly {
				u.page = ids[0]
				u.W, u.H = 1280, 960
				if !only {
					u.W, u.H = 900, 600
					e.st.misc.Pending = 1
				}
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
					if hit.id == "home:rec" && !only && !strings.Contains(hit.tip, "cancel") {
						t.Fatal("pending recording cancellation hint")
					}
					if hit.id == "rt:add" && hit.r.cx() < float64(u.W)*.72 {
						t.Fatal("audio panel overlaps preview")
					}
				}
				for _, name := range []string{"home:clip", "home:rec", "home:cap", "hdr:buf", "rt:add", "c" + itoa(IDC_FPS), "c" + itoa(IDC_LEN), "c" + itoa(IDC_APPLY)} {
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
