// Exercise the add-on's real message handler, holding Firefox promises at
// points where a cancellation in the real browser would be a timing race.
import assert from "node:assert/strict";
import {readFileSync} from "node:fs";
import {runInNewContext} from "node:vm";

const listener = () => ({addListener(fn) { this.fire = fn; }, removeListener() {}});
const answers = new Map(), changed = [], created = [];
const line = {onMessage: listener(), onDisconnect: listener(), postMessage: m => answers.set(m.id, m)};
let pause;
const browser = {
	commands: {onCommand: listener()},
	runtime: {onMessage: listener(), onConnect: listener(), connectNative: () => line},
	webNavigation: {onCreatedNavigationTarget: listener(), onBeforeNavigate: listener(), onDOMContentLoaded: listener(), onErrorOccurred: listener()},
	webRequest: {onBeforeRequest: listener(), onCompleted: listener(), onErrorOccurred: listener()},
	downloads: {onCreated: listener()},
	windows: {
		onRemoved: listener(),
		create: async () => {
			const id = created.length + 1;
			created.push(id);
			return {id, tabs: [{id}]};
		},
	},
	tabs: {
		onRemoved: listener(), onUpdated: listener(),
		get: async id => ({id, windowId: id}),
		update: async (id, what) => changed.push([id, what.url]),
		sendMessage: async (id, m) => {
			assert.equal(m.scope, undefined);
			assert.equal(Object.getOwnPropertySymbols(m).length, 0);
			if (m.do === "begin" && id === pause?.id) {
				pause.started.resolve();
				await pause.resume.promise;
			} else if (m.do === "set") changed.push([id, m.text]);
			return {is: true};
		},
	},
};
const {frameOf, owners} = runInNewContext(readFileSync(new URL("../../apps/agent/firefox/back.js", import.meta.url), "utf8") + "\n({frameOf, owners})",
	{browser, performance, setTimeout: (fn, ms) => setTimeout(fn, ms).unref(), clearTimeout});
browser.commands.onCommand.fire();
let serial = 0;
async function send(scope, job, rest = {}) {
	const id = ++serial;
	await line.onMessage.fire({id, scope, do: job, ...rest});
	return answers.get(id);
}
function hold(id) {
	pause = {id, started: Promise.withResolvers(), resume: Promise.withResolvers()};
}

hold(1);
const first = send("one", "open", {address: "https://one.invalid/"});
await pause.started.promise;
const queued = send("one", "open", {address: "https://also.invalid/"});
const other = send("two", "open", {address: "https://two.invalid/"});
assert.equal((await send("one", "stop")).why, undefined);
pause.resume.resolve();
for (const result of await Promise.all([first, queued])) assert.match(result.why, /stopped/);
assert.equal((await other).tab, 2);
assert.deepEqual(created, [1, 2]);
assert.deepEqual(changed, [[2, "https://two.invalid/"]]);

// Stopping the previous batch does not prevent a new request.
const n = await browser.runtime.onMessage.fire({take: 1}, {tab: {id: 1}, frameId: 0});
assert.match((await send("", "set", {tab: 1, n, text: "wrong"})).why, /another conversation/);
await send("one", "set", {tab: 1, n, text: "allowed"});
hold(1);
const write = send("one", "set", {tab: 1, n, text: "too late"});
await pause.started.promise;
await send("one", "forget");
pause.resume.resolve();
assert.match((await write).why, /stopped/);
assert.match((await send("one", "about", {tab: 1})).why, /another conversation/);
assert.match((await send("two", "about", {tab: 1})).why, /another conversation/);
assert.deepEqual(changed, [[2, "https://two.invalid/"], [1, "allowed"]]);

hold(2);
const going = send("two", "go", {tab: 2, address: "https://late.invalid/"});
await pause.started.promise;
await send(undefined, "stop", {all: true});
pause.resume.resolve();
assert.match((await going).why, /stopped/);
assert.equal(changed.length, 2);
console.log("ok: scoped and global stop, queued opens, cancelled input, forgotten ownership");

// Consecutive numbers share a range only within a frame. Closed tabs leave
// holes, including when another tab gets the next batch of numbers.
const take = (id, frameId, count) => browser.runtime.onMessage.fire({take: count}, {tab: {id}, frameId});
const firstNumber = await take(10, 0, 2);
const ranges = owners.length;
assert.equal(await take(10, 0, 3), firstNumber + 2);
assert.equal(owners.length, ranges);
const middle = await take(11, 7, 2);
const last = await take(10, 8, 4);
assert.equal(frameOf(10, firstNumber + 4), 0);
assert.equal(frameOf(11, middle + 1), 7);
assert.throws(() => frameOf(10, middle), /no number/);
browser.tabs.onRemoved.fire(11);
assert.equal(owners.length, ranges + 1);
assert.throws(() => frameOf(11, middle), /no number/);
assert.equal(frameOf(10, last + 3), 8);
assert.throws(() => frameOf(10, last + 4), /no number/);
browser.tabs.onRemoved.fire(10);
assert.equal(owners.length, ranges - 1);
console.log("ok: element ranges, frame boundaries and closed tabs");
