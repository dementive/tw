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
const mine = new Set();           // tabs the agent opened, or that came of one
let home = null;                  // the agent's own window
const tabs = new Map();           // tab -> what is under way in it
let opened = [], downloads = [];  // since the last look after a step, and of what the agent did
let acted = -Infinity;            // when it last did something
const wait = ms => new Promise(done => setTimeout(done, ms));
const idleMost = 120000;          // ms after which a page that nobody asks is left alone
const linesMost = 300, addressMost = 4000; // some addresses are the whole page

function connect() {
	if (port) return;
	port = browser.runtime.connectNative("tw_agent");
	port.onDisconnect.addListener(() => { port = null; shown.end(); often("removeListener"); rare("removeListener"); clearTimeout(resting); resting = 0; browser.tabs.query({}).then(all => all.forEach(t => rested(t.id))); });
	port.onMessage.addListener(async m => {
		if (m.do === "hello") { next = Math.max(next, m.next || 1); return; }
		let answer;
		try { answer = await jobs[m.do](m) || {}; } catch (error) { answer = {why: /Invalid tab ID/.test(error.message) ? "that tab is closed" : error.message || String(error)}; }
		if (m.id) port?.postMessage({...answer, id: m.id, next});
	});
	rare("addListener");
	often("addListener");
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
	for (const [tab, when] of asked) if (performance.now() - when >= idleMost) { asked.delete(tab); rested(tab); }
	resting = asked.size ? setTimeout(letRest, idleMost / 2) : 0;
	if (!asked.size) often("removeListener");
}

/* --- What goes on in a tab ------------------------------------------------------------ */

const stateOf = tab => { if (!tabs.has(tab)) tabs.set(tab, {loading: false, moved: 0, asked: new Set(), had: 0, watching: false, went: []}); return tabs.get(tab); };
const slow = ["main_frame", "sub_frame", "xmlhttprequest", "script", "stylesheet"];
const originOf = address => { try { return new URL(address).origin; } catch { return "null"; } };

const on = {
	before: d => { if (d.frameId === 0) { const t = stateOf(d.tabId); t.loading = true; t.moved++; t.asked.clear(); } },
	ready: d => { if (d.frameId === 0) stateOf(d.tabId).loading = false; },
	request: d => {
		const t = tabs.get(d.tabId);
		if (t && !/^(xml|script|style)/.test(d.type)) t.went = [...t.went.slice(-20), d.url];
		if (t?.watching && d.type !== "other") { t.asked.add(d.requestId); t.had++; }
	},
	answer: d => tabs.get(d.tabId)?.asked.delete(d.requestId),
	/* What a page opened. The owner opens tabs too, also beside the agent's: those are nobody's business. */
	target: d => { if (mine.has(d.sourceTabId)) mine.add(d.tabId); if (mine.has(d.sourceTabId) || lately(d.sourceTabId)) came(d.tabId); },
	/* A page that comes back out of the memory is not loaded, and says only this. */
	updated: (id, what) => { if (what.status === "complete" && tabs.has(id)) stateOf(id).loading = false; },
	removed: id => { mine.delete(id); tabs.delete(id); asked.delete(id); opened = opened.filter(t => t !== id); },
	window: id => { if (id === home) home = null; },
	/* Firefox does not say which tab a download is of: one that the agent has just worked in asked for that address, or it
	 * comes from the page there. */
	download: async d => {
		const from = originOf(d.referrer || d.url.replace(/^blob:/, ""));
		for (const [id, t] of tabs) if (performance.now() - (t.acted ?? -Infinity) < 30000) {
			const page = await browser.tabs.get(id).catch(() => null);
			if (t.went.includes(d.url) || (from !== "null" && page && originOf(page.url) === from)) return void downloads.push(d.id);
		}
	},
};
const lately = tab => performance.now() - (tabs.get(tab)?.acted ?? -Infinity) < 10000;
const came = id => { if (!opened.includes(id)) opened.push(id); };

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
	for (const [id, t] of tabs) { t.asked.clear(); t.loading = false; if (adding) browser.tabs.get(id).then(now => { t.loading ||= now.status === "loading"; }).catch(() => tabs.delete(id)); }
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
	owners.push([next, m.take, from.tab.id, from.frameId]);
	next += m.take;
	return Promise.resolve(next - m.take);
});

const closed = "Firefox lets no add-on into this page; a picture of its window shows it";
const silent = "the page does not answer: it is busy";

/* Firefox lets go of pages that nobody has looked at for long: such a one is loaded again. */
async function reload(tab) {
	const t = await browser.tabs.get(tab);
	if (!t.discarded) return false;
	/* reload() would leave it empty as long as nobody looks at it. */
	await browser.tabs.update(tab, {url: t.url, loadReplace: true});
	for (let i = 0, began = false; i < 300; i++) {
		await wait(50);
		const now = await browser.tabs.get(tab);
		began = began || now.status === "loading" || i > 40;
		if (began && now.status === "complete") break;
	}
	return true;
}

/* A frame that has not been asked before gets page.js first. */
async function ask(tab, frame, m, limit = 8000) {
	askedNow(tab);
	if (!frame && m.do === "look") await reload(tab);
	const send = () => browser.tabs.sendMessage(tab, {...m, visit}, {frameId: frame});
	const answer = (async () => {
		try { return await send(); } catch (error) {
			if (!/Receiving end|establish connection/i.test(error.message)) throw error;
			try { await browser.tabs.executeScript(tab, {file: "/page.js", frameId: frame, matchAboutBlank: true, runAt: "document_start"}); } catch (e) {
				if (/Missing host permission|not be accessed|Frame not found|No matching message/i.test(e.message)) throw new Error(frame ? "that frame is gone" : closed);
				throw e;
			}
			return send();
		}
	})();
	const result = await Promise.race([answer, wait(limit).then(() => { throw new Error(silent); })]);
	if (!result) throw new Error("the page went away while it was asked");
	if (result.why !== undefined) throw new Error(result.why);
	return result.is;
}

/* Whose a frame is. One that was made by a page, with no address of its own, is that page's. */
async function addressOf(tab, frame, address) {
	if (/^https?:/.test(address) || !frame) return address;
	const all = await browser.webNavigation.getAllFrames({tabId: tab}).catch(() => []) || [];
	for (let f = all.find(a => a.frameId === frame); f; f = all.find(a => a.frameId === f.parentFrameId)) if (/^https?:/.test(f.url)) return f.url;
	return address;
}

const frameOf = (tab, n) => { const o = owners.find(o => o[2] === tab && n >= o[0] && n < o[0] + o[1]); if (!o) throw new Error(`${n} is no number of this page`); return o[3]; };

/* The same for the frame an element is in. */
const askAbout = (m, limit) => ask(m.tab, m.n === undefined ? m.frame || 0 : frameOf(m.tab, m.n), m, limit);

/* A line of the page may stand for a frame: its lines take that place. */
async function frames(m, out, frame, sources, depth) {
	const links = [...out.links || []];
	const parts = await Promise.all((out.lines || []).map(async line => {
		if (typeof line === "string") return [line];
		if (depth > 3 || (line.clip && line.clip.right - line.clip.left < 40)) return [];
		try {
			const inner = await ask(m.tab, line.frame, {...m, do: "look", part: null, clip: line.clip, show: "list"}, 1500);
			const more = await frames(m, inner, line.frame, sources, depth + 1);
			if (!more.lines.length) return [];
			const host = new URL(inner.address, "http://x").host;
			links.push(...more.links);
			sources.push({address: await addressOf(m.tab, line.frame, inner.address), text: more.lines.join("\n"), account: inner.account, stranger: inner.stranger, drawn: inner.drawn});
			return [`frame "${line.title || ""}"${host && host !== m.host ? " of " + host : ""}:`, ...more.lines];
		} catch { return []; /* an advertisement that is still loading, or is gone */ }
	}));
	const lines = parts.flat();
	if (depth === 0 && lines.length > linesMost) lines.splice(linesMost, Infinity, `(${lines.length - linesMost} more lines: ask with find, or for a part)`);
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

const about = async id => { const t = await browser.tabs.get(id); return {tab: t.id, window: t.windowId, title: t.title.slice(0, 300), address: t.url.slice(0, addressMost), active: t.active, mine: mine.has(t.id)}; };

/* Until the page has come to rest after what was done: no change that means anything
 * for `quiet` ms, no request under way that began since, no other page loading. */
async function rest(m) {
	try { return await restOf(m); } finally {
		/* What is pressed there from now on is the owner's. */
		browser.tabs.sendMessage(m.tab, {do: "done", visit}, {frameId: m.frame || 0}).catch(() => { /* it is gone */ });
	}
}
async function restOf({tab, frame, quiet, first, limit, load}) {
	const t = stateOf(tab), began = performance.now(), took = () => Math.round(performance.now() - began), moved = t.began ?? t.moved;
	let heard = null, file, changes = 0, how = "quiet", requested = t.had;
	const over = () => took() > (t.loading || t.moved !== moved ? load : limit);
	for (let asked = 0; ; ) {
		if (t.loading) { if (over()) { how = "restless"; break; } await wait(15); continue; }
		let s;
		try { s = await ask(tab, t.moved === moved ? frame || 0 : 0, {do: "state"}, 1500); } catch (error) {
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

async function begin(tab, frame) {
	const t = stateOf(tab);
	Object.assign(t, {watching: true, had: 0, began: t.moved, acted: performance.now()});
	acted = performance.now();
	t.asked.clear();
	try { await ask(tab, frame || 0, {do: "begin"}); } catch (error) { if (error.message !== closed) throw error; }
}

const base64 = s => Uint8Array.from(atob(s), c => c.charCodeAt(0));
let pieces = [];

const jobs = {
	tabs: async () => ({tabs: await Promise.all((await browser.tabs.query({})).map(t => about(t.id))), home}),
	name: m => browser.windows.update(m.window, {titlePreface: m.title}).then(() => ({})),
	about: async m => { const a = await about(m.tab); return m.cookies ? {...a, cookies: await cookies(await browser.tabs.get(m.tab))} : a; },

	/* The agent's tabs live in a window of its own, made when it is first needed. */
	open: async m => {
		if (home !== null && !await browser.windows.get(home).catch(() => null)) home = null;
		let tab, made = false;
		if (m.adopt) {
			const blank = (await browser.tabs.query({})).filter(t => t.url === "about:blank" || t.url === "about:newtab" || t.url === "about:home");
			for (const t of blank.reverse()) if ((await browser.tabs.query({windowId: t.windowId})).length === 1) { home = t.windowId; tab = t; break; }
		}
		if (m.own === false) {
			const front = await browser.windows.getLastFocused().catch(() => null);
			tab = await browser.tabs.create({url: "about:blank", active: true, ...(front && front.id !== home ? {windowId: front.id} : {})});
		} else if (!tab && home === null) {
			const w = await browser.windows.create({url: "about:blank"});
			home = w.id; tab = w.tabs[0]; made = true;
		} else if (!tab) {
			const own = await browser.tabs.query({windowId: home});
			tab = made || (own.length === 1 && own[0].url === "about:blank") ? own[0] : await browser.tabs.create({url: "about:blank", windowId: home, active: true});
		}
		mine.add(tab.id);
		opened = opened.filter(t => t !== tab.id);
		await begin(tab.id).catch(() => {});
		if (m.address !== "about:blank") { stateOf(tab.id).loading = true; stateOf(tab.id).moved++; await browser.tabs.update(tab.id, {url: m.address}).catch(e => { stateOf(tab.id).loading = false; throw e; }); }
		return about(tab.id);
	},
	go: async m => { await begin(m.tab).catch(() => {}); const t = stateOf(m.tab), moved = t.moved; await browser.tabs.update(m.tab, {url: m.address}); for (let i = 0; i < 20 && t.moved === moved; i++) await wait(10); return {}; },
	back: async m => { await begin(m.tab).catch(() => {}); const t = stateOf(m.tab), moved = t.moved, was = (await browser.tabs.get(m.tab)).url; await browser.tabs.goBack(m.tab); for (let i = 0; i < 40 && t.moved === moved && (await browser.tabs.get(m.tab)).url === was; i++) await wait(10); return {}; },
	/* Only a tab of the agent's own. A page that asks whether it may be left stays. */
	close: async m => {
		await browser.tabs.get(m.tab);
		if (!mine.has(m.tab)) throw new Error("this tab is the owner's: only a tab that you opened is closed");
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
			const inside = (await browser.webNavigation.getAllFrames({tabId: m.tab})).filter(f => f.frameId).slice(0, 40), short = top.text.length < 3000;
			const texts = await Promise.all(inside.map(f => ask(m.tab, f.frameId, {do: "look", show: "text", find: m.find}, short && !f.parentFrameId ? 1500 : 500).catch(() => null)));
			for (const [i, inner] of texts.entries()) if (inner && (inner.drawn || inner.text.trim())) {
				if (short && !inside[i].parentFrameId && inner.text.trim().length > 40) top.text += `\n[frame of ${new URL(inner.address, "http://x").host}]\n${inner.text}`;
				sources.push({address: await addressOf(m.tab, inside[i].frameId, inner.address), text: inner.text, account: inner.account, stranger: inner.stranger, drawn: inner.drawn});
			}
		}
		if (m.find && !lines.length && !top.text?.trim()) {
			const nothing = "(nothing on this page has these words" + (top.grows ? `, but more comes as one scrolls: ["scroll", ${JSON.stringify(m.find)}] goes down until they are there)` : ")");
			if (m.show === "list") lines.push(nothing); else top.text = nothing;
		}
		const after = {};
		const dialog = m.show !== "none" && await modal(m.tab);
		if (dialog) Object.assign(after, {dialog: true, print: dialog === "print"});
		if (m.after) {
			after.opened = [];
			for (const id of opened) if (id !== m.tab) try { after.opened.push(await about(id)); } catch { /* closed again */ }
			after.downloads = [];
			for (const id of downloads) for (const d of await browser.downloads.search({id})) after.downloads.push({file: d.filename, state: d.state});
			opened = []; downloads = [];
			after.gone = [];
			const at = new Map();
			for (const n of m.had || []) { let f = -1; try { f = frameOf(m.tab, n); } catch { /* no longer known */ } at.set(f, [...at.get(f) || [], n]); }
			for (const [f, numbers] of at) try { after.gone.push(...f < 0 ? numbers : await ask(m.tab, f, {do: "gone", numbers}, 1500)); } catch { after.gone.push(...numbers); }
		}
		return {...top, zoom: await browser.tabs.getZoom(m.tab), lines: m.show === "list" ? lines : undefined, links, sources, cookies: await cookies(await browser.tabs.get(m.tab)), ...after, ...await about(m.tab), address: top.address.slice(0, addressMost)};
	},

	/* Where to click. In a frame, what lies over that frame counts too. */
	where: async m => {
		let frame = m.n === undefined ? 0 : frameOf(m.tab, m.n);
		await begin(m.tab, frame);
		let at = await ask(m.tab, frame, m);
		for (let depth = 0; at.frame !== undefined && depth < 4; depth++) { frame = at.frame; await begin(m.tab, frame); at = await ask(m.tab, frame, {...m, x: at.x, y: at.y}); }
		const all = frame ? await browser.webNavigation.getAllFrames({tabId: m.tab}) : [];
		for (let f = frame, brought = false; f; ) {
			const parent = all.find(a => a.frameId === f)?.parentFrameId ?? 0;
			const over = await ask(m.tab, parent, {do: "over", frame: f, screenX: at.screenX, screenY: at.screenY});
			if (over !== true && !brought && m.n !== undefined) {
				/* It is in view in its frame, but that frame is not in the page: from the inside to the outside. */
				brought = true;
				for (let g = frame, x = at.inX, y = at.inY; g; ) {
					const its = all.find(a => a.frameId === g)?.parentFrameId ?? 0, spot = await ask(m.tab, its, {do: "bring", frame: g, x, y});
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
	set: async m => { await begin(m.tab, frameOf(m.tab, m.n)); return askAbout(m); },
	choose: async m => { await begin(m.tab, frameOf(m.tab, m.n)); return askAbout(m); },
	options: m => askAbout(m),
	kept: m => askAbout(m),
	lost: m => ask(m.tab, m.frame || 0, m),
	under: async m => ({under: await ask(m.tab, m.frame || 0, m)}),
	tick: async m => { await begin(m.tab, frameOf(m.tab, m.n)); return askAbout(m); },
	scroll: async m => { await begin(m.tab); return askAbout(m); },
	dial: m => askAbout(m),
	seek: async m => { await begin(m.tab); return askAbout(m); },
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
	begin: async m => { await begin(m.tab, m.frame); return {}; },
	rest,
	/* In the page or a frame of it; what goes on meanwhile is said too. */
	has: async m => {
		const t = stateOf(m.tab), busy = {has: false, busy: true, below: false};
		t.watching = true;
		if (t.loading) return busy;
		const all = (await browser.webNavigation.getAllFrames({tabId: m.tab})).map(f => f.frameId).filter(f => f).slice(0, 10);
		try {
			const [top, ...inner] = await Promise.all([ask(m.tab, 0, m), ...all.map(f => ask(m.tab, f, m, 1000).catch(() => null))]);
			return {...top, changes: t.moved * 1e6 + top.changes, busy: t.asked.size > 0, has: top.has || inner.some(i => i?.has)};
		} catch (error) { if (/gone|went away/.test(error.message)) return busy; throw error; }
	},
	/* Only in pages that were looked at: page.js is there, and is not put into any other for this. */
	link: async m => { for (const t of await browser.tabs.query({})) if (tabs.has(t.id)) try { if ((await browser.tabs.sendMessage(t.id, {...m, visit}, {frameId: 0}))?.is) return {link: true, from: t.url.slice(0, addressMost)}; } catch { /* not that one */ } return {link: false}; },
	selected: async m => ({selected: await ask(m.tab, m.frame ?? await focusedFrame(m.tab), m)}),
	number: async m => ({line: await ask(m.tab, 0, m)}),

	/* A file comes in pieces, as Firefox takes no message above 1 MB. */
	file: async m => {
		if (m.first) pieces = [];
		pieces.push(base64(m.data));
		if (!m.last) return {};
		const bytes = new Uint8Array(pieces.reduce((sum, piece) => sum + piece.length, 0));
		let at = 0;
		for (const piece of pieces) { bytes.set(piece, at); at += piece.length; }
		pieces = [];
		await begin(m.tab, frameOf(m.tab, m.n));
		return askAbout({do: "file", tab: m.tab, n: m.n, name: m.name, type: m.type, bytes: bytes.buffer});
	},

	/* Of a tab that is not in front, which tw does not see. In the shape asked for. */
	picture: async m => {
		const see = await ask(m.tab, 0, {do: "look", show: "none"});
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
		let anew = await reload(m.tab);
		if (m.anew && !anew && !(t.active && (await browser.windows.get(t.windowId)).focused) && !(await putInto(m.tab, "twShow.written()")).some(Boolean)) {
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
