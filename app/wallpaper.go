package main

// The script's wallpaper: an image of your own behind everything (fitted to cover the window, blurred by the
// Wallpaper blur, with its grain, tint and dim), and its accent: the wallpaper's dominant vivid hue (a weighted hue
// histogram, not one lucky pixel), nudged into a range that reads well as tinted glass.

import (
	"image"
	_ "image/gif"
	_ "image/jpeg"
	_ "image/png"
	"io"
	"math"
	"os"
	"path/filepath"
	"strings"
)

type wallImg struct {
	path   string
	w, h   int
	rgb    []uint8 // at most 3840 wide, rows of r, g, b
	accent mCol
	half   *wallImg // the same at half size (made when needed): sampled sparsely, a big picture sparkles
}

// level: the picture halved until a sample of `per` source pixels is no more than ~1.5 of its pixels
func (wi *wallImg) level(per float64) (*wallImg, float64) {
	for per > 1.5 && wi.w > 64 && wi.h > 64 {
		if wi.half == nil {
			W, H := wi.w/2, wi.h/2
			h := &wallImg{path: wi.path, w: W, h: H, rgb: make([]uint8, W*H*3), accent: wi.accent}
			for y := 0; y < H; y++ {
				for x := 0; x < W; x++ {
					for ch := 0; ch < 3; ch++ {
						a := (2*y*wi.w + 2*x) * 3
						b := a + wi.w*3
						h.rgb[(y*W+x)*3+ch] = uint8((int(wi.rgb[a+ch]) + int(wi.rgb[a+3+ch]) + int(wi.rgb[b+ch]) + int(wi.rgb[b+3+ch]) + 2) / 4)
					}
				}
			}
			wi.half = h
		}
		wi, per = wi.half, per/2
	}
	return wi, per
}

var wall *wallImg

func isImagePath(p string) bool {
	switch strings.ToLower(filepath.Ext(p)) {
	case ".png", ".jpg", ".jpeg", ".jfif", ".gif":
		return true
	}
	return false
}

// loadWall: the wallpaper set in the settings (cached while the file is the same)
func loadWall(path string) *wallImg {
	if path == "" {
		wall = nil
		return nil
	}
	if wall != nil && wall.path == path {
		return wall
	}
	f, err := os.Open(path)
	if err != nil {
		wall = nil
		return nil
	}
	defer f.Close()
	img, _, err := image.Decode(f)
	if err != nil {
		wall = nil
		return nil
	}
	b := img.Bounds()
	sw, sh := b.Dx(), b.Dy()
	if sw < 2 || sh < 2 {
		return nil
	}
	W := min(sw, 3840)
	H := max(2, int(math.Round(float64(sh)*float64(W)/float64(sw))))
	wi := &wallImg{path: path, w: W, h: H, rgb: make([]uint8, W*H*3)}
	parallelRows(0, H, func(y0, y1 int) {
		for y := y0; y < y1; y++ { // area average of the source pixels under each one
			sy0, sy1 := b.Min.Y+y*sh/H, b.Min.Y+max((y+1)*sh/H, y*sh/H+1)
			for x := 0; x < W; x++ {
				sx0, sx1 := b.Min.X+x*sw/W, b.Min.X+max((x+1)*sw/W, x*sw/W+1)
				var r, g, bl, n float64
				for yy := sy0; yy < sy1; yy++ {
					for xx := sx0; xx < sx1; xx++ {
						cr, cg, cb, _ := img.At(xx, yy).RGBA()
						r, g, bl = r+float64(cr>>8), g+float64(cg>>8), bl+float64(cb>>8)
						n++
					}
				}
				i := (y*W + x) * 3
				wi.rgb[i], wi.rgb[i+1], wi.rgb[i+2] = uint8(r/n+.5), uint8(g/n+.5), uint8(bl/n+.5)
			}
		}
	})
	wi.accent = wallAccent(wi)
	wall = wi
	return wi
}

// setWallpaper: copies the image next to the settings (the original can move) and returns the copy's path
func setWallpaper(src string) (string, error) {
	dir := filepath.Dir(settingsPath())
	os.MkdirAll(dir, 0o755)
	dst := filepath.Join(dir, "wallpaper"+strings.ToLower(filepath.Ext(src)))
	in, err := os.Open(src)
	if err != nil {
		return "", err
	}
	defer in.Close()
	for _, e := range []string{".png", ".jpg", ".jpeg", ".jfif", ".gif"} { // one wallpaper at a time
		os.Remove(filepath.Join(dir, "wallpaper"+e))
	}
	out, err := os.Create(dst)
	if err != nil {
		return "", err
	}
	_, err = io.Copy(out, in)
	out.Close()
	if err != nil {
		return "", err
	}
	wall = nil
	return dst, nil
}

func rgbToHsl(r, g, b float64) (float64, float64, float64) {
	r, g, b = r/255, g/255, b/255
	mx, mn := math.Max(r, math.Max(g, b)), math.Min(r, math.Min(g, b))
	l := (mx + mn) / 2
	if mx == mn {
		return 0, 0, l
	}
	d := mx - mn
	s := d / (1 - math.Abs(2*l-1))
	var h float64
	switch mx {
	case r:
		h = math.Mod((g-b)/d+6, 6)
	case g:
		h = (b-r)/d + 2
	default:
		h = (r-g)/d + 4
	}
	return h / 6, s, l
}
func hslToRgb(h, s, l float64) (float64, float64, float64) {
	c := (1 - math.Abs(2*l-1)) * s
	hp := h * 6
	x := c * (1 - math.Abs(math.Mod(hp, 2)-1))
	var r, g, b float64
	switch {
	case hp < 1:
		r, g = c, x
	case hp < 2:
		r, g = x, c
	case hp < 3:
		g, b = c, x
	case hp < 4:
		g, b = x, c
	case hp < 5:
		r, b = x, c
	default:
		r, b = c, x
	}
	m := l - c/2
	return (r + m) * 255, (g + m) * 255, (b + m) * 255
}

// wallAccent: the script's extractAccent (48 x 48, 36 hue bins)
func wallAccent(wi *wallImg) mCol {
	const N, BINS = 48, 36
	var bins [BINS][4]float64
	for j := 0; j < N; j++ {
		for i := 0; i < N; i++ {
			x, y := min(wi.w-1, (i*wi.w+wi.w/2)/N), min(wi.h-1, (j*wi.h+wi.h/2)/N)
			o := (y*wi.w + x) * 3
			r, g, b := float64(wi.rgb[o]), float64(wi.rgb[o+1]), float64(wi.rgb[o+2])
			mx, mn := math.Max(r, math.Max(g, b)), math.Min(r, math.Min(g, b))
			if mx < 28 {
				continue
			}
			w := math.Pow((mx-mn)/255, 1.6) * (0.35 + mx/255)
			h, _, _ := rgbToHsl(r, g, b)
			k := int(math.Floor(h*BINS)) % BINS
			bins[k][0] += w
			bins[k][1] += r * w
			bins[k][2] += g * w
			bins[k][3] += b * w
		}
	}
	best, score := -1, 0.0
	for i := 0; i < BINS; i++ {
		s := bins[i][0] + .5*(bins[(i+BINS-1)%BINS][0]+bins[(i+1)%BINS][0])
		if s > score {
			best, score = i, s
		}
	}
	if best < 0 || score < .4 {
		return c8(150, 140, 255, 255)
	}
	var sum [4]float64
	for _, j := range []int{best - 1, best, best + 1} {
		bn := bins[(j+BINS)%BINS]
		k := .5
		if j == best {
			k = 1
		}
		for t := 0; t < 4; t++ {
			sum[t] += bn[t] * k
		}
	}
	h, s, l := rgbToHsl(sum[1]/sum[0], sum[2]/sum[0], sum[3]/sum[0])
	r, g, b := hslToRgb(h, clampF(s, .42, .88), clampF(l, .56, .7))
	return mCol{math.Round(r), math.Round(g), math.Round(b), 1}
}

// wallSample: the wallpaper fitted to cover a w x h window, at small size (sw x sh), blurred by blur window px
func wallSample(wi *wallImg, w, h, sw, sh int, f, blur float64) []float32 {
	out := make([]float32, sw*sh*3)
	k := math.Max(float64(w)/float64(wi.w), float64(h)/float64(wi.h)) // cover
	wi, _ = wi.level(f / k)
	k = math.Max(float64(w)/float64(wi.w), float64(h)/float64(wi.h))
	ox, oy := (float64(w)-float64(wi.w)*k)/2, (float64(h)-float64(wi.h)*k)/2
	parallelRows(0, sh, func(y0, y1 int) {
		for y := y0; y < y1; y++ {
			py := ((float64(y)+.5)*f - oy) / k
			for x := 0; x < sw; x++ {
				px := ((float64(x)+.5)*f - ox) / k
				fx, fy := clampF(px-.5, 0, float64(wi.w-1)), clampF(py-.5, 0, float64(wi.h-1))
				x0, y0 := int(fx), int(fy)
				x1, y1 := min(x0+1, wi.w-1), min(y0+1, wi.h-1)
				tx, ty := float32(fx-float64(x0)), float32(fy-float64(y0))
				for ch := 0; ch < 3; ch++ {
					a := float32(wi.rgb[(y0*wi.w+x0)*3+ch])*(1-tx) + float32(wi.rgb[(y0*wi.w+x1)*3+ch])*tx
					b := float32(wi.rgb[(y1*wi.w+x0)*3+ch])*(1-tx) + float32(wi.rgb[(y1*wi.w+x1)*3+ch])*tx
					out[(y*sw+x)*3+ch] = a*(1-ty) + b*ty
				}
			}
		}
	})
	if blur > .3 {
		gauss13(out, sw, sh, blur/f)
	}
	return out
}
