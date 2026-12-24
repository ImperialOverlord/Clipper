package main

import (
	"image/color"
	"image/png"
	"os"
	"path/filepath"
	"sort"
	"strings"
	"syscall"
	"unsafe"
)

var pPrivateExtractIcons488 = user32.NewProc("PrivateExtractIconsW")
var pGetIconInfo488 = user32.NewProc("GetIconInfo")
var pDestroyIcon488 = user32.NewProc("DestroyIcon")
var pGetDC488 = user32.NewProc("GetDC")
var pReleaseDC488 = user32.NewProc("ReleaseDC")
var gdi488 = syscall.NewLazyDLL("gdi32.dll")
var pGetDIBits488 = gdi488.NewProc("GetDIBits")
var pDelObj488 = gdi488.NewProc("DeleteObject")

func init() {
	iconColor488 = func(exe string) string {
		if strings.HasSuffix(strings.ToLower(exe), ".png") {
			if px := pngPixels488(exe); px != nil {
				return mainColor488(px)
			}
			return ""
		}
		if px := iconPixels488(exe, 48); px != nil {
			return mainColor488(px)
		}
		return ""
	}
	gameExes488 = findExes488
}

// iconPixels488: a program's icon, n x n BGRA (nil: it has none)
func iconPixels488(exe string, n int) []byte {
	p, err := syscall.UTF16PtrFromString(exe)
	if err != nil || len(exe) >= syscall.MAX_PATH {
		return nil
	}
	var icon uintptr
	var id uint32
	got, _, _ := pPrivateExtractIcons488.Call(uintptr(unsafe.Pointer(p)), 0, uintptr(n), uintptr(n), uintptr(unsafe.Pointer(&icon)), uintptr(unsafe.Pointer(&id)), 1, 0)
	if icon == 0 || got == 0 || got == 0xFFFFFFFF {
		return nil
	}
	defer pDestroyIcon488.Call(icon)
	var ii struct {
		isIcon, x, y int32
		mask, color  uintptr
	}
	if ok, _, _ := pGetIconInfo488.Call(icon, uintptr(unsafe.Pointer(&ii))); ok == 0 {
		return nil
	}
	defer pDelObj488.Call(ii.mask)
	if ii.color == 0 { // (a black and white icon)
		return nil
	}
	defer pDelObj488.Call(ii.color)
	type header struct {
		size          uint32
		w, h          int32
		planes, bits  uint16
		comp, image   uint32
		px, py        int32
		used, needful uint32
		pal           [4]uint32
	}
	dc, _, _ := pGetDC488.Call(0)
	defer pReleaseDC488.Call(0, dc)
	read := func(bmp uintptr) []byte {
		b := make([]byte, n*n*4)
		bi := header{size: 40, w: int32(n), h: -int32(n), planes: 1, bits: 32}
		if r, _, _ := pGetDIBits488.Call(dc, bmp, 0, uintptr(n), uintptr(unsafe.Pointer(&b[0])), uintptr(unsafe.Pointer(&bi)), 0); r == 0 {
			return nil
		}
		return b
	}
	px := read(ii.color)
	if px == nil {
		return nil
	}
	for i := 3; i < len(px); i += 4 {
		if px[i] != 0 {
			return px
		}
	}
	m := read(ii.mask) // (an old icon: no alpha, a mask)
	for i := 0; i < len(px); i += 4 {
		if m == nil || m[i] == 0 {
			px[i+3] = 255
		}
	}
	return px
}

// findExes488: the programs an installed game is likely started by, the likeliest first - then its logo pictures (a store
// game's program can't be read, but its logo can). Folder by folder from the top: a game's program is near it, and a deep folder
// full of game files never uses up the look before it's reached.
func findExes488(dir, name string) []string {
	type cand struct {
		path  string
		score float64
	}
	type level struct {
		dir   string
		depth int
	}
	var exes, pics []cand
	want := norm488(name)
	queue := []level{{dir, 0}}
	for looked := 0; len(queue) > 0 && looked < 700; looked++ {
		at := queue[0]
		queue = queue[1:]
		f, err := os.Open(at.dir)
		if err != nil {
			continue
		}
		es, _ := f.ReadDir(4000)
		f.Close()
		for _, e := range es {
			n := strings.ToLower(e.Name())
			if e.IsDir() {
				if at.depth < 4 && n != "_commonredist" && n != "redist" && n != "__installer" && n != "node_modules" && !strings.HasPrefix(n, ".") && e.Type()&os.ModeSymlink == 0 {
					queue = append(queue, level{filepath.Join(at.dir, e.Name()), at.depth + 1})
				}
				continue
			}
			s := -float64(at.depth)
			ext := filepath.Ext(n)
			b := norm488(strings.TrimSuffix(n, ext))
			if ext == ".ico" || ext == ".png" && at.depth <= 2 && (strings.Contains(n, "logo") || strings.Contains(n, "icon")) {
				if b == want {
					s += 10
				}
				if strings.Contains(n, "splash") || strings.Contains(n, "wide") || strings.Contains(n, "unins") {
					s -= 5
				}
				pics = append(pics, cand{filepath.Join(at.dir, e.Name()), s})
			}
			if ext != ".exe" {
				continue
			}
			if knownGames[n] != "" {
				s += 50
			}
			if b == want {
				s += 30
			} else if len(b) > 2 && (strings.Contains(want, b) || strings.Contains(b, want)) {
				s += 18
			}
			for _, bad := range []string{"unins", "crash", "setup", "redist", "dxsetup", "vcredist", "report", "anticheat", "battleye", "beservice", "helper", "install", "update", "service", "cefprocess", "webhelper", "benchmark", "tool", "editor", "server"} {
				if strings.Contains(n, bad) {
					s -= 40
					break
				}
			}
			if strings.Contains(n, "launcher") {
				s -= 6
			}
			if fi, err := e.Info(); err == nil {
				s += min(12, float64(fi.Size())/(8<<20))
			}
			exes = append(exes, cand{filepath.Join(at.dir, e.Name()), s})
		}
	}
	var out []string
	for _, l := range [][]cand{exes, pics} {
		sort.SliceStable(l, func(i, j int) bool { return l[i].score > l[j].score })
		for i := 0; i < len(l) && i < 8; i++ {
			out = append(out, l[i].path)
		}
	}
	return out
}

// pngPixels488: a small logo picture, BGRA
func pngPixels488(path string) []byte {
	f, err := os.Open(path)
	if err != nil {
		return nil
	}
	defer f.Close()
	cfg, err := png.DecodeConfig(f)
	if err != nil || cfg.Width > 2048 || cfg.Height > 2048 {
		return nil
	}
	f.Seek(0, 0)
	img, err := png.Decode(f)
	if err != nil {
		return nil
	}
	r := img.Bounds()
	sx, sy := max(1, r.Dx()/64), max(1, r.Dy()/64)
	var px []byte
	for y := r.Min.Y; y < r.Max.Y; y += sy {
		for x := r.Min.X; x < r.Max.X; x += sx {
			c := color.NRGBAModel.Convert(img.At(x, y)).(color.NRGBA)
			px = append(px, c.B, c.G, c.R, c.A)
		}
	}
	return px
}
