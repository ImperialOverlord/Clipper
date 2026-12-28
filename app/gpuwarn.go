package main

// Blurring on a PC whose GPU isn't an NVIDIA one: nothing is greyed out, but every button that blurs asks first.

const (
	gpuWarnTitle = "Your GPU isn't supported yet"
	gpuWarnBody  = "Blurring only supports NVIDIA GPUs right now. You can still use it, but if the result is bad or it's very slow, that's why."
)

// otherGPU: only an AMD or Intel GPU here
func (u *UI) otherGPU() bool { return u.eng.st.Misc().NoBlur == 1 }

// blurAsk: do starts a blur. With an unsupported GPU the pop-up comes first: Continue does it, Cancel doesn't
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
