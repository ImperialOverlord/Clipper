package main

import "io"

// partsReader48 reads several strings as one file (the embedded FFmpeg archive's parts)
type partsReader48 []string

func (p partsReader48) size() int64 {
	n := int64(0)
	for _, s := range p {
		n += int64(len(s))
	}
	return n
}

func (p partsReader48) ReadAt(b []byte, off int64) (int, error) {
	if off < 0 {
		return 0, io.EOF
	}
	n := 0
	for _, s := range p {
		if len(b) == 0 {
			break
		}
		if off >= int64(len(s)) {
			off -= int64(len(s))
			continue
		}
		k := copy(b, s[off:])
		n += k
		b = b[k:]
		off = 0
	}
	if len(b) > 0 {
		return n, io.EOF
	}
	return n, nil
}
