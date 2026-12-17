package main

import (
	"archive/zip"
	"context"
	"crypto/sha256"
	_ "embed"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// 1.48.8: the archive is kept in parts under GitHub's 25 MB file limit and read through as one (no copy is made)
//
//go:embed ffmpeg48.zip.part0
var ffPart0 string

//go:embed ffmpeg48.zip.part1
var ffPart1 string

//go:embed ffmpeg48.zip.part2
var ffPart2 string

//go:embed ffmpeg48.zip.part3
var ffPart3 string

var binaries48 = partsReader48{ffPart0, ffPart1, ffPart2, ffPart3}
var toolMutex48 sync.Mutex
var toolPaths48 = map[string]string{}

func init() {
	// 1.48.8: the engine only needs the path; an FFmpeg already unpacked isn't read and hashed again (100 MB at every
	// engine start), only a missing one is unpacked (and checked)
	ffmpegForEngine = func() string {
		dir := os.Getenv("LOCALAPPDATA")
		if dir == "" {
			dir = filepath.Dir(settingsPath())
		}
		if p := filepath.Join(dir, "Clipper", "media", "9.1-ED8F66CB87", "ffmpeg.exe"); func() bool { st, e := os.Stat(p); return e == nil && st.Size() > 1<<20 }() {
			return p
		}
		p, err := extract48("ffmpeg")
		if err != nil {
			return ""
		}
		return p
	}
}

// The archive is memory-mapped as read-only executable data. Only touch it
// for an overlay job. Verify the two tools before the first use per process.
func extract48(name string) (string, error) {
	toolMutex48.Lock()
	defer toolMutex48.Unlock()
	if p := toolPaths48[name]; p != "" {
		return p, nil
	}
	hashes := map[string]string{"ffmpeg": "ED8F66CB877087A96F5BBB40A2944F0E764F2AD8870D5CB647360D912E62BC07", "ffprobe": "DF0199F606FAA88E9AD192732A7C3987ACFB647663534C297772E17730611A08"}
	want := hashes[name]
	if want == "" {
		return "", errors.New("unknown media tool")
	}
	dir := os.Getenv("LOCALAPPDATA")
	if dir == "" {
		dir = filepath.Dir(settingsPath())
	}
	dir = filepath.Join(dir, "Clipper", "media", "9.1-"+want[:10])
	if e := os.MkdirAll(dir, 0700); e != nil {
		return "", e
	}
	dst := filepath.Join(dir, name+".exe")
	valid := func() bool {
		f, e := os.Open(dst)
		if e != nil {
			return false
		}
		defer f.Close()
		h := sha256.New()
		_, e = io.Copy(h, f)
		return e == nil && fmt.Sprintf("%X", h.Sum(nil)) == want
	}
	if !valid() {
		z, e := zip.NewReader(binaries48, binaries48.size())
		if e != nil {
			return "", e
		}
		for _, entry := range z.File {
			leaf := filepath.Base(entry.Name)
			if leaf != name+".exe" && leaf != "LICENSE" && leaf != "README.txt" {
				continue
			}
			src, e := entry.Open()
			if e != nil {
				return "", e
			}
			tmp, e := os.CreateTemp(dir, "extract-*.tmp")
			if e != nil {
				src.Close()
				return "", e
			}
			defer os.Remove(tmp.Name())
			h := sha256.New()
			_, e = io.Copy(io.MultiWriter(tmp, h), src)
			src.Close()
			ce := tmp.Close()
			if e != nil {
				return "", e
			}
			if ce != nil {
				return "", ce
			}
			if leaf == name+".exe" && fmt.Sprintf("%X", h.Sum(nil)) != want {
				return "", errors.New("damaged media tool")
			}
			for try := 0; ; try++ {
				e = os.Rename(tmp.Name(), filepath.Join(dir, leaf))
				if e == nil || leaf == name+".exe" && valid() {
					break
				}
				if try >= 7 {
					return "", e
				}
				time.Sleep(15 * time.Millisecond << try)
			}
		}
		if !valid() {
			return "", errors.New("media tools unavailable")
		}
	}
	toolPaths48[name] = dst
	return dst, nil
}
func tool48(ctx context.Context, name string, args ...string) *exec.Cmd {
	path, e := extract48(name)
	if e != nil {
		c := exec.CommandContext(ctx, "missing-clipper-tool")
		c.Err = e
		return c
	}
	c := exec.CommandContext(ctx, path, args...)
	c.WaitDelay = 2 * time.Second
	c.SysProcAttr = &syscall.SysProcAttr{HideWindow: true}
	return c
}

// tempNear48 (1.48.8): where a clip's temporary render goes - Windows' temporary folder when it's on the clip's drive (a rename
// then replaces the clip), otherwise a hidden ".clipper-tmp" folder next to it. Renders older than a day left there by a
// crash or a power cut are removed.
func tempNear48(path string) string {
	if t := os.TempDir(); strings.EqualFold(filepath.VolumeName(t), filepath.VolumeName(path)) {
		return t
	}
	d := filepath.Join(filepath.Dir(path), ".clipper-tmp")
	if strings.EqualFold(filepath.Base(filepath.Dir(path)), ".clipper-tmp") { // (already in one: a clip being made)
		d = filepath.Dir(path)
	}
	if os.MkdirAll(d, 0o755) == nil {
		if p, e := syscall.UTF16PtrFromString(d); e == nil {
			syscall.SetFileAttributes(p, syscall.FILE_ATTRIBUTE_HIDDEN)
		}
		if old, e := os.ReadDir(d); e == nil {
			for _, f := range old {
				if i, e := f.Info(); e == nil && time.Since(i.ModTime()) > 24*time.Hour {
					os.Remove(filepath.Join(d, f.Name()))
				}
			}
		}
		return d
	}
	return filepath.Dir(path)
}

// killHelpers48 (1.48.8): Clipper's own ffmpeg / ffprobe and overlay-browser processes end with it (an overlay render
// kept running at 40% CPU after Clipper was closed from the tray). Only direct children, only those programs.
func killHelpers48() {
	burnStop48()
	snap, err := syscall.CreateToolhelp32Snapshot(syscall.TH32CS_SNAPPROCESS, 0)
	if err != nil {
		return
	}
	defer syscall.CloseHandle(snap)
	me := uint32(os.Getpid())
	var pe syscall.ProcessEntry32
	pe.Size = uint32(unsafe.Sizeof(pe))
	for err = syscall.Process32First(snap, &pe); err == nil; err = syscall.Process32Next(snap, &pe) {
		if pe.ParentProcessID != me {
			continue
		}
		switch strings.ToLower(syscall.UTF16ToString(pe.ExeFile[:])) {
		case "ffmpeg.exe", "ffprobe.exe", "msedge.exe", "chrome.exe":
			if h, e := syscall.OpenProcess(syscall.PROCESS_TERMINATE, false, pe.ProcessID); e == nil {
				syscall.TerminateProcess(h, 1)
				syscall.CloseHandle(h)
			}
		}
	}
}
