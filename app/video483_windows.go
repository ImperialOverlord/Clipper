package main

import (
	"context"
	"io"
	"math"
	"os"
	"os/exec"
	"strconv"
	"strings"
	"syscall"
	"time"
)

func rate483(rate string) float64 {
	a, b, ok := strings.Cut(rate, "/")
	n, _ := strconv.ParseFloat(a, 64)
	if ok {
		d, _ := strconv.ParseFloat(b, 64)
		if d <= 0 {
			return 0
		}
		n /= d
	}
	if math.IsNaN(n) || math.IsInf(n, 0) || n <= 0 || n > 2000 {
		return 0
	}
	return n
}

// Default Windows anonymous pipes are small compared with a video frame.
func framePipe483(cmd *exec.Cmd, size int) (*os.File, error) {
	var r, w syscall.Handle
	if e := syscall.CreatePipe(&r, &w, nil, uint32(min(size, 8<<20))); e != nil {
		return nil, e
	}
	read := os.NewFile(uintptr(r), "video")
	write := os.NewFile(uintptr(w), "ffmpeg")
	cmd.Stdout = write
	e := cmd.Start()
	write.Close()
	if e != nil {
		read.Close()
		return nil, e
	}
	return read, nil
}

// Keep decoding independent of display waits. Buffer about 50 ms, bounded
// by 48 MiB at HD, and recycle the same surfaces until playback stops.
func (p *watchRun482) present484(ctx context.Context, rd io.Reader, w, h int, fps, at float64, still bool, begin func() time.Time, wake func()) int {
	size := w * h * 3 / 2
	slots := max(3, min(int(math.Ceil(fps*.05))+2, (48<<20)/size))
	if still {
		slots = 1
	}
	free := make(chan []byte, slots)
	ready := make(chan []byte, slots)
	primed := make(chan struct{})
	for i := 0; i < slots; i++ {
		free <- nil
	}
	go func() {
		defer close(ready)
		started := false
		defer func() {
			if !started {
				close(primed)
			}
		}()
		for {
			var b []byte
			select {
			case <-ctx.Done():
				return
			case b = <-free:
			}
			if b == nil {
				b = make([]byte, size)
			}
			if _, err := io.ReadFull(rd, b); err != nil {
				return
			}
			ready <- b
			if !started { // 1.48.8: starts on its first picture (a seek shows at once)
				close(primed)
				started = true
			}
			if still {
				return
			}
		}
	}()
	select {
	case <-ctx.Done():
		return 0
	case <-primed:
	}
	var clock time.Time
	i := 0
	for data := range ready {
		if ctx.Err() != nil {
			break
		}
		if i == 0 {
			clock = begin()
		}
		stamp := float64(i) / fps
		if !waitFrame483(ctx, time.Until(clock.Add(time.Duration(stamp*1e9)))) {
			break
		}
		// Present only the newest due frame. Never replay a backlog in a burst.
		due := int(time.Since(clock).Seconds() * fps)
		for i < due && len(ready) > 0 {
			free <- data
			data = <-ready
			i++
		}
		p.mu.Lock()
		prev := p.frame.Pix
		p.frame = Frame{Seq: uint32(i + 1), W: w, H: h, Pix: data}
		p.pos = at + float64(i)/fps
		p.mu.Unlock()
		if prev != nil {
			free <- prev
		}
		wake()
		i++
	}
	return i
}

func waitFrame483(ctx context.Context, d time.Duration) bool {
	if d <= 0 {
		return ctx.Err() == nil
	}
	select {
	case <-ctx.Done():
		return false
	case <-time.After(d):
		return true
	}
}

// NV12 keeps the pipe at 1.5 bytes per pixel on standard 4:2:0 footage.
// Only convert a frame when the window is ready to display it.
func (p *watchRun482) video483(ctx context.Context, path string, at float64, w, h int, fps float64, hw, still bool, begin func() time.Time, wake func()) (int, error) {
	args := inputWatch482(path, at)
	// Permit FFmpeg to choose the video decoder thread count.
	for i, opt := range args {
		if opt == "-threads" {
			args[i+1] = "0"
			break
		}
	}
	if hw {
		args = append([]string{"-hwaccel", "d3d11va"}, args...)
	}
	args = append(args, "-map", "0:v:0", "-an", "-sn", "-dn", "-filter_threads", "3", "-vf", "pad=ceil(iw/2)*2:ceil(ih/2)*2", "-pix_fmt", "nv12", "-threads", "1", "-f", "rawvideo")
	// Match the frame index clock to source timestamps, including capture gaps.
	args = append(args, "-fps_mode", "cfr", "-r", dec48(fps))
	if still {
		args = append(args, "-frames:v", "1")
	}
	cmd := tool48(ctx, "ffmpeg", append(args, "pipe:1")...)
	size := w * h * 3 / 2
	rd, e := framePipe483(cmd, size)
	if e != nil {
		return 0, e
	}
	defer rd.Close()
	i := p.present484(ctx, rd, w, h, fps, at, still, begin, wake)
	rd.Close()
	err := cmd.Wait()
	if i == 0 && err == nil {
		err = io.ErrUnexpectedEOF
	}
	return i, err
}
