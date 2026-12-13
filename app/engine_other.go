//go:build !windows

package main

type enginePlat struct{ alive bool }

func (e *Engine) running() bool { return false }
func (e *Engine) start()        {}
func clipboardText() string     { return "" }

func pickImageFile() string { return "" }

func copyShareLink(hwnd uintptr, link string) bool { return false }
