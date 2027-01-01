package main

// AMD and Intel GPUs blur through their driver's OpenCL. Where the driver has none the processor does it, a lot slower: every button that
// blurs says so first.

const (
	gpuWarnTitle = "Your graphics driver can't blur"
	gpuWarnBody  = "The driver of your AMD or Intel GPU comes without OpenCL, so your processor does the blurring. It looks the same but takes much longer. Updating the graphics driver usually fixes this."
)

// otherGPU: only an AMD or Intel GPU here, and its driver has no OpenCL
func (u *UI) otherGPU() bool { return u.eng.st.Misc().NoBlur == 1 }

// blurAsk: do starts a blur. Without a GPU to do it the pop-up comes first: Continue does it, Cancel doesn't
func (a *appUI) blurAsk(do func()) {
	u := a.u
	if !u.otherGPU() {
		do()
		return
	}
	if u.dialog != nil {
		return
	}
	u.dialog = &question{id: "gpu", title: gpuWarnTitle, body: gpuWarnBody, no: "Cancel", yes: "Continue", onAnswer: func(yes bool) {
		if yes {
			do()
		}
	}}
	u.changed = true
}

// blurs: whether pressing this control starts a blur (or, for the watch folder, will)
func (a *appUI) blurs(id int, k Ctl) bool {
	switch id {
	case IDE_BLUR, IDE_QUEUE, IDE_PREVIEW:
		return true
	case IDC_WATCH:
		return k.K != 1
	case IDC_BLEND: // (Cancel while something runs; plain exports don't blur)
		if k.T == "Cancel" {
			return false
		}
		for _, it := range a.u.eng.st.Queue().Items {
			if it.St == 0 && it.Blur == 1 {
				return true
			}
		}
	}
	return false
}
