package main

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
)

type sequencePart487 struct {
	path, signature     string
	w, h, frames, audio int
	duration            float64
}

func inspect487(ctx context.Context, path string) (sequencePart487, error) {
	var d struct {
		Streams []struct {
			Kind                    string `json:"codec_type"`
			Codec                   string `json:"codec_name"`
			Private                 string `json:"extradata_hash"`
			Width, Height, Channels int
			Rate                    string `json:"sample_rate"`
			FPS                     string `json:"avg_frame_rate"`
			Pixels                  string `json:"pix_fmt"`
			Count                   string `json:"nb_read_packets"`
		}
		Format struct{ Duration string }
	}
	p := sequencePart487{path: path}
	raw, e := tool48(ctx, "ffprobe", "-v", "error", "-protocol_whitelist", "file", "-count_packets", "-show_data_hash", "sha256", "-show_entries", "stream=codec_type,codec_name,width,height,channels,sample_rate,pix_fmt,avg_frame_rate,extradata_hash,nb_read_packets:format=duration", "-of", "json", path).Output()
	if e != nil || json.Unmarshal(raw, &d) != nil {
		return p, errors.New("cannot inspect sequence part")
	}
	p.duration, _ = strconv.ParseFloat(d.Format.Duration, 64)
	for _, s := range d.Streams {
		if s.Kind == "video" && p.w == 0 {
			p.w, p.h = s.Width, s.Height
			p.frames, _ = strconv.Atoi(s.Count)
		}
		if s.Kind == "audio" {
			p.audio++
		}
		s.Count = ""
		p.signature += fmt.Sprintf("%#v", s)
	}
	if p.duration <= 0 || p.frames <= 0 || p.w <= 0 || p.h <= 0 {
		return p, errors.New("empty sequence part")
	}
	return p, nil
}

// Keep all tracks and encoded video for matching exports. Different formats
// are normalized one at a time so a long queue never opens N decoders at once.
func sequence487(ctx context.Context, list, dst string) error {
	data, e := os.ReadFile(list)
	if e != nil {
		return e
	}
	paths := strings.Split(strings.TrimSuffix(string(data), "\n"), "\n")
	if len(paths) < 2 {
		return errors.New("sequence needs two videos")
	}
	var parts []sequencePart487
	compatible, sound := true, false
	duration := 0.
	for _, path := range paths {
		if !filepath.IsAbs(path) || strings.ContainsAny(path, "\r\n") {
			return errors.New("invalid sequence path")
		}
		p, e := inspect487(ctx, path)
		if e != nil {
			return e
		}
		parts = append(parts, p)
		compatible = compatible && p.signature == parts[0].signature && strings.EqualFold(filepath.Ext(path), filepath.Ext(parts[0].path))
		sound = sound || p.audio > 0
		duration += p.duration
	}
	tmp, e := os.MkdirTemp(filepath.Dir(dst), ".clipper-queue-")
	if e != nil {
		return e
	}
	defer os.RemoveAll(tmp)
	join := func() error {
		var lines strings.Builder
		lines.WriteString("ffconcat version 1.0\n")
		total := 0
		for _, p := range parts {
			fmt.Fprintf(&lines, "file 'file:%s'\n", strings.ReplaceAll(filepath.ToSlash(p.path), "'", "'\\''"))
			total += p.frames
		}
		manifest := filepath.Join(tmp, "join.ffconcat")
		if e := os.WriteFile(manifest, []byte(lines.String()), 0600); e != nil {
			return e
		}
		stage := filepath.Join(tmp, "sequence.mkv")
		if e := tool48(ctx, "ffmpeg", "-nostdin", "-v", "error", "-y", "-xerror", "-protocol_whitelist", "file", "-f", "concat", "-safe", "0", "-i", manifest, "-map", "0:v:0", "-map", "0:a?", "-c", "copy", stage).Run(); e != nil {
			return e
		}
		check, e := inspect487(ctx, stage)
		if e != nil || check.frames != total || check.audio != parts[0].audio || math.Abs(check.duration-duration) > max(.2, float64(len(parts))*.045) {
			return errors.New("incomplete sequence")
		}
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return moveWatch482(stage, dst)
	}
	if compatible {
		if e = join(); e == nil || os.IsExist(e) || ctx.Err() != nil {
			return e
		}
	}
	w, h := (parts[0].w+1)&^1, (parts[0].h+1)&^1
	for i, p := range parts {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		out := filepath.Join(tmp, itoa(i)+".mkv")
		args := append(inputWatch482(p.path, 0), "-xerror")
		if sound && p.audio == 0 {
			args = append(args, "-f", "lavfi", "-i", "anullsrc=r=48000:cl=stereo")
		}
		args = append(args, "-map", "0:v:0", "-vf", fmt.Sprintf("scale=%d:%d:force_original_aspect_ratio=decrease:force_divisible_by=2,pad=%d:%d:(ow-iw)/2:(oh-ih)/2,setsar=1", w, h, w, h), "-c:v", "libx264", "-preset", "veryfast", "-crf", "17", "-threads", "4", "-pix_fmt", "yuv420p", "-fps_mode", "passthrough")
		if sound {
			if p.audio == 0 {
				args = append(args, "-map", "1:a:0")
			} else {
				args = append(args, mixArgs482(p.audio)...)
			}
			args = append(args, "-ac", "2", "-ar", "48000", "-c:a", "pcm_s16le")
			if p.audio < 2 {
				args = append(args, "-af", "apad")
			}
		}
		if e = tool48(ctx, "ffmpeg", append(args, "-t", dec48(p.duration), out)...).Run(); e != nil {
			return e
		}
		parts[i], e = inspect487(ctx, out)
		if e != nil {
			return e
		}
	}
	return join()
}
