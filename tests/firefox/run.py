#!/usr/bin/env python3
"""tw-agent and its add-on in the Firefox installed, against pages made up for it: not in
the suite, which has no Firefox and no time for one.

	tests/firefox/run.py [--build DIR] [--tw FILE] [--firefox DIR] [--scale N] [--keep] [TEST...]

All of it at scale 1, and what points at something at 1.25 and 1.5 too. It starts a tw without a screen, Firefox with an empty profile in it, and plays the app. Nothing of
this machine is touched: a runtime directory, home and network of its own (127.0.0.1 and nothing
else), drawing without the graphics card, and a copy of /usr/lib/firefox, as the add-on is
installed among its files. The copy is kept in the build directory for the next time.
"""
import base64, ctypes, http.server, json, os, re, shutil, signal, socket, struct, subprocess, sys, tempfile, threading, time, urllib.parse, zipfile, zlib

here = os.path.dirname(os.path.abspath(__file__))
source = os.path.dirname(os.path.dirname(here))


def option(name, fallback):
	if name in sys.argv:
		at = sys.argv.index(name)
		sys.argv.pop(at)
		return os.path.abspath(sys.argv.pop(at))
	return fallback


def dies_with_parent():
	ctypes.CDLL(None).prctl(1, signal.SIGKILL, 0, 0, 0)


build = option("--build", source + "/build")
# How large everything is drawn: places are counted in other pixels by the page, by Firefox and by tw then.
scales = [1, 1.25, 1.5]
if "--scale" in sys.argv:
	at = sys.argv.index("--scale")
	scales = [float(sys.argv.pop(at + 1))]
	sys.argv.pop(at)
if "TW_TEST_INSIDE" not in os.environ:
	# A network with nothing in it, and processes of its own: whatever is started here, by whomever, ends with the
	# first of them, and that with this one, however it ends.
	def stopped(number, frame):
		sys.exit(128 + number)
	for number in (signal.SIGTERM, signal.SIGHUP, signal.SIGINT):
		signal.signal(number, stopped)
	run_dir = tempfile.mkdtemp(prefix="firefox.", dir=build)
	inside = None
	try:
		inside = subprocess.Popen(["unshare", "--map-current-user", "--net", "--pid", "--fork", "--kill-child", "--mount-proc", "--keep-caps",
			sys.executable, *sys.argv, "--build", build, *(["--scale", str(scales[0])] if len(scales) == 1 else [])], env=dict(os.environ, TW_TEST_INSIDE=run_dir), preexec_fn=dies_with_parent)
		sys.exit(inside.wait())
	finally:
		if inside:
			inside.kill()
			inside.wait()
		if "--keep" in sys.argv:
			print("kept:", run_dir)
		else:
			shutil.rmtree(run_dir, ignore_errors=True)
run_dir = os.environ.pop("TW_TEST_INSIDE")
subprocess.run(["ip", "link", "set", "lo", "up"], check=True)
# The capability for that is needed no more.
ctypes.CDLL(None).prctl(47, 4, 0, 0, 0)
first = os.fork()
if first:
	# The first process buries what the others leave.
	while True:
		pid, status = os.wait()
		if pid == first:
			os._exit(os.waitstatus_to_exitcode(status) & 255)
tw_bin = option("--tw", build + "/tw")
original = option("--firefox", "/usr/lib/firefox")
wanted = [name for name in sys.argv[1:] if name != "--keep"]

firefox_dir = build + "/firefox-copy"
if not os.path.exists(firefox_dir + "/firefox") or os.path.getmtime(firefox_dir + "/omni.ja") != os.path.getmtime(original + "/omni.ja"):
	shutil.rmtree(firefox_dir, ignore_errors=True)
	shutil.copytree(original, firefox_dir, symlinks=True)

# --- Pages ------------------------------------------------------------------------------------

asked = []  # what was asked of the server, with the host


class Pages(http.server.BaseHTTPRequestHandler):
	protocol_version = "HTTP/1.1"

	def log_message(self, *args):
		pass

	def do_GET(self):
		path, _, query = self.path.partition("?")
		asked.append(self.headers["Host"].split(":")[0] + self.path)
		kind, body, extra = "text/html", b"<title>Nothing</title>Nothing here", {}
		file = here + "/pages" + path
		if path == "/slow":
			time.sleep(int(urllib.parse.parse_qs(query).get("ms", ["600"])[0]) / 1000)
			kind, body = "text/plain", b"came late"
		elif path == "/file.bin":
			kind, body, extra = "application/octet-stream", b"x" * 1000, {"Content-Disposition": "attachment; filename=file.bin"}
		elif path == "/paper.pdf":
			page = b"BT /F1 24 Tf 40 100 Td (A paper) Tj ET"
			parts = [b"<</Type/Catalog/Pages 2 0 R>>", b"<</Type/Pages/Kids[3 0 R]/Count 1>>", b"<</Type/Page/Parent 2 0 R/MediaBox[0 0 300 200]/Contents 4 0 R"
				b"/Resources<</Font<</F1 5 0 R>>>>>>", b"<</Length %d>>stream\n%s\nendstream" % (len(page), page), b"<</Type/Font/Subtype/Type1/BaseFont/Helvetica>>"]
			kind, body = "application/pdf", b"%PDF-1.4\n" + b"".join(b"%d 0 obj%s endobj\n" % (i + 1, part) for i, part in enumerate(parts)) + b"trailer<</Root 1 0 R/Size 6>>\n"
		elif re.fullmatch(r"/[a-z]+\.html", path) and os.path.exists(file):
			body = open(file, "rb").read().replace(b"PORT", str(port).encode())
			if path == "/bank.html":
				extra = {"Set-Cookie": "JSESSIONID=0123456789abcdef0123456789; HttpOnly"}
			if path == "/mail.html":
				extra = {"Set-Cookie": "session=0123456789abcdef0123456789; HttpOnly"}
		self.send_response(200)
		self.send_header("Content-Type", kind)
		self.send_header("Content-Length", str(len(body)))
		for name, value in extra.items():
			self.send_header(name, value)
		self.end_headers()
		self.wfile.write(body)


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Pages)
server.daemon_threads = True
port = server.server_port
threading.Thread(target=server.serve_forever, daemon=True).start()
site = f"http://www.example.com:{port}"

# --- The desktop --------------------------------------------------------------------------------

for name in ("home", "profile", "bin", "home/.mozilla/native-messaging-hosts", "config/mozilla/native-messaging-hosts"):
	os.makedirs(f"{run_dir}/{name}", exist_ok=True)
extensions = firefox_dir + "/browser/extensions"
os.makedirs(extensions, exist_ok=True)
for name in os.listdir(extensions):
	os.remove(f"{extensions}/{name}")
subprocess.run([sys.executable, source + "/apps/agent/firefox/pack.py", extensions + "/tw-agent@tw.xpi"], check=True)
manifest = json.load(open(build + "/tw_agent.json"))
manifest["path"] = build + "/tw-agent-tested"  # /usr/local/bin/tw-agent where it is installed
for place in ("home/.mozilla", "config/mozilla"):
	json.dump(manifest, open(f"{run_dir}/{place}/native-messaging-hosts/tw_agent.json", "w"))
# None of this is about the add-on: made-up names for the server, and no page of Mozilla's at the start.
open(run_dir + "/profile/user.js", "w").write("".join(f"user_pref({json.dumps(k)}, {json.dumps(v)});\n" for k, v in {
	"network.dns.forceResolve": "127.0.0.1", "network.captive-portal-service.enabled": False, "network.connectivity-service.enabled": False,
	"browser.startup.homepage_override.mstone": "ignore", "browser.aboutwelcome.enabled": False, "browser.startup.page": 0,
	"datareporting.policy.dataSubmissionEnabled": False, "termsofuse.bypassNotification": True, "browser.shell.checkDefaultBrowser": False,
	"dom.security.https_first": False, "dom.security.https_only_mode": False}.items()))
environment = {
	"PATH": "/usr/bin", "HOME": run_dir + "/home", "XDG_RUNTIME_DIR": run_dir, "LANG": "C.UTF-8", "XDG_CONFIG_HOME": run_dir + "/config",
	"XDG_CACHE_HOME": run_dir + "/cache", "XDG_DATA_HOME": run_dir + "/data", "NO_AT_BRIDGE": "1", "LIBGL_ALWAYS_SOFTWARE": "1",
	"__EGL_VENDOR_LIBRARY_FILENAMES": "/usr/share/glvnd/egl_vendor.d/50_mesa.json", "CUDA_VISIBLE_DEVICES": "",
	"MOZ_CRASHREPORTER_DISABLE": "1", "DBUS_SESSION_BUS_ADDRESS": "disabled:", "MOZ_ENABLE_WAYLAND": "1",
	"ASAN_OPTIONS": "detect_leaks=0", "TW_AGENT_FIREFOX": firefox_dir + "/firefox"}


def program(name, text):
	open(f"{run_dir}/bin/{name}", "w").write(text)
	os.chmod(f"{run_dir}/bin/{name}", 0o755)


# The app is this program: what tw starts only hands over its end of the socket.
door = socket.socket(socket.AF_UNIX)
door.bind(run_dir + "/door")
door.listen(1)
program("ai-desktop", f"""#!{sys.executable} -I
import os, socket
door = socket.socket(socket.AF_UNIX)
door.connect({run_dir + "/door"!r})
socket.send_fds(door, [b"x"], [int(os.environ["TW_AGENT"])])
os.close(int(os.environ["TW_AGENT"]))
door.recv(1)
""")
os.symlink(build + "/tw-agent-tested", run_dir + "/bin/tw-agent")
program("firefox", f"#!/bin/sh\nPATH=/usr/bin exec {firefox_dir}/firefox --no-remote --profile {run_dir}/profile \"$@\" >>{run_dir}/firefox.log 2>&1\n")
children = []


def start(args, log, **more):
	child = subprocess.Popen(args, env=dict(environment, **more), stdout=open(f"{run_dir}/{log}.log", "a"), stderr=subprocess.STDOUT, start_new_session=True)
	children.append(child)
	return child


def until(what, test, limit=20):
	end = time.monotonic() + limit
	while time.monotonic() < end:
		got = test()
		if got:
			return got
		time.sleep(0.02)
	raise AssertionError("timed out: " + what)


def log(name):
	return open(f"{run_dir}/{name}.log").read()


# --- The app ------------------------------------------------------------------------------------------

class Refused(Exception):
	pass


class App:
	def __init__(self, fd):
		self.socket = socket.socket(fileno=fd)
		self.answers, self.events, self.pictures, self.last = {}, [], {}, 0
		self.ready = threading.Condition()
		self.yes = None  # what is answered to a question to the owner
		threading.Thread(target=self.read, daemon=True).start()

	def read(self):
		data = b""
		while True:
			try:
				got = self.socket.recv(1 << 20)
			except OSError:
				return
			if not got:
				return
			data += got
			while b"\n" in data:
				line, data = data.split(b"\n", 1)
				line = json.loads(line)
				with self.ready:
					if "event" in line:
						self.events.append(line)
						if line["event"] == "ask" and self.yes is not None:
							self.send({"id": 0, "do": "yes", "ask": line["ask"], "is": self.yes})
					elif line["id"]:
						if "picture" in line:
							self.pictures[line["id"]] = base64.b64decode(line["picture"].pop("png"), validate=True)
						self.answers[line["id"]] = line
					self.ready.notify_all()

	def send(self, line):
		self.socket.sendall(json.dumps(line).encode() + b"\n")

	def begin(self, verb, **more):
		self.last += 1
		self.send({"id": self.last, "do": verb, **more})
		return self.last

	def end(self, number, limit=60):
		began = time.monotonic()
		try:
			return self.end_(number, limit)
		finally:
			if "TW_TEST_TIMES" in os.environ:
				print(f"      {number} {time.monotonic() - began:.2f} s", flush=True)

	def end_(self, number, limit):
		with self.ready:
			assert self.ready.wait_for(lambda: number in self.answers, limit), "no answer"
			answer = self.answers.pop(number)
		self.picture = self.pictures.pop(number, None)
		if not answer["ok"]:
			raise Refused(answer["why"])
		return answer

	def do(self, verb, **more):
		return self.end(self.begin(verb, **more))


app = None
tab = view = None


def number(lines, *words):
	"""The number of the one line that has all these words."""
	hits = [line for line in lines if all(word in line for word in words)]
	assert len(hits) == 1, (words, hits, lines)
	return int(hits[0].split()[0])


def go(path, show="list", host=None):
	global tab, view
	address = path if "://" in path else (f"http://{host}:{port}" if host else site) + path
	app.do("job", said=f"Work on {address} please", new=True)
	answer = app.do("open", address=address, show=show)
	tab, view = answer["tab"], answer["view"]
	return answer


def look(**more):
	global view
	answer = app.do("look", tab=tab, **more)
	view = answer["view"]
	return answer


def act(*steps, whole=True, of=None, **more):
	"""Does steps, all of which have to work."""
	global view
	answer = app.do("act", view=of or view, steps=list(steps), **more)
	view = answer["view"]
	if whole:
		assert answer["done"] == len(steps) and "stopped" not in answer, answer
	return answer


def pixels(png):
	"""Width, height, and a function that gives the colour at a place."""
	assert png[:8] == b"\x89PNG\r\n\x1a\n"
	at, data = 8, b""
	while at < len(png):
		length, kind = struct.unpack(">I4s", png[at:at + 8])
		if kind == b"IHDR":
			width, height, depth, colour = struct.unpack(">IIBB", png[at + 8:at + 18])
		elif kind == b"IDAT":
			data += png[at + 8:at + 8 + length]
		at += length + 12
	return width, height, zlib.decompress(data)


# --- Tests ---------------------------------------------------------------------------------------------

exec(open(here + "/tests.py").read())


def main():
	global app
	tw = start([tw_bin, "-d", "-b", "0"], "tw", PATH=run_dir + "/bin", TW_SYS=run_dir + "/sys", WLR_BACKENDS="headless", WLR_RENDERER="pixman")
	until("tw", lambda: os.path.exists(run_dir + "/wayland-0"))
	environment["WAYLAND_DISPLAY"] = "wayland-0"
	keys = lambda *names: subprocess.run([build + "/tw-test-keys", *names], env=environment, check=True)
	globals().update(keys=keys, tw=tw)
	start([build + "/tw-test-client"], "owner")
	until("the owner's window", lambda: "keyboard enter" in log("owner"))
	keys("super+a")
	door.settimeout(20)
	connection, _ = door.accept()
	_, fds, _, _ = socket.recv_fds(connection, 1, 1)
	app = App(fds[0])
	failed = 0
	tests = [(name[5:], test) for name, test in globals().items() if name.startswith("test_")]
	written = re.findall(r"^def test_(\w+)", open(here + "/tests.py").read(), re.M)
	assert len(written) == len(tests), f"two tests have one name: {sorted(name for name in set(written) if written.count(name) > 1)}"
	for scale, (name, test) in [(scale, test) for scale in scales for test in tests]:
		if wanted and name not in wanted and name != "opens":
			continue
		# These take long and point at nothing, or end Firefox.
		if len(scales) > 1 and ((scale > 1 and name in ("endless", "waits", "barred", "left", "keyed", "forgets", "shown", "awaited")) or (name == "restarted" and scale != scales[-1])):
			continue
		if name == "opens" and scale != 1:
			# The screen has as many pixels as before, so less of a page is seen.
			print(f"--- at scale {scale}", flush=True)
			open(run_dir + "/config/tw-monitors", "w").write(f"HEADLESS-1\ton\t1280x720@0\t{scale:.2f}\t0,0\n")
			subprocess.run([build + "/tw-monitors", "--apply"], env=environment, check=True)
			time.sleep(0.5)
			open(run_dir + "/owner.log", "w")
		began = time.monotonic()
		app.yes = None
		app.events.clear()
		asked.clear()
		try:
			said = test()
			print(f"ok    {name:12} {time.monotonic() - began:5.1f} s  {said or ''}", flush=True)
		except (AssertionError, Refused, KeyError, IndexError) as error:
			failed += 1
			line = error.__traceback__
			while line.tb_next and line.tb_frame.f_code.co_name != test.__name__:
				line = line.tb_next
			print(f"FAIL  {name:12} line {line.tb_lineno}: {type(error).__name__}: {str(error)[:3000]}", flush=True)
	return failed


failed = main()
sys.exit(failed > 0)
