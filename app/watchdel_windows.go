package main

import (
	"errors"
	"path/filepath"
	"runtime"
	"slices"
	"strings"
	"syscall"
	"time"
	"unsafe"
)

// Deleting the clip that's being watched, from the player. It's the one whose name and picture are on screen and no other: the file is
// taken by its full path as the button goes down, and the button (and the Delete key) rests until the next clip has come in, so a
// double-click never reaches that one too. The next clip slides in at once; the file goes to the Recycle Bin behind it.
type binWatch struct {
	path string       // the clip the button went down on
	last time.Time    // when one was deleted last
	done chan binDone // what became of it
	busy int
}
type binDone struct {
	path   string
	err    error
	before string // the clip it was in front of ("": it was the last one)
}

const binRest = 700 * time.Millisecond

var pSHFileOperationW = shell32.NewProc("SHFileOperationW")
var binFile = recycleFile18 // (tests put their own here)

// watchBin: the button. true: the clip it was drawn for has gone from the player
func (a *appUI) watchBin(c *mCanvas, r rect) bool {
	u, b := a.u, &a.bin
	if u.pressedNow("watch:delete") {
		b.path = ""
		if time.Since(b.last) >= binRest && u.hero == nil {
			b.path = a.watch.path
		}
	}
	if u.btn(c, "watch:delete", r, "Delete", stDanger, true, "Moves this clip to the Recycle Bin and goes on to the next one · Delete") {
		path := b.path
		b.path = ""
		if path != "" {
			a.watchDelete(path)
			return a.watch.path != path
		}
	}
	return false
}

// watchDelete: path is the clip that's open, or nothing happens
func (a *appUI) watchDelete(path string) {
	u, v, b := a.u, &a.watch, &a.bin
	if path == "" || v.clips || v.path != path || v.index >= len(v.items) || v.items[v.index] != path || time.Since(b.last) < binRest || u.hero != nil || u.edit != nil {
		return
	}
	if a.trim != nil && a.trim.path == path {
		u.say("Wait for this export to finish")
		return
	}
	for _, it := range u.eng.st.Queue().Items {
		if it.St == 1 && (strings.EqualFold(it.Path, path) || strings.EqualFold(it.Out, path)) {
			u.say("This clip is being blurred right now. Cancel that first")
			return
		}
	}
	b.last = time.Now()
	left := slices.Delete(slices.Clone(v.items), v.index, v.index+1)
	before := ""
	if v.index < len(left) {
		before = left[v.index]
	}
	switch {
	case len(left) == 0:
		a.closeWatch()
	case before != "":
		a.goWatch(v.index, 1, left)
	default: // (it was the last one: back to the one before it)
		a.goWatch(len(left)-1, -1, left)
	}
	if b.done == nil {
		b.done = make(chan binDone, 64)
	}
	b.busy++
	done, wake, file := b.done, a.wake482(), binFile
	go func() {
		err := errors.New("stopped")
		defer func() { done <- binDone{path, err, before}; wake() }()
		defer caught48("delete")
		err = file(path)
	}()
	u.changed = true
}

// binTick: what became of the files. One that wouldn't go is back in its place among the clips
func (a *appUI) binTick() {
	b := &a.bin
	for b.busy > 0 {
		select {
		case d := <-b.done:
			b.busy--
			a.u.changed = true
			if d.err == nil {
				a.u.say("Moved " + stem(d.path) + " to the Recycle Bin")
				a.u.eng.Click(IDL_REFRESH)
				continue
			}
			a.u.say("Couldn't delete " + stem(d.path) + ": " + d.err.Error())
			if v := &a.watch; v.path != "" && !v.clips && !slices.Contains(v.items, d.path) {
				at := slices.Index(v.items, d.before)
				if at < 0 {
					at = len(v.items)
				}
				v.items = slices.Insert(slices.Clone(v.items), at, d.path)
				if at <= v.index {
					v.index++
				}
			}
		default:
			return
		}
	}
}

// recycleFile18: this one file, to the Recycle Bin. Windows asks first where it can't be recycled (a network drive, too big for the bin)
func recycleFile18(path string) error {
	if !filepath.IsAbs(path) || strings.ContainsAny(path, "*?\x00") {
		return errors.New("not a file's full path")
	}
	from, err := syscall.UTF16FromString(path)
	if err != nil {
		return err
	}
	// (the player, its filmstrip and its preview let go of it in a moment)
	for end := time.Now().Add(6 * time.Second); ; time.Sleep(60 * time.Millisecond) {
		h, e := syscall.CreateFile(&from[0], 0x00010000 /* DELETE */, 7, nil, syscall.OPEN_EXISTING, 0, 0)
		if e == nil {
			syscall.CloseHandle(h)
			break
		}
		if e == syscall.ERROR_FILE_NOT_FOUND || e == syscall.ERROR_PATH_NOT_FOUND {
			return errors.New("it isn't there any more")
		}
		if time.Now().After(end) {
			return errors.New("another app has it open")
		}
	}
	runtime.LockOSThread()
	defer runtime.UnlockOSThread()
	op := struct {
		hwnd     uintptr
		fn       uint32
		from, to *uint16
		flags    uint16
		aborted  int32
		names    uintptr
		title    *uint16
	}{fn: 3 /* FO_DELETE */, from: &append(from, 0)[0], flags: 0x0040 | 0x0010 | 0x4000 | 0x0004} // ALLOWUNDO, NOCONFIRMATION, WANTNUKEWARNING, SILENT
	if theWin != nil {
		op.hwnd = theWin.hwnd
	}
	code, _, _ := pSHFileOperationW.Call(uintptr(unsafe.Pointer(&op)))
	_, e := syscall.GetFileAttributes(&from[0])
	switch {
	case e != nil:
		return nil
	case op.aborted != 0:
		return errors.New("it was kept")
	}
	return errors.New("Windows said no (error " + itoa(int(code)) + ")")
}
