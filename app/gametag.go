package main

// Whose clip a file is, kept inside it: Clipper writes "Game: Minecraft [clipper-game:g1a2b3c4d5e]" into the file's Comments (Explorer:
// Properties > Details), so a clip that's renamed, moved or blurred still belongs to its game. This reads it back - a few small
// reads at the file's start and end, never the video.

import (
	"bytes"
	"encoding/binary"
	"io"
	"os"
	"strings"
)

const gameMark18 = "[clipper-game:"

// parseGameTag18: the number and name in a comment
func parseGameTag18(c string) (id, name string) {
	i := strings.Index(c, gameMark18)
	if i < 0 {
		return "", ""
	}
	rest := c[i+len(gameMark18):]
	e := strings.IndexByte(rest, ']')
	if e < 1 || e > 40 {
		return "", ""
	}
	id = rest[:e]
	for _, r := range id {
		if !(r >= 'a' && r <= 'z' || r >= '0' && r <= '9') {
			return "", ""
		}
	}
	line := c[strings.LastIndexByte(c[:i], '\n')+1 : i]
	return id, strings.TrimSpace(strings.TrimPrefix(strings.TrimSpace(line), "Game:"))
}

func readGameTag18(path string) (id, name string) {
	f, err := os.Open(path)
	if err != nil {
		return "", ""
	}
	defer f.Close()
	return parseGameTag18(fileComment18(f))
}

func fileComment18(f io.ReadSeeker) string {
	var h [12]byte
	if _, err := io.ReadFull(f, h[:]); err != nil {
		return ""
	}
	if bytes.Equal(h[:4], []byte{0x1A, 0x45, 0xDF, 0xA3}) {
		return mkvComment18(f)
	}
	if string(h[4:8]) == "ftyp" || string(h[4:8]) == "moov" || string(h[4:8]) == "mdat" || string(h[4:8]) == "free" {
		return mp4Comment18(f)
	}
	return ""
}

// ---- MP4, MOV: moov / udta / meta / ilst / ©cmt / data

// box18: the first box of a kind between at and end; body is where its contents start
func box18(f io.ReadSeeker, at, end int64, kind string) (body, stop int64) {
	for n := 0; at+8 <= end && n < 4096; n++ {
		var h [16]byte
		if _, err := f.Seek(at, io.SeekStart); err != nil {
			return 0, 0
		}
		if _, err := io.ReadFull(f, h[:8]); err != nil {
			return 0, 0
		}
		size, head := int64(binary.BigEndian.Uint32(h[:4])), int64(8)
		if size == 1 {
			if _, err := io.ReadFull(f, h[8:]); err != nil {
				return 0, 0
			}
			size, head = int64(binary.BigEndian.Uint64(h[8:])), 16
		} else if size == 0 {
			size = end - at
		}
		if size < head || size > end-at {
			return 0, 0
		}
		if string(h[4:8]) == kind {
			return at + head, at + size
		}
		at += size
	}
	return 0, 0
}

func mp4Comment18(f io.ReadSeeker) string {
	end, err := f.Seek(0, io.SeekEnd)
	if err != nil {
		return ""
	}
	at := int64(0)
	for _, k := range []string{"moov", "udta", "meta", "ilst", "\xA9cmt", "data"} {
		from, to := at, end
		if at, end = box18(f, from, to, k); at == 0 {
			if k == "meta" { // (QuickTime's older way: the text right there, after its length and language)
				if at, end = box18(f, from, to, "\xA9cmt"); at != 0 {
					return string(part18(f, at+4, min(end-at-4, 64<<10)))
				}
			}
			return ""
		}
		if k == "meta" { // (version and flags first; QuickTime's own has none)
			var h [8]byte
			f.Seek(at, io.SeekStart)
			if _, err := io.ReadFull(f, h[:]); err != nil {
				return ""
			}
			if string(h[4:8]) != "hdlr" {
				at += 4
			}
		}
	}
	return string(part18(f, at+8, min(end-at-8, 64<<10)))
}

func part18(f io.ReadSeeker, at, n int64) []byte {
	if n <= 0 {
		return nil
	}
	if _, err := f.Seek(at, io.SeekStart); err != nil {
		return nil
	}
	b := make([]byte, n)
	k, _ := io.ReadFull(f, b)
	return b[:k]
}

// ---- Matroska, WebM: Segment / SeekHead -> Tags / Tag / SimpleTag COMMENT

// ebml18: the element at the start of b: its number, its contents' place in b and their length (-1: open)
func ebml18(b []byte) (id uint32, head int, size int64) {
	v := func(b []byte, keep bool) (uint64, int) {
		if len(b) == 0 || b[0] == 0 {
			return 0, 0
		}
		n := 1
		for m := byte(0x80); b[0]&m == 0; m >>= 1 {
			n++
		}
		if len(b) < n {
			return 0, 0
		}
		x := uint64(b[0])
		if !keep {
			x &= 0xFF >> n
		}
		all := !keep && x == 0xFF>>n
		for _, c := range b[1:n] {
			x = x<<8 | uint64(c)
			all = all && c == 0xFF
		}
		if all {
			return 1 << 63, n
		}
		return x, n
	}
	a, n := v(b, true)
	if n == 0 || n > 4 {
		return 0, 0, 0
	}
	s, m := v(b[n:], false)
	if m == 0 {
		return 0, 0, 0
	}
	if s == 1<<63 {
		return uint32(a), n + m, -1
	}
	return uint32(a), n + m, int64(s)
}

// each18: the elements in b, one after another
func each18(b []byte, f func(id uint32, body []byte) bool) {
	for len(b) > 1 {
		id, h, n := ebml18(b)
		if h == 0 {
			return
		}
		body := b[h:]
		if n >= 0 && n < int64(len(body)) {
			body = body[:n]
		}
		if !f(id, body) || n < 0 || int64(h)+n >= int64(len(b)) {
			return
		}
		b = b[int64(h)+n:]
	}
}

func mkvComment18(f io.ReadSeeker) (text string) {
	b := part18(f, 0, 64)
	_, h, n := ebml18(b)
	if h == 0 || n < 0 || int64(h)+n > 4096 {
		return ""
	}
	seg := int64(h) + n
	b = part18(f, seg, 4096)
	id, h, _ := ebml18(b)
	if id != 0x18538067 {
		return ""
	}
	seg += int64(h)
	at := int64(-1)
	each18(b[h:], func(id uint32, body []byte) bool {
		if id == 0x114D9B74 { // SeekHead
			each18(body, func(id uint32, seek []byte) bool {
				tags, pos := false, int64(-1)
				each18(seek, func(id uint32, v []byte) bool {
					if id == 0x53AB {
						tags = bytes.Equal(v, []byte{0x12, 0x54, 0xC3, 0x67})
					} else if id == 0x53AC && len(v) <= 8 {
						pos = 0
						for _, c := range v {
							pos = pos<<8 | int64(c)
						}
					}
					return true
				})
				if tags && pos >= 0 {
					at = pos
				}
				return true
			})
			return at < 0
		}
		return id == 0xEC || id == 0xBF // (Void, CRC-32: the list comes after)
	})
	if at < 0 {
		return ""
	}
	b = part18(f, seg+at, 16)
	id, h, n = ebml18(b)
	if id != 0x1254C367 || n <= 0 {
		return ""
	}
	each18(part18(f, seg+at+int64(h), min(n, 128<<10)), func(id uint32, tag []byte) bool {
		if id == 0x7373 {
			each18(tag, func(id uint32, s []byte) bool {
				if id == 0x67C8 {
					name, val := "", ""
					each18(s, func(id uint32, v []byte) bool {
						if id == 0x45A3 {
							name = string(bytes.TrimRight(v, "\x00"))
						} else if id == 0x4487 {
							val = string(bytes.TrimRight(v, "\x00"))
						}
						return true
					})
					if strings.EqualFold(name, "COMMENT") && (text == "" || strings.Contains(val, gameMark18)) {
						text = val
					}
				}
				return true
			})
		}
		return true
	})
	return text
}
