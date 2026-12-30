/*
 * While the owner points at something in a page (docs/agent.md, `point`): what is under the pointer is framed and named,
 * the keys go from there to what is around it, and a click tells back.js instead of the page. What is wrong with it they
 * write in the app: whatever is typed here the page could read. Put behind page.js and what.js into each frame of a tab,
 * and gone from the page as soon as the pointing is over.
 */
"use strict";
if (!globalThis.twAgentPoint) {
globalThis.twAgentPoint = true;
const {jobs, parentOf, elementAt, textIn, isAtWork, isEmbedded, cut} = globalThis.twAgentParts;
const {describe, short, componentOf} = globalThis.twAgentWhat;

const ways = {ArrowUp: "up", ArrowDown: "down", ArrowLeft: "left", ArrowRight: "right"};
const presses = ["pointerdown", "mousedown", "pointerup", "mouseup", "click", "dblclick"];
const howTo = "Click what you mean   ·   Shift+click: and go on   ·   ↑ ↓ around it and back   ·   Esc ends";
const line = "#5b9dff", ink = "#f4f4f2", paper = "#1b1a18";
const isTop = window === window.top;
let ears = null;            // stops the listeners
let tail = null;            // and those that keep the rest of a click from the page
let host = null, frame, label, hint; // what is drawn, in a shadow of its own
let pointer = null;         // where it is, or null when it is not in here
let hit = null;             // what lies under it
let at = null;              // what is framed: that, or by the keys something around it
let below = [];             // the way back down
let kept = [];              // those that were taken: {e, box}
let swallows = 0;           // until when the rest of a click is kept from the page

/* --- What is drawn ------------------------------------------------------------------------- */

/* Set by script and not by a style sheet: a page may allow none of its own. */
function box(css, parent) {
	const e = document.createElementNS("http://www.w3.org/1999/xhtml", "div");
	e.style.cssText = `all: initial; position: absolute; box-sizing: border-box; pointer-events: none; ${css}`;
	parent.append(e);
	return e;
}
const words = `font: 12px/18px system-ui, sans-serif; color: ${ink}; background: ${paper}; border-radius: 4px; padding: 2px 7px; white-space: nowrap; max-width: 90vw; overflow: hidden; text-overflow: ellipsis;`;

function build() {
	if (host?.isConnected) return;
	host = box("position: fixed; inset: 0; width: auto; height: auto; margin: 0; z-index: 2147483647; overflow: hidden;", document.documentElement);
	const root = host.attachShadow({mode: "closed"});
	frame = box(`display: none; border: 2px solid ${line}; background: rgba(91, 157, 255, .12); box-shadow: 0 0 0 1px rgba(0, 0, 0, .55);`, root);
	label = box(`display: none; ${words}`, root);
	hint = isTop ? box(`left: 50%; bottom: 14px; transform: translateX(-50%); ${words} padding: 5px 12px; border: 1px solid rgba(255, 255, 255, .18);`, root) : null;
	if (hint) hint.textContent = howTo;
	kept = kept.map(({e, n}) => badge(e, n, root));
	/* Over the page's own dialogs too. */
	try { host.popover = "manual"; host.showPopover(); } catch { /* a page that is no HTML */ }
}
function badge(e, n, root) {
	const around = box(`border: 1px solid ${line}; box-shadow: 0 0 0 1px rgba(0, 0, 0, .55);`, root);
	const sign = box(`left: -9px; top: -9px; min-width: 18px; text-align: center; font: 600 11px/16px system-ui, sans-serif; color: #0b1526; background: ${line}; padding: 0 5px; border-radius: 4px;`, around);
	sign.textContent = n;
	return {e, n, around};
}

const put = (e, r) => Object.assign(e.style, {left: `${r.left}px`, top: `${r.top}px`, width: `${r.width}px`, height: `${r.height}px`, display: "block"});
const isThere = e => e?.isConnected && e.getBoundingClientRect().width + e.getBoundingClientRect().height > 0;

function draw() {
	build();
	for (const {e, around} of kept) if (isThere(e)) put(around, e.getBoundingClientRect()); else around.style.display = "none";
	if (hint) {
		/* It is not in the way of what it stands on. */
		const isLow = pointer && pointer.y > innerHeight - 90;
		Object.assign(hint.style, isLow ? {top: "14px", bottom: "auto"} : {top: "auto", bottom: "14px"});
	}
	if (!isThere(at)) { frame.style.display = label.style.display = "none"; return; }
	const r = at.getBoundingClientRect();
	put(frame, r);
	const name = componentOf(at);
	label.textContent = `${cut(short(at), 60)}${name ? "  ·  " + name : ""}  ·  ${Math.round(r.width)} × ${Math.round(r.height)}`;
	label.style.display = "block";
	const height = label.offsetHeight, width = label.offsetWidth;
	const top = r.top >= height + 4 ? r.top - height - 4 : r.bottom + height + 4 <= innerHeight ? r.bottom + 4 : Math.max(4, Math.min(r.top, innerHeight - height) + 4);
	Object.assign(label.style, {left: `${Math.max(4, Math.min(r.left, innerWidth - width - 4))}px`, top: `${top}px`});
}

let drawing = 0;
const drawSoon = () => { drawing ||= requestAnimationFrame(() => { drawing = 0; if (ears) draw(); }); };

/* --- Which one ------------------------------------------------------------------------------------ */

function choose(e) {
	at = e;
	draw();
}
function under() {
	const e = pointer && elementAt(pointer.x, pointer.y);
	/* What is in a frame is that frame's. */
	const now = !e || isEmbedded(e) ? null : e;
	if (now !== hit) { hit = now; below = []; choose(now); }
}
/* By the keys, also when no pointer is in the page: then from what has the cursor, or from the middle. */
function walk(way) {
	if (!isThere(at)) {
		const active = document.activeElement;
		below = [];
		at = active && active !== document.body && !isEmbedded(active) ? active : elementAt(innerWidth / 2, innerHeight / 2) || document.body;
	} else if (way === "up") {
		const up = parentOf(at);
		if (!up || up === document.documentElement) return;
		below.push(at);
		at = up;
	} else if (way === "down") {
		at = below.pop() || [...at.children].find(isThere) || at;
	} else {
		for (let e = at; (e = way === "right" ? e.nextElementSibling : e.previousElementSibling);) if (isThere(e) && e !== host) { at = e; below = []; break; }
	}
	const r = at.getBoundingClientRect();
	if (r.bottom < 0 || r.top > innerHeight || r.right < 0 || r.left > innerWidth) at.scrollIntoView({block: "center", inline: "nearest", behavior: "instant"});
	draw();
}

/* --- Taking it -------------------------------------------------------------------------------------- */

/* So much around it that one sees where it is, and of what is larger than the window what is in view. */
function partOf(r) {
	const span = (from, size, whole, least) => {
		const margin = Math.max(24, (least - size) / 2);
		if (size > whole) { const a = Math.max(0, from), b = Math.min(whole, from + size); return b > a ? [a, b - a] : [from, whole]; }
		return [from - margin, size + 2 * margin];
	};
	const [x, width] = span(r.left, r.width, innerWidth, 360), [y, height] = span(r.top, r.height, innerHeight, 180);
	return {x, y, width, height};
}

/* What a picture of that part shows of this page, in words, and whether there is more in it than words tell. */
function seenIn(part) {
	const {left, top, right, bottom} = {left: part[0] * innerWidth / 1000, top: part[1] * innerHeight / 1000, right: (part[0] + part[2]) * innerWidth / 1000, bottom: (part[1] + part[3]) * innerHeight / 1000};
	const unknown = [...document.querySelectorAll("canvas,embed,object,video,img,iframe,frame")].some(o => { const r = o.getBoundingClientRect(); return r.width > 60 && r.height > 20 && r.left < right && r.right > left && r.top < bottom && r.bottom > top; });
	return {seen: textIn({part}).text, unknown};
}

function take(more) {
	const e = at;
	if (!isThere(e)) return;
	const r = e.getBoundingClientRect(), part = partOf(r);
	const said = {point: "took", more, thing: describe(e), box: {x: r.left, y: r.top, width: r.width, height: r.height}, part, screen: [mozInnerScreenX, mozInnerScreenY],
		address: location.href, ...seenIn([part.x * 1000 / innerWidth, part.y * 1000 / innerHeight, part.width * 1000 / innerWidth, part.height * 1000 / innerHeight])};
	if (!more) over();
	browser.runtime.sendMessage(said).then(n => {
		if (more && ears && n) { kept.push({e, n}); host?.remove(); draw(); }
	}).catch(() => { /* the add-on went away, and says so itself */ });
}

/* The page hears nothing of a click that is not for it, also of the part that comes when the pointing is over. */
const hold = event => { event.preventDefault(); event.stopImmediatePropagation(); };
let pressed = false;
function onPress(event) {
	if (!event.isTrusted || isAtWork() || event.button !== 0) return;
	const now = performance.now();
	if (!ears && now > swallows) return;
	hold(event);
	swallows = now + 400;
	if (!ears) return;
	/* Not at the click: a button that is off gives none. */
	if (event.type === "pointerdown") pressed = true;
	else if (event.type === "pointerup" && pressed) {
		pressed = false;
		pointer = {x: event.clientX, y: event.clientY};
		under();
		take(event.shiftKey);
	}
}

let isDown = "";            // the key whose end is not the page's either
function onKey(event) {
	if (!event.isTrusted || isAtWork() || event.ctrlKey || event.metaKey || event.altKey) return;
	const {key} = event;
	if (key !== "Escape" && key !== "Enter" && !ways[key]) return;
	hold(event);
	isDown = key;
	if (key === "Escape") { if (!event.repeat) tell("escape"); }
	else if (isThere(at)) act(key, event.shiftKey, event.repeat);
	/* It may be framed in another frame than the one that has the keyboard. */
	else browser.runtime.sendMessage({point: "key", key, shift: event.shiftKey}).catch(() => {});
}
const onKeyEnd = event => { if (event.isTrusted && isDown && event.key === isDown) { hold(event); isDown = event.type === "keyup" ? "" : isDown; } };
function act(key, shift, repeat) {
	if (ways[key]) walk(ways[key]);
	else if (key === "Enter" && !repeat) { if (isThere(at)) take(shift); else walk("up"); }
}
const tell = how => browser.runtime.sendMessage({point: "over", how}).catch(() => over());

/* With Alt the wheel goes up and down in the page's tree; without it it scrolls, as always. */
let turned = 0;
function onWheel(event) {
	if (!event.isTrusted || !event.altKey || isAtWork()) return;
	hold(event);
	turned += event.deltaMode ? event.deltaY * 40 : event.deltaY;
	if (Math.abs(turned) < 60) return;
	const way = turned < 0 ? "up" : "down";
	turned = 0;
	if (way === "up" || below.length) walk(way);
}

function begin() {
	if (ears) return;
	ears = new AbortController();
	const {signal} = ears, hears = (type, does, more) => addEventListener(type, does, {capture: true, signal, ...more});
	at = hit = pointer = null;
	below = [];
	kept = [];
	hears("mousemove", event => { if (event.isTrusted && !isAtWork()) { pointer = {x: event.clientX, y: event.clientY}; under(); } }, {passive: true});
	hears("mouseout", event => { if (event.isTrusted && (!event.relatedTarget || isEmbedded(event.relatedTarget))) { pointer = null; under(); } }, {passive: true});
	hears("keydown", onKey);
	hears("wheel", onWheel, {passive: false});
	hears("scroll", () => { drawSoon(); }, {passive: true});
	hears("resize", drawSoon, {passive: true});
	tail?.abort();
	tail = new AbortController();
	for (const type of presses) addEventListener(type, onPress, {capture: true, signal: tail.signal});
	for (const type of ["keypress", "keyup"]) addEventListener(type, onKeyEnd, {capture: true, signal: tail.signal});
	draw();
}
function over() {
	ears?.abort();
	ears = null;
	const mine = tail;
	setTimeout(() => mine?.abort(), 1000);
	cancelAnimationFrame(drawing);
	drawing = 0;
	host?.remove();
	host = at = hit = null;
	below = [];
	kept = [];
	return true;
}
/* Says something to the owner in the page, for as long as it takes to read it. */
function say({text}) {
	over();
	build();
	hint.textContent = text;
	setTimeout(() => { if (!ears) over(); }, 6000);
}

Object.assign(jobs, {
	point: () => { begin(); return true; },
	pointOver: over,
	pointKey: ({key, shift}) => { act(key, shift, false); return true; },
	/* Whether something is framed here, for the keys. */
	pointHas: () => isThere(at),
	/* For a picture without any of this in it. */
	pointHide: ({is}) => { if (host) host.style.visibility = is ? "hidden" : "visible"; return true; },
	pointSay: say,
	pointWhere: () => ({screen: [mozInnerScreenX, mozInnerScreenY], width: innerWidth, height: innerHeight}),
	pointSeen: ({part}) => seenIn(part),
});
}
