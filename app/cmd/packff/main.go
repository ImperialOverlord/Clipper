// packff packs the media tools for mediapack: go run ./cmd/packff ffmpeg.exe ffprobe.exe (needs xz) -> media48.part0 ...
// In parts of 20 MB: GitHub takes no file over 25.
package main

import (
	"bytes"
	"clipper/mediapack"
	"encoding/binary"
	"fmt"
	"log"
	"os"
	"os/exec"
)

func main() {
	var head [8 * mediapack.Files]byte
	var file [][]byte
	most := 0
	for i, p := range os.Args[1:] {
		b, err := os.ReadFile(p)
		if err != nil || len(b) == 0 || i >= mediapack.Files {
			log.Fatal(p, ": ", err)
		}
		mediapack.Calls(b, true)
		binary.LittleEndian.PutUint64(head[i*8:], uint64(len(b)))
		file, most = append(file, b), max(most, len(b))
	}
	var in, out bytes.Buffer
	for at := 0; at < most; at += mediapack.Block {
		for _, b := range file {
			if at < len(b) {
				in.Write(b[at:min(len(b), at+mediapack.Block)])
			}
		}
	}
	out.Write(head[:])
	c := exec.Command("xz", "--format=raw", fmt.Sprintf("--lzma1=preset=9e,lc=3,lp=0,pb=2,nice=273,dict=%d", mediapack.Window), "-c")
	c.Stdin, c.Stdout, c.Stderr = &in, &out, os.Stderr
	if err := c.Run(); err != nil {
		log.Fatal(err)
	}
	b := out.Bytes()
	fmt.Println(len(b), "bytes")
	for i := 0; len(b) > 0; i++ {
		n := min(len(b), 20_000_000)
		if err := os.WriteFile(fmt.Sprintf("media48.part%d", i), b[:n], 0o644); err != nil {
			log.Fatal(err)
		}
		b = b[n:]
	}
}
