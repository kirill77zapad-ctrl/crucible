// SPDX-License-Identifier: MIT
// Copyright (c) 2026 David Behnke
// Crucible's front page (ADR 001): home for every visitor; the browser gate and the terms (once per computer) before an
// install, update, backup or restore. The hash names the screen. Those links open the shared flasher page
// (update.html, #install for the install card).

import { before, canInstall, next, route } from "./gate.js";
import { nextPosts, pressesFor } from "./news.js";

const TERMS = "crucible-terms";		// "1" once the visitor accepted the terms on this computer
const NEXT = "crucible-next";		// the page a visitor was on the way to when the gate or the terms came up (this tab)
const THEME = "rfoundry-theme";		// shared with the update page (site.js)

const root = document.documentElement;

function accepted() {
	try { return localStorage.getItem(TERMS) === "1"; } catch (e) { return false; }
}

function state() {
	return { browserOk: canInstall(), termsOk: accepted() };
}

const NEWS = /^news-/;		// a post's anchor (#news-<date>-<slug>): a note on home, never a screen
const screens = [...document.querySelectorAll("[data-screen]")];

function screen(id) {
	for (const s of screens) s.hidden = s.dataset.screen !== id;
}

function show() {
	const want = decodeURIComponent(location.hash.slice(1));
	if (NEWS.test(want)) return showPost(want);
	const id = route(want, state());
	screen(id);
	if (id !== "home") {
		const h1 = document.querySelector(`[data-screen="${id}"] h1`);
		h1.setAttribute("tabindex", "-1");
		h1.focus({ preventScroll: true });
		scrollTo(0, 0);
		return;
	}
	// a section of home (#workbench): it was hidden while a screen showed, so the browser did not scroll to it
	const target = want && want !== "home" && document.getElementById(want);
	if (target) target.scrollIntoView();
	else if (want === "gate" || want === "terms" || want === "home") scrollTo(0, 0);
}

// Install, update, backup and restore: the gate or the terms first when this computer needs them, then on to the link
document.addEventListener("click", (e) => {
	const a = e.target.closest?.("a[data-flow]");
	if (!a || e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
	const first = before(state());
	if (!first) return;
	e.preventDefault();
	try { sessionStorage.setItem(NEXT, a.href); } catch (err) { /* private mode: Continue goes home */ }
	location.hash = first;
});

const box = document.getElementById("terms-ok");
const go = document.getElementById("terms-go");
box.addEventListener("change", () => { go.disabled = !box.checked; });
go.addEventListener("click", () => {
	try { localStorage.setItem(TERMS, "1"); } catch (e) { /* private mode: asked again next time */ }
	let to = null;
	try { to = next(sessionStorage.getItem(NEXT), location.href); sessionStorage.removeItem(NEXT); } catch (e) { /* none */ }
	if (to) { location.assign(to); return; }
	location.hash = "home";
	show();
});

document.querySelector(".theme-toggle").addEventListener("click", () => {
	const dark = root.dataset.theme ? root.dataset.theme === "dark" : !matchMedia("(prefers-color-scheme: light)").matches;
	root.dataset.theme = dark ? "light" : "dark";
	try { localStorage.setItem(THEME, root.dataset.theme); } catch (e) { /* private mode: not remembered */ }
});

// The explainer video: the card is a link to YouTube. With JavaScript a click swaps it for the player (youtube-nocookie);
// nothing is requested from YouTube before then.
const play = document.getElementById("video-play");
play?.addEventListener("click", (e) => {
	if (e.metaKey || e.ctrlKey || e.shiftKey || e.button) return;	// a new tab or window keeps the plain link
	e.preventDefault();
	const frame = document.createElement("iframe");
	frame.className = "video-frame";
	frame.src = play.dataset.embed;
	frame.title = play.querySelector("b").textContent;
	frame.allow = "autoplay; encrypted-media; picture-in-picture; fullscreen";
	frame.allowFullscreen = true;
	frame.referrerPolicy = "strict-origin-when-cross-origin";
	play.replaceWith(frame);
	frame.focus();
});

// More: the next posts from the feed, read once; the button goes after the last post. Focus moves to the first new post
const list = document.getElementById("news-list");
const more = document.getElementById("news-more");
let feed = null;

async function loadMore() {
	if (!feed) feed = await (await fetch(more.dataset.feed)).json();
	const shown = list.querySelectorAll("article").length;
	const { posts, done } = nextPosts(feed, shown);
	const tpl = document.createElement("template");
	tpl.innerHTML = posts.map((p) => p.html).join("\n");	// built from the repository's posts (crucible_site.py)
	const first = tpl.content.querySelector("article h3 a");
	list.append(tpl.content);
	if (done) more.remove();
	return first;
}

if (more) more.addEventListener("click", async () => {
	more.disabled = true;
	try {
		const first = await loadMore();
		more.textContent = "More notes";
		first?.focus();
	} catch (e) {
		more.textContent = "The notes did not load. Try again.";
	} finally {
		more.disabled = false;
	}
});

// A link to one post: home, then the post, with older posts loaded until it is there. :target opens it
async function showPost(id) {
	screen("home");
	if (!document.getElementById(id) && more?.isConnected && !more.disabled) {
		more.disabled = true;		// a press during these loads would add the same posts twice
		try {
			if (!feed) feed = await (await fetch(more.dataset.feed)).json();
			for (let n = pressesFor(feed, list.querySelectorAll("article").length, id); n > 0 && more.isConnected; n--) await loadMore();
		} catch (e) { /* the post stays unloaded; the page shows the newest */ }
		more.disabled = false;
	}
	const post = document.getElementById(id);
	post?.classList.add("open");		// a post loaded after the hash changed is not :target
	post?.scrollIntoView();
}

addEventListener("hashchange", show);
show();
