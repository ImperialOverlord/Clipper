package main

import (
	"context"
	"encoding/json"
	"errors"

	"io"
	"os"
	"path/filepath"
	"runtime"
	"strconv"
	"strings"
	"sync/atomic"
	"syscall"
	"time"
	"unsafe"
)

// The player never changes the editor queue or the recording engine.
type waveHeader482 struct {
	data           *byte
	size, recorded uint32
	user           uintptr
	flags, loops   uint32
	next, reserved uintptr
}

var winSound482 = syscall.NewLazyDLL("winmm.dll")
var waveOpen482 = winSound482.NewProc("waveOutOpen")
var waveClose482 = winSound482.NewProc("waveOutClose")
var wavePrepare482 = winSound482.NewProc("waveOutPrepareHeader")
var waveUnprepare482 = winSound482.NewProc("waveOutUnprepareHeader")
var waveWrite482 = winSound482.NewProc("waveOutWrite")
var waveReset482 = winSound482.NewProc("waveOutReset")

// Six 20ms stereo buffers. Hold both the headers and samples until the
// Windows audio driver has returned them, including on seek/cancellation.
func playPCM482(ctx context.Context, in io.Reader, start chan<- time.Time) error {
	return playPCMDev482(ctx, in, start, 0xffffffff)
}

// playPCMDev482: on one output device (1.48: the clip's own), the Windows default when that one can't open
func playPCMDev482(ctx context.Context, in io.Reader, start chan<- time.Time, dev uint32) error {
	format := struct {
		Tag, Channels      uint16
		Rate, Bytes        uint32
		Align, Bits, Extra uint16
	}{1, 2, 48000, 192000, 4, 16, 0}
	var device uintptr
	if code, _, _ := waveOpen482.Call(uintptr(unsafe.Pointer(&device)), uintptr(dev), uintptr(unsafe.Pointer(&format)), 0, 0, 0); code != 0 {
		if dev == 0xffffffff {
			return errors.New("audio device unavailable")
		}
		if code, _, _ := waveOpen482.Call(uintptr(unsafe.Pointer(&device)), 0xffffffff, uintptr(unsafe.Pointer(&format)), 0, 0, 0); code != 0 {
			return errors.New("audio device unavailable")
		}
	}
	var blocks [6][3840]byte
	var hdr [6]waveHeader482
	var pin runtime.Pinner
	pin.Pin(&blocks)
	pin.Pin(&hdr)
	defer pin.Unpin()
	defer func() {
		waveReset482.Call(device)
		for i := range hdr {
			if hdr[i].data != nil {
				waveUnprepare482.Call(device, uintptr(unsafe.Pointer(&hdr[i])), unsafe.Sizeof(hdr[i]))
			}
		}
		waveClose482.Call(device)
	}()
	for i := 0; ; i++ {
		k := i % len(hdr)
		h := &hdr[k]
		size := unsafe.Sizeof(*h)
		for h.data != nil && atomic.LoadUint32(&h.flags)&1 == 0 {
			if ctx.Err() != nil {
				return ctx.Err()
			}
			time.Sleep(2 * time.Millisecond)
		}
		if h.data != nil {
			waveUnprepare482.Call(device, uintptr(unsafe.Pointer(h)), size)
			*h = waveHeader482{}
		}
		n, err := io.ReadFull(in, blocks[k][:])
		if n >= 4 {
			h.data = &blocks[k][0]
			h.size = uint32(n &^ 3)
			if ret, _, _ := wavePrepare482.Call(device, uintptr(unsafe.Pointer(h)), size); ret != 0 {
				return errors.New("audio buffer unavailable")
			}
			if ret, _, _ := waveWrite482.Call(device, uintptr(unsafe.Pointer(h)), size); ret != 0 {
				return errors.New("audio output stopped")
			}
			if i == 0 {
				start <- time.Now()
			}
		}
		if err != nil {
			for j := range hdr {
				for hdr[j].data != nil && atomic.LoadUint32(&hdr[j].flags)&1 == 0 && ctx.Err() == nil {
					time.Sleep(2 * time.Millisecond)
				}
			}
			if i == 0 && n == 0 {
				return err
			}
			return nil
		}
	}
}

type details483 struct {
	variable bool
	fps      float64
	names    []string
}

func probeWatch482(ctx context.Context, path string, details ...*details483) (int, int, float64, int, error) {
	var info struct {
		Streams []struct {
			CodecType     string `json:"codec_type"`
			Width, Height int
			Duration      string
			Avg           string `json:"avg_frame_rate"`
			Rate          string `json:"r_frame_rate"`
			Tags          struct{ Title string }
			Side          []struct{ Rotation int } `json:"side_data_list"`
		}
		Format struct{ Duration string }
	}
	b, err := tool48(ctx, "ffprobe", "-v", "error", "-protocol_whitelist", "file", "-show_entries", "stream=codec_type,width,height,duration,avg_frame_rate,r_frame_rate:stream_tags=title:stream_side_data=rotation:format=duration", "-of", "json", path).Output()
	if err != nil || json.Unmarshal(b, &info) != nil {
		return 0, 0, 0, 0, errors.New("Cannot read this video")
	}
	var meta details483
	w, h, a := 0, 0, 0
	dur, _ := strconv.ParseFloat(info.Format.Duration, 64)
	for _, s := range info.Streams {
		if s.CodecType == "audio" {
			a++
			title := strings.TrimSpace(s.Tags.Title)
			if title == "" {
				title = "Track " + itoa(a)
			}
			meta.names = append(meta.names, title)
		}
		if s.CodecType == "video" && w == 0 {
			w, h = s.Width, s.Height
			meta.fps = rate483(s.Avg)
			meta.variable = meta.fps != rate483(s.Rate)

			if meta.fps == 0 {
				meta.fps = rate483(s.Rate)
			}
			if meta.fps == 0 {
				meta.fps = 30
			}
			for _, side := range s.Side {
				if side.Rotation%180 != 0 {
					w, h = h, w
					break
				}
			}
			if dur <= 0 {
				dur, _ = strconv.ParseFloat(s.Duration, 64)
			}
		}
	}
	if w <= 0 || h <= 0 {
		return 0, 0, 0, 0, errors.New("No video track")
	}
	if w > 16384 || h > 16384 || w*h > 4096*8192 {
		return 0, 0, 0, 0, errors.New("Video dimensions too large")
	}
	if len(details) > 0 {
		*details[0] = meta
	}
	return (w + 1) &^ 1, (h + 1) &^ 1, dur, a, nil
}
func inputWatch482(path string, at float64) []string {
	return []string{"-nostdin", "-v", "error", "-protocol_whitelist", "file,pipe", "-threads", "3", "-ss", dec48(at), "-i", path}
}
func audioWatch482(ctx context.Context, path string, at float64, tracks int, start chan<- time.Time, play func(context.Context, io.Reader, chan<- time.Time) error, levels ...*levels483) error {
	args := inputWatch482(path, at)
	live := len(levels) > 0 && tracks > 0
	if live {
		args = append(args, splitAudio483(tracks)...)
	} else {
		args = append(args, mixArgs482(tracks)...)
		args = append(args, "-ac", "2")
	}
	child, stop := context.WithCancel(ctx)
	defer stop()
	cmd := tool48(child, "ffmpeg", append(args, "-vn", "-ar", "48000", "-f", "s16le", "pipe:1")...)
	rd, err := cmd.StdoutPipe()
	if err != nil {
		return err
	}
	if err = cmd.Start(); err != nil {
		return err
	}
	var src io.Reader = rd
	if live {
		src = &mixer483{src: rd, l: levels[0]}
	}
	err = play(child, src, start)
	if err != nil {
		stop()
	}
	if wait := cmd.Wait(); err == nil {
		err = wait
	}
	return err
}
func (p *watchRun482) decode(ctx context.Context, path string, at float64, mute, still bool, wake func()) {
	var issue string
	defer func() { p.mu.Lock(); p.done = true; p.err = issue; p.mu.Unlock(); wake() }()
	var meta details483
	w, h, dur, tracks, err := probeWatchCached488(ctx, path, &meta)
	if err != nil {
		issue = err.Error()
		return
	}
	// 1.48: always Windows' default output (it followed the device a track was recorded from: a clip recorded from your
	// headphones played on them even with the speakers as the default)
	dev := uint32(0xffffffff) // WAVE_MAPPER
	play := func(ctx context.Context, in io.Reader, start chan<- time.Time) error {
		return playPCMDev482(ctx, &stretch488{src: in, clk: p.clk, at: at}, start, dev) // (follows the picture's clock, at any speed)
	}
	p.mu.Lock()
	p.duration = dur
	p.fps, p.variable = meta.fps, meta.variable
	if p.levels == nil || len(p.levels.gain) != tracks {
		p.levels = newLevels483(meta.names)
		p.levels.muted.Store(p.initialMute)
	}
	l := p.levels
	p.mu.Unlock()
	var audioDone chan struct{}
	audioCtx, cancelAudio := context.WithCancel(ctx)
	defer cancelAudio()
	begin := func() time.Time {
		clock := time.Now()
		if tracks > 0 && !mute {

			ready := make(chan time.Time, 1)
			audioDone = make(chan struct{})
			p.clk.start(clock, at)
			go func() {
				defer close(audioDone)
				defer caught48("sound")
				if audioWatch482(audioCtx, path, at, tracks, ready, play, l) != nil && audioCtx.Err() == nil {
					p.mu.Lock()
					p.audioFail = true
					p.mu.Unlock()
					wake()
				}
			}()
			// (the picture starts now; the sound joins it as soon as its device is open, at the same point)
			go func() {
				select {
				case <-ready:
				case <-audioDone:
				case <-ctx.Done():
				case <-time.After(4 * time.Second):
					cancelAudio()
					p.mu.Lock()
					p.audioFail = true
					p.mu.Unlock()
				}
			}()
		}
		return clock
	}
	p.clk.mu.Lock()
	div := divide488(meta.fps, p.clk.speed)
	p.clk.mu.Unlock()
	p.mu.Lock()
	p.div = div
	p.mu.Unlock()
	fps := meta.fps / float64(div)
	frames, e := p.video483(ctx, path, at, w, h, fps, true, still, begin, wake)
	if frames == 0 && ctx.Err() == nil {
		frames, e = p.video483(ctx, path, at, w, h, fps, false, still, begin, wake)
	}
	if ctx.Err() == nil && (e != nil || frames == 0) {
		issue = "Playback interrupted or file unavailable"
	}

	if audioDone != nil {
		select {
		case <-audioDone:
		case <-ctx.Done():
		case <-time.After(250 * time.Millisecond):
		}
		cancelAudio()
		<-audioDone
	}
}

// MoveFile never replaces an existing destination, even if it appears after validation.
func moveWatch482(old, next string) error {
	a, e := syscall.UTF16PtrFromString(old)
	if e != nil {
		return e
	}
	b, e := syscall.UTF16PtrFromString(next)
	if e != nil {
		return e
	}
	return syscall.MoveFile(a, b)
}
func renameWatch482(path, name string) (string, error) {
	ext := filepath.Ext(path)
	if name == stem(path) {
		return path, nil
	}
	if strings.Trim(name, " .") != name || !filepath.IsLocal(name) || strings.ContainsAny(name, "<>:\"/\\|?*") || strings.IndexFunc(name, func(r rune) bool { return r < 32 }) >= 0 || !filepath.IsLocal(name+ext) {
		return "", errors.New("Choose a valid Windows filename")
	}
	next := filepath.Join(filepath.Dir(path), name+ext)
	oldScene, newScene := sceneFile48(path), sceneFile48(next)
	if _, err := os.Stat(newScene); !os.IsNotExist(err) {
		return "", errors.New("That name already has saved overlays")
	}
	_, err := os.Stat(oldScene)
	if err != nil && !os.IsNotExist(err) {
		return "", errors.New("Cannot read saved overlays")
	}
	if err == nil {
		if moveWatch482(oldScene, newScene) != nil {
			return "", errors.New("Cannot rename the saved overlays")
		}
	}
	if e := moveWatch482(path, next); e != nil {
		if err == nil && moveWatch482(newScene, oldScene) != nil {
			return "", errors.New("Could not restore overlay metadata after rename")
		}
		if os.IsExist(e) {
			return "", errors.New("That filename already exists")
		}
		return "", errors.New("Cannot rename this file. Close it in other apps and retry")
	}
	sceneRevision48.Add(1)
	return next, nil
}
