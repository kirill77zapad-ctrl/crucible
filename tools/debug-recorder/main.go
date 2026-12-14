// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke

// Crucible Debug Recorder records a radio's debug link diagnostics over its USB serial port for a support report: the
// firmware's identity once, then a sample every few seconds, with markers the operator sets. It only reads, and the
// recording stays on this computer until the user saves it and attaches it. See README.md.
package main

import (
	"embed"
	"flag"
	"io/fs"
	"log"
	"os"
	"path/filepath"
	"time"

	"github.com/wailsapp/wails/v3/pkg/application"

	"github.com/wc8mi/crucible/tools/debug-recorder/internal/serialbridge"
	"github.com/wc8mi/crucible/tools/debug-recorder/internal/simpeer"
)

// Version is the recorder's own version, written into every recording.
const Version = "0.1.0"

// frontend/shared is the site's link.js and its imports, copied by `go run ./cmd/vendorjs` (make does it): the
// build fails here without it
//
//go:embed frontend/index.html frontend/style.css frontend/app.js frontend/gostream.js frontend/sampler.js frontend/livelog.js frontend/radiostatus.js frontend/shared
var assets embed.FS

func main() {
	simulate := flag.Bool("simulate", false, "offer a simulated radio instead of the serial ports (no hardware)")
	blank := flag.Duration("simulate-blank", 90*time.Second, "with -simulate: the backlight goes off after this long")
	flag.Parse()

	var driver serialbridge.Driver = serialbridge.System{}
	if *simulate {
		driver = &simpeer.Driver{Radio: &simpeer.Radio{Start: time.Now(), Opts: simpeer.Options{BlankAfter: *blank, Traffic: true}}}
	}
	cache, err := os.UserCacheDir()
	if err != nil {
		cache = os.TempDir()
	}
	a := newApp(driver, filepath.Join(cache, "crucible-debug-recorder"), *simulate)

	web, err := fs.Sub(assets, "frontend")
	if err != nil {
		log.Fatal(err)
	}
	app := application.New(application.Options{
		Name:        "Crucible Debug Recorder",
		Description: "Records a radio's debug link diagnostics for a support report",
		Services:    []application.Service{application.NewService(a)},
		Assets:      application.AssetOptions{Handler: application.AssetFileServerFS(web)},
		Mac:         application.MacOptions{ApplicationShouldTerminateAfterLastWindowClosed: true},
	})
	win := app.Window.NewWithOptions(application.WebviewWindowOptions{
		Title:     "Crucible Debug Recorder",
		Width:     980,
		Height:    760,
		MinWidth:  760,
		MinHeight: 600,
		URL:       "/",
	})
	a.emit = func(name string, data any) { app.Event.Emit(name, data) }
	a.saveAs = func(name string) (string, error) {
		return app.Dialog.SaveFile().SetFilename(name).AddFilter("ZIP archive", "*.zip").
			CanCreateDirectories(true).AttachToWindow(win).PromptForSingleSelection()
	}
	if err := app.Run(); err != nil {
		log.Fatal(err)
	}
}
