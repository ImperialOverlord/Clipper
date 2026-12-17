package main

import (
	"context"
	"errors"
	"math"
	"os"
	"path/filepath"
	"strings"
)

func (v *sharing) sendJob485(ctx context.Context, j shareJob, progress func(int)) (string, error) {
	if j.origin != "share:library" && j.origin != "watch:share" {
		return v.send(ctx, j.path, progress)
	}
	var info details483
	_, _, duration, n, err := probeWatch482(ctx, j.path, &info)
	if err != nil {
		return "", err
	}
	if j.mb == 0 && strings.EqualFold(filepath.Ext(j.path), ".mp4") && (j.origin == "watch:share" || info.fps == 60 && !info.variable) {
		return v.send(ctx, j.path, progress)
	}
	dir, err := os.MkdirTemp("", "ClipperShare-")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(dir)
	out := filepath.Join(dir, "Clip.mp4")
	args := append(inputWatch482(j.path, 0), "-xerror", "-map", "0:v:0")
	args = append(args, mixArgs482(n)...)
	args = append(args, "-vf", "fps=60,pad=ceil(iw/2)*2:ceil(ih/2)*2", "-c:v", "libx264", "-preset", "veryfast", "-pix_fmt", "yuv420p", "-c:a", "aac", "-ac", "2", "-movflags", "+faststart", "-y")
	audio := 256
	limit := int64(j.mb) * 1000000
	rate := 0
	if limit > 0 {
		if duration <= 0 {
			return "", errors.New("Cannot determine the video duration")
		}
		rate = int(float64(limit) * .00765 / duration)
		if n > 0 {
			audio = min(192, max(48, rate/5))
			rate -= audio
		}
	}
	for attempt := 0; attempt < 3; attempt++ {
		opts := []string{"-crf", "17"}
		if limit > 0 {
			if rate < 64 {
				return "", errors.New("Choose a larger share size or a shorter trim")
			}
			opts = []string{"-b:v", itoa(rate) + "k", "-maxrate", itoa(rate) + "k", "-bufsize", itoa(rate) + "k"}
		}
		cmd := tool48(ctx, "ffmpeg", append(append(args, opts...), "-b:a", itoa(audio)+"k", out)...)
		if cmd.Run() != nil {
			return "", errors.New("Could not create the 60 FPS MP4")
		}
		st, e := os.Stat(out)
		if e != nil {
			return "", e
		}
		if limit == 0 || st.Size() <= limit {
			break
		}
		if attempt == 2 {
			return "", errors.New("MP4 exceeds the selected size. Increase the limit or shorten the trim")
		}
		rate = int(float64(rate) * .90 * float64(limit) / float64(st.Size()))
	}
	_, _, d, a, err := probeWatch482(ctx, out, &info)
	if err != nil || info.fps != 60 || n > 0 && a == 0 || duration > 0 && math.Abs(d-duration) > .25 {
		return "", errors.New("60 FPS copy failed verification")
	}
	return v.send(ctx, out, progress)
}
