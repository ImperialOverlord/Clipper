package main

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"time"
)

// cutOff: the connection broke or went quiet. Worth another try, unlike an answer that says no.
type cutOff string

func (e cutOff) Error() string { return string(e) }

// stalled: a context that ends once nothing has moved for d. alive says that something did; stop ends it for good.
func stalled(ctx context.Context, d time.Duration) (_ context.Context, alive, stop func()) {
	ctx, cancel := context.WithCancel(ctx)
	t := time.AfterFunc(d, cancel)
	return ctx, func() { t.Reset(d) }, func() { t.Stop(); cancel() }
}

// fetchFile downloads url into path, whole or not at all. A connection that breaks, or says nothing for as long as quiet, is taken up
// again where it stopped (up to four times). size is what's expected (0: whatever the server says). Returns the SHA-256.
func fetchFile(cli *http.Client, url, path string, size int64, quiet, pause time.Duration, progress func(got, size int64)) (string, error) {
	f, err := os.Create(path)
	if err != nil {
		return "", err
	}
	h := sha256.New()
	var got int64
	buf := make([]byte, 1<<20)
	part := func() error {
		ctx, alive, stop := stalled(context.Background(), quiet)
		defer stop()
		req, err := http.NewRequestWithContext(ctx, "GET", url, nil)
		if err != nil {
			return err
		}
		req.Header.Set("User-Agent", "Clipper-updater")
		if got > 0 {
			req.Header.Set("Range", fmt.Sprintf("bytes=%d-", got))
		}
		res, err := cli.Do(req)
		if err != nil {
			return cutOff("can't reach the server")
		}
		defer res.Body.Close()
		switch {
		case got > 0 && res.StatusCode == http.StatusPartialContent:
		case res.StatusCode == http.StatusOK: // (from the start, also when only the rest was asked for)
			if _, err := f.Seek(0, io.SeekStart); err != nil {
				return err
			}
			if err := f.Truncate(0); err != nil {
				return err
			}
			h.Reset()
			got = 0
		case res.StatusCode >= 500:
			return cutOff(fmt.Sprintf("HTTP %d", res.StatusCode))
		default:
			return fmt.Errorf("HTTP %d", res.StatusCode)
		}
		if size <= 0 && res.ContentLength > 0 {
			size = got + res.ContentLength
		}
		for {
			n, rerr := res.Body.Read(buf)
			if n > 0 {
				alive()
				if _, err := f.Write(buf[:n]); err != nil {
					return err
				}
				h.Write(buf[:n])
				got += int64(n)
				if progress != nil {
					progress(got, size)
				}
			}
			if rerr == io.EOF && (size <= 0 || got >= size) {
				return nil
			}
			if rerr != nil {
				return cutOff(fmt.Sprintf("interrupted at %d of %d bytes", got, size))
			}
		}
	}
	for try := 1; ; try++ {
		var cut cutOff
		if err = part(); err == nil || !errors.As(err, &cut) || try > 4 {
			break
		}
		time.Sleep(time.Duration(try) * pause)
	}
	if err == nil && size > 0 && got != size {
		err = fmt.Errorf("%d bytes instead of %d", got, size)
	}
	if err == nil {
		err = f.Sync() // (it's on the disk before anything relies on it)
	}
	if e := f.Close(); err == nil {
		err = e
	}
	if err != nil {
		os.Remove(path)
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func fileSHA(p string) (string, error) {
	f, err := os.Open(p)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}
