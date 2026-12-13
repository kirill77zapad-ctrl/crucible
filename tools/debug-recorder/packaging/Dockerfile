# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (c) 2026 David Behnke
# The Linux and Windows builder for the Debug Recorder's release packages (packaging/README.md). Ubuntu 24.04 is the
# oldest common release with GTK 4.10+ and WebKitGTK 6.0, so the Linux binary can ask for no newer glibc than 2.39.
# Everything is pinned: the base image by digest, the packages by an Ubuntu archive snapshot, Go by its SHA-256.
#   docker build --platform linux/amd64 -t crucible-debug-recorder-builder packaging
FROM ubuntu@sha256:168a88cc61bdd95c8f871e3903d4e0a525e340c2b28a70dadd6d1503ecc7c391
ARG SNAPSHOT=20261212T000000Z
ARG GO_VERSION=1.27.4
ARG GO_SHA256=7226736c2339719cda28fbf3a54d71aa63bcefe376e98cef00034268dab24840
ENV DEBIAN_FRONTEND=noninteractive
# ca-certificates first, from the live archive, so apt can reach the snapshot service over HTTPS
RUN apt-get update -q && apt-get install -qy --no-install-recommends ca-certificates \
	&& apt-get --snapshot "$SNAPSHOT" update -q \
	&& apt-get --snapshot "$SNAPSHOT" install -qy --no-install-recommends \
		build-essential pkg-config libgtk-4-dev libwebkitgtk-6.0-dev \
		curl gnupg file zip unzip xz-utils desktop-file-utils squashfs-tools binutils \
	&& rm -rf /var/lib/apt/lists/*
RUN curl -fsSLo /tmp/go.tgz "https://go.dev/dl/go${GO_VERSION}.linux-amd64.tar.gz" \
	&& echo "$GO_SHA256  /tmp/go.tgz" | sha256sum -c - \
	&& tar -C /usr/local -xzf /tmp/go.tgz && rm /tmp/go.tgz
ENV PATH=/usr/local/go/bin:$PATH GOTOOLCHAIN=local GOFLAGS=-trimpath
