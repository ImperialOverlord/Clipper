//go:build !windows

package main

type enginePlat struct{ alive bool }

func newEnginePlat() enginePlat { return enginePlat{} }
func (e *Engine) unrest()       { e.rest.CompareAndSwap(resting48, awake48) }

func (e *Engine) running() bool { return false }
func (e *Engine) start()        {}
func clipboardText() string     { return "" }

func pickImageFile() string { return "" }

func copyShareLink(hwnd uintptr, link string) bool { return false }
