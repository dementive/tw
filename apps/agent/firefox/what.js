/*
 * What an element of a page is, for whoever has to change it: its name and place, how it looks and by which rules, its
 * HTML, and the file it was written in, when the page says so. For point.js, which is put into a page behind page.js and
 * this. The page wrote all of it and may lie: nothing here is more than words, and none of its functions is called.
 */
"use strict";
if (!globalThis.twAgentWhat) {
globalThis.twAgentWhat = (() => {
const {kindOf, nameOf, wordsOf, parentOf, shadowOf, tidy, cut} = globalThis.twAgent;

const htmlMost = 1600, chainMost = 8, rulesMost = 8, pathMost = 400;

/* --- What it is called ------------------------------------------------------------------- */

const classesOf = e => [...e.classList];
/* Made by a tool, and another with the next build. */
const isMade = name => /^(css|sc|jsx|jss|emotion|svelte|astro|data-v)-|[0-9]{4,}|^:r|«|[a-z][A-Z][a-z]?[0-9]|_[A-Za-z0-9-]{5,}_|__[A-Za-z0-9+-]{5}$/.test(name);
const isPlain = name => /^[A-Za-z_][\w-]*$/.test(name) && !isMade(name);
const short = e => e.localName + (e.id && isPlain(e.id) ? "#" + e.id : classesOf(e).filter(isPlain).slice(0, 2).map(c => "." + c).join(""));

/* The shortest that finds this one and no other. What is in a shadow is found from its root on, behind ">>>". */
function selectorOf(e) {
	const root = e.getRootNode(), inside = root instanceof ShadowRoot;
	const isOne = s => { try { const all = root.querySelectorAll(s); return all.length === 1 && all[0] === e; } catch { return false; } };
	const before = inside ? selectorOf(root.host) + " >>> " : "";
	let path = "";
	for (let at = e; at && at.nodeType === 1 && path.length < 300; at = at.parentElement) {
		const tag = CSS.escape(at.localName), all = [];
		if (at.id && !isMade(at.id)) all.push("#" + CSS.escape(at.id));
		for (const name of ["data-testid", "data-test", "data-cy", "name", "aria-label"]) {
			const value = at.getAttribute(name);
			if (value && value.length < 60) all.push(`${tag}[${name}=${JSON.stringify(value)}]`);
		}
		const plain = classesOf(at).filter(isPlain).slice(0, 3).map(c => "." + CSS.escape(c));
		for (const one of plain) all.push(tag + one);
		if (plain.length > 1) all.push(tag + plain.join(""));
		all.push(tag);
		const behind = path && " > " + path;
		for (const one of all) if (isOne(one + behind)) return before + one + behind;
		/* Not by itself: its place among its like, and on to what is above it. */
		const own = plain.length ? tag + plain[0] : tag, like = at.parentElement ? [...at.parentElement.children].filter(o => o.localName === at.localName) : [];
		const placed = (at.id && !isMade(at.id) ? "#" + CSS.escape(at.id) : own) + (like.length > 1 ? `:nth-of-type(${like.indexOf(at) + 1})` : "");
		path = placed + behind;
		if (isOne(path)) return before + path;
	}
	return before + path;
}

function chainOf(e) {
	const out = [];
	for (let at = parentOf(e); at && at !== document.documentElement; at = parentOf(at)) out.unshift(short(at));
	return out.length > chainMost ? ["…", ...out.slice(-chainMost)] : out;
}

/* --- How it looks ---------------------------------------------------------------------------- */

const seen = colour => colour !== "transparent" && !/^rgba\(.*, 0\)$/.test(colour);
const sides = (s, name, end = "") => { const all = ["Top", "Right", "Bottom", "Left"].map(d => s[name + d + end]); return all.every(v => v === all[0]) ? all[0] : all[0] === all[2] && all[1] === all[3] ? `${all[0]} ${all[1]}` : all.join(" "); };

function layoutOf(s) {
	const out = [`display: ${s.display}`];
	if (/flex/.test(s.display)) out.push(`flex-direction: ${s.flexDirection}`, ...s.flexWrap === "nowrap" ? [] : [`flex-wrap: ${s.flexWrap}`]);
	if (/grid/.test(s.display)) out.push(`grid-template-columns: ${cut(s.gridTemplateColumns, 80)}`);
	if (/flex|grid/.test(s.display)) for (const name of ["align-items", "justify-content", "justify-items", "gap"]) { const v = s.getPropertyValue(name); if (v && v !== "normal" && v !== "legacy" && v !== "normal legacy") out.push(`${name}: ${v}`); }
	return out;
}

/* Those that make its look, and only what is not as it would be anyway. */
function stylesOf(e) {
	const s = getComputedStyle(e), out = layoutOf(s);
	const say = (name, value, usual) => { if (value && value !== usual) out.push(`${name}: ${cut(value, 120)}`); };
	if (s.position !== "static") say("position", [s.position, ...["top", "right", "bottom", "left"].map(k => [k, s[k]]).filter(([, v]) => v !== "auto").map(p => p.join(" "))].join(", "));
	say("margin", sides(s, "margin"), "0px");
	say("padding", sides(s, "padding"), "0px");
	if (parentOf(e) && /flex/.test(getComputedStyle(parentOf(e)).display)) say("flex", s.flex, "0 1 auto");
	const width = sides(s, "border", "Width");
	if (width !== "0px") say("border", `${width} ${sides(s, "border", "Style")} ${sides(s, "border", "Color")}`);
	say("border-radius", s.borderRadius, "0px");
	say("font", `${s.fontWeight} ${s.fontSize}/${s.lineHeight} ${s.fontFamily.split(",")[0]}`);
	say("color", s.color);
	/* What is seen behind it, whoever painted it. */
	if (s.backgroundImage !== "none") say("background-image", s.backgroundImage);
	if (seen(s.backgroundColor)) say("background-color", s.backgroundColor);
	else for (let at = parentOf(e); at; at = parentOf(at)) { const b = getComputedStyle(at).backgroundColor; if (seen(b)) { out.push(`background: that of ${short(at)}, ${b}`); break; } }
	say("text-align", s.textAlign, "start");
	say("white-space", s.whiteSpace, "normal");
	say("text-overflow", s.textOverflow, "clip");
	say("overflow", s.overflow, "visible");
	say("box-shadow", s.boxShadow, "none");
	say("opacity", s.opacity, "1");
	say("transform", s.transform, "none");
	say("z-index", s.zIndex, "auto");
	return out;
}

/* The rules that are about it, those that win last, each with the file it is in as far as the page says that. */
function rulesOf(e, details = false, property = "") {
	const out = [], root = e.getRootNode();
	let left = 20000;
	const matches = (rule, above) => {
		const own = above ? rule.selectorText.includes("&") ? rule.selectorText.replaceAll("&", `:is(${above})`) : `:is(${above}) :is(${rule.selectorText})` : rule.selectorText;
		try { return [own, e.matches(own)]; } catch { return [own, false]; }
	};
	const go = (rules, from, above, context = []) => {
		for (const rule of rules) {
			if (left-- < 0) return;
			if (rule.media?.mediaText && !matchMedia(rule.media.mediaText).matches) continue;
			if (rule instanceof CSSSupportsRule && !CSS.supports(rule.conditionText)) continue;
			let own = above;
			if (rule.selectorText !== undefined) {
				let is;
				[own, is] = matches(rule, above);
				/* One for everything says nothing about this. */
				if (is && rule.style.length && (details || !/^\s*(\*|:root|html|::?(before|after|backdrop))/.test(rule.selectorText))) {
					const declarations = details ? declarationsOf(rule.style, property) : undefined;
					if (!details || declarations.length) {
						if (details && out.length >= 12) out.shift();
						out.push({selector: cut(tidy(rule.selectorText), 120), from, context, declarations, little: rule.style.length < 3 && /^\.[^\s.:>+~]+$/.test(rule.selectorText)});
					}
				}
			}
			let inner = null;
			try { inner = rule.cssRules || rule.styleSheet?.cssRules; } catch { /* of another site */ }
			const under = rule.conditionText || (rule instanceof CSSLayerBlockRule && rule.name ? `layer ${rule.name}` : "");
			if (inner?.length && context.length < 12) go(inner, rule.href ? cut(rule.href, pathMost) : from, own, under ? [...context, cut(under, 120)] : context);
		}
	};
	for (const sheet of [...root.styleSheets || [], ...root.adoptedStyleSheets || []]) {
		if (sheet.disabled || (sheet.media.mediaText && !matchMedia(sheet.media.mediaText).matches)) continue;
		let rules;
		try { rules = sheet.cssRules; } catch { continue; }
		const owner = sheet.ownerNode;
		go(rules, cut(owner?.getAttribute?.("data-vite-dev-id") || sheet.href || "", pathMost), "");
	}
	/* The classes of a tool that has one for each thing are read off the element itself. */
	if (details) return out.slice(-12).map(({selector, from, context, declarations}) => ({selector, from, context, declarations}));
	const all = out.length > rulesMost ? out.filter(r => !r.little) : out;
	return all.slice(-rulesMost).map(({selector, from}) => ({selector, from}));
}

function declarationsOf(style, property = "") {
	const names = property ? [property] : Array.from(style).slice(0, 12);
	return names.map(name => {
		const value = style.getPropertyValue(name);
		return value ? `${name}: ${cut(value, 120)}${style.getPropertyPriority(name) ? " !important" : ""}` : "";
	}).filter(Boolean);
}

/* Its HTML with what is in it, as far as there is room. What nobody sees of a form is left out: it may be a key. */
function htmlOf(e, inspect = false) {
	let left = htmlMost;
	const put = s => { left -= s.length; return s; };
	const empty = /^(area|base|br|col|embed|hr|img|input|link|meta|source|track|wbr)$/;
	const open = n => {
		const secret = n.localName === "input" && /^(hidden|password)$/.test(n.type);
		return `<${n.localName}${[...n.attributes].filter(a => !inspect || /^(id|class|role|type|name|aria-[\w-]+|data-test(id)?|data-cy|for|tabindex|disabled|required|hidden|alt|title|placeholder|checked|selected)$/.test(a.name)).slice(0, 20).map(a => {
			const value = a.name === "value" && secret ? "…" : /^data:/.test(a.value) ? cut(a.value, 30) : cut(a.value, n === e ? 300 : 120);
			return value ? ` ${a.name}="${value.replaceAll('"', "&quot;")}"` : ` ${a.name}`;
		}).join("")}>`;
	};
	const go = (n, depth) => {
		const tag = n.localName;
		if (tag === "script" || tag === "style") return put(`<${tag}>…</${tag}>`);
		const begins = put(open(n));
		if (empty.test(tag)) return begins;
		const children = [...(shadowOf(n) || n).childNodes].filter(c => c.nodeType === 1 || (c.nodeType === 3 && tidy(c.data)));
		let inner = "";
		if (tag === "svg" || (inspect && (tag === "textarea" || n.isContentEditable)) || (depth > 3 && children.length)) inner = "…";
		else for (const [k, c] of children.entries()) {
			if (left < 60) { inner += put(`<!-- ${children.length - k} more -->`); break; }
			inner += c.nodeType === 3 ? put(cut(tidy(c.data), 120)) : go(c, depth + 1);
		}
		return begins + inner + put(`</${tag}>`);
	};
	return cut(go(e, 0), htmlMost + 200);
}

/* --- Where it was written --------------------------------------------------------------------- */

/* A page's own objects, as its scripts see them. Whatever they are made of: what cannot be read is not there. */
const page = o => { try { return o.wrappedJSObject || o; } catch { return o; } };
const get = (o, key) => { try { return o === null || (typeof o !== "object" && typeof o !== "function") ? undefined : Object.getOwnPropertyDescriptor(o, key)?.value; } catch { return undefined; } };
const text = v => typeof v === "string" ? v.slice(0, pathMost) : "";
const count = v => { const n = typeof v === "string" ? parseInt(v, 10) : v; return Number.isInteger(n) && n > 0 && n < 1e7 ? n : undefined; };
const isComponent = name => /^[A-Z][\w$.]{2,60}$/.test(name);
const keyOf = (o, starts) => { try { return Object.keys(o).find(k => starts.some(s => k.startsWith(s))); } catch { return undefined; } };
const above = (e, most, of) => { for (let at = e, up = 0; at && up < most; at = parentOf(at), up++) { const found = of(at, up); if (found) return found; } return null; };

const nameOfType = t => text(get(t, "displayName")) || text(get(t, "name")) || text(get(get(t, "render"), "name")) || text(get(get(t, "type"), "name"));
function stackOf(error) {
	const own = text(error) || text(get(error, "stack"));
	if (own) return own;
	try { return text(Object.getOwnPropertyDescriptor(Error.prototype, "stack")?.get?.call(error)); } catch { return ""; }
}

/* "name@http://localhost:5173/src/App.tsx:12:5" and, by others, "at name (…)". The first that is no library's is where it was written. */
function frameOf(stack) {
	for (const line of stack.slice(0, 6000).split("\n").slice(0, 25)) {
		const m = /^(?:\s*at\s+)?(?:(.*?)(?:@|\s+\())?((?:[a-z][a-z-]*:\/\/|\/).*?):(\d+):(\d+)\)?$/.exec(line.trim());
		if (m && !/node_modules|\/\.vite\/|react-stack|\/chunk-|react(-dom|-jsx)?[._-]|\/@react-refresh|jsx-(dev-)?runtime/.test(m[2])) return {file: m[2].slice(0, pathMost), line: +m[3], column: +m[4]};
	}
	return null;
}

function react(e) {
	const found = above(e, 12, (at, up) => { const o = page(at), key = keyOf(o, ["__reactFiber$", "__reactInternalInstance$"]); return key && {fiber: get(o, key), up}; });
	if (!found) return null;
	const sources = [], names = [];
	let isUsed = false; // the component it is in has been met: where that is used is the second place
	for (let f = found.fiber, k = 0; f && k < 200 && (names.length < 4 || !sources.length); f = get(f, "return"), k++) {
		const type = get(f, "type"), given = get(f, "_debugSource"), stack = get(f, "_debugStack");
		const isOne = typeof type !== "string" && isComponent(nameOfType(type)) && !isUsed;
		isUsed ||= isOne;
		if (!sources.length || isOne) {
			const at = frameOf(stackOf(stack));
			if (text(get(given, "fileName"))) sources.push({by: "react", file: text(get(given, "fileName")), line: count(get(given, "lineNumber")), column: count(get(given, "columnNumber")), up: k + found.up});
			else if (at) sources.push({by: "stack", ...at, up: k + found.up});
		}
		if (typeof type !== "string") { const name = nameOfType(type); if (isComponent(name) && names[names.length - 1] !== name && names.length < 4) names.push(name); }
	}
	return {sources, names};
}

function preact(e) {
	/* The tree hangs on what it was rendered into, and each part of it knows its element: under short names, that stay. */
	const root = above(e, 100, at => get(page(at), "__k") && page(at));
	if (!root) return null;
	const own = page(e), way = [];
	let left = 20000;
	const go = v => {
		if (!v || typeof v !== "object" || left-- < 0) return false;
		way.push(v);
		if (typeof get(v, "type") === "string" && get(v, "__e") === own) return true;
		const inner = get(v, "__k"), n = get(inner, "length") || 0;
		for (let i = 0; i < n; i++) if (go(get(inner, i))) return true;
		way.pop();
		return false;
	};
	if (!go(get(root, "__k"))) return null;
	const sources = [], names = [];
	for (const [up, v] of way.reverse().entries()) {
		const given = get(v, "__source"), name = typeof get(v, "type") === "function" ? nameOfType(get(v, "type")) : "";
		if (!sources.length && text(get(given, "fileName"))) sources.push({by: "preact", file: text(get(given, "fileName")), line: count(get(given, "lineNumber")), column: count(get(given, "columnNumber")), up});
		if (isComponent(name) && names.length < 4) names.push(name);
	}
	return {sources, names};
}

function vue(e) {
	const found = above(e, 30, (at, up) => { const o = page(at), one = get(o, "__vueParentComponent"), old = get(o, "__vue__"); return (one || old) && {one, old, up}; });
	if (!found) return null;
	const sources = [], names = [];
	for (let c = found.one || found.old, k = 0; c && k < 40; c = get(c, found.one ? "parent" : "$parent"), k++) {
		const type = found.one ? get(c, "type") : get(c, "$options"), file = text(get(type, "__file"));
		const name = text(get(type, "name")) || text(get(type, "__name")) || (file.split("/").pop() || "").replace(/\.\w+$/, "");
		if (file && !sources.length) sources.push({by: "vue", file, up: found.up});
		if (isComponent(name) && names.length < 4) names.push(name);
	}
	return {sources, names};
}

function svelte(e) {
	const found = above(e, 6, (at, up) => { const loc = get(get(page(at), "__svelte_meta"), "loc"); return text(get(loc, "file")) && {loc, up}; });
	return found && {sources: [{by: "svelte", file: text(get(found.loc, "file")), line: count(get(found.loc, "line")), column: count(get(found.loc, "column")), up: found.up}], names: []};
}

/* What a tool wrote onto the element: data-source="src/App.tsx:12:5", or the file and the line each by themselves. */
const isFile = /^((?:[a-z]+:\/\/)?[^\t\r\n:"'<>|]*[\w)\]$-]\.(?:[cm]?[jt]sx?|vue|svelte|astro|mdx?|html?|php|erb|haml|slim|twig|py|jinja2?|rb|h?eex|ex|leex|templ|gohtml|tmpl|rs|cshtml|razor|liquid|njk|hbs|ejs|pug|jsp|ftl))(?::(\d+))?(?::(\d+))?(?::|$)/i;
function attribute(e) {
	return above(e, 6, (at, up) => {
		for (const a of at.attributes) {
			if (!/^data-.*(sour|insp|loc|file|path|component|origin|dev|v-)/.test(a.name)) continue;
			const m = isFile.exec(a.value.slice(0, pathMost));
			if (!m) continue;
			let [, file, line, column] = m;
			if (!line) for (const o of at.attributes) {
				if (!/^data-.*(-line|-loc|-start|-column|-col)$/.test(o.name) || o === a) continue;
				const n = /^(\d+)(?::(\d+))?$/.exec(o.value);
				if (n && /col/.test(o.name)) column = n[1];
				else if (n) [, line, column = column] = n;
			}
			return {sources: [{by: "attribute", file, line: count(line), column: count(column), up}], names: []};
		}
		return null;
	});
}

/* The nearest first: what is written on the element itself is more than what is known of the component around it. */
function whenceOf(e) {
	const all = [attribute, react, preact, vue, svelte].map(of => { try { return of(e); } catch { return null; } }).filter(Boolean);
	const sources = all.flatMap(a => a.sources).sort((a, b) => a.up - b.up || (b.line ? 1 : 0) - (a.line ? 1 : 0));
	return {sources: sources.slice(0, 3), names: [...new Set(all.flatMap(a => a.names))].slice(0, 4)};
}

/* The words written right into it, by which it is found in a file: those of its parts stand elsewhere. */
function textsOf(e) {
	const own = n => [...n.childNodes].filter(c => c.nodeType === 3).map(c => tidy(c.data)).filter(s => /\p{L}{2}/u.test(s));
	const all = own(e);
	if (!all.length) for (const inner of [...e.querySelectorAll("*")].slice(0, 40)) { all.push(...own(inner)); if (all.length > 2) break; }
	return all.slice(0, 3).map(s => s.slice(0, 160));
}

const roleOf = (e, kind) => attribute_(e, "role") || (kind === "text" || kind === "" ? "" : kind);
const attribute_ = (e, name) => tidy(e.getAttribute(name));

function describe(e) {
	const kind = kindOf(e) || (/^h[1-6]$/.test(e.localName) ? "heading" : e.localName === "img" ? "picture" : "");
	const {sources, names} = whenceOf(e), box = e.getBoundingClientRect(), parent = parentOf(e), s = getComputedStyle(e);
	const name = nameOf(e, kind), words = wordsOf(e, 400);
	return {
		tag: e.localName, id: e.id.slice(0, 100), classes: classesOf(e).slice(0, 40).map(c => c.slice(0, 80)), role: roleOf(e, kind), name: cut(name, 120), text: cut(words, 300),
		/* What it says is no name of a box that has half the page in it. */
		selector: selectorOf(e), chain: chainOf(e), box: [box.left, box.top, box.width, box.height].map(Math.round), view: [innerWidth, innerHeight],
		styles: stylesOf(e), around: parent && !/^(static|inline)$/.test(s.display) && /flex|grid/.test(getComputedStyle(parent).display) ? {what: short(parent), styles: layoutOf(getComputedStyle(parent))} : undefined,
		rules: rulesOf(e), html: htmlOf(e), sources, components: names,
		clues: {id: e.id.slice(0, 100), marks: ["data-testid", "data-test", "data-cy", "name", "placeholder", "aria-label", "alt", "title"].map(n => attribute_(e, n)).filter(v => v && v.length < 100).slice(0, 4), texts: textsOf(e)},
	};
}

/* Asked for with each move of the pointer to another one: found once. */
const known = new WeakMap();
function componentOf(e) {
	if (!known.has(e)) known.set(e, whenceOf(e).names[0] || "");
	return known.get(e);
}

return {describe, short, componentOf, selectorOf, htmlOf, stylesOf, layoutOf, rulesOf, declarationsOf, whenceOf};
})();
}
