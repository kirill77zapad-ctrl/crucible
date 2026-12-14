// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// Crucible's test links (testlink.js, tools/crucible_testlinks.py): update.html?test=<tag>/<slug> offers one pinned
// image and nothing else. The address, the link file, the radio, its options and image, and the downloaded bytes are
// each checked; every failure is a STOP of its own kind, never another version. No radio is named here.
import { test } from "node:test";
import assert from "node:assert/strict";
import { createHash } from "node:crypto";
import { readFileSync } from "node:fs";
import * as tl from "../static/js/flasher/testlink.js";
import { parseIndex, forRadio } from "../static/js/flasher/releases.js";

const sha = (b) => createHash("sha256").update(b).digest("hex");
const IMG = new Uint8Array([1, 2, 3, 4]);
const MAN = new TextEncoder().encode(JSON.stringify({ board: "b1", git: "abc1234", image: { size: 4 } }));
const open = (over = {}) => ({
	format: tl.FORMAT, id: "v1.2.3/b1", state: "open", tag: "v1.2.3", name: "v1.2.3", title: "T", board: "b1", radio: "Maker One",
	options: {}, variant: "full", git: "abc1234", test: ["Do a call."], feedback: "https://github.com/o/r/issues/new/choose", note: "",
	unlisted: false, stable: { tag: "v1.1.0", name: "v1.1.0" },
	image: { path: "releases/v1.2.3/i.bin", sha256: sha(IMG), size: 4 }, manifest: { path: "releases/v1.2.3/i.json", sha256: sha(MAN) },
	git_time: 9, ...over });
const kind = (fn) => { try { fn(); } catch (e) { assert.ok(e instanceof tl.TestLinkError, String(e)); return e.kind; } return null; };
const akind = async (p) => { try { await p; } catch (e) { assert.ok(e instanceof tl.TestLinkError, String(e)); return e.kind; } return null; };

test("the address: no link, a link, and a malformed link that is an error, never ignored", () => {
	assert.equal(tl.linkId(""), "");
	assert.equal(tl.linkId("?reporting=0"), "");
	assert.equal(tl.linkId("?test=v0.15.1/dm32"), "v0.15.1/dm32");
	assert.equal(tl.linkId("?test=v0.15.1%2Fdm32-hotspot"), "v0.15.1/dm32-hotspot");
	for (const bad of ["?test=", "?test=v0.15.1", "?test=../x/y", "?test=v1/../../x", "?test=v1/DM32", "?test=v1/a/b",
		"?test=https://evil.example/x", "?test=//evil.example/a", "?test=v1/a%3Fb", "?test=../dm32"])
		assert.equal(kind(() => tl.linkId(bad)), "bad", bad);
	// the file is always this site's, under test/
	assert.equal(tl.linkPath("v0.15.1/dm32"), "test/v0.15.1/dm32/link.json");
});

test("link.json: an open link with its pins; anything malformed, for another id or pointing away is refused", () => {
	const l = tl.parseLink(open(), "v1.2.3/b1");
	assert.equal(l.image.sha256, sha(IMG));
	assert.deepEqual(l.stable, { tag: "v1.1.0", name: "v1.1.0" });
	assert.equal(kind(() => tl.parseLink(open(), "v1.2.3/b2")), "missing", "another link's file");
	assert.equal(kind(() => tl.parseLink({ ...open(), format: "x" }, "v1.2.3/b1")), "missing");
	for (const path of ["https://evil.example/i.bin", "/releases/i.bin", "releases/../../i.bin", "data/i.bin", "//evil.example/i.bin"])
		assert.equal(kind(() => tl.parseLink(open({ image: { path, sha256: sha(IMG), size: 4 } }), "v1.2.3/b1")), "missing", path);
	assert.equal(kind(() => tl.parseLink(open({ image: { path: "releases/v1.2.3/i.bin", sha256: "x", size: 4 } }), "v1.2.3/b1")), "missing");
	assert.equal(kind(() => tl.parseLink(open({ manifest: undefined }), "v1.2.3/b1")), "missing");
	assert.equal(tl.parseLink(open({ feedback: "javascript:alert(1)" }), "v1.2.3/b1").feedback, "", "only https feedback links");
});

test("a closed link and a link whose firmware is not on the site stop before a radio is read", () => {
	const closed = tl.parseLink(open({ state: "withdrawn", note: "Bad audio.", image: undefined, manifest: undefined }), "v1.2.3/b1");
	assert.equal(closed.note, "Bad audio.");
	assert.equal(kind(() => tl.usable(closed)), "withdrawn");
	assert.equal(kind(() => tl.entry(closed)), "withdrawn", "no entry to install from a closed link");
	const gone = tl.parseLink(open({ state: "missing", image: undefined, manifest: undefined }), "v1.2.3/b1");
	assert.equal(kind(() => tl.usable(gone)), "missing");
	assert.equal(kind(() => tl.parseLink(open({ state: "maybe" }), "v1.2.3/b1")), "missing");
});

test("the radio read, its options and image must be the link's", () => {
	const l = tl.parseLink(open(), "v1.2.3/b1");
	assert.equal(tl.mismatch(l, { board: "b1", options: {}, variant: "full" }), null);
	assert.equal(tl.mismatch(l, { board: "b2", options: {}, variant: "full" }).kind, "radio");
	assert.equal(tl.mismatch(l, { board: "b1", options: { POWER: "10w" }, variant: "full" }).kind, "options");
	assert.equal(tl.mismatch(l, { board: "b1", options: {}, variant: "hotspot" }).kind, "image");
	const p = tl.parseLink(open({ options: { POWER: "10w" }, variant: "hotspot" }), "v1.2.3/b1");
	assert.equal(tl.mismatch(p, { board: "b1", options: {}, variant: "hotspot" }).kind, "options");
	assert.equal(tl.mismatch(p, { board: "b1", options: { POWER: "5w" }, variant: "hotspot" }).kind, "options");
	assert.equal(tl.mismatch(p, { board: "b1", options: { POWER: "10w" }, variant: "hotspot" }), null);
});

test("the entry is a release list's {release, image}, a test release, with the link's own paths", () => {
	const e = tl.entry(tl.parseLink(open(), "v1.2.3/b1"));
	assert.equal(e.release.prerelease, true);
	assert.equal(e.release.url, "", "no link away from the site");
	assert.deepEqual([e.image.board, e.image.variant, e.image.image, e.image.manifest, e.image.size],
		["b1", "full", "releases/v1.2.3/i.bin", "releases/v1.2.3/i.json", 4]);
	assert.ok(e.link);
});

test("the downloaded files must be the pinned bytes: a changed image or manifest stops", async () => {
	const l = tl.parseLink(open(), "v1.2.3/b1");
	assert.equal(await akind(tl.checkPinned(l, MAN, IMG)), null);
	assert.equal(await akind(tl.checkPinned(l, MAN, new Uint8Array([1, 2, 3, 5]))), "changed");
	assert.equal(await akind(tl.checkPinned(l, MAN, new Uint8Array([1, 2, 3]))), "changed");
	assert.equal(await akind(tl.checkPinned(l, new TextEncoder().encode("{}"), IMG)), "changed");
});

test("the way out of a link is the same page without it", () => {
	assert.equal(tl.withoutLink("https://h/crucible/update.html?test=v1/b1#install&radio=b1"), "https://h/crucible/update.html");
	assert.equal(tl.withoutLink("https://h/crucible/update.html?reporting=0&test=v1/b1"), "https://h/crucible/update.html?reporting=0");
});

// The site's other lists stay as they were: a link-only release is not in the index, so no list, default or feed
// shows it; a listed test release stays behind Show test releases
test("a link-only release is in no list; a listed test release stays a test release", () => {
	const ix = parseIndex({ format: "release-index/1", releases: [
		{ tag: "v1.2.3", prerelease: true, published: "2026-12-14", images: [{ board: "b1", image: "v1.2.3/i.bin", manifest: "v1.2.3/i.json" }] },
		{ tag: "v1.1.0", prerelease: false, published: "2026-12-13", images: [{ board: "b1", image: "v1.1.0/i.bin", manifest: "v1.1.0/i.json" }] }] });
	assert.deepEqual(forRadio(ix, "b1").map((e) => e.release.tag), ["v1.1.0"], "the default is the full release");
	assert.deepEqual(forRadio(ix, "b1", {}, { tests: true }).map((e) => e.release.tag), ["v1.2.3", "v1.1.0"]);
});

// app.js takes the link only on a page of releases, and keeps it nowhere but the address
test("the flasher keeps the link in the address only and has no way around its STOP", () => {
	const app = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	assert.match(app, /TEST = RELEASES \? tl\.linkId\(location\.search\) : ""/);
	const lines = app.split("\n").filter((l) => /TEST|testLink|tl\./.test(l));
	assert.ok(!lines.some((l) => /localStorage|sessionStorage/.test(l)), "no stored override");
	assert.match(app, /fetch\(new URL\(tl\.linkPath\(TEST\), location\.href\)/, "the link file is the site's own");
	assert.match(app, /const list = offer \? \(offer\.entry \? \[offer\.entry\] : \[\]\)/, "a link offers its entry or nothing");
	assert.match(app, /await tl\.checkPinned\(entry\.link, mb, ib\)/, "the pins are checked before the manifest is read");
});

// A link that offers nothing (closed, missing, another radio) asks for no image change, and options read as the
// installer names them (Power: 10 W)
test("a stopped link hides the image opt-in and names options by their titles", () => {
	const app = readFileSync(new URL("../static/js/flasher/app.js", import.meta.url), "utf8");
	assert.match(app, /S\.testStopped = !!offer\?\.stop;/);
	assert.match(app, /if \(!imgs\.length \|\| \(S\.data\?\.testLink && \(S\.data\.testLink\.error \|\| S\.testStopped\)\)\) return \[\];/);
	assert.match(app, /return val \? `\$\{x\.title \|\| k\}: \$\{val\.title\}` : `\$\{k\} \$\{v\}`;/);
});
