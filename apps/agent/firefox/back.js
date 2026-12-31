/*
 * The add-on's own part: carries what tw-agent asks to the frames of a page, and does
 * what a page cannot: tabs, windows, navigation, requests under way, downloads.
 *
 * It does not run until tw-agent sends Firefox the key named in the manifest, and
 * goes to sleep half a minute after tw-agent has gone. For that nothing but the key
 * is listened to at the top of this file: a listener there would wake it.
 */
"use strict";

browser.commands.onCommand.addListener(connect);

let port = null;
const visit = Math.random();      // the numbers given out are this run's
let next = 1;                     // the next number for an element
const owners = [];                // [first, count, tab, frame]: whose numbers are whose
const scopes = new Map();         // conversation -> window and pending events
const ownersOfTabs = new Map();   // tab -> conversation's state (also after forget)
const ownersOfWindows = new Map();
const tabs = new Map();           // tab -> what is under way in it
const pending = new Set();        // work already received, including opens waiting for an earlier one
const ticket = Symbol();          // follows a request in the background only
const wait = ms => new Promise(done => setTimeout(done, ms));
const idleMost = 120000;          // ms after which a page that nobody asks is left alone
const linesMost = 300, addressMost = 4000; // some addresses are the whole page

function conversation(key = "") {
	if (!scopes.has(key)) scopes.set(key, {home: null, active: true, opened: new Set(), downloads: new Set(), opening: Promise.resolve()});
	return scopes.get(key);
}
const inScope = (id, key) => key === undefined || !ownersOfTabs.has(id) || ownersOfTabs.get(id) === scopes.get(key);
function check(m) {
	if (m[ticket]?.stopped) throw new Error("the owner stopped it");
}
function stopWork({scope = "", all = false}) {
	for (const work of pending) if (all || work.scope === scope) work.stopped = true;
	const ctx = scopes.get(scope);
	for (const t of tabs.values()) if (t.file && (all || t.file.ctx === ctx)) t.file = null;
}
function remember(events, id) {
	if (events.size >= 40) events.delete(events.values().next().value);
	events.add(id);
}

function connect() {
	if (port) return;
	port = browser.runtime.connectNative("tw_agent");
	const line = port;
	line.onDisconnect.addListener(() => {
		stopWork({all: true});
		port = null; shown.end(); often("removeListener"); rare("removeListener");
		clearTimeout(resting); resting = 0;
		for (const tab of asked.keys()) rested(tab);
		asked.clear();
		for (const t of tabs.values()) { t.action = null; t.network = null; t.console = null; t.file = null; }
		for (const ctx of scopes.values()) { ctx.opened.clear(); ctx.downloads.clear(); }
	});
	line.onMessage.addListener(async m => {
		if (m.do === "hello") { next = Math.max(next, m.next || 1); return; }
		const work = m[ticket] = {scope: m.scope ?? ""};
		if (m.do !== "stop" && m.do !== "forget") pending.add(work);
		let answer;
		try {
			if (m.tab !== undefined && !inScope(m.tab, m.scope)) throw new Error("that tab belongs to another conversation");
			answer = await jobs[m.do](m) || {};
			check(m);
		} catch (error) { answer = {why: /Invalid tab ID/.test(error.message) ? "that tab is closed" : error.message || String(error)}; }
		finally { pending.delete(work); }
		if (m.id && line === port) line.postMessage({...answer, id: m.id, next});
	});
	rare("addListener");
}

/* page.js watches a page only while somebody asks about it. */
const rested = tab => browser.tabs.sendMessage(tab, {do: "sleep"}).catch(() => { /* it was never there */ });
const asked = new Map();          // tab -> when it was last asked something
let resting = 0;
function askedNow(tab) {
	often("addListener");
	asked.set(tab, performance.now());
	if (!resting) resting = setTimeout(letRest, idleMost);
}
function letRest() {
	for (const [tab, when] of asked) if (performance.now() - when >= idleMost) {
		asked.delete(tab); rested(tab);
		const t = tabs.get(tab);
		if (t) { t.network = null; t.console = null; }
	}
	resting = asked.size ? setTimeout(letRest, idleMost / 2) : 0;
	if (!asked.size) often("removeListener");
}

/* --- What goes on in a tab ------------------------------------------------------------ */

const stateOf = tab => { if (!tabs.has(tab)) tabs.set(tab, {loading: false, moved: 0, asked: new Set(), had: 0, watching: false}); return tabs.get(tab); };
const slow = ["main_frame", "sub_frame", "xmlhttprequest", "script", "stylesheet"];
const originOf = address => { try { return new URL(address).origin; } catch { return "null"; } };
function resourceAddress(address) {
	try { const url = new URL(address); return /^https?:$/.test(url.protocol) ? (url.origin + url.pathname).slice(0, 300) : url.protocol; } catch { return ""; }
}
function rememberRequest(network, d) {
	if (network.pending.size >= 60) network.pending.delete(network.pending.keys().next().value);
	network.pending.set(d.requestId, d.timeStamp);
}
function finishRequest(network, d) {
	const started = network.pending.get(d.requestId);
	if (started === undefined) return;
	network.pending.delete(d.requestId);
	network.rows.push(`${d.method} ${d.type} ${resourceAddress(d.url)}: ${d.error || d.statusCode || "complete"} (${Math.max(0, Math.round(d.timeStamp - started))} ms)`);
	if (network.rows.length > 40) network.rows.shift();
}

const on = {
	before: d => { const t = tabs.get(d.tabId); if (t && d.frameId === 0) { t.loading = true; t.moved++; t.asked.clear(); } },
	ready: d => { const t = tabs.get(d.tabId); if (t && d.frameId === 0) t.loading = false; },
	request: d => {
		const t = tabs.get(d.tabId);
		if (t?.action && performance.now() - t.acted < 30000 && !/^(xml|script|style)/.test(d.type)) remember(t.action.went, d.url);
		if (t?.network && d.frameId === 0) rememberRequest(t.network, d);
		if (t?.watching && d.type !== "other") { t.asked.add(d.requestId); t.had++; }
	},
	answer: d => {
		const t = tabs.get(d.tabId);
		t?.asked.delete(d.requestId);
		if (t?.network && d.frameId === 0) finishRequest(t.network, d);
	},
	/* What a page opened. Tabs whose opener was the user's only become ours during an agent action. */
	target: d => {
		const t = tabs.get(d.sourceTabId);
		const ctx = ownersOfTabs.get(d.sourceTabId) || (performance.now() - (t?.acted ?? -Infinity) < 10000 && t?.action?.ctx);
		if (!ctx) return;
		ownersOfTabs.set(d.tabId, ctx);
		if (ctx.active) remember(ctx.opened, d.tabId);
	},
	/* A page that comes back out of the memory is not loaded, and says only this. */
	updated: (id, what) => { if (what.status === "complete" && tabs.has(id)) tabs.get(id).loading = false; },
	removed: id => {
		ownersOfTabs.get(id)?.opened.delete(id); ownersOfTabs.delete(id); tabs.delete(id); asked.delete(id);
		let kept = 0;
		for (const range of owners) if (range[2] !== id) owners[kept++] = range;
		owners.length = kept;
	},
	window: id => { const ctx = ownersOfWindows.get(id); if (ctx?.home === id) ctx.home = null; ownersOfWindows.delete(id); },
	/* Firefox gives no source tab for a download. Prefer an exact request and drop
	 * ambiguous matches when two conversations recently used the same origin. */
	download: async d => {
		const from = originOf(d.referrer || d.url.replace(/^blob:/, ""));
		const recent = [...tabs].filter(([, t]) => t.action?.ctx.active && performance.now() - t.acted < 30000);
		let matches = new Set(recent.filter(([, t]) => t.action.went.has(d.url)).map(([, t]) => t.action.ctx));
		if (!matches.size && from !== "null") {
			const possible = await Promise.all(recent.map(async ([id, t]) => {
				const action = t.action;
				const page = await browser.tabs.get(id).catch(() => null);
				return action === t.action && action.ctx.active && page && !page.incognito && originOf(page.url) === from ? action.ctx : null;
			}));
			matches = new Set(possible.filter(Boolean));
		}
		if (matches.size === 1) remember(matches.values().next().value.downloads, d.id);
	},
};

/* What comes seldom is heard as long as tw-agent runs, and what every page of the owner's makes only while somebody asks. */
function rare(how) {
	browser.webNavigation.onCreatedNavigationTarget[how](on.target);
	browser.tabs.onRemoved[how](on.removed);
	browser.windows.onRemoved[how](on.window);
}
let hears = false;
function often(how) {
	const {webNavigation: nav, webRequest: web} = browser, filter = {urls: ["<all_urls>"], types: [...slow, "other"]};
	const adding = how === "addListener";
	if (adding === hears) return;
	hears = adding;
	/* What was under way when nobody listened has long ended, or is said by the tab itself. */
	for (const t of tabs.values()) { t.asked.clear(); t.loading = false; }
	nav.onBeforeNavigate[how](on.before);
	nav.onDOMContentLoaded[how](on.ready);
	nav.onErrorOccurred[how](on.ready);
	web.onBeforeRequest[how](on.request, ...(adding ? [filter] : []));
	web.onCompleted[how](on.answer, ...(adding ? [filter] : []));
	web.onErrorOccurred[how](on.answer, ...(adding ? [filter] : []));
	browser.tabs.onUpdated[how](on.updated);
	browser.downloads.onCreated[how](on.download);
}

/* --- Asking a page ------------------------------------------------------------------------ */

browser.runtime.onMessage.addListener((m, from) => {
	if (m.take === undefined || from.id !== browser.runtime.id || !from.tab) return;
	const last = owners.at(-1);
	if (last && last[0] + last[1] === next && last[2] === from.tab.id && last[3] === from.frameId) last[1] += m.take;
	else owners.push([next, m.take, from.tab.id, from.frameId]);
	next += m.take;
	return Promise.resolve(next - m.take);
});

const closed = "Firefox lets no add-on into this page; a picture of its window shows it";
const silent = "the page does not answer: it is busy";

/* Firefox lets go of pages that nobody has looked at for long: such a one is loaded again. */
async function reload(tab, m) {
	const t = await browser.tabs.get(tab);
	if (!t.discarded) return false;
	check(m);
	/* reload() would leave it empty as long as nobody looks at it. */
	await browser.tabs.update(tab, {url: t.url, loadReplace: true});
	for (let i = 0, began = false; i < 300; i++) {
		check(m);
		await wait(50);
		const now = await browser.tabs.get(tab);
		began = began || now.status === "loading" || i > 40;
		if (began && now.status === "complete") break;
	}
	return true;
}

/* A frame that has not been asked before gets page.js first. */
async function ask(tab, frame, m, limit = 8000) {
	check(m);
	if (m.do !== "inspect" || m.kind === "console" || m.kind === "network") askedNow(tab);
	if (!frame && m.do === "look" && !m.preview) await reload(tab, m);
	const {scope, [ticket]: work, ...question} = m;
	let expired = false;
	const send = () => {
		check(m);
		if (expired) throw new Error(silent);
		return browser.tabs.sendMessage(tab, {...question, visit}, {frameId: frame});
	};
	const answer = (async () => {
		try {
			const result = await send();
			if (!result?.load) return result;
		} catch (error) {
			if (!/Receiving end|establish connection/i.test(error.message)) throw error;
		}
		const files = m.do === "inspect" ? ["/page.js", "/what.js", "/inspect.js"] : ["/page.js"];
		try {
			for (const file of files) {
				check(m);
				if (expired) throw new Error(silent);
				await browser.tabs.executeScript(tab, {file, frameId: frame, matchAboutBlank: true, runAt: "document_start"});
			}
		} catch (e) {
			if (/Missing host permission|not be accessed|Frame not found|No matching message/i.test(e.message)) throw new Error(frame ? "that frame is gone" : closed);
			throw e;
		}
		return send();
	})();
	let clock;
	const result = await Promise.race([answer, new Promise((_, reject) => { clock = setTimeout(() => reject(new Error(silent)), limit); })]).finally(() => { expired = true; clearTimeout(clock); });
	check(m);
	if (!result) throw new Error("the page went away while it was asked");
	if (result.why !== undefined) throw new Error(result.why);
	return result.is;
}

/* Whose a frame is. One that was made by a page, with no address of its own, is that page's. */
async function addressOf(tab, frame, address, frames) {
	if (/^https?:/.test(address) || !frame) return address;
	const all = frames || await browser.webNavigation.getAllFrames({tabId: tab}).catch(() => []) || [];
	for (let f = all.find(a => a.frameId === frame); f; f = all.find(a => a.frameId === f.parentFrameId)) if (/^https?:/.test(f.url)) return f.url;
	return address;
}

function frameOf(tab, n) {
	let low = 0, high = owners.length;
	while (low < high) {
		const mid = (low + high) >>> 1;
		if (owners[mid][0] <= n) low = mid + 1; else high = mid;
	}
	const range = owners[low - 1];
	if (!range || range[2] !== tab || !(n < range[0] + range[1])) throw new Error(`${n} is no number of this page`);
	return range[3];
}

/* The same for the frame an element is in. */
const askAbout = (m, limit) => ask(m.tab, m.n === undefined ? m.frame || 0 : frameOf(m.tab, m.n), m, limit);

/* A line of the page may stand for a frame: its lines take that place. */
async function frames(m, out, frame, sources, depth) {
	const links = [...out.links || []];
	const parts = await Promise.all((out.lines || []).map(async line => {
		if (typeof line === "string") return [line];
		if (depth > 3 || (line.clip && line.clip.right - line.clip.left < 40)) { out.incomplete = true; return []; }
		try {
			const inner = await ask(m.tab, line.frame, {...m, do: "look", part: null, clip: line.clip, show: "list"}, 1500);
			const more = await frames(m, inner, line.frame, sources, depth + 1);
			out.incomplete ||= inner.incomplete;
			out.modal ||= inner.modal;
			if (!more.lines.length) return [];
			const host = new URL(inner.address, "http://x").host;
			links.push(...more.links);
			sources.push({address: await addressOf(m.tab, line.frame, inner.address), text: more.lines.join("\n"), account: inner.account, stranger: inner.stranger, drawn: inner.drawn});
			return [`frame "${line.title || ""}"${host && host !== m.host ? " of " + host : ""}:`, ...more.lines];
		} catch { out.incomplete = true; return []; /* an advertisement that is still loading, or is gone */ }
	}));
	const lines = parts.flat();
	if (depth === 0 && lines.length > linesMost) {
		out.incomplete = true;
		lines.splice(linesMost, Infinity, `(${lines.length - linesMost} more lines: ask with find, or for a part)`);
	}
	return {lines, links};
}

/* Cookies that a script of the page cannot see are what logins are kept in; those of
 * the networks that carry the page are not. */
async function cookies({url: address, cookieStoreId: storeId}) {
	try {
		const all = await browser.cookies.getAll({url: address, storeId, firstPartyDomain: null, partitionKey: {}});
		return all.some(c => c.httpOnly && !/^(__cf|cf_|_cfuvid|AWSALB|ak_|bm_|incap_|visid_|nlbi_|datadome|csrf)/i.test(c.name) && c.value.length >= 16);
	} catch { return false; }
}

function tabInfo(t, ctx) {
	return {tab: t.id, window: t.windowId, title: (t.title || "").slice(0, 300), address: (t.url || "").slice(0, addressMost), active: t.active,
		mine: ctx === undefined ? ownersOfTabs.has(t.id) : ownersOfTabs.get(t.id) === ctx};
}
const about = async (id, ctx) => tabInfo(await browser.tabs.get(id), ctx);

/* Until the page has come to rest after what was done: no change that means anything
 * for `quiet` ms, no request under way that began since, no other page loading. */
async function rest(m) {
	try { return await restOf(m); } finally {
		/* What is pressed there from now on is the owner's. */
		if (!m[ticket]?.stopped) browser.tabs.sendMessage(m.tab, {do: "done", visit}, {frameId: m.frame || 0}).catch(() => { /* it is gone */ });
	}
}
async function restOf(m) {
	const {tab, frame, quiet, first, limit, load} = m;
	const t = stateOf(tab), began = performance.now(), took = () => Math.round(performance.now() - began), moved = t.began ?? t.moved;
	let heard = null, file, changes = 0, how = "quiet", requested = t.had;
	const over = () => took() > (t.loading || t.moved !== moved ? load : limit);
	for (let asked = 0; ; ) {
		check(m);
		if (t.loading) { if (over()) { how = "restless"; break; } await wait(15); continue; }
		let s;
		try { s = await ask(tab, t.moved === moved ? frame || 0 : 0, {do: "state", [ticket]: m[ticket]}, 1500); } catch (error) {
			if (t.loading) continue;
			if (/gone|went away/.test(error.message) && ++asked < 20) { await wait(20); continue; }
			if (error.message === closed) return {rest: "closed", took: took(), moved: t.moved !== moved};
			if (error.message === silent) return {rest: "restless", took: took(), heard, moved: t.moved !== moved};
			return {rest: "gone", took: took(), heard, moved: t.moved !== moved, note: error.message};
		}
		heard = s.heard ?? heard;
		file = s.file ?? file;
		changes = s.changes;
		if (over()) { how = "restless"; break; }
		if (t.asked.size === 0 && !s.loading && s.ago >= quiet && s.frozen) {
			/* Asked again until that timer has had its time. */
			if (!t.frozen) t.frozen = performance.now();
			if (performance.now() - t.frozen < 120) { await wait(15); continue; }
			t.watching = false;
			t.frozen = 0;
			return {rest: "dialog", print: s.print, took: took(), heard, moved: t.moved !== moved};
		}
		t.frozen = 0;
		if (t.asked.size === 0 && !s.loading && s.ago >= quiet) {
			const anything = changes > 0 || t.moved !== moved || requested > 0;
			if (anything || took() >= first) { how = anything ? "quiet" : "unchanged"; break; }
		}
		await wait(Math.max(8, Math.min(quiet - s.ago, 25)));
	}
	t.watching = false;
	return {rest: how, took: took(), heard, file, moved: t.moved !== moved, loading: t.loading};
}

/* Whether the page shows a dialog of its own: "busy" if it says nothing at all, "print" if it is the preview of a print. */
async function modal(tab) {
	let s;
	for (let i = 0; i < 6; i++) {
		try { s = await ask(tab, 0, {do: "state"}, 500); if (!s.frozen) return false; } catch { return "busy"; }
		await wait(20);
	}
	return s.print ? "print" : "dialog";
}

async function begin(tab, frame, ctx, m) {
	check(m);
	const t = stateOf(tab);
	Object.assign(t, {watching: true, had: 0, began: t.moved, acted: performance.now(), action: {ctx, went: new Set()}});
	if (!t.network || t.network.ctx !== ctx) t.network = {ctx, pending: new Map(), rows: []};
	t.asked.clear();
	try { await ask(tab, frame || 0, {do: "begin", [ticket]: m[ticket]}); } catch (error) { if (error.message !== closed) throw error; }
	check(m);
}

const kindsOfInspection = {
	dom: "dom", selector: "dom", css: "css", style: "css", layout: "layout", source: "source", component: "source",
	a11y: "a11y", accessibility: "a11y", performance: "performance", console: "console", network: "network", responsive: "responsive",
	interaction: "interaction", verify: "state", state: "state",
};
async function inspect(m) {
	const kind = Object.hasOwn(kindsOfInspection, m.kind) ? kindsOfInspection[m.kind] : null;
	if (!kind) throw new Error("unknown inspection kind");
	const tab = await browser.tabs.get(m.tab);
	check(m);
	if (tab.incognito || !/^https?:/.test(tab.url)) throw new Error("developer reports are available for regular web pages");
	const frame = m.n === undefined ? m.frame || 0 : frameOf(m.tab, m.n);
	const query = typeof m.query === "string" ? m.query.trim().slice(0, 510) : "";
	let reset = false;
	if (kind === "network" || kind === "console") {
		const t = stateOf(m.tab), ctx = conversation(m.scope);
		if (kind === "console") {
			t.console ??= new Map();
			reset = t.console.get(frame) !== ctx;
			t.console.set(frame, ctx);
		} else if (!frame && t.network?.ctx !== ctx) {
			t.network = {ctx, pending: new Map(), rows: []};
		}
	}
	const out = await ask(m.tab, frame, {do: "inspect", kind, n: m.n, query, reset, equals: m.equals, [ticket]: m[ticket]});
	out.address = (await addressOf(m.tab, frame, out.address)).slice(0, addressMost);
	if (kind === "network" && !frame) {
		const network = tabs.get(m.tab)?.network;
		const live = network?.ctx === scopes.get(m.scope ?? "") ? network : null;
		const rows = live?.rows.filter(s => s.toLowerCase().includes(query.toLowerCase())) || [];
		out.text = [`Observed requests (${rows.length} matching; ${live?.pending.size || 0} in flight)`, ...rows,
			rows.length ? "" : "Request observation starts when the agent acts here or requests a network report.", "", out.text].join("\n").slice(0, 14000);
	}
	return out;
}

const base64 = s => Uint8Array.from(atob(s), c => c.charCodeAt(0));

/* A conversation's first two opens may come together. Only the first creates a window. */
function open(m) {
	const ctx = conversation(m.scope);
	const task = ctx.opening.then(() => openIn(m, ctx));
	ctx.opening = task.then(() => {}, () => {});
	return task;
}
async function openIn(m, ctx) {
	check(m);
	if (!ctx.active) throw new Error("that conversation has ended");
	const home = ctx.home;
	if (home !== null && !await browser.windows.get(home).catch(() => null)) on.window(home);
	check(m);
	let tab, made = false;
	const setHome = id => { ctx.home = id; ownersOfWindows.set(id, ctx); };
	if (m.adopt && ctx.home === null) {
		const blank = (await browser.tabs.query({})).filter(t => !t.incognito && !ownersOfTabs.has(t.id) && !ownersOfWindows.has(t.windowId) &&
			["about:blank", "about:newtab", "about:home"].includes(t.url));
		for (const t of blank.reverse()) if ((await browser.tabs.query({windowId: t.windowId})).length === 1 &&
			!ownersOfTabs.has(t.id) && !ownersOfWindows.has(t.windowId)) {
			check(m);
			if (m.own !== false) setHome(t.windowId);
			ownersOfTabs.set(t.id, ctx);
			tab = t;
			break;
		}
	}
	if (!tab && m.own === false) {
		const how = {windowTypes: ["normal"], populate: true};
		const front = await browser.windows.getLastFocused(how).catch(() => null);
		const accepts = w => w && !w.incognito && (!ownersOfWindows.has(w.id) || ownersOfWindows.get(w.id) === ctx) &&
			!(w.tabs || []).some(t => ownersOfTabs.has(t.id) && ownersOfTabs.get(t.id) !== ctx);
		const w = accepts(front) ? front : (await browser.windows.getAll(how)).find(accepts);
		check(m);
		if (w) tab = await browser.tabs.create({url: "about:blank", windowId: w.id, active: true});
	}
	if (!tab && ctx.home === null) {
		check(m);
		const w = await browser.windows.create({url: "about:blank"});
		setHome(w.id);
		tab = w.tabs[0];
		made = true;
	} else if (!tab) {
		const own = await browser.tabs.query({windowId: ctx.home});
		check(m);
		tab = own.length === 1 && own[0].url === "about:blank" && ownersOfTabs.get(own[0].id) === ctx ?
			own[0] : await browser.tabs.create({url: "about:blank", windowId: ctx.home, active: true});
	}
	ownersOfTabs.set(tab.id, ctx);
	check(m);
	if (!ctx.active) throw new Error("that conversation has ended");
	ctx.opened.delete(tab.id);
	await begin(tab.id, 0, ctx, m).catch(() => {});
	check(m);
	if (m.address !== "about:blank") {
		const t = stateOf(tab.id);
		t.loading = true; t.moved++;
		await browser.tabs.update(tab.id, {url: m.address}).catch(e => { t.loading = false; throw e; });
	}
	return {...await about(tab.id, ctx), made};
}

const jobs = {
	stop: stopWork,
	tabs: async m => {
		const ctx = scopes.get(m.scope ?? "");
		return {tabs: (await browser.tabs.query({})).filter(t => inScope(t.id, m.scope)).map(t => tabInfo(t, ctx || (m.scope === undefined ? undefined : null))), home: ctx?.home ?? null, scoped: true};
	},
	forget: m => {
		stopWork(m);
		const ctx = scopes.get(m.scope ?? "");
		if (!ctx) return;
		ctx.active = false;
		ctx.opened.clear(); ctx.downloads.clear();
		scopes.delete(m.scope ?? "");
		for (const [id, t] of tabs) {
			if (t.action?.ctx === ctx) t.action = null;
			if (t.network?.ctx === ctx) t.network = null;
			for (const [frame, owner] of t.console || []) if (owner === ctx) {
				t.console.delete(frame);
				browser.tabs.sendMessage(id, {do: "inspectStop"}, {frameId: frame}).catch(() => {});
			}
		}
	},
	name: m => browser.windows.update(m.window, {titlePreface: m.title}).then(() => ({})),
	matches: async m => {
		const t = await browser.tabs.get(m.tab);
		const value = m.kind === "title" ? t.title?.replaceAll('"', "'") : t.url;
		if (typeof value !== "string" || t.status === "loading") return {};
		return {matches: value === m.text};
	},
	about: async m => { const t = await browser.tabs.get(m.tab), a = tabInfo(t, m.scope === undefined ? undefined : scopes.get(m.scope) || null); return m.cookies ? {...a, cookies: await cookies(t)} : a; },
	open,
	inspect,
	go: async m => {
		await begin(m.tab, 0, conversation(m.scope), m).catch(() => {});
		check(m);
		const t = stateOf(m.tab), moved = t.moved;
		await browser.tabs.update(m.tab, {url: m.address});
		for (let i = 0; i < 20 && t.moved === moved; i++) await wait(10);
	},
	back: async m => {
		await begin(m.tab, 0, conversation(m.scope), m).catch(() => {});
		const t = stateOf(m.tab), moved = t.moved, was = (await browser.tabs.get(m.tab)).url;
		check(m);
		await browser.tabs.goBack(m.tab);
		for (let i = 0; i < 40 && t.moved === moved && (await browser.tabs.get(m.tab)).url === was; i++) await wait(10);
	},
	/* Only a tab of the agent's own. A page that asks whether it may be left stays. */
	close: async m => {
		await browser.tabs.get(m.tab);
		check(m);
		if (!ownersOfTabs.has(m.tab)) throw new Error("this tab is the owner's: only a tab that you opened is closed");
		if (ownersOfTabs.get(m.tab) !== scopes.get(m.scope ?? "")) throw new Error("that tab belongs to another conversation");
		const gone = browser.tabs.remove(m.tab).catch(() => {});
		await Promise.race([gone, wait(1000)]);
		for (let i = 0; i < 20; i++) { if (!await browser.tabs.get(m.tab).catch(() => null)) return {}; await wait(25); }
		return {asks: true};
	},
	front: async m => { await browser.tabs.update(m.tab, {active: true}); return {}; },

	look: async m => {
		const top = await ask(m.tab, 0, m), sources = [];
		const {lines, links} = m.show !== "list" ? {lines: [], links: []} : await frames({...m, host: new URL(top.address, "http://x").host}, top, 0, sources, 0);
		if (m.show !== "list" && top.text !== undefined) {
			/* A short page may be all frames: theirs is told too. What a picture shows of any of them has to be known at least. */
			const all = await browser.webNavigation.getAllFrames({tabId: m.tab});
			const inside = all.filter(f => f.frameId).slice(0, 40), short = top.text.length < 3000;
			const texts = await Promise.all(inside.map(f => ask(m.tab, f.frameId, {do: "look", show: "text", find: m.find, preview: m.preview, [ticket]: m[ticket]}, short && !f.parentFrameId ? 1500 : 500).catch(() => null)));
			for (const [i, inner] of texts.entries()) if (inner && (inner.drawn || inner.text.trim())) {
				if (short && !inside[i].parentFrameId && inner.text.trim().length > 40) top.text += `\n[frame of ${new URL(inner.address, "http://x").host}]\n${inner.text}`;
				sources.push({address: await addressOf(m.tab, inside[i].frameId, inner.address, all), text: inner.text, account: inner.account, stranger: inner.stranger, drawn: inner.drawn});
			}
		}
		if (m.find && !lines.length && !top.text?.trim()) {
			const nothing = "(nothing on this page has these words" + (top.grows ? `, but more comes as one scrolls: ["scroll", ${JSON.stringify(m.find)}] goes down until they are there)` : ")");
			if (m.show === "list") lines.push(nothing); else top.text = nothing;
		}
		const after = {};
		const ctx = scopes.get(m.scope ?? "");
		const dialog = !m.preview && m.show !== "none" && await modal(m.tab);
		check(m);
		if (dialog) Object.assign(after, {dialog: true, modal: true, print: dialog === "print"});
		if (m.after && !m.preview) {
			const opened = [...ctx?.opened || []], downloads = [...ctx?.downloads || []];
			ctx?.opened.clear(); ctx?.downloads.clear();
			after.opened = [];
			for (const id of opened) if (id !== m.tab) try { after.opened.push(await about(id, ctx)); } catch { /* closed again */ }
			after.downloads = [];
			for (const id of downloads) for (const d of await browser.downloads.search({id})) after.downloads.push({file: d.filename, state: d.state});
			after.gone = [];
			const at = new Map();
			for (const n of m.had || []) {
				let f = -1;
				try { f = frameOf(m.tab, n); } catch { /* no longer known */ }
				if (!at.has(f)) at.set(f, []);
				at.get(f).push(n);
			}
			for (const [f, numbers] of at) try { after.gone.push(...f < 0 ? numbers : await ask(m.tab, f, {do: "gone", numbers}, 1500)); } catch { after.gone.push(...numbers); }
		}
		const [tab, zoom] = await Promise.all([browser.tabs.get(m.tab), browser.tabs.getZoom(m.tab)]);
		return {...top, zoom, lines: m.show === "list" ? lines : undefined, links, sources, cookies: await cookies(tab), ...after, ...tabInfo(tab, ctx || null), address: top.address.slice(0, addressMost)};
	},

	/* Where to click. In a frame, what lies over that frame counts too. */
	where: async m => {
		let frame = m.n === undefined ? 0 : frameOf(m.tab, m.n);
		const ctx = conversation(m.scope);
		await begin(m.tab, frame, ctx, m);
		let at = await ask(m.tab, frame, m);
		for (let depth = 0; at.frame !== undefined && depth < 4; depth++) { frame = at.frame; await begin(m.tab, frame, ctx, m); at = await ask(m.tab, frame, {...m, x: at.x, y: at.y}); }
		const all = frame ? await browser.webNavigation.getAllFrames({tabId: m.tab}) : [];
		for (let f = frame, brought = false; f; ) {
			const parent = all.find(a => a.frameId === f)?.parentFrameId ?? 0;
			const over = await ask(m.tab, parent, {do: "over", frame: f, screenX: at.screenX, screenY: at.screenY});
			if (over !== true && !brought && m.n !== undefined) {
				/* It is in view in its frame, but that frame is not in the page: from the inside to the outside. */
				brought = true;
				for (let g = frame, x = at.inX, y = at.inY; g; ) {
					const its = all.find(a => a.frameId === g)?.parentFrameId ?? 0, spot = await ask(m.tab, its, {do: "bring", frame: g, x, y, [ticket]: m[ticket]});
					({x, y} = spot);
					g = its;
				}
				at = await ask(m.tab, frame, m);
				f = frame;
				continue;
			}
			if (over !== true) throw new Error(`${m.n ?? "that place"} is in a frame that is ${over ? "covered by " + over : "out of view"}`);
			f = parent;
		}
		const t = await browser.tabs.get(m.tab);
		return {...at, address: await addressOf(m.tab, frame, at.address), inFrame: frame, window: t.windowId, active: t.active, zoom: await browser.tabs.getZoom(m.tab)};
	},
	/* What a number stands for: whose page or frame it is in, and whether a password goes there. */
	what: async m => { const at = await askAbout(m); return {...at, address: await addressOf(m.tab, frameOf(m.tab, m.n), at.address)}; },
	/* Whether a dialog of the page's own is open. The first question only winds the clock. */
	asks: async m => { try { await ask(m.tab, 0, {do: "state"}, 500); } catch (error) { return {dialog: error.message === silent}; } await wait(5); const is = await modal(m.tab); return {dialog: !!is, print: is === "print", busy: is === "busy"}; },
	set: async m => { await begin(m.tab, frameOf(m.tab, m.n), conversation(m.scope), m); return askAbout(m); },
	choose: async m => { await begin(m.tab, frameOf(m.tab, m.n), conversation(m.scope), m); return askAbout(m); },
	options: m => askAbout(m),
	kept: m => askAbout(m),
	lost: m => ask(m.tab, m.frame || 0, m),
	under: async m => ({under: await ask(m.tab, m.frame || 0, m)}),
	tick: async m => { await begin(m.tab, frameOf(m.tab, m.n), conversation(m.scope), m); return askAbout(m); },
	scroll: async m => { await begin(m.tab, 0, conversation(m.scope), m); return askAbout(m); },
	dial: m => askAbout(m),
	seek: async m => { await begin(m.tab, 0, conversation(m.scope), m); return askAbout(m); },
	on: async m => ({on: await askAbout(m)}),
	reads: async m => ({reads: await askAbout(m)}),
	enter: async m => {
		const frame = await focusedFrame(m.tab), press = await ask(m.tab, frame, m);
		return {press: press && {...press, address: await addressOf(m.tab, frame, press.address)}};
	},
	/* Of a page that lets no add-on in there is only the address. `inside`: the cursor is in Firefox itself, or in such a page, or
	 * the tools for developers are open and it may be there. A window without the keyboard does not say. */
	focus: async m => {
		const t = await browser.tabs.get(m.tab);
		try {
			const frame = await focusedFrame(m.tab), at = await ask(m.tab, frame, m), top = frame ? await ask(m.tab, 0, m) : at;
			return {...at, page: at.page || top.page, inside: !at.page && !top.page && (top.tools || (await browser.windows.get(t.windowId)).focused), address: await addressOf(m.tab, frame, at.address)};
		} catch (error) { if (error.message !== closed) throw error; return {address: t.url, page: false, inside: true}; }
	},
	begin: async m => { await begin(m.tab, m.frame, conversation(m.scope), m); return {}; },
	rest,
	/* In the page or a frame of it; what goes on meanwhile is said too. */
	has: async m => {
		const t = stateOf(m.tab), busy = {has: false, busy: true, incomplete: true, below: false};
		t.watching = true;
		if (t.loading) return busy;
		const all = (await browser.webNavigation.getAllFrames({tabId: m.tab})).map(f => f.frameId).filter(f => f);
		try {
			const [top, ...inner] = await Promise.all([ask(m.tab, 0, m), ...all.slice(0, 10).map(f => ask(m.tab, f, m, 1000).catch(() => null))]);
			const incomplete = all.length > inner.length || inner.some(i => typeof i?.has !== "boolean");
			return {...top, changes: t.moved * 1e6 + top.changes, busy: t.loading || t.asked.size > 0, incomplete, has: top.has || inner.some(i => i?.has)};
		} catch (error) { if (/gone|went away/.test(error.message)) return busy; throw error; }
	},
	/* Only in pages that were looked at: page.js is there, and is not put into any other for this. */
	link: async m => { for (const t of await browser.tabs.query({})) if (tabs.has(t.id) && inScope(t.id, m.scope)) try { if ((await browser.tabs.sendMessage(t.id, {do: "link", address: m.address, visit}, {frameId: 0}))?.is) return {link: true, from: t.url.slice(0, addressMost)}; } catch { /* not that one */ } return {link: false}; },
	selected: async m => ({selected: await ask(m.tab, m.frame ?? await focusedFrame(m.tab), m)}),
	number: async m => ({line: await ask(m.tab, 0, m)}),

	/* A file comes in pieces, as Firefox takes no message above 1 MB. */
	file: async m => {
		const ctx = conversation(m.scope), t = stateOf(m.tab);
		if (m.first) t.file = {ctx, pieces: []};
		if (t.file?.ctx !== ctx) throw new Error("no file was started for this tab");
		const {pieces} = t.file;
		pieces.push(base64(m.data));
		if (!m.last) return {};
		const bytes = new Uint8Array(pieces.reduce((sum, piece) => sum + piece.length, 0));
		let at = 0;
		for (const piece of pieces) { bytes.set(piece, at); at += piece.length; }
		t.file = null;
		await begin(m.tab, frameOf(m.tab, m.n), ctx, m);
		return askAbout({do: "file", tab: m.tab, n: m.n, name: m.name, type: m.type, bytes: bytes.buffer, [ticket]: m[ticket]});
	},

	/* Of a tab that is not in front, which tw does not see. In the shape asked for. */
	picture: async m => {
		const see = await ask(m.tab, 0, {do: "look", show: "none", preview: true, [ticket]: m[ticket]});
		const w = see.width * m.w / 1000, h = see.height * m.h / 1000;
		const data = await browser.tabs.captureTab(m.tab, {format: "png", rect: {x: see.scroll[0] + see.width * m.x / 1000, y: see.scroll[1] + see.height * m.y / 1000, width: w, height: h}, scale: m.width / w});
		const image = await createImageBitmap(await (await fetch(data)).blob());
		const canvas = document.createElement("canvas");
		canvas.width = m.width; canvas.height = m.height;
		canvas.getContext("2d", {alpha: false}).drawImage(image, 0, 0, m.width, m.height);
		return {png: canvas.toDataURL("image/png").slice(22)};
	},
};

/* --- What the owner shows, and what is waited for (show.js) ----------------------------- */

/* A frame opens a line and is heard as long as that is held. It is while tw-agent has it so, which is while tw draws its
 * frame around the screen, and no longer than the time that was given; a page of a private window never is. */
const shown = {
	lines: new Set(), until: 0, timer: 0, pages: null,
	files: ["/page.js", "/show.js"].map(file => ({file})),
	hears: () => port !== null && performance.now() < shown.until,
	begin: async seconds => {
		shown.end();
		shown.until = performance.now() + Math.min(seconds, 600) * 1000;
		shown.timer = setTimeout(shown.end, Math.min(seconds, 600) * 1000);
		browser.webNavigation.onCommitted.addListener(shown.went);
		const pages = await browser.contentScripts.register({matches: ["<all_urls>"], js: [...shown.files, {code: "globalThis.twShow?.listen();"}], allFrames: true, matchAboutBlank: true, runAt: "document_start"});
		if (!shown.hears()) return void pages.unregister();
		shown.pages = pages;
		/* As many as answer: a tab that nobody has looked at yet has no page to put it into. */
		await Promise.race([wait(3000), Promise.all((await browser.tabs.query({})).filter(t => !t.incognito && !t.discarded).map(t => putInto(t.id, "twShow.listen()").catch(() => {})))]);
	},
	end: () => {
		clearTimeout(shown.timer);
		shown.until = 0;
		shown.pages?.unregister();
		shown.pages = null;
		browser.webNavigation.onCommitted.removeListener(shown.went);
		for (const line of shown.lines) line.disconnect();
		shown.lines.clear();
	},
	/* What the owner typed as an address, or took from their bookmarks. All else comes of a click. */
	went: async d => {
		if (d.frameId || d.url === "about:blank") return;
		const back = d.transitionQualifiers?.includes("forward_back");
		if (back || /^(typed|auto_bookmark|generated|keyword)$/.test(d.transitionType)) shown.tell(d.tabId, back ? {do: "back"} : {do: "go", value: cleanAddress(d.url)});
	},
	tell: async (tab, step) => {
		const t = await browser.tabs.get(tab).catch(() => null);
		/* The agent may be at work meanwhile: what it does is no doing of the owner's. */
		if (!t || t.incognito || !shown.hears() || performance.now() - (tabs.get(tab)?.acted ?? -Infinity) < 1500) return;
		port.postMessage({shown: {...step, tab, title: t.title.slice(0, 120), address: cleanAddress(t.url)}});
	},
};
browser.runtime.onConnect.addListener(line => {
	const tab = line.sender?.tab;
	if (line.name !== "show" || line.sender.id !== browser.runtime.id || !tab || tab.incognito || !shown.hears()) return void line.disconnect();
	shown.lines.add(line);
	line.onDisconnect.addListener(() => shown.lines.delete(line));
	line.onMessage.addListener(step => shown.tell(tab.id, step));
	line.postMessage({});
});

/* An address without what lets somebody in: keys and tokens stand there. */
function cleanAddress(address) {
	let url;
	try { url = new URL(address); } catch { return ""; }
	if (!/^https?:$/.test(url.protocol)) return url.protocol + "//";
	url.username = url.password = "";
	const secret = (k, v) => /tok|key|auth|sig|sess|sid$|code|pass|secret|jwt|ticket|otp|nonce|^state$/i.test(k) || (v.length >= 32 && !/[\s,]/.test(v));
	for (const [k, v] of [...url.searchParams]) if (secret(k, v)) url.searchParams.delete(k);
	if (/=/.test(url.hash) || url.hash.length > 60) url.hash = "";
	return url.href.slice(0, 600);
}

/* Runs a line of code beside show.js, in the page and each frame of it. */
async function putInto(tab, code, allFrames = true) {
	const how = {allFrames, matchAboutBlank: true, runAt: "document_start"};
	try { for (const {file} of shown.files) await browser.tabs.executeScript(tab, {...how, file}); } catch (error) { throw new Error(/Missing host permission|not be accessed|No matching message/i.test(error.message) ? closed : error.message); }
	return browser.tabs.executeScript(tab, {...how, code});
}

Object.assign(jobs, {
	show: async m => { if (m.seconds > 0) await shown.begin(m.seconds); else shown.end(); return {}; },
	/* One look at what is waited for in a tab, which stays where it is: whether a text is there, or what a place says. Where
	 * `anew` is set the page is loaded again first, if nobody is looking at it and nothing is written in it. */
	await: async m => {
		let t = await browser.tabs.get(m.tab);
		if (t.incognito) throw new Error("that tab is in a private window: nothing is waited for there");
		let anew = await reload(m.tab, m);
		if (m.anew && !anew && !(t.active && (await browser.windows.get(t.windowId)).focused) && !(await putInto(m.tab, "twShow.written()")).some(Boolean)) {
			check(m);
			await browser.tabs.reload(m.tab);
			anew = true;
			for (let i = 0, began = false; i < 300; i++) { await wait(50); const {status} = await browser.tabs.get(m.tab); began ||= status === "loading" || i > 20; if (began && status === "complete") break; }
			await wait(1000); // many pages fetch what they show only then
		}
		t = await browser.tabs.get(m.tab);
		if (t.status === "loading" && !anew) return {loading: true};
		if (m.text !== undefined) return {has: (await putInto(m.tab, `twShow.has(${JSON.stringify(m.text)})`)).some(Boolean)};
		const frame = m.n === undefined ? m.frame || 0 : frameOf(m.tab, m.n);
		if (m.n !== undefined && frame) await browser.tabs.executeScript(m.tab, {file: "/show.js", frameId: frame, matchAboutBlank: true});
		const code = {code: `twShow.place(${m.n ?? null}, ${JSON.stringify(m.path || "")})`, frameId: frame, matchAboutBlank: true};
		await putInto(m.tab, "0", false);
		const [place] = await browser.tabs.executeScript(m.tab, code);
		return place ? {...place, frame} : {path: "", words: "", frame};
	},
});

/* The frame that has the cursor, also when the owner's keyboard is in another window. */
async function focusedFrame(tab) {
	let frame = 0;
	for (let depth = 0; depth < 5; depth++) {
		const at = await ask(tab, frame, {do: "focus"}, 1500);
		if (at.frame === undefined) break;
		frame = at.frame;
	}
	return frame;
}
