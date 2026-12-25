package main

// What outlives the engine (src/keepbuf.h). The replay buffer's pieces are shared memory this process holds a handle of too - the engine
// puts it there - so an engine that crashed or had to be ended leaves them behind, listed in this small section, and the next one takes
// them over. The section also has the engine's heartbeat and its clip list.

import (
	"crypto/rand"
	"encoding/hex"
	"log"
	"os"
	"sync/atomic"
	"unsafe"
)

const (
	keepBytes    = 4096 + 1<<20
	keepJournals = 64
)

type keepRoot struct {
	name string
	mem  unsafe.Pointer // {magic, ver uint32; journals [64]int64; beat, packets int64; ...}
}

func newKeepRoot() *keepRoot {
	var id [6]byte
	rand.Read(id[:])
	k := &keepRoot{name: `Local\ClipperKeep-` + itoa(os.Getpid()) + "-" + hex.EncodeToString(id[:])}
	h, _, err := kernel32.NewProc("CreateFileMappingW").Call(^uintptr(0), 0, 4, 0, keepBytes, uintptr(unsafe.Pointer(u16(k.name))))
	if h != 0 { // (the handle stays open as long as Clipper runs: its name lives with it)
		if v, _, e := pMapViewOfFile.Call(h, 0x0006, 0, 0, keepBytes); v != 0 {
			k.mem = mappedAt(v)
		} else {
			err = e
		}
	}
	if k.mem == nil { // (then it's as it was: the buffer ends with the engine)
		log.Print("the replay buffer can't outlive the engine: ", err)
	}
	return k
}

// mappedAt: a view's address as a pointer (Windows says it: no arithmetic on a bare number)
func mappedAt(p uintptr) unsafe.Pointer {
	var info struct {
		base, allocation     unsafe.Pointer
		allocationProtect    uint32
		size                 uintptr
		state, protect, kind uint32
	}
	if n, _, _ := kernel32.NewProc("VirtualQuery").Call(p, uintptr(unsafe.Pointer(&info)), unsafe.Sizeof(info)); n < unsafe.Sizeof(info) {
		return nil
	}
	return info.base
}

func (k *keepRoot) env() []string {
	if k.mem == nil {
		return nil
	}
	return []string{"CLIPPER_KEEP=" + k.name, "CLIPPER_KEEP_PID=" + itoa(os.Getpid())}
}

func (k *keepRoot) num(i int) int64 {
	if k.mem == nil {
		return 0
	}
	return atomic.LoadInt64((*int64)(unsafe.Add(k.mem, 8+8*i)))
}
func (k *keepRoot) beat() int64    { return k.num(keepJournals) }
func (k *keepRoot) packets() int64 { return k.num(keepJournals + 1) }

// left: buffers in the list
func (k *keepRoot) left() (n int) {
	for i := range keepJournals {
		if k.num(i) != 0 {
			n++
		}
	}
	return
}

// hangWatch: an engine whose own thread stopped answering can't save, stop or restart anything any more - ended after a minute, or after
// 20 s when its capture stands still too. It's asked every 5 s, and only while it has something to do or the window is open.
type hangWatch struct {
	beat, packets int64
	still, frozen int
	asked         bool
}

// step: one look, 5 s after the last; true: it hangs. busy: it's worth asking; capture: frames should be coming in
func (w *hangWatch) step(beat, packets int64, busy, capture bool) bool {
	if !busy {
		*w = hangWatch{}
		return false
	}
	if !w.asked || beat != w.beat {
		*w = hangWatch{beat: beat, packets: packets, asked: true}
		return false
	}
	w.still++
	if capture && packets == w.packets {
		w.frozen++
	} else {
		w.frozen = 0
	}
	w.packets = packets
	return w.still >= 12 || w.frozen >= 4
}
