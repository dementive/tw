"""Exercise native observation with a private D-Bus session and sanitizer binaries."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time


def environment(runtime):
	return {
		"PATH": "/usr/bin",
		"XDG_RUNTIME_DIR": str(runtime),
		"HOME": str(runtime / "home"),
		"XDG_CONFIG_HOME": str(runtime / "config"),
		"XDG_CACHE_HOME": str(runtime / "cache"),
		"XDG_DATA_HOME": str(runtime / "data"),
		"LANG": "C.UTF-8",
		"TW_A11Y": "1",
		"GDK_BACKEND": "wayland",
		"WLR_BACKENDS": "headless",
		"WLR_RENDERER": "pixman",
		"TW_SYS": str(runtime / "sys"),
	}


def check(tw, keys, agent_bin, runtime):
	env = dict(environment(runtime), DBUS_SESSION_BUS_ADDRESS=os.environ["DBUS_SESSION_BUS_ADDRESS"])
	dependency = subprocess.run([sys.executable, "-c", "import gi; gi.require_version('Gtk', '3.0')"],
		env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
	if dependency.returncode != 0:
		print("GTK 3 and PyGObject are needed by this fixture")
		return 77

	door_path = runtime / "door"
	app = runtime / "bin/ai-desktop"
	app.write_text(f"""#!{sys.executable} -I
import os, socket
door = socket.socket(socket.AF_UNIX)
door.connect({str(door_path)!r})
fd = int(os.environ["TW_AGENT"])
socket.send_fds(door, [b"x"], [fd])
os.close(fd)
door.recv(1)
""")
	app.chmod(0o755)
	(runtime / "bin/tw-agent").symlink_to(agent_bin)

	children = []

	def start(args, name, **values):
		with (runtime / (name + ".log")).open("w") as log:
			child = subprocess.Popen(args, env=dict(env, **values), stdout=log, stderr=subprocess.STDOUT)
		children.append(child)

	def until(test, message):
		end = time.monotonic() + 15
		while time.monotonic() < end:
			if test():
				return
			time.sleep(.02)
		raise AssertionError(message)

	def press(*what):
		subprocess.run([keys, *what], env=dict(env, WAYLAND_DISPLAY="wayland-0"), check=True)

	fixture = Path(__file__).with_name("fixture.py").resolve()

	def program(name, label):
		start([sys.executable, fixture], name, WAYLAND_DISPLAY="wayland-0", TW_TEST_APP=name, TW_TEST_LABEL=label)
		until(lambda: f" map {name} " in (runtime / "tw.log").read_text(), f"{name} window never mapped")

	try:
		with socket.socket(socket.AF_UNIX) as door:
			door.bind(str(door_path))
			door.listen(1)
			door.settimeout(15)
			start([tw, "-d", "-b", "0", "-a", "0"], "tw", PATH=str(runtime / "bin"))
			until((runtime / "wayland-0").is_socket, "private Wayland socket did not appear")
			program("native-fixture", "Visible made-up label")
			press("super+a")
			holder, _ = door.accept()
		with holder:
			_, fds, _, _ = socket.recv_fds(holder, 1, 1)
			with socket.socket(fileno=fds[0]) as sock:
				sock.settimeout(15)
				with sock.makefile("rwb", buffering=0) as stream:
					exercise(stream, program, press, until, lambda: (runtime / "native-fixture.log").read_text())
	except BaseException:
		for log in sorted(runtime.glob("*.log")):
			print(f"{log.name}\n{log.read_text()}", file=sys.stderr)
		raise
	finally:
		for child in reversed(children):
			if child.poll() is None:
				child.terminate()
			child.wait(timeout=8)
	return 0


def exercise(stream, program, press, until, fixture_log):
	serial = 0

	def send(verb, **given):
		nonlocal serial
		serial += 1
		stream.write((json.dumps({"id": serial, "do": verb, **given}) + "\n").encode())
		return serial

	def take(wanted):
		while True:
			line = json.loads(stream.readline())
			if line.get("id") == wanted:
				return line

	def call(verb, **given):
		return take(send(verb, **given))

	windows = call("windows")
	assert windows["observe"] and windows["inputScopes"]
	window = next(w["window"] for w in windows["windows"] if w["app"] == "native-fixture")
	talk = "fixture"
	assert call("job", talk=talk, new=True, said="Press Apply fixture")["ok"]
	def settled_list(target):
		seen = None
		def still():
			nonlocal seen
			seen = call("look", talk=talk, window=target, show="list")
			return seen.get("surface", {}).get("quietMs", 0) >= 220 and "accessibility" in seen
		until(still, "the visible GTK window never came to rest")
		return seen

	first = settled_list(window)
	assert first["accessibility"]["source"] == "at-spi", first.keys()
	assert "SYNTHETIC" not in json.dumps(first)
	assert any(line["name"] == "Visible made-up label" for line in first["lines"])
	assert any(line["name"] == "Nested fixture action" for line in first["lines"])
	target = next(line for line in first["lines"] if line["name"] == "Apply fixture")
	assert target["actionable"]
	assert call("mark", view=first["view"], at=target["ref"])["ok"]
	assert call("mark", view=first["view"], clear=True)["ok"]

	click = call("act", talk=talk, view=first["view"], steps=[["click", target["ref"]]], show="list",
		expect={"what": "appears", "text": "Applied fixture", "timeout_ms": 1600})
	assert click["done"] == 1, click.get("stopped")
	assert click["verified"], click.get("note")
	assert any(line["name"] == "Applied fixture" for line in click["lines"])
	gone = call("act", talk=talk, view=click["view"], steps=[["wait", 0]], show="none",
		expect={"what": "disappears", "text": "Visible made-up label", "timeout_ms": 1600})
	assert gone["verified"], gone.get("note")
	immediate = call("act", talk=talk, view=click["view"], steps=[["wait", 0]], show="none",
		expect={"what": "appears", "text": "Applied fixture", "timeout_ms": 0})
	assert immediate["verified"], immediate.get("note")
	nested = call("act", talk=talk, view=click["view"], steps=[["wait", 0]], show="none",
		expect={"what": "disappears", "text": "Nested fixture action", "timeout_ms": 450})
	assert not nested["verified"], nested
	change = call("inspect", talk=talk, view=first["view"], kind="changes", wait_ms=1000)
	assert change["changes"]["comparable"] and change["changes"]["visual"]
	stale = call("act", talk=talk, view=first["view"], steps=[["click", target["ref"]]], show="none")
	assert stale["done"] == 0 and "changed" in stale["stopped"]

	press("move:400,110:1280,720")
	until(lambda: "pointer entered" in fixture_log(), "the pointer did not reach the fixture")
	log_before = len(fixture_log())
	ticket = send("pick")
	until(lambda: "pointer left" in fixture_log()[log_before:], "the compositor did not take the pointer for pick")
	press("click")
	pick = take(ticket)
	assert pick["thing"]["name"] == "Apply fixture", pick
	pick_changes = call("inspect", talk=talk, view=pick["view"], kind="changes")
	assert pick_changes["changes"]["comparable"], pick_changes
	picture = call("look", talk=talk, window=window, show="picture")
	scroll = call("act", talk=talk, view=picture["view"], steps=[["scroll", 1]], show="none")
	assert scroll["done"] == 1, scroll.get("stopped")
	refreshed = call("inspect", talk=talk, view=pick["view"], kind="accessibility", query="Apply fixture")
	assert refreshed["ok"], refreshed
	ref = next(line["ref"] for line in refreshed["lines"] if line["name"] == "Apply fixture")
	after_scroll = call("act", talk=talk, view=refreshed["view"], steps=[["click", ref]], show="none")
	assert after_scroll["done"] == 1, after_scroll.get("stopped")

	# A different process with the same title supplies different content.
	program("native-decoy", "Other process label")
	def matched():
		# GTK may still redraw as the new window takes focus. Only compare
		# against an unchanged frame if no real commit crossed this check.
		before = call("inspect", talk=talk, view=click["view"], kind="surface")["surface"]
		if before["quietMs"] < 220:
			return False
		result = call("inspect", talk=talk, view=click["view"], kind="accessibility", query="Applied fixture")
		if not result["ok"]:
			return False
		assert [line["name"] for line in result["lines"]] == ["Applied fixture"], result
		fresh = call("inspect", talk=talk, view=result["view"], kind="changes")
		if fresh["surface"]["visualRevision"] != before["visualRevision"]:
			return False
		assert fresh["changes"]["comparable"] and not fresh["changes"]["visual"], fresh
		return True
	until(matched, "the original window did not settle after the same-title decoy mapped")
	preview = call("look", talk=talk, window=window, show="picture", preview=True)
	assert preview["view"] == 0 and "picture" in preview, preview.keys()

	decoy = next(w["window"] for w in call("windows")["windows"] if w["app"] == "native-decoy")
	long_name = settled_list(decoy)
	assert any(line["name"] == "x" * 239 for line in long_name["lines"]), long_name
	assert long_name["accessibility"]["truncated"], long_name
	suffix = call("act", talk=talk, view=long_name["view"], steps=[["wait", 0]], show="none",
		expect={"what": "disappears", "text": "still present", "timeout_ms": 450})
	assert not suffix["verified"] and "could not be verified" in suffix["note"], suffix

	# This window has the same nested button but its parent reports STALE.
	program("native-stale", "Fresh sibling")
	stale_window = next(w["window"] for w in call("windows")["windows"] if w["app"] == "native-stale")
	stale = settled_list(stale_window)
	assert stale["accessibility"]["truncated"], stale
	assert any(line["name"] == "Fresh sibling" for line in stale["lines"]), stale
	assert not any(line["name"] == "Nested fixture action" for line in stale["lines"]), stale
	unknown = call("act", talk=talk, view=stale["view"], steps=[["wait", 0]], show="none",
		expect={"what": "disappears", "text": "Nested fixture action", "timeout_ms": 450})
	assert not unknown["verified"] and "could not be verified" in unknown["note"], unknown


if __name__ == "__main__":
	if len(sys.argv) == 4:
		launcher = "/usr/bin/dbus-run-session"
		if not os.path.isfile(launcher) or not Path("/usr/share/dbus-1/services/org.a11y.Bus.service").is_file():
			print("D-Bus and AT-SPI are needed by this fixture")
			sys.exit(77)
		binaries = [Path(name).resolve() for name in sys.argv[1:]]
		with tempfile.TemporaryDirectory(prefix="native.", dir=binaries[0].parent) as name:
			runtime = Path(name)
			for sub in ("home", "bin", "config", "cache", "data"):
				(runtime / sub).mkdir()
			child = subprocess.run([launcher, "--", sys.executable, __file__, "--private", name, *binaries],
				env=environment(runtime))
			sys.exit(child.returncode)
	if len(sys.argv) != 6 or sys.argv[1] != "--private" or "DBUS_SESSION_BUS_ADDRESS" not in os.environ:
		raise SystemExit("run.py TW TEST_KEYS TW_AGENT")
	runtime = Path(sys.argv[2])
	binaries = [Path(name).resolve() for name in sys.argv[3:]]
	sys.exit(check(*binaries, runtime))
