//go:build !windows

package main

import "context"

func (v *sharing) sendJob485(ctx context.Context, j shareJob, progress func(int)) (string, error) {
	return v.send(ctx, j.path, progress)
}
