// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// A test link's page (test/<tag>/<slug>/index.html, tools/crucible_testlinks.py). Its Update and Install links go
// through the front page's browser gate and terms, as the help page's do (help.js), and keep the link's ?test= so
// the installer offers the same firmware after them. A browser that cannot do the update is told so at the action,
// with a way to copy the link for a computer. The page reads and works without this file.

import { before, canInstall } from "./installer/gate.js";

const TERMS = "crucible-terms";		// as installer.js
const NEXT = "crucible-next";

function accepted() {
	try { return localStorage.getItem(TERMS) === "1"; } catch (e) { return false; }
}

document.addEventListener("click", (e) => {
	const a = e.target.closest?.("a[data-flow]");
	if (!a || e.defaultPrevented || e.button !== 0 || e.metaKey || e.ctrlKey || e.shiftKey || e.altKey) return;
	const first = before({ browserOk: canInstall(), termsOk: accepted() });
	if (!first) return;
	e.preventDefault();
	try { sessionStorage.setItem(NEXT, a.href); } catch (err) { /* private mode: Continue goes home */ }
	location.assign(new URL(`../../../#${first}`, location.href).href);
});

// A phone, or a browser without Web Serial and WebUSB: the note at the action, and Copy the link
const device = document.querySelector("[data-device]");
if (device && !canInstall()) {
	device.hidden = false;
	document.querySelector(".tl-action")?.classList.add("tl-elsewhere");
}
const copy = document.querySelector("[data-copy]");
copy?.addEventListener("click", async () => {
	const link = location.href.split("#")[0];
	try {
		await navigator.clipboard.writeText(link);
		copy.textContent = "Link copied";
	} catch (e) {
		copy.textContent = link;		// no clipboard: the link to select by hand
	}
});
