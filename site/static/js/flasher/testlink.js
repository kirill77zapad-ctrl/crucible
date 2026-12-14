// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A Crucible test link (tools/crucible_testlinks.py): update.html?test=<tag>/<slug> offers one exact image, the one the
// site build pinned in test/<tag>/<slug>/link.json, and nothing else. No DOM, so the Node tests can use it.
//
// The link comes only from this site (a path made from the id, never a URL from the address), is kept only in the
// address (no storage: a visit without ?test= is the normal page again), and never falls back: a link that is not
// there, closed, for another radio or image, or whose files changed stops the update with a STOP and the way back.
//
// link.json (crucible-test-link/1): {format, id, state: open|withdrawn|missing, tag, name, title, board, radio,
//   options, variant, git, test: [...], feedback, note, unlisted, stable: {tag, name} | null,
//   image: {path, sha256, size}, manifest: {path, sha256}, git_time}   (image, manifest and git_time while open)

export const FORMAT = "crucible-test-link/1";
const SAFE = /^[A-Za-z0-9._-]+$/;
const SLUG = /^[a-z0-9][a-z0-9-]*$/;
const HEX = /^[0-9a-f]{64}$/;
const str = (x) => typeof x === "string" && x.length > 0;
const safePath = (p) => str(p) && /^[A-Za-z0-9._\-/]+$/.test(p) && !p.split("/").includes("..") && !p.startsWith("/")
	&& (p.startsWith("releases/") || p.startsWith("test/"));

// Why a test link cannot be used. kind: bad (the address), missing (not on the site), withdrawn, changed (its files
// differ from the pins), radio, options, image (the radio or image is another one)
export class TestLinkError extends Error {
	constructor(kind, message, detail = {}) {
		super(message);
		this.kind = kind;
		this.detail = detail;
	}
}

// The id in a page address's query (?test=<tag>/<slug>), "" for none; a malformed one is an error, never ignored
export function linkId(search) {
	const q = new URLSearchParams(search || "");
	if (!q.has("test")) return "";
	const id = q.get("test") || "";
	const [tag, slug, ...rest] = id.split("/");
	if (rest.length || !SAFE.test(tag || "") || tag === "." || tag === ".." || !SLUG.test(slug || ""))
		throw new TestLinkError("bad", `"${id}" is not a test link`);
	return id;
}

// Where the link's file is, under the site root (the update page's folder)
export const linkPath = (id) => `test/${id}/link.json`;

// link.json, checked against the id that asked for it: anything malformed is refused, not repaired
export function parseLink(json, id) {
	if (!json || json.format !== FORMAT) throw new TestLinkError("missing", `not a ${FORMAT} file`);
	if (json.id !== id) throw new TestLinkError("missing", `the file is for ${json.id}, not ${id}`);
	const state = json.state;
	if (!["open", "withdrawn", "missing"].includes(state)) throw new TestLinkError("missing", `unknown state ${state}`);
	for (const k of ["tag", "board", "radio", "variant", "git"]) if (!str(json[k])) throw new TestLinkError("missing", `no ${k}`);
	const options = json.options && typeof json.options === "object" && !Array.isArray(json.options) ? { ...json.options } : null;
	if (!options || !Object.values(options).every(str)) throw new TestLinkError("missing", "bad options");
	const link = { id, state, tag: json.tag, name: str(json.name) ? json.name : json.tag, title: str(json.title) ? json.title : "",
		board: json.board, radio: json.radio, options, variant: json.variant, git: json.git,
		test: Array.isArray(json.test) ? json.test.filter(str) : [], feedback: /^https:\/\//.test(json.feedback || "") ? json.feedback : "",
		note: str(json.note) ? json.note : "", unlisted: !!json.unlisted,
		stable: json.stable && str(json.stable.tag) ? { tag: json.stable.tag, name: str(json.stable.name) ? json.stable.name : json.stable.tag } : null };
	if (state !== "open") return link;
	const img = json.image || {}, man = json.manifest || {};
	if (!safePath(img.path) || !HEX.test(img.sha256 || "") || !(Number(img.size) > 0) || !safePath(man.path) || !HEX.test(man.sha256 || ""))
		throw new TestLinkError("missing", "the file names no image it can use");
	return { ...link, image: { path: img.path, sha256: img.sha256, size: Number(img.size) },
		manifest: { path: man.path, sha256: man.sha256 }, git_time: Number(json.git_time) || 0 };
}

// What stops the link before a radio is read: closed or not on the site
export function usable(link) {
	if (link.state === "withdrawn") throw new TestLinkError("withdrawn", "the test link is closed", { note: link.note });
	if (link.state !== "open") throw new TestLinkError("missing", "the firmware of the test link is not on the site");
	return link;
}

const same = (a, b) => {
	const ka = Object.keys(a || {}), kb = Object.keys(b || {});
	return ka.length === kb.length && ka.every((k) => (b || {})[k] === a[k]);
};

// The radio read, its options and the image picked against the link: the first difference, or null
//   board: S.board.id; options: the build options (the band, the power); variant: the image ("full" the normal one)
export function mismatch(link, { board, options = {}, variant = "full" }) {
	if (board !== link.board) return new TestLinkError("radio", `the link is for ${link.board}, the radio is ${board}`, { want: link.board, got: board });
	if (!same(options, link.options)) return new TestLinkError("options", "the radio's options differ from the link's", { want: link.options, got: options });
	if ((variant || "full") !== link.variant) return new TestLinkError("image", `the link is the ${link.variant} image`, { want: link.variant, got: variant });
	return null;
}

// The link as the one entry of a release list (releases.js forRadio's {release, image}), so the update steps and their
// checks (the manifest, the radio, an older version) run on it as on any release
export function entry(link) {
	usable(link);
	return {
		release: { tag: link.tag, name: link.name, prerelease: true, published: "", url: "", notes: "" },
		image: { board: link.board, options: { ...link.options }, variant: link.variant, image: link.image.path,
			manifest: link.manifest.path, git: link.git, git_time: link.git_time, size: link.image.size },
		link,
	};
}

const hex = (buf) => [...new Uint8Array(buf)].map((b) => b.toString(16).padStart(2, "0")).join("");
export async function digest(bytes) {
	return hex(await globalThis.crypto.subtle.digest("SHA-256", bytes));
}

// The downloaded manifest and image against the link's pins: the bytes the maintainer pinned, or a STOP
export async function checkPinned(link, manifestBytes, imageBytes) {
	if (imageBytes.length !== link.image.size) throw new TestLinkError("changed", "the image's size differs from the link's");
	if (await digest(manifestBytes) !== link.manifest.sha256) throw new TestLinkError("changed", "the manifest differs from the link's");
	if (await digest(imageBytes) !== link.image.sha256) throw new TestLinkError("changed", "the image differs from the link's");
}

// The address of the same page without the link: the normal update, the way back
export function withoutLink(href) {
	const u = new URL(href);
	u.searchParams.delete("test");
	u.hash = "";
	return u.href;
}
