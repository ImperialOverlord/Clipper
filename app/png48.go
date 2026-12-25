package main

import (
	"bytes"
	"encoding/binary"
	"errors"
	"image"
	"image/draw"
	"image/png"
	"io"
	"sync"
)

// pngBGRA48 reads the browser's own PNGs (8 bits a channel, not interlaced, with or without opacity) straight into a picture as
// overlays want it: B, G, R, A, colours not multiplied by opacity, cw x ch with the rest see-through. The library's decoder makes a
// second picture and several rows per frame, at up to 90 frames a second; here everything but the result is kept between frames.
// Any other kind of PNG: errPNG48 (the caller uses the library).
type pngBGRA48 struct {
	idat  []byte
	raw   []byte // the rows, each with its filter's number in front
	inf   inflate48
	unmul *[256 * 256]uint8 // [a<<8|c]: c divided by opacity a, to the nearest
}

var errPNG48 = errors.New("another kind of png")
var errFrame48 = errors.New("Browser sent an invalid image")

func (d *pngBGRA48) decode(data []byte, cw, ch int, premul bool) (pix []byte, w, h int, err error) {
	if len(data) < 45 || string(data[:8]) != "\x89PNG\r\n\x1a\n" {
		return nil, 0, 0, errPNG48
	}
	d.idat = d.idat[:0]
	bpp := 0
	for p := 8; p+12 <= len(data); {
		n := int(binary.BigEndian.Uint32(data[p:]))
		if n < 0 || n > len(data)-p-12 {
			return nil, 0, 0, io.ErrUnexpectedEOF
		}
		body := data[p+8 : p+8+n]
		switch string(data[p+4 : p+8]) {
		case "IHDR":
			if n != 13 || body[8] != 8 || body[10] != 0 || body[11] != 0 || body[12] != 0 {
				return nil, 0, 0, errPNG48
			}
			w, h = int(binary.BigEndian.Uint32(body)), int(binary.BigEndian.Uint32(body[4:]))
			switch body[9] {
			case 2:
				bpp = 3
			case 6:
				bpp = 4
			default:
				return nil, 0, 0, errPNG48
			}
			if w < 1 || h < 1 || w > 16384 || h > 16384 {
				return nil, 0, 0, errPNG48
			}
		case "tRNS":
			return nil, 0, 0, errPNG48
		case "IDAT":
			d.idat = append(d.idat, body...)
		}
		p += 12 + n
	}
	if bpp == 0 {
		return nil, 0, 0, errPNG48
	}
	row := 1 + w*bpp
	if len(d.raw) != row*h {
		d.raw = make([]byte, row*h)
	}
	if err = d.inf.run(d.idat, d.raw); err != nil {
		return nil, 0, 0, err
	}
	if premul && d.unmul == nil {
		d.unmul = new([256 * 256]uint8)
		for a := 0; a < 256; a++ {
			for c := 0; c < 256; c++ {
				v := c
				if a > 0 && a < 255 {
					v = min(255, (c*255+a/2)/a)
				}
				d.unmul[a<<8|c] = uint8(v)
			}
		}
	}
	up := make([]byte, w*bpp) // (above the first row: nothing)
	pix = make([]byte, cw*ch*4)
	for y := 0; y < h; y++ {
		kind, cur := d.raw[y*row], d.raw[y*row+1:][:w*bpp]
		if !unfilter48(kind, cur, up, bpp) {
			return nil, 0, 0, errors.New("png filter")
		}
		if y < ch {
			n := min(w, cw)
			out, in := pix[y*cw*4:][:n*4], cur[:n*bpp]
			switch {
			case bpp == 3:
				for len(out) >= 4 && len(in) >= 3 {
					out[0], out[1], out[2], out[3] = in[2], in[1], in[0], 255
					out, in = out[4:], in[3:]
				}
			case premul:
				for len(out) >= 4 && len(in) >= 4 {
					if a := in[3]; a == 0 || a == 255 {
						out[0], out[1], out[2], out[3] = in[2], in[1], in[0], a
					} else {
						t := d.unmul[int(a)<<8:][:256]
						out[0], out[1], out[2], out[3] = t[in[2]], t[in[1]], t[in[0]], a
					}
					out, in = out[4:], in[4:]
				}
			default:
				for len(out) >= 4 && len(in) >= 4 {
					out[0], out[1], out[2], out[3] = in[2], in[1], in[0], in[3]
					out, in = out[4:], in[4:]
				}
			}
		}
		up = cur
	}
	return pix, w, h, nil
}

// unfilter48 undoes one row's PNG filter in place (up: the row above, already undone)
func unfilter48(kind byte, row, up []byte, bpp int) bool {
	up = up[:len(row)]
	switch kind {
	case 0:
	case 1:
		for i := bpp; i < len(row); i++ {
			row[i] += row[i-bpp]
		}
	case 2:
		i := 0
		for ; i+8 <= len(row); i += 8 { // eight bytes at once: the low seven bits of each add without carrying over
			a, b := binary.LittleEndian.Uint64(row[i:]), binary.LittleEndian.Uint64(up[i:])
			const lo = 0x7f7f7f7f7f7f7f7f
			binary.LittleEndian.PutUint64(row[i:], (a&lo+b&lo)^((a^b)&^uint64(lo)))
		}
		for ; i < len(row); i++ {
			row[i] += up[i]
		}
	case 3:
		for i := range row {
			l := 0
			if i >= bpp {
				l = int(row[i-bpp])
			}
			row[i] += uint8((l + int(up[i])) / 2)
		}
	case 4:
		for i := range row {
			a, b, c := 0, int(up[i]), 0
			if i >= bpp {
				a, c = int(row[i-bpp]), int(up[i-bpp])
			}
			pa, pb := b-c, a-c
			pc := pa + pb
			pa, pb, pc = max(pa, -pa), max(pb, -pb), max(pc, -pc)
			if pa <= pb && pa <= pc {
				b = a
			} else if pb > pc {
				b = c
			}
			row[i] += uint8(b)
		}
	default:
		return false
	}
	return true
}

var pngs48 = sync.Pool{New: func() any { return new(pngBGRA48) }}

// premul: its colours are multiplied by their opacity (undone here)
func pngFrame48(data []byte, seq uint32, premul bool) (*Frame, error) {
	d := pngs48.Get().(*pngBGRA48)
	pix, w, h, err := d.decode(data, 800, 450, premul)
	pngs48.Put(d)
	if err == nil && (w < 784 || w > 816 || h < 434 || h > 466) {
		return nil, errFrame48
	}
	if err == nil {
		return &Frame{W: 800, H: 450, Seq: seq, Pix: pix}, nil
	} else if err != errPNG48 {
		return nil, err
	}
	cfg, e := png.DecodeConfig(bytes.NewReader(data))
	// (a compositor frame can come a pixel or two off the page's size: placed on the 800x450 picture)
	if e != nil || cfg.Width < 784 || cfg.Width > 816 || cfg.Height < 434 || cfg.Height > 466 {
		return nil, errFrame48
	}
	img, e := png.Decode(bytes.NewReader(data))
	if e != nil {
		return nil, e
	}
	m, ok := img.(*image.NRGBA)
	if !ok || cfg.Width != 800 || cfg.Height != 450 {
		m = image.NewNRGBA(image.Rect(0, 0, 800, 450))
		draw.Draw(m, m.Bounds(), img, img.Bounds().Min, draw.Src)
	}
	for i := 0; i < len(m.Pix); i += 4 {
		m.Pix[i], m.Pix[i+2] = m.Pix[i+2], m.Pix[i]
		if a := uint32(m.Pix[i+3]); premul && a > 0 && a < 255 {
			for k := i; k < i+3; k++ {
				m.Pix[k] = uint8(min(255, (uint32(m.Pix[k])*255+a/2)/a))
			}
		}
	}
	return &Frame{W: 800, H: 450, Seq: seq, Pix: m.Pix}, nil
}
