// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Behnke
// The emulator's page: draws the radio picked from radios.json, sends its keys to core.mjs and shows its screen
import { Radio } from './core.mjs';

const LONG_MS = 600, REPEAT_MS = 180, TICK_MS = 50;	// the long press as the radio's default
const $ = (s) => document.querySelector(s);
const ICONS = {
	up: 'M5 15l7-7 7 7', down: 'M5 9l7 7 7-7', left: 'M15 5l-7 7 7 7', right: 'M9 5l7 7-7 7',
	ccw: 'M4 12a8 8 0 1 0 3-6.2M4 4v4.5h4.5', cw: 'M20 12a8 8 0 1 1-3-6.2M20 4v4.5h-4.5',
};
const CALLS = ['rx:9991234,91,g,Joe', 'rx:9994321,3100,g,Kim', 'rx:9997777,9996543,p,Sam'];
let radios = [], info, radio, ctx, panel, last = 0, owed = 0, calls = 0, callEnds = 0, held = new Map();

function el(tag, props = {}, ...kids) {
	const e = Object.assign(document.createElement(tag), props);
	e.append(...kids);
	return e;
}

function say(s) { $('#status').textContent = s; }

function stopped(e) {
	radio = null;
	console.error(e);
	say('The emulator stopped. Press Restart the radio to start it again.');
}

// Every call into the radio: a fault in it ends this radio, not the page
function send(script) {
	if (!radio) return 'stopped';
	try { return radio.run(script); } catch (e) { stopped(e); return 'stopped'; }
}

function draw() {
	if (!radio) return;
	panel.putImageData(new ImageData(radio.screen().slice(), radio.width, radio.height), 0, 0);
	if (ctx !== panel) ctx.drawImage(panel.canvas, 0, 0, ctx.canvas.width, ctx.canvas.height);
}

function frame(now) {
	requestAnimationFrame(frame);
	// The radio's clock follows the page's, in its own steps; a page that was in the background doesn't catch up
	owed += Math.min(now - last, 250);
	last = now;
	if (owed < TICK_MS || !radio) return;
	const ms = Math.floor(owed / TICK_MS) * TICK_MS;
	owed -= ms;
	if (callEnds && now >= callEnds) { callEnds = 0; send('rxend'); }
	send(`wait:${ms}`);
	draw();
}

// ---- keys: a press is sent on release, a long press once held, then repeats

function press(k, node) {
	if (held.has(k.id)) return;
	const h = { node, long: false };
	held.set(k.id, h);
	node?.classList.add('down');
	if (k.hold) {
		send(k.hold[0]);
	} else {
		h.timer = setTimeout(() => {
			h.long = true;
			if (k.token.startsWith('enc')) return turn();
			send(`long:${k.token}`);
			if (k.repeat) h.repeat = setInterval(() => send(`rep:${k.token}`), REPEAT_MS);
		}, LONG_MS);
		const turn = () => { h.repeat = setInterval(() => send(k.token), REPEAT_MS); };
	}
	draw();
}

function release(k, cancel) {
	const h = held.get(k.id);
	if (!h) return;
	held.delete(k.id);
	clearTimeout(h.timer);
	clearInterval(h.repeat);
	h.node?.classList.remove('down');
	if (k.hold) send(k.hold[1]);
	else if (!h.long && !cancel) send(k.token);
	draw();
}

function releaseAll() {
	for (const k of info?.keys ?? []) release(k, true);
}

const keyOf = new WeakMap();
function keyButton(k) {
	const b = el('button', { type: 'button', className: `key key-${k.id}` });
	if (k.icon) {
		b.innerHTML = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="${ICONS[k.icon]}"/></svg>`;
		b.ariaLabel = k.label;
		if (/^P\d$/.test(k.label)) b.append(el('span', { textContent: k.label }));
	} else {
		b.append(el('span', { textContent: k.label }));
		if (k.sub) b.append(el('small', { textContent: k.sub }));
	}
	keyOf.set(b, k);
	// Not focused by the mouse: Space stays PTT
	b.addEventListener('pointerdown', (e) => { e.preventDefault(); b.setPointerCapture(e.pointerId); press(k, b); });
	for (const t of ['pointerup', 'pointercancel', 'lostpointercapture']) b.addEventListener(t, () => release(k));
	b.addEventListener('click', (e) => { if (e.detail === 0) { press(k, b); release(k); } });	// assistive technology
	b.addEventListener('contextmenu', (e) => e.preventDefault());
	return b;
}

// Enter and Space belong to a focused button, of the page itself (the picker, the actions) or the radio; everything else
// is the radio's
function keyFor(e) {
	if (e.ctrlKey || e.metaKey || e.altKey || !info) return null;
	if (e.key === 'Enter' || e.key === ' ') {
		const b = e.target.closest?.('button, a');	// a link of the page around it too
		if (b) return keyOf.get(b) ?? null;
	}
	return info.keys.find((k) => k.key === e.key);
}
const pressed = new Map();
addEventListener('keydown', (e) => {
	const k = keyFor(e);
	if (!k) return;
	e.preventDefault();
	if (e.repeat) return;
	press(k, $(`.key-${CSS.escape(k.id)}`));
	pressed.set(e.code, k);
});
addEventListener('keyup', (e) => {
	const k = pressed.get(e.code);	// not what the focus is on by now: a key held down must come up
	if (!k) return;
	pressed.delete(e.code);
	e.preventDefault();	// Space is a click as well
	release(k);
});
addEventListener('blur', releaseAll);
document.addEventListener('visibilitychange', releaseAll);

// ---- the radio

function keyName(key) {
	return { ' ': 'Space', ArrowUp: 'Up arrow', ArrowDown: 'Down arrow', ArrowLeft: 'Left arrow',
		ArrowRight: 'Right arrow' }[key] ?? (key.length === 1 ? key.toUpperCase() : key);
}

// The photo's keys are on the photo already: buttons without a face over them. The knob is turned by its two halves or
// the wheel
const SHARP = 4;	// the photo's screen is no whole number of pixels: drawn this much larger, then scaled smoothly
function buildPhoto(p) {
	const at = (node, [x, y, w, h]) => {
		Object.assign(node.style, { left: `${x}%`, top: `${y}%`, width: `${w}%`, height: `${h}%` });
		return node;
	};
	const canvas = el('canvas', { width: radio.width * SHARP, height: radio.height * SHARP, role: 'img',
		ariaLabel: `The screen of the ${info.name}` });
	ctx = canvas.getContext('2d');
	ctx.imageSmoothingEnabled = false;
	panel = el('canvas', { width: radio.width, height: radio.height }).getContext('2d');
	const body = el('div', { className: 'photo' }, el('img', { src: p.image, alt: '', draggable: false,
		onerror: () => { if (body.isConnected) { view = 'plain'; build(); } } }),
		at(canvas, p.screen));
	body.style.aspectRatio = p.size.join('/');
	body.style.maxWidth = `${p.width}px`;
	for (const k of info.keys) {
		if (!p.keys[k.id]) continue;
		const b = at(keyButton(k), p.keys[k.id]);
		b.classList.add(p.tabs.includes(k.id) ? 'tab' : 'spot');
		b.ariaLabel = k.label + (k.sub ? ` (${k.sub})` : '');
		b.title = `${b.ariaLabel}: ${keyName(k.key)}`;
		if (!p.tabs.includes(k.id)) b.replaceChildren();
		if (k.token?.startsWith('enc')) {
			b.addEventListener('wheel', (e) => {
				if (e.ctrlKey) return;	// the page's zoom
				e.preventDefault();
				turned += e.deltaY;
				if (Math.abs(turned) < 30) return;
				send(turned > 0 ? 'enc+' : 'enc-');
				turned = 0;
				draw();
			}, { passive: false });
		}
		body.append(b);
	}
	$('#radio').replaceChildren(body);
}
let turned = 0;

function fit() {
	const c = $('.body canvas');
	if (!c) return;
	// Whole steps only, so every pixel of the panel is the same size
	const room = Math.min($('#radio').clientWidth - (info.layout === 'mobile' ? 60 : 110), 560);
	const step = Math.max(1, Math.floor(room / c.width));
	c.style.width = `${c.width * (info.mono ? step : Math.min(step, c.width < 240 ? 2 : 1))}px`;
}
addEventListener('resize', fit);

function build() {
	$('#view').hidden = !info.photo;
	for (const b of document.querySelectorAll('#view button')) b.ariaPressed = String(!!info.photo && b.dataset.view === viewNow());
	const photo = info.photo && viewNow() === 'photo';
	$('main').classList.toggle('broad', !!photo && info.photo.size[0] > info.photo.size[1]);
	if (photo) buildPhoto(info.photo);
	else buildPlain();
	const mic = info.keys.filter((k) => k.mic);
	if (mic.length) {
		$('#radio').append(el('div', { className: 'mic' }, el('p', { textContent: 'Hand microphone' }),
			el('div', { className: 'keys' }, ...mic.map(keyButton))));
	}
	$('#help').replaceChildren(...info.keys.filter((k) => !/^\d$/.test(k.id)).map((k) =>
		el('div', {}, el('dt', {}, el('kbd', { textContent: keyName(k.key) })),
			el('dd', { textContent: k.label + (k.sub ? ` (${k.sub})` : '') }))));
	fit();
	draw();
}

function buildPlain() {
	const canvas = el('canvas', { width: radio.width, height: radio.height, role: 'img',
		ariaLabel: `The screen of the ${info.name}` });
	ctx = panel = canvas.getContext('2d');
	const body = el('div', { className: `body ${info.layout}${radio.width < 240 && info.layout === 'handheld' ? ' wide' : ''}` });
	const face = info.keys.filter((k) => !k.mic);
	body.append(el('div', { className: 'lens' }, canvas), el('div', { className: 'keys' }, ...face.map(keyButton)));
	$('#radio').replaceChildren(body);
}

// Simple to start with on a phone: the photo's keys would be too small for a finger
let view = null;
function viewNow() {
	return view ?? (innerWidth < 760 ? 'plain' : 'photo');
}
$('#view').addEventListener('click', (e) => {
	const want = e.target.dataset.view;
	if (!want || !radio) return;
	view = want;
	releaseAll();
	if (e.detail) e.target.blur();
	build();
});

let menus = 'grid';
function showMenus() {
	$('#style').hidden = !radio.x.emu_grid(1);	// a display without room for the grid has nothing to choose
	radio.x.emu_grid(+(menus === 'grid'));
	for (const b of document.querySelectorAll('#style button')) b.ariaPressed = String(b.dataset.style === menus);
}
$('#style').addEventListener('click', (e) => {
	const style = e.target.dataset.style;
	if (!style || !radio) return;
	menus = style;
	if (e.detail) e.target.blur();
	showMenus();
	send('wait:50');
	draw();
});

let numbers = 'dial';	// as on the radio until its user changes it
function setNumbers() {
	radio.x.emu_keys(+(numbers === 'keys'));
	for (const b of document.querySelectorAll('#numbers button')) b.ariaPressed = String(b.dataset.numbers === numbers);
}
$('#numbers').addEventListener('click', (e) => {
	const set = e.target.dataset.numbers;
	if (!set || !radio) return;
	numbers = set;
	if (e.detail) e.target.blur();
	setNumbers();
});

let picking = 0;
async function pick(id) {
	const mine = ++picking;
	releaseAll();
	radio = null;
	callEnds = 0;
	const want = radios.find((r) => r.id === id) ?? radios[0];
	for (const b of document.querySelectorAll('#picker button')) b.ariaPressed = String(b.dataset.id === want.id);
	try {
		const got = await fetch(want.wasm);
		if (!got.ok) throw new Error(`${want.wasm}: ${got.status}`);
		const r = await Radio.load(await got.arrayBuffer());
		if (mine !== picking) return;	// another radio was picked meanwhile
		info = want;
		radio = r;
		say('');
		history.replaceState(null, '', `#${want.id}`);
		showMenus();
		setNumbers();
		build();
	} catch (e) {
		if (mine === picking) {
			stopped(e);
			say('The radio could not start. Reload the page to try again.');
		}
	}
}

document.querySelector('.actions').addEventListener('click', (e) => {
	const what = e.target.dataset.do;
	if (e.detail) e.target.blur();	// clicked, not keyed: Space is PTT again
	if (what === 'restart') { if (info) pick(info.id); return; }
	if (what === 'call') {
		if (callEnds) { say('A call is already on.'); return; }
		const err = send(CALLS[calls++ % CALLS.length]);
		if (!err) callEnds = performance.now() + 5000;
		say(err ? 'The radio can\'t take a call right now.' : 'A 5 second call is coming in.');
	}
	if (what === 'text') say(send('msg:9991234,Hello_from_the_web') ? 'The radio can\'t take a message right now.' :
		'A text message came in.');
	draw();
});

// The site's light and dark switch, as on its other pages (docs.js)
$('.theme-toggle')?.addEventListener('click', () => {
	const root = document.documentElement;
	const dark = root.dataset.theme ? root.dataset.theme === 'dark' : !matchMedia('(prefers-color-scheme: light)').matches;
	root.dataset.theme = dark ? 'light' : 'dark';
	try { localStorage.setItem('rfoundry-theme', root.dataset.theme); } catch { /* private mode: not remembered */ }
});

radios = await (await fetch('radios.json')).json();
$('#picker').append(...radios.map((r) => {
	const b = el('button', { type: 'button', textContent: r.name });
	b.dataset.id = r.id;
	b.addEventListener('click', () => { pick(r.id); b.blur(); });
	return b;
}));
await pick(location.hash.slice(1));
requestAnimationFrame((t) => { last = t; frame(t); });
window.emulator = { send, get radio() { return radio; } };	// for the tests
