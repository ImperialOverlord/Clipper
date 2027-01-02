package main

import "regexp"

const appVersion = "1.85" // (the same as in app.rc and main.cpp's CLIPPER_VERSION)

var versionIn = regexp.MustCompile(`(\d+)\.(\d+(?:\.\d+)*)`)

// olderRelease: the release's name has a version, and it comes before own. What follows the first dot reads as decimals,
// with further dots only marking places: 1.48 < 1.48.1 = 1.481 < 1.482 < 1.49 < 1.5 < 1.6 < 1.61 < 1.7 < 1.71 < 1.8 < 1.85.
func olderRelease(name, own string) bool {
	parts := func(s string) (major int, rest string, ok bool) {
		m := versionIn.FindStringSubmatch(s)
		if m == nil {
			return 0, "", false
		}
		for _, c := range m[2] {
			if c != '.' {
				rest += string(c)
			}
		}
		for _, c := range m[1] {
			major = major*10 + int(c-'0')
		}
		return major, rest, true
	}
	a, ar, ok := parts(name)
	b, br, ok2 := parts(own)
	return ok && ok2 && (a < b || a == b && ar < br)
}
