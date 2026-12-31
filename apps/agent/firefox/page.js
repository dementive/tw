/*
 * What tw-agent sees of a page and does in it: put into each frame of a tab the
 * first time something is asked about it, and asleep but for a list of what has
 * changed. The page cannot see it. It answers the messages at the end of the file.
 */
"use strict";
if (!globalThis.twAgent) {
globalThis.twAgent = true;

const known = new Map();    // number -> WeakRef of the element
let numbers = new WeakMap(); // element -> number; one is never given to another
const called = new Map();      // number -> what it was called when it was told
const written = new WeakSet(); // fields the agent has written into
let visit = 0;                // which run of the background script the numbers are from

const wholeMost = 80;    // lines up to which a page is listed whole
const viewMost = 150;    // lines of what is in view
const foundMost = 40;
const textMost = 16000;  // letters
const nameMost = 90, valueMost = 200;

/* --- Text ------------------------------------------------------------------------ */

const tidy = s => (s || "").replace(/[\s\u200b\u200e\u200f\u00ad\ufeff]+/g, " ").trim();
const cut = (s, most) => s.length > most ? s.slice(0, most - 1).trimEnd() + "…" : s;
const quote = (s, most) => '"' + cut(s, most).replace(/"/g, "'") + '"';
const attribute = (e, name) => tidy(e.getAttribute(name));
const parentOf = e => e.assignedSlot || e.parentElement || (e.getRootNode() instanceof ShadowRoot ? e.getRootNode().host : null);
const shadowOf = e => e.openOrClosedShadowRoot;

/* What is in open and closed shadows is part of the page like all else. */
const shadows = new Set(); // those that were met, as they are watched
const deep = selector => [document, ...shadows].flatMap(r => [...r.querySelectorAll(selector)]);

function closest(e, selector) {
	for (; e; e = e.getRootNode().host) {
		const found = e.closest(selector);
		if (found) return found;
	}
	return null;
}
function holds(outer, inner) {
	for (let e = inner; e; e = parentOf(e)) if (e === outer) return true;
	return false;
}

/* What an element says to somebody who looks at it, pictures by their names. */
function wordsOf(e, most = 400) {
	let out = "";
	const add = node => {
		if (out.length > most) return;
		if (node.nodeType === 3) { out += node.data; return; }
		if (node.nodeType !== 1) return;
		const tag = node.localName;
		if (tag === "script" || tag === "style" || tag === "noscript" || tag === "template" || tag === "select" || tag === "textarea") return;
		if (tag === "br") { out += " "; return; }
		if (tag === "img") { out += " " + (node.alt || "") + " "; return; }
		if (tag === "svg") { const t = node.querySelector("title"); out += " " + (attribute(node, "aria-label") || (t ? t.textContent : "")) + " "; return; }
		const {display} = getComputedStyle(node);
		if (node !== e && !node.checkVisibility() && display !== "contents") return; // that has no box, but what is in it has
		if (node !== e && node.hasAttribute("aria-label") && !tidy(node.textContent)) { out += " " + attribute(node, "aria-label") + " "; return; }
		const inline = display.startsWith("inline") || display === "contents";
		if (!inline) out += " ";
		const shadow = shadowOf(node);
		for (const child of shadow ? shadow.childNodes : tag === "slot" && node.assignedNodes().length ? node.assignedNodes() : node.childNodes) add(child);
		if (!inline) out += " ";
	};
	add(e);
	return tidy(out);
}

/* --- What an element is --------------------------------------------------------------- */

const roles = {
	button: "button", link: "link", checkbox: "checkbox", radio: "radio", switch: "switch", tab: "tab", menuitem: "menu item",
	menuitemcheckbox: "menu item", menuitemradio: "menu item", option: "option", combobox: "combobox", textbox: "textbox",
	searchbox: "textbox", slider: "slider", spinbutton: "number", treeitem: "tree item",
};
const inputs = {
	checkbox: "checkbox", radio: "radio", submit: "button", button: "button", reset: "button", image: "button", file: "file",
	range: "slider", number: "number", password: "password", color: "colour", date: "date", time: "time", month: "month",
	week: "week", "datetime-local": "date and time", email: "textbox", search: "textbox", tel: "textbox", url: "textbox", text: "textbox",
};
const roleOf = e => (e.getAttribute("role") || "").trim().split(/\s+/)[0];
/* A slider or a spin button that the page has made itself. */
const isDial = e => !/^(input|textarea|select)$/.test(e.localName) && /^(slider|spinbutton)$/.test(roleOf(e));
const isEditor = e => e.isContentEditable && !(e.parentElement && e.parentElement.isContentEditable);
const isField = e => e.localName === "textarea" || (e.localName === "input" && !/^(checkbox|radio|submit|button|reset|image|file|hidden)$/.test(e.type));

function kindOf(e) {
	const tag = e.localName;
	if (tag === "input") {
		if (e.type === "hidden") return "";
		if (e.getAttribute("role") === "switch") return "switch";
		if (isField(e) && e.type !== "password" && (e.list || e.getAttribute("role") === "combobox" || /list|both/.test(e.getAttribute("aria-autocomplete") || ""))) return "combobox";
		return inputs[e.type] || "textbox";
	}
	if (tag === "textarea") return "textbox";
	if (tag === "select") return "choice";
	if (isDial(e)) return roles[roleOf(e)];
	if (isEditor(e)) return "editor";
	if (e.isContentEditable && tag !== "a" && tag !== "button") return "";
	const role = roles[roleOf(e)];
	if (role) return role;
	if (tag === "a") return e.hasAttribute("href") ? "link" : e.hasAttribute("onclick") ? "button" : "";
	if (tag === "button" || tag === "summary") return "button";
	if (tag === "area" && e.href) return "link";
	if (tag === "video" || tag === "audio") return e.controls ? tag : "";
	if (e.hasAttribute("onclick")) return "button";
	return "";
}

function byIds(e, name) {
	const ids = e.getAttribute(name);
	return ids ? tidy(ids.split(/\s+/).map(id => { const o = e.getRootNode().getElementById?.(id); return o ? wordsOf(o) || o.textContent : ""; }).join(" ")) : "";
}

/* The words that stand before a field nobody has named: the cell or line in front. */
function wordsBefore(e) {
	for (let at = e, up = 0; at && up < 4; at = at.parentElement, up++) {
		for (let before = at.previousSibling; before; before = before.previousSibling) {
			if (before.nodeType === 1 && (before.matches("input,select,textarea,button") || before.querySelector("input,select,textarea,button"))) return "";
			const words = before.nodeType === 3 ? tidy(before.data) : before.nodeType === 1 && before.checkVisibility() ? wordsOf(before) : "";
			if (words) return words.slice(-nameMost);
		}
	}
	return "";
}

function nameOf(e, kind) {
	let name = byIds(e, "aria-labelledby") || attribute(e, "aria-label");
	if (name) return name;
	const field = "value" in e && e.localName !== "button" && e.localName !== "li" || kind === "editor";
	/* A button that stands for a field says what is chosen, and its label what for. */
	if (e.localName === "button" && /^(combobox|checkbox|radio|switch|textbox)$/.test(kind)) for (const label of e.labels) {
		name = tidy([...label.childNodes].map(n => n.nodeType === 3 ? n.data : n.nodeType === 1 && !n.contains(e) ? wordsOf(n) : "").join(" "));
		if (name) return name;
	}
	if (field) {
		if (e.localName === "input" && /^(submit|button|reset)$/.test(e.type)) return tidy(e.value) || attribute(e, "title") || (e.type === "submit" ? "Submit" : e.type);
		for (const label of e.labels || []) {
			name = tidy([...label.childNodes].map(n => n === e || (n.nodeType === 1 && n.contains(e) && n.childElementCount === 1 && !tidy(n.textContent)) ? "" :
				n.nodeType === 3 ? n.data : n.nodeType === 1 ? wordsOf(n) : "").join(" "));
			if (name) return name;
		}
		return attribute(e, "alt") || attribute(e, "placeholder") || attribute(e, "data-placeholder") || attribute(e, "aria-placeholder") ||
			attribute(e, "title") || wordsBefore(e) || attribute(e, "name") || attribute(e, "id");
	}
	name = wordsOf(e) || attribute(e, "title") || attribute(e, "alt") || byIds(e, "aria-describedby");
	if (!name && e.localName === "a") {
		try { name = decodeURIComponent(new URL(e.href).pathname.split("/").filter(Boolean).pop() || new URL(e.href).host); } catch { /* no address */ }
	}
	if (!name) name = attribute(e, "data-testid") || attribute(e, "name") || (typeof e.className === "string" ? tidy(e.className).split(" ")[0] : "");
	return name;
}

const isOn = e => e.localName === "input" ? e.checked : e.getAttribute("aria-checked") === "true" || e.getAttribute("aria-pressed") === "true";
const isDisabled = e => e.matches(":disabled") || closest(e, "[aria-disabled=true],[inert]") !== null;
const chosen = e => [...e.selectedOptions].map(o => tidy(o.label || o.text)).join(", ");

function valueOf(e, kind) {
	if (kind === "password") return e.value ? "filled" : "empty";
	if (kind === "choice") return chosen(e);
	if (kind === "file") return [...e.files].map(f => f.name).join(", ") || "empty";
	if (kind === "editor") return tidy(e.innerText);
	if (isField(e)) return e.value;
	if (e.localName === "input" && e.type === "range") return e.value;
	return attribute(e, "aria-valuetext") || attribute(e, "aria-valuenow") || (kind === "combobox" || kind === "textbox" ? wordsOf(e) : "");
}

/* Behind the name: what it is set to and in what state. */
function stateOf(e, kind, short) {
	const out = [];
	if (/^(checkbox|radio|switch)$/.test(kind) || e.hasAttribute("aria-checked")) out.push(e.indeterminate || e.getAttribute("aria-checked") === "mixed" ? "partly ticked" : isOn(e) ? "ticked" : "off");
	else if (/^(textbox|combobox|number|password|choice|file|editor|slider|colour|date|time|month|week|date and time)$/.test(kind)) {
		const value = valueOf(e, kind), letters = tidy(value);
		out.push("= " + (kind === "password" || !letters || (kind === "file" && value === "empty") ? value && kind === "password" ? value : "empty" : quote(letters, short || valueMost)) +
			(letters.length > valueMost && !short ? ` (${letters.length} letters)` : ""));
		if (kind === "choice" && !short) {
			const names = [...e.options].map(o => tidy(o.label || o.text));
			out.push("of " + names.slice(0, 15).map(n => cut(n, 40)).join(" / ") + (names.length > 15 ? ` and ${names.length - 15} more` : ""));
		}
		if (kind === "slider") out.push(`(${e.min || attribute(e, "aria-valuemin") || 0} to ${e.max || attribute(e, "aria-valuemax") || 100})`);
	}
	if (e.getAttribute("aria-pressed") && !e.hasAttribute("aria-checked")) out.push(isOn(e) ? "pressed" : "not pressed");
	if (e.getAttribute("aria-selected") === "true" || (e.getAttribute("aria-current") || "false") !== "false") out.push("chosen");
	const open = e.localName === "summary" ? String(e.parentElement?.open) : e.getAttribute("aria-expanded");
	if (open === "true" || open === "false") out.push(open === "true" ? "open" : "closed");
	else if ((e.getAttribute("aria-haspopup") || "false") !== "false" && kind !== "combobox") out.push("opens a menu");
	if (isDisabled(e)) out.push("disabled");
	if (e.required || e.getAttribute("aria-required") === "true") out.push("required");
	if (e.readOnly) out.push("read only");
	if (e.getAttribute("aria-invalid") === "true" || e.matches(":user-invalid")) out.push("wrong" + (byIds(e, "aria-errormessage") || e.validationMessage ? ": " + quote(byIds(e, "aria-errormessage") || tidy(e.validationMessage), 100) : ""));
	if (kind === "link") {
		try { const to = new URL(e.href); if (/^http/.test(to.protocol) && to.host !== location.host) out.push("to " + to.host.replace(/^www\./, "")); else if (!/^http/.test(to.protocol) && to.protocol !== "javascript:") out.push("to " + cut(e.href, 80)); } catch { /* no address */ }
	}
	if (deepActive() === e) out.push("has the cursor");
	return out.join(" ");
}

function deepActive() {
	let e = document.activeElement;
	while (e && shadowOf(e) && shadowOf(e).activeElement) e = shadowOf(e).activeElement;
	return e === document.body ? null : e;
}

/* Where a "Delete" among many belongs: the row or card it stands in. */
function placeOf(e, own) {
	for (let at = parentOf(e), up = 0; at && up < 12; at = parentOf(at), up++) {
		if (!at.matches("tr,li,article,fieldset,section,form,[role=row],[role=listitem],[role=article],[role=group],[role=gridcell]") || (roleOf(at) === "gridcell" && closest(at, "[role=row]"))) continue;
		const words = tidy(wordsOf(at, 300).replace(own, " "));
		if (words.length > 2) return words;
	}
	return "";
}

const lettersOf = s => s.toLowerCase().replace(/[^\p{L}\p{N}]+/gu, " ").trim();

/* The words around something that was looked for, which are mostly what was wanted:
 * from the smallest part of the page that says more than itself, else what comes next. */
function besideOf(items, item, k) {
	const own = item.kind ? item.name : item.text;
	/* In a table it is the row, and not the button beside it. */
	const row = item.kind && closest(item.e, "tr,[role=row]");
	if (row && row !== item.e) {
		const words = wordsOf(row, own.length + 300), rest = tidy(words.replace(own, " "));
		if (words.length <= own.length + 300 && rest.length > 2) return rest;
	}
	for (let at = item.kind ? parentOf(item.e) : item.e, up = 0; at && at !== document.body && up < 8; at = parentOf(at), up++) {
		const words = wordsOf(at, own.length + 300);
		if (words.length > own.length + 300) break;
		if (lettersOf(words) === lettersOf(own)) continue;
		const rest = tidy(words.replace(own, " "));
		if (rest.length > 2) return rest;
	}
	for (const next of items.slice(k + 1, k + 6)) if (next.text && !next.e.contains(item.e) && !item.e.contains(next.e)) return next.text;
	return "";
}

/* --- Going through the page ------------------------------------------------------------- */

const cross = (a, b) => ({left: Math.max(a.left, b.left), top: Math.max(a.top, b.top), right: Math.min(a.right, b.right), bottom: Math.min(a.bottom, b.bottom)});
const some = r => r.right - r.left > 1 && r.bottom - r.top > 1;
const ticks = "input[type=checkbox],input[type=radio]";
const popups = "[role=listbox],[role=menu],[role=tooltip],[role=alertdialog],[role=dialog],dialog,[popover]";

function firstBox(root, limit = Infinity, visible = false) {
	const walk = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT);
	for (let e; limit-- > 0 && (e = walk.nextNode()); ) {
		const box = e.getBoundingClientRect();
		if (some(visible ? cross(box, view()) : box)) return box;
	}
	return null;
}

/* A dialog moved out of the window is closed. */
function modal() {
	let last = null;
	for (const e of deep("dialog:modal,[aria-modal=true]")) {
		if (!e.checkVisibility({visibilityProperty: true, opacityProperty: true})) continue;
		if (e.matches(":modal")) { last = e; continue; }
		const box = e.getBoundingClientRect();
		if (some(box) ? some(cross(box, view())) : firstBox(e, 50, true)) last = e;
	}
	return last;
}

/* Every element that can be acted on and every piece of text, in the order of the
 * page. `region` is what counts as seen. An item: {e, kind, box, where}, {text, box, where}
 * or {frame, box, clip}; `where`: 0 in view, 1 below, -1 above. */
function survey(region) {
	pruneShadows();
	const items = [], boss = modal();
	let line = null; // the text under way

	const place = (box, clip) => some(cross(box, clip)) ? 0 : box.top >= clip.bottom - 1 || (box.left >= clip.right - 1 && box.bottom > clip.top) ? 1 : -1;
	const flush = () => {
		const text = line && tidy(line.text);
		if (text) {
			if (line.kept) line.lines = line.text.replace(/[\u200b\u200e\u200f\u00ad\ufeff]/g, "").trimEnd().split("\n");
			const bare = tidy(line.bare);
			const range = document.createRange();
			range.selectNodeContents(line.first);
			const box = range.getBoundingClientRect();
			items.push({text, lines: line.lines, bare, e: line.first.parentElement, box, where: place(box, line.clip), inner: !bare});
		}
		line = null;
	};

	const go = (e, clip, inner, on, pointed) => {
		const tag = e.localName;
		if (tag === "script" || tag === "style" || tag === "noscript" || tag === "template" || tag === "head" || tag === "br") {
			if (tag === "br" && line) line.text += "\n";
			return;
		}
		const style = getComputedStyle(e);
		if (style.display === "none" || style.contentVisibility === "hidden") {
			if (!on) return;
			/* Pages hide the field for a file behind a button of their own. */
			for (const file of e.matches("input[type=file]") ? [e] : e.querySelectorAll("input[type=file]")) items.push({e: file, kind: "file", box: e.getBoundingClientRect(), where: 0, hidden: true});
			/* And a tick box behind a drawn one, which is its label. */
			for (const box of e.matches(ticks) ? [e] : e.querySelectorAll(ticks)) add(box, kindOf(box), clip);
			return;
		}
		const tick = tag === "input" && /^(checkbox|radio|file)$/.test(e.type);
		if (style.opacity === "0" && !tick) {
			if (!on) return;
			/* Nothing of it is seen, but a tick box may lie under a drawn one. */
			for (const box of e.querySelectorAll(ticks + ",input[type=file]")) add(box, kindOf(box), clip);
			/* Or a field over a drawn one: it is there if the pointer meets it. */
			for (const box of e.matches("input,select,textarea") ? [e] : e.querySelectorAll("input,select,textarea")) if (!box.matches("[type=checkbox],[type=radio],[type=file]")) {
				const r = box.getBoundingClientRect(), s = getComputedStyle(box);
				if (!kindOf(box) || !some(r) || s.visibility !== "visible" || s.pointerEvents === "none") continue;
				const at = elementAt((r.left + r.right) / 2, (r.top + r.bottom) / 2);
				if (at ? holds(box, at) : !some(cross(r, view()))) add(box, kindOf(box), clip);
			}
			return;
		}
		if (boss && !on) on = e === boss || (e.matches(popups) && !e.contains(boss));
		if (style.position === "fixed") clip = region;
		const block = !style.display.startsWith("inline") && style.display !== "contents";
		if (block && tag !== "td" && tag !== "th") flush();
		else if (line && (tag === "td" || tag === "th")) line.text += " | ";
		if (tag === "iframe" || tag === "frame") {
			const box = e.getBoundingClientRect();
			if (on && some(box) && style.visibility === "visible") items.push({frame: browser.runtime.getFrameId(e), box, clip: cross(box, clip), where: place(box, clip), title: attribute(e, "title")});
			return;
		}
		const kind = kindOf(e), seen = style.visibility === "visible";
		let mine = -1;
		if (kind && on && (seen || tick)) {
			mine = items.length;
			if (!add(e, kind, clip)) mine = -1;
		}
		if (tag === "img" || tag === "svg" || tag === "canvas") {
			if (on && seen && tag === "canvas") { const box = e.getBoundingClientRect(); if (box.width > 100 && box.height > 60) items.push({e, canvas: true, box, where: place(box, clip)}); }
			/* A picture with the hand as its cursor is a button, if nothing around it is. */
			if (on && seen && tag !== "canvas" && !kind && !inner && !pointed && style.cursor === "pointer" && !closest(e, "label")) {
				const box = e.getBoundingClientRect();
				if (some(box) && box.height < 400) { flush(); items.push({e, kind: "button", box, where: place(box, clip), guessed: true}); }
			}
			return;
		}
		if (on && seen && !kind && tag === "table" && e.rows.length > 2) {
			const box = e.getBoundingClientRect();
			items.push({e, table: true, box, where: place(box, clip)});
		}
		if (tag === "select" || tag === "textarea" || tag === "input") return;
		/* What has the hand as its cursor and nothing in it that can be pressed is pressed itself. */
		const hand = style.cursor === "pointer";
		const press = hand && !pointed && !inner && mine < 0 && on && seen && !kind && tag !== "label" && !closest(e, "label");
		const from = items.length;
		if (style.overflowX !== "visible" || style.overflowY !== "visible") if (e !== document.documentElement && e !== document.body) clip = cross(clip, e.getBoundingClientRect());
		const shadow = shadowOf(e);
		if (shadow) watch(shadow);
		const slotted = tag === "slot" ? e.assignedNodes() : null;
		for (const child of shadow ? shadow.childNodes : slotted && slotted.length ? slotted : e.childNodes) {
			if (child.nodeType === 1) go(child, clip, inner || mine >= 0, on, hand);
			else if (child.nodeType === 3 && on && seen && /\S/.test(child.data)) {
				if (!line) line = {text: "", bare: "", first: child, clip};
				if (style.whiteSpaceCollapse !== "collapse" && child.data.includes("\n")) line.kept = true; // as in <pre>
				line.text += child.data;
				if (!inner && mine < 0) line.bare += child.data; // what is no name of a button in it
			} else if (child.nodeType === 3 && line) {
				if (style.whiteSpaceCollapse === "collapse") line.text += " ";
				else { line.text += child.data; line.kept ||= child.data.includes("\n"); }
			}
		}
		if (press && !items.slice(from).some(i => i.kind)) {
			flush();
			const box = e.getBoundingClientRect();
			if (some(box) && box.height < 400) items.splice(from, 0, {e, kind: "button", box, where: place(box, clip), guessed: true});
		}
		if (block && tag !== "td" && tag !== "th") flush();
	};
	const add = (e, kind, clip) => {
		let box = e.getBoundingClientRect();
		if (!some(box) || (e.matches(ticks + ",input[type=file]") && getComputedStyle(e).opacity === "0")) {
			for (const label of e.labels || []) {
				const rect = label.getBoundingClientRect();
				if (some(rect)) { box = rect; break; }
			}
			if (!some(box)) {
				/* A link around a picture that hangs out of it. */
				if (e.localName === "input" || !(box = firstBox(e))) return false;
			}
		}
		items.push({e, kind, box, where: place(box, clip)});
		return true;
	};
	if (document.documentElement) go(document.documentElement, region, false, !boss, false);
	flush();
	return {items, boss};
}

async function number(elements) {
	const fresh = elements.filter(e => !numbers.has(e));
	if (fresh.length) {
		let next = await browser.runtime.sendMessage({take: fresh.length});
		for (const e of fresh) { numbers.set(e, next); known.set(next++, new WeakRef(e)); }
		if (known.size > 4000) for (const [n, ref] of known) if (!ref.deref()) { known.delete(n); called.delete(n); }
	}
}

/* A page can take an element for something else than it was: the rows of a list that shows only those in view. What it was
 * called when the number was told, and the row it stood in, say whether it is still the same. */
function rowOf(e) {
	let row = parentOf(e) && closest(parentOf(e), "tr,li,article,[role=row],[role=listitem],[role=article],[role=option]");
	/* Or whatever has more of its kind beside it. */
	for (let at = parentOf(e), up = 0; !row && at && up < 5; at = parentOf(at), up++) {
		const beside = at.parentElement?.children || [];
		if (beside.length > 1 && beside.length < 2000 && !/^(a|button|input|p|span|label|td)$/.test(at.localName)) {
			for (const b of beside) if (b !== at && b.localName === at.localName && b.className === at.className) { row = at; break; }
		}
	}
	return row ? tidy(row.textContent).slice(0, 400) : "";
}
let acted = new WeakSet(); // what the agent did something with: such a one may call itself something else by that
const asTold = (e, name = nameOf(e, kindOf(e))) => ({name, row: rowOf(e), link: e.localName === "a" ? e.origin + e.pathname : ""});
function alike(a, b) {
	const x = new Set(lettersOf(a).split(" ")), y = new Set(lettersOf(b).split(" ")), both = [...x].filter(w => y.has(w)).length;
	return both * 2 >= x.size + y.size - both;
}
function meant(n) {
	const e = find(n), was = called.get(n);
	if (!was) return e;
	const now = asTold(e), field = isField(e) || e.isContentEditable || e.localName === "select" || e.getAttribute("role") === "combobox";
	/* A button that counts is the same with another number. */
	const uncounted = s => lettersOf(s.replace(/[\d.,]+/g, ""));
	called.set(n, now);
	if (field && (e.id || e.name)) return e;
	const same = was.name === now.name ? !was.row || alike(was.row, now.row) : was.row ? alike(was.row, now.row) : acted.has(e) || uncounted(was.name) === uncounted(now.name) || alike(was.name, now.name);
	if (same && (was.link === now.link || acted.has(e))) { acted.add(e); return e; }
	throw new Error(`nothing was done: the page has made something else of ${n}. It was ${quote(was.name, 60)}${was.row && was.row !== was.name ? " in " + quote(was.row, 100) : ""} and is ${quote(now.name, 60)}${now.row && now.row !== now.name ? " in " + quote(now.row, 100) : ""} now`);
}

const view = () => ({left: 0, top: 0, right: innerWidth, bottom: innerHeight});

/* A part in thousandths of what is seen; it may reach below. */
function regionOf(part, clip) {
	const all = view();
	if (!part) return clip ? cross(clip, all) : all;
	return {left: part[0] * innerWidth / 1000, top: part[1] * innerHeight / 1000, right: (part[0] + part[2]) * innerWidth / 1000, bottom: (part[1] + part[3]) * innerHeight / 1000};
}

const alerts = "[role=alert],[role=status],[role=alertdialog],[aria-live=polite],[aria-live=assertive],output";
/* What an alert says is told whole if it is short; a list of results or a chat that tells of what is new in it is like the rest of the page. */
function alertOf(e, isLong = new Map()) {
	const root = closest(e, alerts);
	if (!root || root.matches("[role=alert],[role=alertdialog]")) return root;
	if (!isLong.has(root)) isLong.set(root, wordsOf(root, 260).length > 240);
	return isLong.get(root) ? null : root;
}
const say = (item, more) => `${numbers.get(item.e)} ${item.kind} ${quote(item.name, nameMost)}${item.place ? " in " + quote(item.place, item.found ? 200 : 60) : ""} ${stateOf(item.e, item.kind)}${item.hidden ? " (hidden; give it the file)" : ""}${more || ""}`.replace(/ +/g, " ").trim();

function howMany(items) {
	const count = {};
	for (const i of items) if (i.kind) { const k = /^(link|button)$/.test(i.kind) ? i.kind : /^(textbox|combobox|number|password|choice|file|editor|slider|date|checkbox|radio|switch)$/.test(i.kind) ? "field" : "other"; count[k] = (count[k] || 0) + 1; }
	return ["field", "button", "link", "other"].filter(k => count[k]).map(k => `${count[k]} ${k}${count[k] > 1 && k !== "other" ? "s" : ""}`).join(", ");
}

/* The page as lines. Those of frames are filled in by back.js, where {frame} stands. */
async function list({part, find, clip, frames, fresh: after, preview}, scan) {
	const region = regionOf(part, clip);
	const {items, boss} = scan(region);
	const actual = items.filter(i => i.kind && !(i.kind === "option" && closest(i.e, "select")));
	const counts = new Map();
	for (const i of actual) { i.name = nameOf(i.e, i.kind); const key = i.kind + "\n" + i.name; counts.set(key, (counts.get(key) || 0) + 1); }

	const lines = [], links = [], came = [];
	const words = find ? tidy(find).toLowerCase().split(" ") : null;
	const place = i => { if (counts.get(i.kind + "\n" + i.name) > 1 || !i.name) i.place = placeOf(i.e, i.name); };
	const describe = i => {
		if (i.kind) return say(i);
		if (i.canvas) return `drawing ${quote(attribute(i.e, "aria-label"), nameMost)}: only a picture shows what is on it`;
		if (i.table) {
			const head = i.e.tHead?.rows[0] || i.e.rows[0];
			return `table ${quote(tidy(i.e.caption?.textContent) || attribute(i.e, "aria-label"), nameMost)} ${i.e.rows.length} rows: ${cut([...head.cells].map(c => wordsOf(c, 60)).join(" | "), 160)}`;
		}
		return i.line;
	};
	/* Searching must not hide a modal or turn a partial result into a unique match. */
	let incomplete = false, whole = false;
	if (boss) lines.push(`dialog ${quote(byIds(boss, "aria-labelledby") || attribute(boss, "aria-label") || "", nameMost)}, in front of everything else:`);
	if (words) {
		const hits = [], all = s => { const lower = s.toLowerCase(); return words.every(w => lower.includes(w)); };
		const found = (i, k) => { i.found = true; i.place = besideOf(items, i, k); hits.push(i); };
		for (const [k, i] of items.entries()) {
			if (hits.length >= foundMost) { incomplete = true; break; }
			if (i.frame !== undefined) { hits.push(i); continue; }
			if (i.kind) {
				if (i.name !== undefined && all(`${i.kind} ${i.name} ${placeOf(i.e, i.name)} ${valueOf(i.e, i.kind)}`)) found(i, k);
			} else if (i.text && !i.inner && all(i.text)) {
				/* What can be pressed in it comes first, and may have said it all. */
				const within = [], around = closest(i.e, "tr") || i.e;
				for (let j = k - 1; j >= 0 && within.length < 4 && items[j].kind && around.contains(items[j].e); j--) if (items[j].name !== undefined) within.unshift(j);
				for (const j of within) if (!items[j].found) found(items[j], j);
				const letters = lettersOf(i.text);
				if (within.some(j => { const said = lettersOf(`${items[j].name} ${items[j].place}`); return letters.split(" ").every(w => said.includes(w)); })) continue;
				const at = i.text.toLowerCase().indexOf(words[0]);
				i.line = "text " + quote((at > 120 ? "…" : "") + i.text.slice(Math.max(0, at - 120), at + 200), 330);
				if (i.text.length < 100) { const beside = besideOf(items, i, k); if (beside) i.line += " in " + quote(beside, 200); }
				hits.push(i);
			}
		}
		await number(hits.filter(i => i.kind).map(i => i.e));
		if (!preview) for (const i of hits) if (i.kind) called.set(numbers.get(i.e), asTold(i.e, i.name));
		for (const i of hits) {
			if (i.frame !== undefined) lines.push({frame: i.frame, title: i.title, clip: null});
			else lines.push(describe(i) + (i.where > 0 ? " (further down)" : i.where < 0 ? " (further up)" : ""));
			if (i.kind === "link") links.push(i.e.href);
		}
		if (incomplete) lines.push("(and more: ask with more words)");
	} else {
		/* Besides what can be acted on: headings, what an alert or a dialog says. */
		const told = new Set(), isLong = new Map();
		const shown = items.filter(i => {
			if (i.kind) return i.name !== undefined;
			if (i.canvas || i.table || i.frame !== undefined) return true;
			if (i.inner) return false;
			const heading = closest(i.e, "h1,h2,h3,h4,h5,h6,[role=heading],legend,caption"), alert = heading ? null : alertOf(i.e, isLong);
			const dialog = heading || alert ? null : closest(i.e, "dialog,[role=dialog],[role=alertdialog]");
			const root = heading || alert;
			if (root) {
				if (told.has(root) || (heading && heading.localName === "caption")) return false;
				told.add(root);
				const text = wordsOf(root, 300);
				i.line = (heading ? "heading " : "notice ") + quote(text, heading ? 100 : 240);
				return text !== "" && !(heading && closest(heading, "a,button,summary"));
			}
			if (!dialog || closest(i.e, "label")?.control) return false;
			i.line = "text " + quote(i.bare, 240);
			return true;
		});
		const at = w => shown.filter(i => i.where === w);
		const real = shown.filter(i => i.frame === undefined);
		whole = !part && !clip && real.length <= wholeMost;
		let here = at(0), left = 0;
		if (here.length > viewMost) { left = here.length - viewMost; here = here.slice(0, viewMost); }
		const down = at(1), up = at(-1);
		incomplete = left > 0 || (!whole && down.length + up.length > 0);
		const listed = whole ? [...here, ...down, ...up] : here;
		for (const i of listed) if (i.kind) place(i);
		await number(listed.filter(i => i.kind).map(i => i.e));
		/* Behind a step only the lines that changed are told: a button that says the same in another row is not among them. */
		if (!preview) for (const i of listed) if (i.kind) {
			const n = numbers.get(i.e), was = called.get(n), now = asTold(i.e, i.name);
			if (!(after && was && was.name === now.name && was.row && !alike(was.row, now.row))) called.set(n, now);
		}
		const put = group => { for (const i of group) {
			if (i.frame !== undefined && i.where) lines.push({frame: i.frame, title: i.title, clip: null});
			else if (i.frame !== undefined) lines.push({frame: i.frame, title: i.title, clip: {left: i.clip.left - i.box.left, top: i.clip.top - i.box.top, right: i.clip.right - i.box.left, bottom: i.clip.bottom - i.box.top}});
			else {
				lines.push(describe(i));
				if (after && touched.size < 400 && !isAmong(i.e, touched)) came.push(lines.at(-1));
			}
			if (i.kind === "link") links.push(i.e.href);
		} };
		put(here);
		if (left) lines.push(`(${left} more lines in view: ask with find, or for a part)`);
		const page = pageHeight();
		const screens = clip ? 0 : Math.ceil((page - scrollY - region.bottom) / innerHeight);
		const headings = group => { const h = group.filter(i => i.line && i.line.startsWith("heading")).map(i => i.line.slice(8)); return h.length ? ", under " + h.slice(0, 6).join(", ") + (h.length > 6 ? ` and ${h.length - 6} more headings` : "") : ""; };
		if (whole) {
			if (down.length) { lines.push("(further down:)"); put(down); }
			if (up.length) { lines.push("(further up:)"); put(up); }
			if (screens > 1 && !down.length) lines.push(`(further down, ${screens} screens: only text; show "text" gives it)`);
		} else {
			if (down.length) lines.push(`(further down${screens > 0 ? `, ${screens} screen${screens > 1 ? "s" : ""}` : ""}: ${howMany(down) || "text"}${headings(down)})`);
			if (up.length) lines.push(`(further up: ${howMany(up) || "text"}${headings(up)})`);
		}
	}
	return {lines, links, came, modal: !!boss, incomplete, whole, ...find ? {below: below(), grows: grows(scan)} : {}};
}

/* The text of the page from where it is looked at. */
function text({part, find, from = 0}, scan = survey) {
	const {items} = scan(regionOf(part));
	let texts = items.filter(i => i.text).flatMap(i => i.lines ? i.lines.map(text => ({text, where: i.where})) : i);
	if (find) {
		const words = tidy(find).toLowerCase().split(" ");
		const hit = texts.map(i => { const lower = i.text.toLowerCase(); return words.every(w => lower.includes(w)); });
		texts = texts.filter((_, k) => hit[k - 1] || hit[k] || hit[k + 1]);
	} else if (part) texts = texts.filter(i => i.where === 0);
	else texts = [...texts.filter(i => i.where >= 0), ...texts.filter(i => i.where < 0)];
	let length = 0, out = "", more = "";
	for (const i of texts) {
		const end = length + i.text.length + 1;
		if (end > from && length < from + textMost)
			out += (i.text + "\n").slice(Math.max(0, from - length), from + textMost - length);
		length = end;
	}
	if (from + textMost < length) {
		const end = out.lastIndexOf("\n") + 1;
		if (end > textMost / 2) out = out.slice(0, end);
		more = `the text goes on, ${length - from - out.length} letters more: the same with "from": ${from + out.length}`;
	}
	return {text: out, more, ...find ? {below: below(), grows: grows(scan)} : {}};
}

/* Whether the page looks as if somebody is logged in, or could be. */
function who() {
	let account = false, stranger = false;
	for (const e of deep("a,button,[role=button],[role=menuitem],[aria-label],img[alt],form[action]")) {
		const words = (attribute(e, "aria-label") || e.alt || e.title || (e.childElementCount < 4 ? tidy(e.textContent) : "")).slice(0, 60), to = e.getAttribute("href") || e.getAttribute("action") || "";
		if (/\b(sign|log) ?(out|off)\b|^(my )?account\b|\bavatar\b|^(your|my) (profile|orders|account)|^inbox\b/i.test(words) || /(sign|log)[-_]?(out|off)\b/i.test(to)) account = true;
		else if (/^(sign|log) ?(in|on)\b|^(sign up|register|create (an )?account)\b/i.test(words)) stranger = true;
		if (account) break;
	}
	return {account: account || deep("input[type=password]").some(e => e.value), stranger};
}

/* --- What changes ------------------------------------------------------------------------------ */

let lastChange = 0, changes = 0, everChanged = 0;
let seen = 0;             // changes of any kind
let touched = new Set();  // elements whose text is new since the page was last looked at
let restless = new WeakMap(); // node -> how often it changed since something was done, and in which run
let run = 0;
let expected = null, heard = null;

/* While a page shows a dialog of its own (alert, confirm, prompt) it answers, but its
 * timers stand still. In a tab that is not in front they are only slow. */
let probe = 0;
function frozen() {
	if (document.visibilityState !== "visible") return false;
	if (!probe) { probe = performance.now(); setTimeout(() => { probe = 0; }, 0); }
	return performance.now() - probe > 1;
}

/* The preview of a print is such a dialog as well, and only this tells. */
let printed = 0;
function printing() {
	if (printed && !frozen() && performance.now() - printed > 200) printed = 0;
	return printed > 0;
}

const timesOf = node => { const r = restless.get(node); return r && (r.run === run || r.times > 3) ? r.times : 0; };

/* A list that is made anew all the time leaves many behind that are gone again. */
function touch(e) {
	if (touched.size >= 400) for (const t of touched) if (!t.isConnected) touched.delete(t);
	if (touched.size < 400) touched.add(e);
}

const watcher = new MutationObserver(records => {
	let real = false;
	seen += records.length;
	const again = new Set();
	for (const r of records) {
		const e = r.type === "characterData" ? r.target.parentElement : r.target;
		if (!e) continue;
		/* A clock, a spinner and a list that is made anew change the same thing again and
		 * again. What only grows, an answer that is being written, is no such thing. */
		if (r.type !== "childList" || r.removedNodes.length) {
			again.add(r.target);
			if (timesOf(r.target) > 3) continue;
		}
		real = true;
		if (r.type === "childList") { for (const n of r.addedNodes) touch(n.nodeType === 1 ? n : e); }
		else if (r.type === "characterData") touch(e);
		else if (r.type === "attributes" && /^(class|style|hidden|open|aria-hidden)$/.test(r.attributeName)) touch(e);
	}
	for (const node of again) restless.set(node, {times: timesOf(node) + 1, run});
	if (real) { changes++; everChanged++; lastChange = performance.now(); }
});

/* The page is watched while somebody asks about it, and else costs nothing. */
let ears = null; // stops the listeners
let resized = 0;                // when its size changed last
let hearing = false;            // of its size and of what scrolls it is told from the first look on
const scrolls = new WeakMap();  // what scrolls -> when it last did
const scrolling = new WeakSet(); // the shadows that tell of it
const watching = {subtree: true, childList: true, attributes: true, characterData: true};
function watch(shadow) {
	if (shadows.has(shadow)) return;
	shadows.add(shadow);
	watcher.observe(shadow, watching);
	if (!scrolling.has(shadow)) { scrolling.add(shadow); shadow.addEventListener("scroll", onScroll, {capture: true, passive: true}); }
}
function pruneShadows() {
	for (const shadow of shadows) if (!shadow.host.isConnected) shadows.delete(shadow);
}
function watchAll(root = document) {
	if (root === document) pruneShadows();
	for (const e of root.querySelectorAll("*")) { const shadow = shadowOf(e); if (shadow) { watch(shadow); watchAll(shadow); } }
}
function wake() {
	if (ears) return;
	ears = new AbortController();
	const {signal} = ears;
	watcher.observe(document, watching);
	watchAll();
	if (!hearing) {
		hearing = true;
		addEventListener("scroll", onScroll, {capture: true, passive: true});
		addEventListener("resize", () => { resized = Date.now(); }, {passive: true});
	}
	addEventListener("mousemove", event => { if (event.isTrusted) { hovered = event.composedPath()[0]; came = {x: event.clientX, y: event.clientY}; } }, {capture: true, passive: true, signal});
	addEventListener("beforeprint", () => { printed = performance.now(); }, {signal});
	addEventListener("click", onFileAsked, {capture: true, signal});
	for (const type of ["mousedown", "click", "dblclick", "contextmenu"]) addEventListener(type, onPress, {capture: true, signal});
}
function sleep() {
	globalThis.twInspect?.stop();
	ears?.abort();
	ears = null;
	watcher.disconnect();
	touched = new Set();
	restless = new WeakMap();
	shadows.clear();
	expected = heard = seekIn = hovered = null;
	disarm();
	return true;
}

const pageHeight = () => Math.max(document.documentElement?.scrollHeight || 0, document.body?.scrollHeight || 0);
const below = () => pageHeight() - scrollY - innerHeight > 2;
/* Whether more comes as one scrolls: it has before, or what stands at the end says so. */
let scrolledAt = 0, grew = false, scrollVersion = 0;
const onScroll = event => { scrollVersion++; scrolls.set(event.target, Date.now()); const height = pageHeight(); if (scrolledAt && height > scrolledAt + innerHeight / 4) grew = true; scrolledAt = height; };
function grows(scan = survey) {
	if (grew || document.querySelector("[role=feed],[aria-busy=true]")) return true;
	const last = scan(view()).items.filter(i => i.text && i.where > 0).slice(-4);
	return last.some(i => /\b(loading|(load|show|see|view) more|more results)\b/i.test(i.text) && i.text.length < 60);
}

/* A number at the end of what is looked for is a whole one: "post 4" is not in "post 45". */
function says(hay, wanted) {
	hay = hay.toLowerCase();
	for (let at = hay.indexOf(wanted); at >= 0; at = hay.indexOf(wanted, at + 1))
		if (!(/\d$/.test(wanted) && /\d/.test(hay[at + wanted.length] || "")) && !(/^\d/.test(wanted) && /\d/.test(hay[at - 1] || ""))) return true;
	return false;
}
function placeWith(text) {
	const wanted = tidy(text).toLowerCase();
	return survey({left: -1e9, top: -1e9, right: 1e9, bottom: 1e9}).items.find(i => says(i.text ||
		(i.kind ? `${valueOf(i.e, i.kind)} ${attribute(i.e, "aria-label")} ${attribute(i.e, "placeholder")} ${i.kind === "button" && i.e.value || ""}` : ""), wanted));
}

const isAmong = (e, all) => { for (let o = e; o; o = parentOf(o)) if (all.has(o)) return true; return false; };

/* The text that came since the last look, without what a line of the list says: `whole` if that has all of the page. What
 * came where nobody looks is told too, as an error above the button that was pressed is, but not much of it. */
function fresh(whole, scan) {
	const out = new Map(), isLong = new Map(), mostHere = 25, mostAway = 6;
	let letters = 0, here = 0, away = 0, more = touched.size >= 400;
	const all = new Set([...touched].filter(e => e.isConnected));
	touched = new Set();
	if (!all.size) return [];
	for (const i of scan(view()).items) {
		if (!i.text || i.inner || i.e.isContentEditable || !isAmong(i.e, all)) continue;
		const heading = closest(i.e, "h1,h2,h3,h4,h5,h6,[role=heading]"), alert = heading ? null : alertOf(i.e, isLong);
		if ((heading || alert || closest(i.e, "dialog,[role=dialog]")) && (whole || i.where === 0)) continue;
		/* A page that grows as one scrolls has more below all the time. */
		if (i.where > 0 && !whole && !alert) continue;
		const t = quote(alert ? wordsOf(alert, 300) : i.bare, 240), k = `${heading ? "heading" : alert ? "notice" : "text"} ${t}`;
		if (out.has(k)) continue;
		if (letters > 1500 || (i.where ? away >= mostAway : here >= mostHere)) { more = true; continue; }
		if (i.where) away++; else here++;
		out.set(k, i.where);
		letters += t.length;
	}
	return [...[...out].map(([t, where]) => t + (where > 0 ? " (further down)" : where < 0 ? " (further up)" : "")), ...more ? ["(and more that is new: look again)"] : []];
}

/* Whether what was pressed is what was meant: the page itself says where it landed. */
const onPress = event => {
	if (!event.isTrusted || !expected) return;
	const at = event.composedPath()[0];
	if (heard !== true) heard = isIt(at) || describeShort(at);
};
/* What is in a closed shadow is only seen as the element that has it. */
const isIt = at => holds(expected, at) || (shadowOf(at) && holds(at, expected)) || (at.closest?.("label")?.control === expected) || expected.contains?.(at);
/* The same before anything is pressed, when only the pointer has come: true, or what lies there. */
let hovered = null, aimed = null, came = null; // where the pointer was last
async function under() {
	/* On a busy computer it takes its time. One that is there already does not come again. */
	const isThere = came && aimed && Math.hypot(came.x - aimed.x, came.y - aimed.y) < 2;
	for (const until = performance.now() + (isThere ? 60 : 500); !hovered && performance.now() < until;) await wait(4);
	/* What the page does about the pointer it does at once: something may lie there now. */
	const now = hovered && aimed && elementAt(aimed.x, aimed.y);
	return !hovered || !expected || (!!isIt(hovered) || describeShort(hovered)) && (!now || !!isIt(now) || describeShort(now));
}

/* A button that asks for a file with a window of Firefox's: that would stand there, and nobody be told. While the agent does
 * something it is not opened, and the field is told instead. */
let doing = 0; // until when what comes in is the agent's: for a step, and no longer than one can last
let armed = 0, wants = null, wantedLast = null; // the last is kept, as nobody else may have it
const onFileAsked = event => { const e = event.composedPath()[0]; if (armed && e.localName === "input" && e.type === "file") { event.preventDefault(); wants = e; } };
/* Such a field need not be on the page: then only its own click() tells. */
function arm() {
	clearTimeout(armed);
	const page = window.wrappedJSObject, its = page.HTMLInputElement.prototype;
	if (!armed) for (const name of ["click", "showPicker"]) {
		const was = name === "click" ? page.HTMLElement.prototype.click : its.showPicker;
		if (was) Object.defineProperty(its, name, {configurable: true, writable: true, value: exportFunction(function() { if (this.type === "file") wants = this; else was.call(this); }, window)});
		if (name === "showPicker") shown = was;
	}
	armed = setTimeout(disarm, 3000);
	wants = null;
}
let shown = null;
function disarm() {
	if (!armed) return;
	clearTimeout(armed);
	armed = 0;
	const its = window.wrappedJSObject.HTMLInputElement.prototype;
	delete its.click;
	if (shown) Object.defineProperty(its, "showPicker", {configurable: true, writable: true, value: shown});
}
async function wanted() {
	if (!wants) return undefined;
	const e = wantedLast = wants;
	wants = null;
	await number([e]);
	return numbers.get(e);
}

function describeShort(e) {
	for (let at = e; at; at = parentOf(at)) { const kind = kindOf(at); if (kind) return `${kind} ${quote(nameOf(at, kind), 60)}`; }
	const dialog = closest(e, popups);
	if (dialog) return `dialog ${quote(attribute(dialog, "aria-label") || byIds(dialog, "aria-labelledby") || wordsOf(dialog, 80), 60)}`;
	return quote(wordsOf(e, 80), 60) === '""' ? `a ${e.localName} without words` : `${quote(wordsOf(e, 80), 60)}`;
}

/* --- What a button is for ------------------------------------------------------------------------- */

const toField = /^(to|cc|bcc|recipients?|send to|invite|people|add people|share with|to recipients?)\b/i;

/* The form or dialog something is in. */
function formOf(e) {
	const form = closest(e, "form,dialog,[role=dialog],[role=alertdialog],[role=form]");
	if (form) return form;
	for (let at = parentOf(e), up = 0; at && at !== document.body && up < 12; at = parentOf(at), up++) if (at.querySelector("textarea,[contenteditable=''],[contenteditable=true],input:not([type=hidden])")) return at;
	return null;
}

function pressOf(e, kind) {
	const form = formOf(e), to = new Set();
	let wrote = false, text = false, change = false;
	for (const f of form ? form.querySelectorAll("input,textarea,[contenteditable=''],[contenteditable=true],[role=combobox],[role=textbox]") : []) {
		const editor = f.isContentEditable, name = nameOf(f, editor ? "editor" : kindOf(f));
		if (f.type === "password" && f.value && (f.autocomplete === "new-password" || /new|repeat|confirm|again/i.test(name + " " + f.name))) change = true;
		if (toField.test(name) || toField.test(f.name || "") && f.type !== "hidden") {
			wrote = wrote || written.has(f);
			if (f.value) f.value.split(/[;,]/).forEach(v => tidy(v) && to.add(tidy(v)));
			const around = closest(f, "tr,[role=group],[role=list],[class*=recipient]") || f.parentElement;
			for (const chip of around.querySelectorAll("[email],[data-email],[data-hovercard-id*='@'],[data-recipient],[role=option],[role=listitem]"))
				if (chip.checkVisibility() && !closest(chip, "[role=listbox]")) { const mail = attribute(chip, "email") || attribute(chip, "data-email") || attribute(chip, "data-hovercard-id") || attribute(chip, "data-recipient"); to.add(tidy(wordsOf(chip, 80) + (mail ? ` <${mail}>` : ""))); }
		} else if ((editor || f.localName === "textarea") && tidy(editor ? f.innerText : f.value)) text = true;
	}
	/* What it costs may stand beside a button that is in no form. */
	let sum = "";
	for (let at = parentOf(e), up = 0; !form && at && up < 8 && !sum; at = parentOf(at), up++) { const words = wordsOf(at, 1500); if (/total|amount|to pay/i.test(words) && /\d/.test(words)) sum = words.slice(0, 1500); }
	return {sum, name: nameOf(e, kind), near: form ? wordsOf(form, 1500).slice(0, 1500) : "", to: [...to].join("\n"), wrote, text, change, link: leadsTo(e), address: location.href};
}

/* Where a link goes, if it goes anywhere and is no button that only looks like one. */
function leadsTo(e) {
	const a = closest(e, "a[href],area[href]"), bare = s => s.replace(/#.*/, "");
	return a && /^(https?|mailto):/.test(a.href) && bare(a.href) !== bare(location.href) ? a.href : "";
}

/* What the key Return would do with the cursor where it is. */
function enter({modified, access}) {
	const e = deepActive();
	leave(e);
	/* A letter that a page has given to a button, with alt. */
	if (access) { const b = [...document.querySelectorAll("[accesskey]")].find(b => attribute(b, "accesskey").toLowerCase().split(" ").includes(access)); return b ? pressOf(b, kindOf(b)) : null; }
	if (!e) return null;
	const many = e.localName === "textarea" || e.isContentEditable;
	if (e.localName === "button" || e.localName === "a" || e.getAttribute("role") === "button" || (e.localName === "input" && /^(submit|button|image)$/.test(e.type))) return pressOf(e, kindOf(e));
	const form = closest(e, "form");
	const button = form && !many && [...form.elements].find(b => b.type === "submit" || b.type === "image");
	if (button) return pressOf(button, "button");
	const near = formOf(e);
	const send = near && [...near.querySelectorAll("button,[role=button],input[type=submit]")].find(b => /^(send|post|comment|reply|publish|submit|pay|share|tweet)\b/i.test(nameOf(b, "button")));
	const name = nameOf(e, "editor");
	/* A field for a message with others beside it is a form's, where Return begins a line. */
	const chat = /^(message|write a message|send a message|chat)\b/i.test(name) || (/^(type|write|enter|send|say) (a |an |your |some)?(message|reply|chat|thing)|^type here\b/i.test(name) &&
		!(near && [...near.querySelectorAll("input:not([type=hidden]),textarea,select")].some(f => f !== e && f.checkVisibility() && !/^(submit|button|image|file|checkbox|search)$/.test(f.type))));
	if (send && (modified || !many || chat || /^reply\b/i.test(name) || !tidy(attribute(e, "aria-multiline")))) return pressOf(send, "button");
	if (many && !modified && chat) return {...pressOf(e, "editor"), name: "Send", text: true};
	return null;
}

/* --- Doing ------------------------------------------------------------------------------------------- */

const wait = ms => new Promise(done => setTimeout(done, ms));
/* After what the page does at once. A timer in a tab that is not in front takes a second. */
const soon = () => new Promise(done => { const c = new MessageChannel(); c.port1.onmessage = done; c.port2.postMessage(0); });

function find(n) {
	const e = known.get(n)?.deref();
	/* A field for a file may be on no page. */
	if (!e || (!e.isConnected && e.type !== "file")) throw new Error(`${n} is gone`);
	return e;
}
const label = (n, e) => `${n} (${describeShort(e)})`;

function elementAt(x, y) {
	let e = document.elementFromPoint(x, y);
	while (e && shadowOf(e)) { const inner = shadowOf(e).elementFromPoint(x, y); if (!inner || inner === e) break; e = inner; }
	return e;
}

/* A point of an element where a click reaches it. */
function pointOf(e) {
	let target = e;
	if (!some(e.getBoundingClientRect()) || (e.localName === "input" && getComputedStyle(e).opacity === "0")) target = [...(e.labels || [])].find(l => some(l.getBoundingClientRect())) || e;
	const boxes = [...target.getClientRects()].filter(some);
	if (!boxes.length) { const box = firstBox(target); if (box) boxes.push(box); }
	let hit = null, inside = false;
	for (const box of boxes.slice(0, 3)) {
		const b = cross(box, view());
		if (!some(b)) continue;
		inside = true;
		for (const [fx, fy] of [[.5, .5], [.25, .5], [.75, .5], [.5, .25], [.5, .75], [.1, .5]]) {
			const x = b.left + (b.right - b.left) * fx, y = b.top + (b.bottom - b.top) * fy, at = elementAt(x, y);
			if (!at) continue;
			const good = holds(target, at) || holds(e, at) || at.closest("label")?.control === e || (getComputedStyle(e).pointerEvents === "none" && holds(at, e));
			if (good) return {x, y, box: b};
			hit = hit || at;
		}
	}
	return {hit, inside};
}

const inWindow = (x, y) => ({x: (x + mozInnerScreenX) * devicePixelRatio, y: (y + mozInnerScreenY) * devicePixelRatio, screenX: x + mozInnerScreenX, screenY: y + mozInnerScreenY,
	ratio: devicePixelRatio, outerWidth: outerWidth * devicePixelRatio, outerHeight: outerHeight * devicePixelRatio});

/* A place in a picture stands for what was there: not when the page is another one, has another size, or what lies there was
 * scrolled. `since`: when the picture was taken. */
let looked = {at: 0, path: ""};
function stale(since, e) {
	if (!since) return "";
	if (performance.timeOrigin > since || (since >= looked.at && looked.path !== location.pathname)) return "the page is another one";
	if (resized > since) return "the page has another size";
	for (let at = e; at; at = parentOf(at)) if (scrolls.get(at) > since) return "what lies there was scrolled";
	return scrolls.get(document) > since ? "the page was scrolled" : "";
}

/* For the page that has a frame, so that a place in it comes into view: `x` and `y` are counted in the frame. */
async function bring({frame, x, y}) {
	const e = deep("iframe,frame").find(f => browser.runtime.getFrameId(f) === frame);
	if (!e) throw new Error("that frame is gone");
	const at = () => { const r = e.getBoundingClientRect(); return {x: r.left + e.clientLeft + x, y: r.top + e.clientTop + y}; };
	for (let p = parentOf(e); p; p = parentOf(p)) {
		const page = p === document.scrollingElement, s = getComputedStyle(p);
		if (!page && !/auto|scroll|hidden/.test(s.overflowY + s.overflowX)) continue;
		const box = page ? view() : cross(p.getBoundingClientRect(), {left: -1e9, top: -1e9, right: 1e9, bottom: 1e9}), to = at();
		p.scrollBy({left: to.x < box.left + 5 || to.x > box.right - 5 ? to.x - (box.left + box.right) / 2 : 0, top: to.y < box.top + 5 || to.y > box.bottom - 5 ? to.y - (box.top + box.bottom) / 2 : 0, behavior: "instant"});
	}
	await wait(30);
	return at();
}

/* Brings it into view and says where it is, what it is, and what it would do. */
async function where({n, x, y, aim, since}) {
	let e, point;
	if (n === undefined) {
		e = elementAt(x, y);
		const other = stale(since, e);
		if (other) throw new Error(`${other} since that picture: look again`);
		if (!e) throw new Error("there is nothing at that place");
		if (e.localName === "iframe" || e.localName === "frame") { const b = e.getBoundingClientRect(); return {frame: browser.runtime.getFrameId(e), x: x - b.left - e.clientLeft, y: y - b.top - e.clientTop}; }
		point = {x, y, box: e.getBoundingClientRect()};
		for (let at = e; at; at = parentOf(at)) if (kindOf(at)) { e = at; break; }
	} else {
		e = aim === undefined ? meant(n) : find(n);
		if (isDisabled(e)) throw new Error(`${label(n, e)} is disabled`);
		leave(e);
		const r = e.getBoundingClientRect(), v = view();
		point = pointOf(e);
		if (!point.box || r.bottom > v.bottom || r.top < v.top) {
			(some(r) ? e : (e.labels || [])[0] || e).scrollIntoView({block: "center", inline: "nearest", behavior: "instant"});
			await wait(30);
			point = pointOf(e);
			if (!point.box) { await wait(150); point = pointOf(e); }
		}
		if (!e.isConnected) throw new Error(`${n} is gone`);
		if (!point.box) throw new Error(point.hit ? `${label(n, e)} is covered by ${describeShort(point.hit)}` : `${label(n, e)} cannot be seen on the page`);
	}
	if (aim !== undefined) point = aimAt(n, e, aim);
	const kind = kindOf(e) || "";
	expected = n === undefined || aim !== undefined ? null : e;
	heard = hovered = null;
	aimed = point;
	return {...inWindow(point.x, point.y), inX: point.x, inY: point.y, at: inWindow(point.box.left, point.box.top), width: (point.box.right - point.box.left) * devicePixelRatio, height: (point.box.bottom - point.box.top) * devicePixelRatio,
		kind, editor: kind === "editor" || e.isContentEditable, field: isField(e), password: e.type === "password",
		scroll: [scrollX, scrollY], ...pressOf(e, kind), words: describeShort(e)};
}

/* --- Sliders and spin buttons of the page's own making: work.c turns them, by keys and the mouse. */

const dialNumber = (e, name) => { const v = parseFloat(attribute(e, name).replace(",", ".")); return isFinite(v) ? v : null; };
const upright = e => attribute(e, "aria-orientation") === "vertical";

function dial({n, focus}) {
	const e = find(n);
	if (focus) {
		(e.tabIndex >= 0 ? e : e.querySelector("input,[tabindex]") || e).focus({preventScroll: true});
		if (e.isContentEditable) getSelection().selectAllChildren(e);
	}
	const spin = roleOf(e) === "spinbutton";
	return {now: dialNumber(e, "aria-valuenow") ?? parseFloat(tidy(attribute(e, "aria-valuetext") || e.textContent).replace(",", ".")), min: dialNumber(e, "aria-valuemin") ?? (spin ? null : 0),
		max: dialNumber(e, "aria-valuemax") ?? (spin ? null : 100), spin, typed: e.isContentEditable, cursor: document.hasFocus() && holds(e, deepActive()), words: label(n, e)};
}

/* The place on the bar of a slider for a part of its range, or its handle for less than
 * nothing. What has the role may be the bar, or the handle on it. */
function aimAt(n, e, aim) {
	const length = r => upright(e) ? r.height : r.width, across = r => upright(e) ? r.width : r.height;
	const own = e.getBoundingClientRect();
	let bar = own, handle = false;
	if (length(own) < 3 * across(own)) for (let at = parentOf(e), up = 0; at && up < 5; at = parentOf(at), up++) {
		const r = at.getBoundingClientRect();
		if (length(r) >= 4 * length(own)) { bar = r; handle = true; break; }
	}
	const box = {left: own.left, top: own.top, right: own.right, bottom: own.bottom};
	if (aim < 0 && handle) return {x: (own.left + own.right) / 2, y: (own.top + own.bottom) / 2, box};
	if (aim < 0) { const d = dial({n}); aim = (d.now - d.min) / (d.max - d.min); }
	aim = Math.min(1, Math.max(0, aim));
	if (upright(e) || getComputedStyle(e).direction === "rtl") aim = 1 - aim;
	/* Along the bar at the height of the handle: what is around it may be higher. */
	const along = Math.min(length(bar) - 1, Math.max(1, aim * length(bar)));
	const x = upright(e) ? (own.left + own.right) / 2 : bar.left + along, y = upright(e) ? bar.top + along : (own.top + own.bottom) / 2;
	const at = elementAt(x, y);
	if (!at) throw new Error(`${label(n, e)} is not all in view`);
	return {x, y, box};
}

/* What a page hears when somebody writes: that the field has the cursor, a key, the text, and at the end that they went on. The
 * cursor itself stays where it is: it may be the owner's. A field that has opened a list is not left before something else is
 * done, as the list would close. */
let entered = null;
const event = (e, type, Kind, more) => e.dispatchEvent(new Kind(type, {composed: true, view: window, ...more}));
function enterField(e) {
	leave(e);
	if (entered === e) return;
	entered = e;
	if (deepActive() !== e) { event(e, "focus", FocusEvent, {}); event(e, "focusin", FocusEvent, {bubbles: true}); }
}
function leave(next) {
	const e = entered;
	if (!e || e === next) return;
	entered = null;
	if (e.isConnected && deepActive() !== e) { event(e, "blur", FocusEvent, {}); event(e, "focusout", FocusEvent, {bubbles: true}); }
}
const lastKey = text => { const key = [...String(text)].pop(); return {key: key ?? "Backspace", bubbles: true, cancelable: true}; };

/* After the page has come to rest: whether it kept what was written, and then the field is left. */
/* A field that makes something of what is written, and is empty again for the next. */
const tookIt = (e, value, now = touched) => [...now].some(t => t.isConnected && !holds(t, e) && lettersOf(t.textContent).includes(lettersOf(value)));
let put = null, puts = []; // the last field that was set, and to what; and all of the row
/* A page may also take it back a moment later: said when the row is done. */
function lost() {
	const bare = s => s.replace(/[^\p{L}\p{N}]/gu, "").toLowerCase(), last = new Map(puts.map(p => [p.e, p]));
	puts = [];
	return {lost: [...last.values()].filter(({e, value}) => e.isConnected && e.type !== "password" && e.value && value && bare(e.value) !== bare(value) && !bare(e.value).includes(bare(value)))
		.map(({n, e, value}) => `${label(n, e)} did not keep ${quote(value, 60)}: it says ${quote(e.value, 60)}`).join("; ")};
}
async function kept({n}) {
	const e = find(n), was = put?.e === e ? put.value : null, bare = s => s.replace(/[^\p{L}\p{N}]/gu, "").toLowerCase(), touchedNow = [...touched];
	const list = kindOf(e) === "combobox" || e.getAttribute("aria-expanded") === "true" || touchedNow.some(t => t.isConnected && !holds(t, e) && t.checkVisibility({visibilityProperty: true}) && some(t.getBoundingClientRect()) &&
		(t.matches(popups + ",li,[role=option]") || t.querySelector("li,[role=option]")));
	if (!list) { leave(null); await soon(); }
	if (was === null || !e.isConnected || e.type === "password" || e.value === was || bare(e.value) === bare(was)) return {};
	if (!e.value && tookIt(e, was, touchedNow)) return {};
	throw new Error(`${label(n, e)} did not keep it: it says ${quote(e.value, 80)}`);
}

function tell(e, text) {
	e.dispatchEvent(new InputEvent("input", {bubbles: true, composed: true, inputType: "insertReplacementText", data: text}));
	e.dispatchEvent(new Event("change", {bubbles: true}));
}

/* A field without the cursor in it. The value is set past what a framework has put in
 * front of it, so that it notices. */
async function set({n, text, add}) {
	const e = meant(n), kind = kindOf(e);
	if (isDisabled(e)) throw new Error(`${label(n, e)} is disabled`);
	if (e.readOnly) throw new Error(`${label(n, e)} is read only`);
	const range = e.localName === "input" && e.type === "range";
	let to = NaN, step = 0;
	if (range || isDial(e)) {
		const said = /^\s*([-+]?\d+(?:[.,]\d+)?)\s*\D{0,12}$/.exec(text), d = range ? {min: +(e.min || 0), max: +(e.max || 100)} : dial({n});
		if (!said) throw new Error(`${label(n, e)} takes a number, not ${quote(String(text), 40)}`);
		to = parseFloat(said[1].replace(",", "."));
		if ((d.min !== null && to < d.min) || (d.max !== null && to > d.max)) throw new Error(`${label(n, e)} goes from ${d.min ?? "anything"} to ${d.max ?? "anything"}`);
		if (!range) return {dial: true, to};
		text = String(to);
		add = false;
		step = parseFloat(e.step || "1") || 0;
	}
	if (kind === "editor" || e.isContentEditable) return {editor: true};
	if (!isField(e)) throw new Error(`${label(n, e)} is no field to write in`);
	const value = add ? e.value + text : text;
	if (e.maxLength > 0 && value.length > e.maxLength) throw new Error(`${label(n, e)} takes ${e.maxLength} letters at most, and this is ${value.length}`);
	const type = e.localName === "textarea" ? HTMLTextAreaElement : HTMLInputElement;
	enterField(e);
	const key = lastKey(text);
	event(e, "keydown", KeyboardEvent, key);
	Object.getOwnPropertyDescriptor(type.prototype, "value").set.call(e, value);
	if (value && !e.value) {
		const form = {date: "2026-12-31", time: "14:30", month: "2026-12", week: "2026-W52", "datetime-local": "2026-12-31T14:30", number: "12.5", color: "#ff8800"}[e.type];
		throw new Error(`${label(n, e)} does not take ${quote(value, 40)}${form ? `; it wants it like ${form}` : ""}`);
	}
	written.add(e);
	tell(e, value);
	event(e, "keyup", KeyboardEvent, key);
	await soon();
	put = {e, value: e.value};
	puts.push({n, ...put});
	if (!e.isConnected) return {};
	if (e.type === "password") { if (e.value !== value) throw new Error(`${label(n, e)} did not keep what was written`); return {}; }
	if (range && Math.abs(e.value - to) <= Math.max(step, 1e-9)) return +e.value === to ? {} : {note: `${n} now says ${e.value}: it goes in steps of ${step || "its own"}`};
	/* The page may have put it into its own form: that is said, and only nothing kept is a failure. */
	if (e.value === value) return {};
	const bare = s => s.replace(/[^\p{L}\p{N}]/gu, "").toLowerCase();
	if (!e.value && tookIt(e, value)) return {};
	if (bare(e.value) === bare(value)) return {note: `${n} now says ${quote(e.value, 80)}`};
	throw new Error(`${label(n, e)} did not keep it: it says ${quote(e.value, 80)}`);
}

const fits = (names, wanted) => {
	const w = tidy(String(wanted)).toLowerCase(), all = names.map(s => tidy(s).toLowerCase());
	let k = all.indexOf(w);
	for (const test of [s => s.startsWith(w), s => s.includes(w)]) if (k < 0 && w) { const hits = all.flatMap((s, i) => test(s) ? [i] : []); if (hits.length === 1) k = hits[0]; }
	return k;
};

/* The entries that are there before a list is opened are none of its: the menu of the page, another list. */
const entries = "[role=option],[role=menuitem],[role=menuitemradio],[role=treeitem]";
const isShown = o => o.checkVisibility({visibilityProperty: true}) && some(o.getBoundingClientRect());
let there = new WeakSet(), opened;
async function choose({n, option}) {
	const e = meant(n);
	leave(e);
	there = new WeakSet(deep(entries).filter(isShown));
	opened = openList(e);
	if (isDisabled(e)) throw new Error(`${label(n, e)} is disabled`);
	if (e.localName !== "select") return {open: true, field: isField(e), expanded: e.getAttribute("aria-expanded") === "true"};
	const options = [...e.options];
	let k = fits(options.map(o => o.label || o.text), option);
	if (k < 0) k = options.findIndex(o => o.value === String(option));
	if (k < 0) throw new Error(`${label(n, e)} has no ${quote(String(option), 60)}: it has ${cut(options.map(o => tidy(o.label || o.text)).join(" / "), 400)}`);
	if (options[k].disabled) throw new Error(`${quote(tidy(options[k].text), 60)} is disabled`);
	if (e.multiple) options[k].selected = true; else e.selectedIndex = k;
	tell(e, options[k].value);
	await soon();
	if (e.isConnected && !options[k].selected && chosen(e) !== tidy(options[k].text)) throw new Error(`${label(n, e)} went back to ${quote(chosen(e), 60)}`);
	return {};
}

/* A list that was open already, beside the field it belongs to. */
function openList(e) {
	if (e.getAttribute("aria-expanded") !== "true") return undefined;
	for (let at = parentOf(e), up = 0; at && up < 4; at = parentOf(at), up++) { const list = at.querySelector("[role=listbox]") || (e.getAttribute("role") !== "combobox" && at.querySelector("[role=menu]")); if (list) return list; }
	return undefined;
}

/* The entries of whatever list has opened, for a choice that is no <select>. */
async function options({n, option}) {
	const e = find(n), ids = (e.getAttribute("aria-controls") || e.getAttribute("aria-owns") || "").split(/\s+/).filter(Boolean);
	const lists = ids.map(id => e.getRootNode().getElementById?.(id) || document.getElementById(id)).filter(Boolean);
	const all = (lists.length ? lists.flatMap(root => [...root.querySelectorAll(entries)]) : deep(entries).filter(o => !there.has(o) || (opened && closest(o, "[role=listbox],[role=menu]") === opened))).filter(isShown);
	const names = all.map(o => nameOf(o, "option")), k = fits(names, option);
	if (k < 0) return {names: names.length ? cut(names.join(" / "), 400) : ""};
	await number([all[k]]);
	return {option: numbers.get(all[k])};
}

async function tick({n, on}) {
	const e = meant(n), kind = kindOf(e);
	if (!/^(checkbox|radio|switch)$/.test(kind) && !e.hasAttribute("aria-checked") && !e.hasAttribute("aria-pressed")) throw new Error(`${label(n, e)} cannot be ticked`);
	if (isOn(e) === on) return {already: true};
	if (isDisabled(e)) throw new Error(`${label(n, e)} is disabled`);
	if (e.localName !== "input") return {click: true};
	leave(e);
	if (e.type === "radio" && !on) throw new Error(`${label(n, e)} goes off only when another one is ticked`);
	e.click();
	await soon();
	if (e.isConnected && isOn(e) !== on) return {click: true};
	return {};
}

/* What scrolls when something in it is to move. */
function scrollerOf(n, right, down) {
	let e = n === undefined ? null : find(n);
	const can = (e, dx, dy) => { const s = getComputedStyle(e); return (dy && e.scrollHeight > e.clientHeight + 1 && /auto|scroll/.test(s.overflowY)) || (dx && e.scrollWidth > e.clientWidth + 1 && /auto|scroll/.test(s.overflowX)); };
	while (e && !can(e, right, down)) e = parentOf(e);
	if (!e) {
		/* Without a target: the page, or the largest thing on it that scrolls. */
		const page = document.scrollingElement, boss = modal(), largest = all => all.filter(o => can(o, right, down)).sort((a, b) => b.clientWidth * b.clientHeight - a.clientWidth * a.clientHeight)[0];
		/* Behind a dialog nothing is meant to move, and a page may have been held fast. */
		const its = getComputedStyle(document.documentElement).overflowY, held = /hidden|clip/.test(its === "visible" && document.body ? getComputedStyle(document.body).overflowY : its), inBoss = boss && largest([boss, ...boss.querySelectorAll("*")]);
		if (inBoss) e = inBoss;
		else if (held && !right) e = largest(deep("*")) || page;
		else if (page.scrollHeight > page.clientHeight + 1 || right) e = page;
		else e = largest(deep("*")) || page;
	}
	return e;
}

function scroll({n, down, right}, e = scrollerOf(n, right, down)) {
	const before = [e.scrollLeft, e.scrollTop], notch = Math.max(100, e.clientHeight / 8);
	e.scrollBy({left: right * notch, top: down * notch, behavior: "instant"});
	const moved = e.scrollLeft !== before[0] || e.scrollTop !== before[1], end = e.scrollHeight - e.clientHeight;
	return {note: moved ? `scrolled to ${end > 0 ? Math.round(e.scrollTop * 100 / end) : 100} % of the way down` : "nothing moved: that is the end of it"};
}

/* One screen further towards a text, or to it if it is there. A list that has only the
 * rows that are seen drops the one it was named by. */
let seekIn = null, soughtAt = -1;
function seek({n, text, first}) {
	if (first) { seekIn = scrollerOf(n, 0, 1); soughtAt = -1; }
	const at = seen !== soughtAt && placeWith(text);
	soughtAt = seen;
	if (at) { at.e.scrollIntoView({block: "center", inline: "nearest", behavior: "instant"}); return {has: true}; }
	/* No more than is seen of it, so that nothing is passed over. */
	const before = seekIn.scrollTop;
	seekIn.scrollBy({top: Math.max(40, seekIn.clientHeight * .85), behavior: "instant"});
	return {has: false, moved: seekIn.scrollTop !== before, height: seekIn.scrollHeight};
}

function giveFile({n, name, type, bytes}) {
	const e = meant(n);
	if (e.localName !== "input" || e.type !== "file") throw new Error(`${label(n, e)} is no field for a file`);
	const data = new DataTransfer();
	data.items.add(new File([bytes], name, {type}));
	e.files = data.files;
	e.dispatchEvent(new Event("input", {bubbles: true, composed: true}));
	e.dispatchEvent(new Event("change", {bubbles: true}));
	if (e.isConnected && e.files.length && e.files[0].name !== name) throw new Error(`${label(n, e)} did not take the file`);
	return {};
}

function selected() {
	const e = deepActive();
	if (e && isField(e) && e.type !== "password" && e.selectionEnd > e.selectionStart) return e.value.slice(e.selectionStart, e.selectionEnd);
	return String(getSelection());
}

const jobs = {
	look: async m => {
		/* A page that is only just beginning. */
		for (let i = 0; !document.documentElement && i < 40; i++) await wait(25);
		const at = Date.now();
		if (!m.preview && m.show !== "none") looked = {at, path: location.pathname};
		const out = {at, begun: performance.timeOrigin, address: location.href, title: document.title, scroll: [scrollX, scrollY], width: innerWidth, height: innerHeight, ...who()};
		const corner = inWindow(0, 0);
		Object.assign(out, {left: corner.x, top: corner.y, outerWidth: corner.outerWidth, outerHeight: corner.outerHeight, ratio: devicePixelRatio});
		out.drawn = deep("canvas,embed,object").some(e => { const box = cross(e.getBoundingClientRect(), view()); return box.right - box.left > 100 && box.bottom - box.top > 60; });
		/* Share only this look's full viewport. Numbering may yield to the page. */
		let cached;
		const scan = region => {
			if (region.left || region.top || region.right !== innerWidth || region.bottom !== innerHeight) return survey(region);
			if (!cached || cached.version !== seen || cached.x !== scrollX || cached.y !== scrollY ||
					cached.width !== innerWidth || cached.height !== innerHeight || cached.scroll !== scrollVersion)
				cached = {...survey(region), version: seen, x: scrollX, y: scrollY, width: innerWidth, height: innerHeight, scroll: scrollVersion};
			return cached;
		};
		if (m.show === "list") Object.assign(out, await list(m, scan));
		if (m.show === "text") Object.assign(out, text(m, scan));
		if (!m.preview) {
			if (m.fresh) out.fresh = fresh(out.whole, scan); else touched = new Set();
			frozen();
		}
		return out;
	},
	where, bring, under, kept, lost, set, dial, seek, choose, options, tick, scroll, file: giveFile, selected,
	enter, sleep,
	what: ({n}) => { const e = find(n); return {address: location.href, password: e.type === "password", name: nameOf(e, kindOf(e))}; },
	/* Is the frame this is about what lies there, and not something over it? */
	over: ({frame, screenX, screenY}) => { const e = elementAt(screenX - mozInnerScreenX, screenY - mozInnerScreenY); return !e ? "" : (e.localName === "iframe" || e.localName === "frame") && browser.runtime.getFrameId(e) === frame ? true : describeShort(e); },
	begin: () => { doing = performance.now() + 3000; watchAll(); arm(); run++; changes = 0; lastChange = performance.now(); return true; },
	done: () => { doing = 0; return true; },
	state: async () => ({print: printing(), file: await wanted(), changes, ago: performance.now() - lastChange, heard, frozen: frozen(), loading: document.readyState === "loading"}),
	reads: ({n, text}) => { const e = find(n), has = tidy(e.isContentEditable ? e.innerText : e.value ?? e.textContent); written.add(e); return has.replace(/ /g, "").includes(tidy(text).replace(/ /g, "")) || cut(has, 100); },
	on: ({n}) => isOn(find(n)),
	/* Which of these can no longer be seen by scrolling to them. */
	gone: ({numbers}) => numbers.filter(n => { const e = known.get(n)?.deref(); return !e || !e.isConnected || !e.checkVisibility({visibilityProperty: true}); }),
	has: ({text}) => ({has: !!placeWith(text), changes: everChanged, below: below() || grows()}),
	link: ({address}) => deep("a[href]").some(a => a.href === address),
	focus: () => {
		const e = deepActive(), corner = inWindow(0, 0);
		/* What lies below the page or to the right of it, but for the shadow of the window, is the tools for developers. */
		const below = corner.outerHeight / devicePixelRatio - corner.y / devicePixelRatio - innerHeight, right = corner.outerWidth / devicePixelRatio - corner.x / devicePixelRatio - innerWidth;
		return {page: document.hasFocus(), tools: below > 120 || right > 200, address: location.href, password: e?.type === "password", frame: e && (e.localName === "iframe" || e.localName === "frame") ? browser.runtime.getFrameId(e) : undefined};
	},
	number: async ({x, y}) => { let e = elementAt(x - mozInnerScreenX, y - mozInnerScreenY); for (let at = e; at; at = parentOf(at)) if (kindOf(at)) { e = at; break; } if (!e) return null; await number([e]); const kind = kindOf(e) || "text"; return `${numbers.get(e)} ${kind} ${quote(nameOf(e, kind), nameMost)}`; },
};

browser.runtime.onMessage.addListener(async m => {
	if (m.do === "sleep") return void sleep();
	if (m.do === "inspectStop") return void globalThis.twInspect?.stop();
	if (m.do === "inspect" && !globalThis.twInspect) return {load: true};
	if (m.do !== "inspect") wake();
	/* Another run of the background script counts from one again. */
	if (m.visit !== visit) { visit = m.visit; known.clear(); called.clear(); numbers = new WeakMap(); }
	try { return {is: m.do === "inspect" ? globalThis.twInspect.read(m) : await jobs[m.do](m)}; } catch (error) { return {why: error.message || String(error)}; }
});
/* For what.js and point.js, and for show.js: they are put beside it when the owner points at something, shows something or waits for it. */
globalThis.twAgent = {attribute, awake: () => ears !== null, chosen, closest, cut, deep, elementAt, find, isAtWork: () => performance.now() < doing, isDial, isEditor,
	isEmbedded: e => e.localName === "iframe" || e.localName === "frame", isField, isOn, jobs, kindOf, nameOf, parentOf, placeOf, placeWith, shadowOf, sleep,
	deepActive, isDisabled, pointOf, textIn: text, tidy, valueOf, wake, wordsOf};
0; // Firefox takes the last value of a script to back.js, and refuses that of the line above
}
