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
	for _, c := range []struct {
		name string
		old  bool
	}{{"Clipper 1.482", true}, {"v1.48.1", true}, {"1.48", true}, {"0.99", true}, {"Clipper 1.49", true}, {"1.491", true}, {"Clipper 1.5", false}, {"1.51", false}, {"2.0", false}, {"latest", false}, {"", false}} {
		if olderRelease(c.name, "1.5") != c.old {
			t.Error(c.name, "older:", !c.old)
		}
	}
}
