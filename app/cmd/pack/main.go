// Command pack compresses the native engine once at build time.
package main

import (
	"compress/gzip"
	"io"
	"log"
	"os"
)

func pack() error {
	src, err := os.Open("engine/ClipperEngine.exe")
	if err != nil {
		return err
	}
	defer src.Close()
	dst, err := os.CreateTemp("engine", "pack-*")
	if err != nil {
		return err
	}
	defer os.Remove(dst.Name())
	defer dst.Close()
	z := gzip.NewWriter(dst)
	if _, err = io.Copy(z, src); err != nil {
		return err
	}
	if err = z.Close(); err != nil {
		return err
	}
	if err = dst.Close(); err != nil {
		return err
	}
	return os.Rename(dst.Name(), "engine/ClipperEngine.gz")
}
func main() {
	if err := pack(); err != nil {
		log.Fatal(err)
	}
}
