package main

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"regexp"
	"sync"
	"sync/atomic"
	"time"
)

const savedBase = "https://savedly.net/api/upload"

var savedID = regexp.MustCompile("^[a-zA-Z0-9_-]{1,128}$")

type savedResult struct{ ID, URL string }
type savedPart struct {
	Number int    `json:"partNumber"`
	ETag   string `json:"etag"`
}

func savedUpload(ctx context.Context, f *os.File, size int64, ext string, report func(int), transport http.RoundTripper) (string, error) {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	cli := http.Client{Transport: transport, Timeout: 15 * time.Minute, CheckRedirect: func(*http.Request, []*http.Request) error { return http.ErrUseLastResponse }}
	call := func(method, path, kind string, body io.Reader, length int64, to any) error {
		ctx, alive, stop := stalled(ctx, 2*time.Minute)
		defer stop()
		if r, ok := body.(*uploadReader); ok {
			r.alive = alive
		}
		req, err := http.NewRequestWithContext(ctx, method, savedBase+path, body)
		if err != nil {
			return err
		}
		req.ContentLength = length
		req.Header.Set("User-Agent", "Clipper/34")
		req.Header.Set("Content-Type", kind)
		if path == "" {
			req.Header.Set("x-filename", "clip"+ext)
		}
		res, err := cli.Do(req)
		if err != nil {
			return cutOff("SAVEDLY connection interrupted")
		}
		defer res.Body.Close()
		if res.StatusCode < 200 || res.StatusCode >= 300 {
			return fmt.Errorf("SAVEDLY upload failed (HTTP %d)", res.StatusCode)
		}
		b, err := io.ReadAll(io.LimitReader(res.Body, 65537))
		if err != nil || len(b) > 65536 || json.Unmarshal(b, to) != nil {
			return errors.New("Invalid SAVEDLY response")
		}
		return nil
	}
	post := func(path string, data, to any) error {
		b, err := json.Marshal(data)
		if err != nil {
			return err
		}
		return call("POST", path, "application/json", bytes.NewReader(b), int64(len(b)), to)
	}
	var result savedResult
	if size <= 90<<20 {
		body := &uploadReader{Reader: io.NewSectionReader(f, 0, size), total: size, progress: report}
		if err := call("POST", "", "application/octet-stream", body, size, &result); err != nil {
			return "", err
		}
	} else {
		var init struct {
			ID, UploadID    string
			PartSize, Parts int64
		}
		mime := map[string]string{".mp4": "video/mp4", ".mkv": "video/x-matroska", ".webm": "video/webm", ".mov": "video/quicktime", ".avi": "video/x-msvideo", ".m4v": "video/mp4", ".ts": "video/mp2t", ".wmv": "video/x-ms-wmv"}[ext]
		if err := post("/init", map[string]any{"name": "clip" + ext, "size": size, "type": mime}, &init); err != nil {
			return "", err
		}
		if !savedID.MatchString(init.ID) || init.UploadID == "" || init.PartSize < 1 || init.Parts < 1 || init.Parts > 10000 || init.Parts != (size-1)/init.PartSize+1 {
			return "", errors.New("Invalid SAVEDLY transfer plan")
		}
		parts := make([]savedPart, init.Parts)
		var next atomic.Int64
		var wg sync.WaitGroup
		var once sync.Once
		var failure error
		var mu sync.Mutex
		var sent int64
		upload := func(n int64) error {
			start := (n - 1) * init.PartSize
			length := min(init.PartSize, size-start)
			query := url.Values{"id": {init.ID}, "uploadId": {init.UploadID}, "n": {fmt.Sprint(n)}}
			var best int64
			for attempt := 1; ; attempt++ {
				reader := &uploadReader{Reader: io.NewSectionReader(f, start, length), total: length, progress: func(p int) {
					mu.Lock()
					defer mu.Unlock()
					done := int64(p) * length / 100
					if done > best {
						prev := sent * 100 / size
						sent += done - best
						best = done
						if pct := sent * 100 / size; pct > prev && report != nil {
							report(int(pct))
						}
					}
				}}
				var part savedPart
				err := call("PUT", "/part?"+query.Encode(), "application/octet-stream", reader, length, &part)
				if err == nil {
					if part.Number != int(n) || part.ETag == "" {
						return errors.New("SAVEDLY did not confirm a video part")
					}
					parts[n-1] = part
					return nil
				}
				if attempt >= 3 {
					return err
				}
				select {
				case <-ctx.Done():
					return ctx.Err()
				case <-time.After(time.Duration(attempt) * 1500 * time.Millisecond):
				}
			}
		}
		for i := int64(0); i < min(init.Parts, 3); i++ {
			wg.Add(1)
			go func() {
				defer wg.Done()
				defer caught48("upload")
				for ctx.Err() == nil {
					n := next.Add(1)
					if n > init.Parts {
						return
					}
					if err := upload(n); err != nil {
						once.Do(func() { failure = err; cancel() })
						return
					}
				}
			}()
		}
		wg.Wait()
		if failure != nil {
			return "", failure
		}
		if ctx.Err() != nil {
			return "", ctx.Err()
		}
		if err := post("/complete", map[string]any{"id": init.ID, "uploadId": init.UploadID, "parts": parts}, &result); err != nil {
			return "", err
		}
		if result.ID != init.ID {
			return "", errors.New("SAVEDLY returned a different upload ID")
		}
	}
	if !savedID.MatchString(result.ID) || result.URL != "https://savedly.net/f/"+result.ID {
		return "", errors.New("Invalid SAVEDLY video link")
	}
	return result.URL, nil
}
