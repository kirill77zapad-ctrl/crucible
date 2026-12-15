// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The recovery and support page (help/index.html): its links to the installer go through the front page's browser
// gate and terms, as the front page's own links do (installer.js). The page reads and works without this file: a
// link then opens the installer, which asks for the terms itself (crucible_site.py TERMS_FIRST).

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
	location.assign(new URL(`../#${first}`, location.href).href);
});
