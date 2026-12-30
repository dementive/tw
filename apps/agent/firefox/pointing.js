/*
 * The background's part of pointing (docs/agent.md, `point`): begins it in every tab that is in front of its window, makes
 * the picture of what was clicked, and tells tw-agent. It goes on in the tab that the owner turns to, and in a page that
 * is loaded again. Behind back.js, whose names it has.
 */
"use strict";

let pointing = null;      // {count, tabs}: while something is pointed at
let telling = Promise.resolve(); // one after the other, in the order they were clicked
const cross = "* { cursor: crosshair !important; }";
const cursor = {code: cross, allFrames: true, matchAboutBlank: true, cssOrigin: "user", runAt: "document_start"};
const later = {
	activated: ({tabId}) => pointIn(tabId).catch(() => { /* a page of Firefox's own */ }),
	updated: (tab, what, now) => { if (what.status === "complete" && now.active) pointIn(tab).catch(() => {}); },
	window: async id => { if (id < 0) return; const [t] = await browser.tabs.query({windowId: id, active: true}); if (t) pointIn(t.id).catch(() => {}); },
};
function hearLater(how) {
	browser.tabs.onActivated[how](later.activated);
	browser.tabs.onUpdated[how](later.updated);
	browser.windows.onFocusChanged[how](later.window);
}

const framesOf = async tab => (await browser.webNavigation.getAllFrames({tabId: tab}).catch(() => []) || []).map(f => f.frameId);
/* In each frame of it. One that is loading, or of a kind that takes no script, is passed over. */
const askAll = async (tab, m) => Promise.all((await framesOf(tab)).map(f => ask(tab, f, m, 1500).catch(() => null)));

async function bring(tab) {
	const all = {allFrames: true, matchAboutBlank: true, runAt: "document_start"};
	try { for (const file of ["/page.js", "/what.js", "/point.js"]) await browser.tabs.executeScript(tab, {...all, file}); } catch (error) {
		throw new Error(/Missing host permission|not be accessed|No matching message/i.test(error.message) ? "Firefox lets no add-on into this page" : error.message);
	}
}
async function pointIn(tab) {
	await bring(tab);
	if (!pointing) return;
	if (!pointing.tabs.has(tab)) { pointing.tabs.add(tab); await browser.tabs.insertCSS(tab, cursor).catch(() => {}); }
	else await browser.tabs.removeCSS(tab, cursor).then(() => browser.tabs.insertCSS(tab, cursor)).catch(() => {});
	await askAll(tab, {do: "point"});
	/* It may have been over by then. */
	if (!pointing) await askAll(tab, {do: "pointOver"});
}
async function pointEnd(how) {
	if (!pointing) return;
	const {tabs: all} = pointing;
	pointing = null;
	hearLater("removeListener");
	await Promise.all([...all].map(async tab => { await browser.tabs.removeCSS(tab, cursor).catch(() => {}); await askAll(tab, {do: "pointOver"}).catch(() => {}); }));
	telling = telling.then(() => { port?.postMessage({event: "point", is: "over", how}); });
}

jobs.point = async m => {
	asking = null;
	if (m.end) { await pointEnd("asked"); return {}; }
	const front = await browser.windows.getLastFocused({windowTypes: ["normal"]}), all = await browser.tabs.query({active: true});
	const own = all.find(t => t.windowId === front.id);
	if (!own) throw new Error("there is no page in front in Firefox");
	if (!pointing) {
		pointing = {count: 0, tabs: new Set()};
		hearLater("addListener");
		port.onDisconnect.addListener(() => pointEnd("gone"));
	}
	try { await pointIn(own.id); } catch (error) { await pointEnd("closed"); throw error; }
	/* The others beside it, if they can be. */
	for (const t of all) if (t !== own) pointIn(t.id).catch(() => {});
	return {tab: own.id, window: own.windowId};
};

/* The place with what is around it, and a line around the thing itself. `at`, `part`: in what is seen of the page. */
async function pictureOf(tab, at, part) {
	const see = await ask(tab, 0, {do: "look", show: "none"});
	const left = Math.max(0, see.scroll[0] + part.x), top = Math.max(0, see.scroll[1] + part.y), width = part.x + see.scroll[0] + part.width - left, height = part.y + see.scroll[1] + part.height - top;
	/* Small things larger than they are, and none larger than a model looks at. */
	const scale = Math.min(Math.max(see.ratio, 480 / width), 3, 1280 / width, 960 / height);
	await askAll(tab, {do: "pointHide", is: true});
	let data;
	try { data = await browser.tabs.captureTab(tab, {format: "png", rect: {x: left, y: top, width, height}, scale}); } finally { await askAll(tab, {do: "pointHide", is: false}); }
	const image = await createImageBitmap(await (await fetch(data)).blob()), canvas = document.createElement("canvas"), pen = canvas.getContext("2d", {alpha: false});
	canvas.width = image.width; canvas.height = image.height;
	pen.drawImage(image, 0, 0);
	const by = image.width / width, x = (at.x + see.scroll[0] - left) * by, y = (at.y + see.scroll[1] - top) * by;
	for (const [colour, thick, out] of [["#000", 5, 3.5], ["#ff3ea5", 3, 3.5]]) { pen.strokeStyle = colour; pen.lineWidth = thick; pen.strokeRect(x - out, y - out, at.width * by + 2 * out, at.height * by + 2 * out); }
	return {width: canvas.width, height: canvas.height, png: canvas.toDataURL("image/png").slice(22)};
}

async function took(m, tab, frame, n) {
	const said = {event: "pointed", ...await about(tab), more: m.more, count: n, thing: m.thing, seen: m.seen, drawn: false};
	if (frame) said.frame = await addressOf(tab, frame, m.address.slice(0, addressMost));
	try {
		const top = await ask(tab, 0, {do: "pointWhere"});
		/* What is counted in a frame begins where that begins. */
		const dx = m.screen[0] - top.screen[0], dy = m.screen[1] - top.screen[1], moved = r => ({...r, x: r.x + dx, y: r.y + dy});
		const part = moved(m.part);
		said.picture = await pictureOf(tab, moved(m.box), part);
		/* What it shows can be read too, and what is in other frames or drawn there is not known. */
		const shows = await ask(tab, 0, {do: "pointSeen", part: [part.x * 1000 / top.width, part.y * 1000 / top.height, part.width * 1000 / top.width, part.height * 1000 / top.height]});
		if (frame) said.around = shows.seen;
		said.drawn = shows.unknown || m.unknown;
	} catch (error) { said.blind = error.message; }
	port?.postMessage(said);
}

browser.runtime.onMessage.addListener((m, from) => {
	if (m.point === undefined || from.id !== browser.runtime.id || !from.tab || !pointing) return;
	const tab = from.tab.id;
	if (m.point === "over") pointEnd(m.how);
	else if (m.point === "key") (async () => {
		const all = await framesOf(tab), has = await Promise.all(all.map(f => ask(tab, f, {do: "pointHas"}, 1500).catch(() => false))), k = has.indexOf(true);
		await ask(tab, k < 0 ? 0 : all[k], {do: "pointKey", key: m.key, shift: m.shift});
	})().catch(() => {});
	else if (m.point === "took") {
		const n = ++pointing.count;
		telling = telling.then(() => took(m, tab, from.frameId, n)).catch(() => {});
		if (!m.more) pointEnd("done");
		return Promise.resolve(n);
	}
});

/* The key for it. tw-agent asks the app, which knows for whom it is, and that begins it. */
let asking = null;
browser.commands.onCommand.addListener(async name => {
	if (name !== "point") return;
	if (pointing) return pointEnd("key");
	const [tab] = await browser.tabs.query({active: true, lastFocusedWindow: true});
	if (!tab) return;
	const mine = asking = {};
	connect();
	port.postMessage({event: "point", is: "asked", ...await about(tab.id)});
	for (let i = 0; i < 40 && asking === mine && port; i++) await wait(100);
	if (asking !== mine) return;
	asking = null;
	await bring(tab.id).then(() => ask(tab.id, 0, {do: "pointSay", text: port ? "The app did not answer." : "The app is not running. Mod+A starts it."})).catch(() => {});
});
