/*
 * What the owner does in a page, told as steps while they show it, and what is
 * waited for there. Put into a frame after page.js, whose words for things it
 * uses, and only when one of the two is asked for.
 *
 * It listens as long as back.js holds the other end of a line that it opens itself,
 * and back.js holds that only while tw draws its frame around the screen. Of a field
 * for a password, a card or a code there is only that the owner fills it in.
 */
"use strict";
if (!globalThis.twShow) {
const {attribute, awake, chosen, closest, cut, deep, find, isDial, isEditor, isField, isOn, kindOf, nameOf, parentOf, placeOf, placeWith, sleep, tidy, valueOf, wake, wordsOf} = globalThis.twAgent;
const show = globalThis.twShow = {};
const nameLong = 90, valueLong = 500;

/* --- What is never told ---------------------------------------------------------------- */

const secrets = new WeakSet(); // fields that were one for a password at some time: pages show it at a click
const secretName = /pass(word|wort|phrase|code)?\b|passw|kennwort|\bpin\b|\bcv[cv]\d?\b|\bcsc\b|\bcard\b|card.?(no|num)|cardnumber|\bcode\b|(code|otp|token|secret|cvc|cvv|pin)$|one.?time|verif|security|\b2fa\b|\bmfa\b|\btan\b|\biban\b|\bssn\b|api.?key|private.?key|seed.?phrase|recovery/i;

function isSecret(e) {
	if (e.type === "password") secrets.add(e);
	const complete = attribute(e, "autocomplete");
	if (secrets.has(e) || /password|one-time-code|(^|\s)cc-/i.test(complete)) return true;
	/* A row of boxes with a digit in each is a code. */
	if (e.maxLength === 1) return true;
	const plain = s => (s || "").replace(/([a-z])([A-Z])/g, "$1 $2").replace(/[_\-[\].]+/g, " ").replace(/\b(zip|post|postal|country) ?code\b/gi, "");
	return [e.name, e.id, attribute(e, "aria-label"), attribute(e, "placeholder"), nameOf(e, kindOf(e))].some(s => secretName.test(plain(s)));
}

/* Nor what looks like one wherever it stands: the number of a card, a key. */
function looksSecret(value) {
	const digits = value.replace(/[\s-]/g, "");
	if (/^\d{12,19}$/.test(digits)) {
		let sum = 0;
		for (let i = 0; i < digits.length; i++) { let d = Number(digits[digits.length - 1 - i]); if (i % 2) { d *= 2; if (d > 9) d -= 9; } sum += d; }
		if (sum % 10 === 0) return true;
	}
	return value.split(/\s+/).some(word => word.length >= 20 && /\d/.test(word) && /[a-z]/i.test(word) && !/[/:@]/.test(word) && !/^[\d-]+$/.test(word)) || /-----BEGIN/.test(value);
}

/* --- Steps -------------------------------------------------------------------------------- */

const pressable = "a,button,input,select,textarea,summary,area,video,audio,[role],[onclick],[contenteditable]";

/* What a thing is called, and which of those that are called the same. */
function named(e, kind = kindOf(e) || "text") {
	const name = cut(tidy(nameOf(e, kind)), nameLong), out = {kind, name};
	const words = tidy(e.textContent);
	const same = [...e.getRootNode().querySelectorAll(kindOf(e) ? pressable : e.localName)].slice(0, 4000).filter(o => o === e || (tidy(o.textContent) === words && kindOf(o) === kindOf(e) && o.checkVisibility() && cut(tidy(nameOf(o, kind)), nameLong) === name));
	if (same.length > 1) Object.assign(out, {nth: same.indexOf(e) + 1, of: same.length, near: cut(placeOf(e, name), nameLong)});
	return out;
}

/* What was pressed: the nearest thing that can be, else what the page gives a hand for a pointer. */
function pressedOf(path) {
	const first = path.find(n => n.nodeType === 1);
	for (let e = first; e; e = parentOf(e)) if (kindOf(e)) return {e, kind: kindOf(e)};
	if (!first || getComputedStyle(first).cursor !== "pointer") return null;
	let e = first;
	while (parentOf(e) && getComputedStyle(parentOf(e)).cursor === "pointer") e = parentOf(e);
	return {e, kind: "button"};
}

let line = null, ears = null;
const tell = (what, step) => line?.postMessage({do: what, ...step});
const told = new WeakMap();   // field -> what was told of it last
let returned = -Infinity;     // when Return was pressed in a field

const textOf = e => isEditor(e) ? tidy(e.innerText) : valueOf(e, kindOf(e));
function filled(e, value = textOf(e)) {
	const kind = kindOf(e);
	if (isSecret(e) || looksSecret(value)) {
		if (told.get(e) !== true && value) { told.set(e, true); tell("fill", {...named(e, kind), secret: true}); }
		return;
	}
	if (told.get(e) === value) return;
	told.set(e, value);
	tell("fill", {...named(e, kind), value: cut(value, valueLong)});
}

const on = {
	focusin(event) {
		const e = event.composedPath()[0];
		if (e.nodeType !== 1 || !(isField(e) || isEditor(e))) return;
		if (isField(e)) isSecret(e);
		if (!told.has(e)) told.set(e, isEditor(e) ? tidy(e.innerText) : e.value);
	},
	/* An editor says nothing when it was changed: what stands in it when it is left is. */
	focusout(event) { const e = event.composedPath()[0]; if (e.nodeType === 1 && isEditor(e)) filled(e); },
	input(event) { const e = event.composedPath()[0]; if (e.type === "password") secrets.add(e); },
	change(event) {
		const e = event.composedPath()[0], kind = e.nodeType === 1 && kindOf(e);
		if (!kind) return;
		if (/^(checkbox|radio|switch)$/.test(kind)) tell(isOn(e) ? "tick" : "untick", named(e, kind));
		else if (kind === "choice") tell("pick", {...named(e, kind), value: cut(chosen(e), nameLong)});
		else if (kind === "file") tell("file", {...named(e, kind), value: cut([...e.files].map(f => f.name).join(", "), valueLong)});
		else if (isField(e) || e.localName === "input") filled(e);
	},
	click(event) {
		const at = pressedOf(event.composedPath());
		if (!at || event.button !== 0) return;
		/* Those are told by what they are set to; and Return in a field presses a button too. */
		if (/^(checkbox|radio|switch|choice|file|textbox|number|editor|date|time|month|week|date and time|colour|slider|password)$/.test(at.kind) && at.e.matches("input,select,textarea,[contenteditable]")) return;
		if (event.detail === 0 && performance.now() - returned < 200) return;
		if (event.detail > 1) return;
		const label = at.kind === "text" ? null : closest(at.e, "label");
		if (label?.control && label.control !== at.e && at.e === label) return;
		tell("click", named(at.e, at.kind));
	},
	dblclick(event) { const at = pressedOf(event.composedPath()), e = at?.e || event.composedPath()[0]; if (e.nodeType === 1 && !isField(e)) tell("double", named(e, at?.kind || "text")); },
	contextmenu(event) { const at = pressedOf(event.composedPath()), e = at?.e || event.composedPath()[0]; if (e.nodeType === 1) tell("menu", named(e, at?.kind || "text")); },
	keydown(event) {
		const e = event.composedPath()[0], {key} = event, field = e.nodeType === 1 && (isField(e) || isEditor(e)), held = event.ctrlKey || event.altKey || event.metaKey;
		if (event.repeat || /^(Control|Shift|Alt|AltGraph|Meta|Dead|Unidentified|Process)$/.test(key) || event.isComposing) return;
		returned = -Infinity;
		if (key === "Enter" && !held) {
			if (!field && e.nodeType === 1 && kindOf(e)) return; // the press of a button, which comes as a click
			const sent = () => { returned = performance.now(); tell("key", {value: "Return"}); };
			if (field && e.localName !== "input") {
				/* A new line, or a message that is sent by it: then the field is empty. */
				const value = textOf(e);
				if (value) setTimeout(() => { if (!textOf(e)) { filled(e, value); sent(); told.set(e, ""); } }, 150);
				return;
			}
			if (field) filled(e);
			sent();
		} else if (key === "Escape" || /^F\d+$/.test(key)) tell("key", {value: key});
		else if (event.ctrlKey !== event.metaKey || (event.altKey && key.length === 1 && !event.getModifierState("AltGraph"))) {
			/* Firefox's own, and what is written and copied is told by itself. */
			if (event.getModifierState("AltGraph") || /^[acvxzyflrtnwkpdhjbu+0-9-]$/i.test(key) || /^(Arrow|Home|End|Backspace|Delete|Tab|Page)/.test(key)) return;
			tell("key", {value: [event.ctrlKey && "ctrl", event.altKey && "alt", event.metaKey && "super", event.shiftKey && "shift", key.length === 1 ? key.toLowerCase() : key === "Enter" ? "Return" : key].filter(Boolean).join("+")});
		}
	},
	copy(event) {
		const e = event.composedPath()[0], field = e.nodeType === 1 && isField(e);
		const words = tidy(field ? e.value.slice(e.selectionStart, e.selectionEnd) : String(getSelection()));
		if (!words) return;
		const at = field ? e : getSelection().anchorNode?.parentElement, secret = (field && isSecret(e)) || looksSecret(words);
		tell("copy", {near: at ? cut(placeOf(at, words), nameLong) : "", ...(secret ? {secret} : {value: cut(words, valueLong)})});
	},
	drop(event) {
		const at = pressedOf(event.composedPath()), e = at?.e || event.composedPath()[0];
		if (e.nodeType === 1) tell("drop", {...named(e, at?.kind || "text"), ...(event.dataTransfer?.files.length ? {value: cut([...event.dataTransfer.files].map(f => f.name).join(", "), valueLong)} : {})});
	},
};

/* back.js cuts the line when nothing is to be told any more, and at once where nothing is. A page that Firefox keeps in its
 * memory for the way back has lost it as well. */
function listen() {
	if (line || browser.extension.inIncognitoContext) return;
	line = browser.runtime.connect({name: "show"});
	line.onDisconnect.addListener(deaf);
	line.onMessage.addListener(() => {
		if (ears) return;
		ears = new AbortController();
		for (const [type, does] of Object.entries(on)) addEventListener(type, event => { if (event.isTrusted) try { does(event); } catch { /* a step less */ } }, {capture: true, passive: true, signal: ears.signal});
		for (const e of deep("input[type=password]")) secrets.add(e);
	});
}
function deaf() {
	ears?.abort();
	ears = null;
	line = null;
}
addEventListener("pagehide", () => { line?.disconnect(); deaf(); });
addEventListener("pageshow", event => { if (event.persisted) listen(); });
show.listen = listen;

/* --- What is waited for ----------------------------------------------------------------------- */

/* The way to a thing from above, by which it is found again when the page was loaded anew. */
function pathTo(e) {
	const out = [];
	for (let at = e; at && at.nodeType === 1 && at !== document.documentElement; at = at.parentElement) {
		if (at.id && document.querySelectorAll("#" + CSS.escape(at.id)).length === 1) { out.unshift("#" + CSS.escape(at.id)); break; }
		out.unshift(`${CSS.escape(at.localName)}:nth-of-type(${[...at.parentElement?.children || [at]].filter(o => o.localName === at.localName).indexOf(at) + 1})`);
	}
	return out.join(">");
}
show.has = text => {
	const was = awake();
	wake();
	try { return !!placeWith(text); } finally { if (!was) sleep(); }
};
/* `n`: a number that was told; else the path. Null when it is not there. */
show.place = (n, path) => {
	const e = n === null ? document.querySelector(path) : find(n);
	if (!e) return null;
	const kind = kindOf(e), value = kind && kind !== "password" && (isField(e) || kind === "choice" || isDial(e)) ? valueOf(e, kind) : "";
	return {path: pathTo(e), words: `${wordsOf(e, 4000)}\n${value}\n${e.matches(":disabled,[aria-disabled=true]")}`};
};
/* Whether something was written here that is not sent yet: loading the page again would lose it. */
show.written = () => deep("input,textarea").some(e => isField(e) && e.value !== e.defaultValue) || deep("input[type=checkbox],input[type=radio]").some(e => e.checked !== e.defaultChecked) ||
	(deep("[contenteditable]").some(isEditor) && document.hasFocus());
}
0; // the value of the file, which Firefox hands back
