package main

import (
	"os"
	"strings"
	"testing"
)

func TestVersion488(t *testing.T) {
	rc, err := os.ReadFile("app.rc")
	if err != nil || !strings.Contains(string(rc), `"FileVersion", "`+appVersion+`"`) {
		t.Fatal("app.rc has another version", err)
	}
	if src, err := os.ReadFile("../src/main.cpp"); err == nil && !strings.Contains(string(src), `#define CLIPPER_VERSION "`+appVersion+`"`) {
		t.Fatal("the engine has another version")
	}
	for _, c := range []struct {
		name string
		old  bool
	}{{"Clipper 1.482", true}, {"v1.48.1", true}, {"1.48", true}, {"0.99", true}, {"Clipper 1.49", true}, {"1.491", true}, {"Clipper 1.39", true}, {"Clipper 1.5", true}, {"1.51", true}, {"Clipper 1.6", true}, {"1.60", true}, {"Clipper 1.61", true}, {"1.61", true}, {"1.69", true}, {"Clipper 1.7", true}, {"1.7", true}, {"1.70", true}, {"Clipper 1.71", true}, {"1.71", true}, {"1.79", true}, {"Clipper 1.8", true}, {"1.8", true}, {"1.81", true}, {"Clipper 1.85", false}, {"1.85", false}, {"1.86", false}, {"1.9", false}, {"2.0", false}, {"latest", false}, {"", false}} {
		if olderRelease(c.name, "1.85") != c.old {
			t.Error(c.name, "older:", !c.old)
		}
	}
}
