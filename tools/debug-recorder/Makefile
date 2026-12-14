# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# Crucible Debug Recorder (README.md). Needs Go and, for the tests, Node 20+.
#   make            the app for this machine, in bin/
#   make test       the Go and JavaScript tests
#   make app        macOS: bin/Crucible Debug Recorder.app
#   make windows    bin/crucible-debug-recorder.exe (cross-built, needs no C compiler)
#   make run-sim    the app with a simulated radio

GO ?= go
NODE ?= node
BIN := bin
NAME := crucible-debug-recorder
UNAME := $(shell uname -s)
# Go 1.27 links for macOS 13; the C parts must say the same or the linker warns
ifeq ($(UNAME),Darwin)
export CGO_CFLAGS := -mmacosx-version-min=13.0
export CGO_LDFLAGS := -mmacosx-version-min=13.0
endif

.PHONY: all shared test app windows run-sim clean

all: shared
	$(GO) build -trimpath -o $(BIN)/$(NAME) .

shared:
	$(GO) run ./cmd/vendorjs

test: shared
	$(GO) vet ./...
	$(GO) test -race ./...
	$(NODE) --test frontend/test/

app: all
	scripts/macos-app.sh $(BIN)/$(NAME) "$(BIN)/Crucible Debug Recorder.app"

windows: shared
	GOOS=windows GOARCH=amd64 $(GO) build -trimpath -ldflags "-H windowsgui" -o $(BIN)/$(NAME).exe .

run-sim: all
	$(BIN)/$(NAME) -simulate

clean:
	rm -rf $(BIN) frontend/shared
