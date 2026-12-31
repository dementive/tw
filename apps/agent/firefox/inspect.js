/*
 * Read-only developer diagnostics. Loaded behind page.js and what.js in one
 * requested frame. A console observation is the only mode that listens there.
 */
"use strict";
if (!globalThis.twInspect) globalThis.twInspect = (() => {
const {cut, tidy, kindOf, nameOf, wordsOf, parentOf, shadowOf, find, deepActive, isDisabled, isOn, pointOf, valueOf} = twAgent;
const {short, selectorOf, htmlOf, stylesOf, layoutOf, rulesOf, declarationsOf, whenceOf} = twAgentWhat;
const limit = 10000;
const rounds = n => Math.round(n * 10) / 10;
const box = r => [r.x, r.y, r.width, r.height].map(rounds).join(", ");
const shown = e => e.checkVisibility({checkOpacity: true, checkVisibilityCSS: true}) && !!(e.getClientRects().length);
const safeAttribute = /^(id|class|role|type|name|aria-[\w-]+|data-test(id)?|data-cy|for|tabindex|disabled|required|hidden|alt|title|placeholder|checked|selected)$/i;

function address(value) {
	try {
		const url = new URL(value, location.href);
		return /^https?:$/.test(url.protocol) ? cut(url.origin + url.pathname, 260) : url.protocol;
	} catch { return ""; }
}
const stripURLs = text => text.replace(/url\(\s*["']?([^)"']+)["']?\s*\)/gi, (_, url) => `url(${address(url)})`);
const boxOf = e => `[${box(e.getBoundingClientRect())}] CSS px`;
const roleOf = e => e.getAttribute("role") || kindOf(e) || (/^h[1-6]$/.test(e.localName) ? "heading" :
	{main: "main", nav: "navigation", aside: "complementary", figure: "figure", img: "image"}[e.localName]) || "";

function roots(root, left = {nodes: 12000}, found = [root]) {
	const walk = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT);
	for (let e; left.nodes > 0 && (e = walk.nextNode()); ) {
		left.nodes--;
		const shadow = shadowOf(e);
		if (shadow && found.length < 80) {
			found.push(shadow);
			roots(shadow, left, found);
		}
	}
	return found;
}

/* Selectors can refer to exposed attributes. In particular, selecting against a
 * hidden field's value is as much a read as returning the value outright. */
function selectors(query) {
	if (query.length > 500) throw new Error("use a CSS selector of at most 500 characters");
	const parts = [];
	let at = 0, quote = "";
	for (let i = 0; i < query.length; i++) {
		const c = query[i];
		if (c === "\\") { i++; continue; }
		if (quote) { if (c === quote) quote = ""; continue; }
		if (c === "'" || c === '"') { quote = c; continue; }
		if (c === "[") {
			const name = /^\[\s*([a-z][\w-]*)(?=\s*(?:[~|^$*]?=|\]))/i.exec(query.slice(i))?.[1];
			if (!safeAttribute.test(name || "")) throw new Error("that selector uses an unavailable attribute");
		}
		if (query.startsWith(">>>", i)) { parts.push(query.slice(at, i).trim()); i += 2; at = i + 1; }
	}
	parts.push(query.slice(at).trim());
	if (parts.length > 6 || parts.some(s => !s)) throw new Error("use a CSS selector with at most five shadow-root boundaries");
	return parts;
}

function matching(query) {
	const parts = selectors(query);
	let all = parts.length > 1 ? [document] : roots(document);
	try {
		for (const [i, part] of parts.entries()) {
			const matches = [];
			for (const root of all) {
				for (const e of root.querySelectorAll(part)) { matches.push(e); if (matches.length === 16) break; }
				if (matches.length === 16) break;
			}
			all = i < parts.length - 1 ? matches.map(shadowOf).filter(Boolean) : matches;
		}
	} catch { throw new Error("invalid CSS selector"); }
	return all;
}

function identity(e) {
	const role = roleOf(e), name = role && cut(nameOf(e, role), 120);
	return `${cut(selectorOf(e), 320)}${role ? ` (${role}${name ? ` "${name}"` : ""})` : ""} ${boxOf(e)}${shown(e) ? "" : ", hidden"}`;
}

function dom(e, all) {
	if (all.length > 1) return [
		`${all.length === 16 ? "At least " : ""}${all.length} matches in this frame`, ...all.map(identity),
		"Use a narrower selector to see one element's HTML.",
	];
	return [identity(e), htmlOf(e, true)];
}

function layout(e) {
	const s = getComputedStyle(e), parent = parentOf(e), r = e.getBoundingClientRect();
	const out = [identity(e), ...layoutOf(s), `position: ${s.position}; box-sizing: ${s.boxSizing}; z-index: ${s.zIndex}`,
		`client: ${e.clientWidth} × ${e.clientHeight}; scroll: ${e.scrollWidth} × ${e.scrollHeight}; offset: ${e.offsetWidth ?? "–"} × ${e.offsetHeight ?? "–"}`,
		`overflow-x: ${s.overflowX}; overflow-y: ${s.overflowY}; margin: ${s.margin}; padding: ${s.padding}`];
	if (parent) out.push(`Parent ${short(parent)} ${boxOf(parent)}: ${layoutOf(getComputedStyle(parent)).join("; ")}`);
	if (r.left < 0 || r.right > innerWidth || r.top < 0 || r.bottom > innerHeight) out.push("The box extends beyond the current viewport.");
	for (let p = parent, depth = 0; p && depth < 15; p = parentOf(p), depth++) {
		const ps = getComputedStyle(p), pr = p.getBoundingClientRect();
		const clips = /^(auto|scroll|hidden|clip)$/;
		const x = clips.test(ps.overflowX) && (r.left < pr.left || r.right > pr.right);
		const y = clips.test(ps.overflowY) && (r.top < pr.top || r.bottom > pr.bottom);
		if (x || y) out.push(`May be clipped by ${short(p)} on ${x && y ? "both axes" : x ? "the horizontal axis" : "the vertical axis"} (${ps.overflowX}, ${ps.overflowY}).`);
	}
	const page = document.scrollingElement;
	if (page?.scrollWidth > innerWidth) out.push(`The document is ${page.scrollWidth - innerWidth} CSS px wider than the viewport.`);
	return out;
}

function css(e, property) {
	if (property && !/^(?:--[\w-]+|[a-z][a-z-]*)$/i.test(property)) throw new Error("use a CSS property name with an element number");
	const computed = property && getComputedStyle(e).getPropertyValue(property);
	const out = [identity(e), "Computed styles", ...property ? [`${property}: ${cut(computed || "(unset)", 300)}`] : stylesOf(e)];
	const inline = e.style && declarationsOf(e.style, property);
	if (inline?.length) out.push(`Inline style: ${inline.join("; ")}`);
	for (const {selector, from, context, declarations} of rulesOf(e, true, property)) {
		const source = /^https?:/i.test(from) ? address(from) : from || "inline stylesheet";
		out.push(`${selector} (${source}${context.length ? `; ${context.join("; ")}` : ""}): ${declarations.join("; ")}`);
	}
	out.push("Listed declarations are selector matches in readable stylesheets. The browser computes the final value, including inheritance and the cascade.");
	return out.map(stripURLs);
}

function source(e) {
	const {sources, names} = whenceOf(e);
	return [identity(e), ...names.length ? [`Components: ${names.join(" → ")}`] : [],
		...sources.map(s => `${s.by}: ${/^https?:/i.test(s.file) ? address(s.file) : s.file}${s.line ? `:${s.line}` : ""}${s.column ? `:${s.column}` : ""}${s.up ? ` (${s.up} levels above)` : ""}`),
		...sources.length ? [] : ["This page exposes no source location for this element."]];
}

function accessibility(e) {
	if (e) {
		const aria = [...e.attributes].filter(a => a.name.startsWith("aria-")).slice(0, 18).map(a => `${a.name}: ${cut(a.value, 120)}`);
		const hidden = !shown(e) || !!twAgent.closest(e, "[aria-hidden=true],[inert]");
		return [identity(e), `Inferred role: ${roleOf(e) || "none"}`, `Accessible-name hint: ${cut(nameOf(e, roleOf(e)), 180) || "(empty)"}`,
			`Tab index: ${e.tabIndex}; disabled: ${isDisabled(e)}; hidden: ${hidden}`, ...aria];
	}
	const out = ["Landmarks and headings in this frame", ...matching("main,nav,aside,header,footer,h1,h2,h3,h4,h5,h6,[role=main],[role=navigation],[role=heading]").filter(shown).map(identity)];
	if (!document.documentElement.lang) out.push("The document has no lang attribute.");
	const unnamed = matching("button,a:any-link,input:not([type=hidden]),select,textarea,[role=button],[role=link],img:not([alt])").filter(e =>
		shown(e) && !e.getAttribute("aria-label") && !e.getAttribute("aria-labelledby") && !e.labels?.length && !e.getAttribute("alt") &&
		!e.getAttribute("title") && !wordsOf(e, 60));
	if (unnamed.length) out.push("Possible missing labels among the first controls and images:", ...unnamed.map(identity));
	return out;
}

const sensitive = e => e.type === "hidden" || e.type === "password" || e.type === "file" ||
	/\b(?:current-password|new-password|one-time-code|cc-[\w-]+|transaction-[\w-]+)\b/i.test(e.autocomplete || "") ||
	/\b(?:pass(?:word|phrase)?|secret|token|otp|pin|cv[vc]|verification[ -]?code|card[ -]?number|security[ -]?code)\b/i.test(
		[e.name, e.id, e.getAttribute("aria-label"), e.placeholder, ...Array.from(e.labels || []).map(l => wordsOf(l, 80))].join(" ").replace(/([a-z])([A-Z])/g, "$1 $2").replace(/_/g, " "));

function state(e, diagnostic, equals) {
	const kind = kindOf(e), enabled = !isDisabled(e), visible = shown(e);
	const out = {enabled, visible};
	const mixed = e.indeterminate || e.getAttribute("aria-checked") === "mixed" || e.getAttribute("aria-pressed") === "mixed";
	if (!mixed && (/^(checkbox|radio|switch)$/.test(kind) || e.hasAttribute("aria-checked") || e.hasAttribute("aria-pressed"))) out.checked = isOn(e);
	const field = /^(input|select|textarea)$/.test(e.localName) ? !/^(button|submit|reset|image|checkbox|radio)$/.test(e.type) :
		e.isContentEditable || /^(slider|spinbutton|combobox|textbox)$/.test(roleOf(e));
	const value = field && visible && !sensitive(e) ? (kind === "editor" ? e.innerText : valueOf(e, kind)) : undefined;
	/* A comparison needs the whole value, but the value need not leave the frame. */
	if (typeof equals === "string") return {equals: value === equals, text: []};
	if (value !== undefined) out.value = cut(value, 500);
	const text = [identity(e), `Enabled: ${enabled}; visible: ${visible}; focused: ${deepActive() === e}`];
	if (mixed) text.push("Checked: mixed");
	else if (out.checked !== undefined) text.push(`Checked: ${out.checked}`);
	if (out.value !== undefined) text.push(`Value: ${JSON.stringify(out.value)}`);
	for (const name of ["aria-expanded", "aria-selected", "aria-busy", "aria-invalid"]) if (e.hasAttribute(name)) text.push(`${name}: ${cut(e.getAttribute(name), 80)}`);
	if (diagnostic) {
		const p = pointOf(e);
		text.push(p.box ? `Accepts pointer at ${rounds(p.x)}, ${rounds(p.y)} CSS px in this frame` : p.hit ? `Covered at sampled points by ${short(p.hit)}` : `No clickable point in the current viewport`);
	}
	return {...out, text};
}

function performanceOf(query, network) {
	const out = [], nav = performance.getEntriesByType("navigation")[0];
	if (nav && !network) {
		for (const [name, value] of [["Time to first byte", nav.responseStart], ["DOM interactive", nav.domInteractive], ["DOMContentLoaded", nav.domContentLoadedEventEnd], ["Load event", nav.loadEventEnd]])
			out.push(`${name}: ${value ? `${rounds(value)} ms` : "pending or unavailable"}`);
		for (const paint of performance.getEntriesByType("paint")) out.push(`${paint.name}: ${rounds(paint.startTime)} ms`);
	}
	const all = performance.getEntriesByType("resource"), wanted = query.toLowerCase();
	const rows = all.slice(-500).map(r => ({url: address(r.name), r})).filter(({url, r}) => `${r.initiatorType} ${url}`.toLowerCase().includes(wanted));
	out.push(`Resource timings in this frame (${rows.length}${all.length > 500 ? " of the most recent 500" : ""} matching stored entries)`);
	for (const {url, r} of rows.sort((a, b) => b.r.duration - a.r.duration).slice(0, network ? 20 : 10)) {
		out.push(`${r.initiatorType} ${url}: ${rounds(r.duration)} ms${r.responseStatus ? `, HTTP ${r.responseStatus}` : ""}${r.transferSize ? `, ${r.transferSize} B transferred` : ""}`);
	}
	return out;
}

function responsive(query) {
	const root = document.scrollingElement;
	const out = [`Viewport: ${innerWidth} × ${innerHeight} CSS px; device pixel ratio: ${devicePixelRatio}`,
		`Visual viewport: ${rounds(visualViewport.width)} × ${rounds(visualViewport.height)} CSS px; scale: ${visualViewport.scale}`,
		`Document: ${root?.scrollWidth || 0} × ${root?.scrollHeight || 0} CSS px`];
	const viewport = document.querySelector("meta[name=viewport]")?.content;
	if (viewport) out.push(`Viewport meta: ${cut(viewport, 200)}`);
	if (query) {
		const media = matchMedia(query);
		out.push(`Media query ${cut(media.media, 320)}: ${media.matches ? "matches" : "does not match"}`);
		return out;
	}
	const seen = new Set();
	let left = 3000;
	const scan = (rules, depth) => {
		for (const rule of rules) {
			if (--left < 0 || seen.size >= 24) return;
			if (rule.media?.mediaText) seen.add(cut(rule.media.mediaText, 160));
			if (rule.cssRules && depth < 8) scan(rule.cssRules, depth + 1);
		}
	};
	for (const sheet of document.styleSheets) {
		if (left < 0 || seen.size >= 24) break;
		try { if (!sheet.disabled) scan(sheet.cssRules, 0); } catch { /* cross-origin stylesheet */ }
	}
	for (const media of seen) out.push(`${matchMedia(media).matches ? "matches" : "inactive"}: ${media}`);
	return out;
}

let ears, errors = [];
function stop() {
	ears?.abort();
	ears = null;
	errors = [];
}
function observeConsole(query, reset) {
	if (reset) stop();
	if (!ears) {
		ears = new AbortController();
		const options = {capture: true, passive: true, signal: ears.signal};
		const note = s => {
			errors.push(cut(tidy(s).replace(/https?:\/\/[^\s"'<>]+/gi, address)
				.replace(/((?:token|password|key|secret|authorization)\s*[:=]\s*|bearer\s+)[^\s&]+/gi, "$1…"), 400));
			if (errors.length > 30) errors.shift();
		};
		addEventListener("error", event => {
			if (!event.isTrusted) return;
			if (event instanceof ErrorEvent) note(`Error: ${event.message} (${address(event.filename)}:${event.lineno}:${event.colno})`);
			else if (event.target?.localName) note(`Failed to load ${event.target.localName}: ${address(event.target.currentSrc || event.target.src || event.target.href || "")}`);
		}, options);
		addEventListener("unhandledrejection", event => {
			if (!event.isTrusted) return;
			const reason = event.reason;
			const own = reason && typeof reason === "object" ? Object.getOwnPropertyDescriptor(reason, "message")?.value : reason;
			note(`Unhandled rejection${typeof own === "string" ? `: ${own}` : ""}`);
		}, options);
		addEventListener("securitypolicyviolation", event => {
			if (event.isTrusted) note(`CSP ${event.violatedDirective}: ${address(event.blockedURI)}`);
		}, options);
	}
	const rows = errors.filter(e => e.toLowerCase().includes(query.toLowerCase()));
	return ["Runtime errors, resource errors, and CSP violations observed in this frame",
		...rows.length ? rows : ["No matching events since observation began."],
		"Observation starts on the first request for this document. Browser console messages and earlier events are unavailable."];
}

function read({kind, n, query = "", reset, equals}) {
	let report;
	if (kind === "console") report = observeConsole(query, reset);
	else if (kind === "performance" || kind === "network") report = performanceOf(query, kind === "network");
	else if (kind === "responsive") report = responsive(query);
	else {
		const all = n !== undefined ? [find(n)] : query ? matching(query) : [];
		if (query && n === undefined && !all.length) return {text: "No matching elements in this frame.", address: location.href};
		const e = all[0] || document.body || document.documentElement;
		if (all.length > 1 && kind !== "dom") throw new Error("that selector matches more than one element; use a narrower selector");
		if (kind === "dom") report = dom(e, all);
		else if (kind === "css") report = css(e, n !== undefined ? query : "");
		else if (kind === "layout") report = layout(e);
		else if (kind === "source") report = source(e);
		else if (kind === "a11y") report = accessibility(all[0]);
		else if (kind === "state" || kind === "interaction") {
			if (!all.length) throw new Error("give an element number or CSS selector for this report");
			const result = state(e, kind === "interaction", equals);
			return {...result, text: cut(result.text.join("\n"), limit), address: location.href};
		} else throw new Error("unknown inspection kind");
	}
	return {text: cut(report.join("\n"), limit), address: location.href};
}
return {read, stop};
})();
0;
