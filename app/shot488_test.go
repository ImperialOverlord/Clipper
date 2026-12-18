package main

import (
	"image"
	"image/png"
	"os"
	"testing"
)

func TestHomeGameCardShot488(t *testing.T) {
	set := defaultSettings()
	set.ClipOnly = true
	set.SetupPending = false
	set.InlineLive = "no"
	e := newEngine(nil)
	e.st.up = true
	u := newUI(e, set)
	ids, _, _, _ := u.ui.navPages()
	u.page = ids[0]
	u.W, u.H = 1280, 960
	u.fontR = loadFont("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf")
	u.fontB = u.fontR
	for _, id := range []int{IDC_FPS, IDC_LEN, IDC_APPLY, IDC_DEVS, IDC_CLIP} {
		e.st.ctl[id] = Ctl{I: id, E: 1, V: 1, T: "60", O: []string{"Speakers"}}
	}
	u.set.Profiles = []gameProfile{{Folder: "Desktop"}, {Match: `C:\M\javaw.exe`, Folder: "Minecraft", FPS: 60, Rate: 80, Capture: 2}}
	u.tools.lockMatch, u.tools.lockPID = `C:\M\javaw.exe`, 5
	e.st.misc.Clip = 1
	e.st.misc.GCap = 2
	c := newCanvas(u.W, u.H, make([]byte, u.W*u.H*4))
	u.layout(c)
	for i := 0; i < 4; i++ {
		u.full = true
		u.frame(c, 0.016)
	}
	found := false
	for _, h := range u.hits {
		if h.id == "home:game:cap" {
			found = true
		}
	}
	if !found {
		t.Fatal("no Game Capture toggle on Home")
	}
	if os.Getenv("SHOT_DIALOG") != "" {
		u.profile(`C:\M\javaw.exe`).Capture = 1
		u.setCapture488(`C:\M\javaw.exe`, 2)
		for i := 0; i < 3; i++ {
			u.full = true
			u.frame(c, 0.016)
		}
	}
	img := image.NewRGBA(image.Rect(0, 0, c.W, c.H))
	for i := 0; i < len(c.Pix); i += 4 {
		img.Pix[i], img.Pix[i+1], img.Pix[i+2], img.Pix[i+3] = c.Pix[i+2], c.Pix[i+1], c.Pix[i], 255
	}
	f, _ := os.Create("/tmp/home_game.png")
	defer f.Close()
	png.Encode(f, img)
}
