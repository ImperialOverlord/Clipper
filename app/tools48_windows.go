package main

import (
	"clipper/mediapack"
	"context"
	"crypto/sha256"
	_ "embed"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime/debug"
	"strings"
	"sync"
	"syscall"
	"time"
	"unsafe"
)

// FFmpeg and ffprobe, packed together (mediapack; go run ./cmd/packff), in parts under GitHub's 25 MB file limit and read through as one

//go:embed media48.part0
var ffPart0 string

//go:embed media48.part1
var ffPart1 string

//go:embed mediapack/ffmpeg-LICENSE.txt
var ffLicense string

//go:embed mediapack/ffmpeg-README.txt
var ffReadme string

var toolMutex48 sync.Mutex
var toolPaths48 = map[string]string{}

func init() {
	// 1.48: the engine only needs the path; an FFmpeg already unpacked isn't read and hashed again (100 MB at every
	// engine start), only a missing one is unpacked (and checked)
	ffmpegForEngine = func() string {
		if p := toolPath48("ffmpeg"); func() bool { st, e := os.Stat(p); return e == nil && st.Size() > 1<<20 }() {
			return p
		}
		p, err := extract48("ffmpeg")
		if err != nil {
			return ""
		}
		return p
	}
}

// The archive is memory-mapped as read-only executable data. Only touch it for an overlay job.
var toolSums48 = map[string]string{"ffmpeg": "ED8F66CB877087A96F5BBB40A2944F0E764F2AD8870D5CB647360D912E62BC07", "ffprobe": "DF0199F606FAA88E9AD192732A7C3987ACFB647663534C297772E17730611A08"}

func toolPath48(name string) string {
	dir := os.Getenv("LOCALAPPDATA")
	if dir == "" {
		dir = filepath.Dir(settingsPath())
	}
	return filepath.Join(dir, "Clipper", "media", "9.1-"+toolSums48[name][:10], name+".exe")
}

// toolStamp48: a file as it was when it was last read through and found right (110 MB: not again at every start, only once it changed)
func toolStamp48(p string) string {
	st, e := os.Stat(p)
	if e != nil {
		return ""
	}
	return fmt.Sprint(st.Size(), " ", st.ModTime().UnixNano())
}

func toolValid48(name string) bool {
	p := toolPath48(name)
	now := toolStamp48(p)
	if now == "" {
		return false
	}
	if b, e := os.ReadFile(p + ".ok"); e == nil && string(b) == now {
		return true
	}
	f, e := os.Open(p)
	if e != nil {
		return false
	}
	defer f.Close()
	h := sha256.New()
	if _, e = io.Copy(h, f); e != nil || fmt.Sprintf("%X", h.Sum(nil)) != toolSums48[name] {
		return false
	}
	os.WriteFile(p+".ok", []byte(now), 0600)
	return true
}

func extract48(name string) (string, error) {
	toolMutex48.Lock()
	defer toolMutex48.Unlock()
	if p := toolPaths48[name]; p != "" {
		return p, nil
	}
	if toolSums48[name] == "" {
		return "", errors.New("unknown media tool")
	}
	if !toolValid48(name) {
		if e := unpackTools48(); e != nil {
			return "", e
		}
		if !toolValid48(name) {
			return "", errors.New("media tools unavailable")
		}
	}
	toolPaths48[name] = toolPath48(name)
	return toolPaths48[name], nil
}

// unpackTools48: both, as they're packed together; one that's there and right stays
func unpackTools48() error {
	names := []string{"ffmpeg", "ffprobe"}
	file := make([][]byte, len(names))
	if e := mediapack.Unpack(io.MultiReader(strings.NewReader(ffPart0), strings.NewReader(ffPart1)), func(i, size int) []byte {
		if i < len(names) && !toolValid48(names[i]) {
			file[i] = make([]byte, size)
			return file[i]
		}
		return nil
	}); e != nil {
		return e
	}
	defer debug.FreeOSMemory()
	for i, name := range names {
		if file[i] == nil {
			continue
		}
		if fmt.Sprintf("%X", sha256.Sum256(file[i])) != toolSums48[name] {
			return errors.New("damaged media tool")
		}
		dst := toolPath48(name)
		dir := filepath.Dir(dst)
		if e := os.MkdirAll(dir, 0700); e != nil {
			return e
		}
		os.WriteFile(filepath.Join(dir, "LICENSE"), []byte(ffLicense), 0600)
		os.WriteFile(filepath.Join(dir, "README.txt"), []byte(ffReadme), 0600)
		tmp, e := os.CreateTemp(dir, "extract-*.tmp")
		if e != nil {
			return e
		}
		_, e = tmp.Write(file[i])
		if ce := tmp.Close(); e == nil {
			e = ce
		}
		for try := 0; e == nil; try++ {
			if e = os.Rename(tmp.Name(), dst); e == nil || toolValid48(name) {
				e = nil
				break
			}
			if try >= 7 {
				break
			}
			e = nil
			time.Sleep(15 * time.Millisecond << try)
		}
		os.Remove(tmp.Name())
		if e != nil {
			return e
		}
	}
	return nil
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

// tempNear48 (1.48): where a clip's temporary render goes - Windows' temporary folder when it's on the clip's drive (a rename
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

// killHelpers48 (1.48): Clipper's own ffmpeg / ffprobe and overlay-browser processes end with it (an overlay render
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
