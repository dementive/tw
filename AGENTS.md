# tw

A scrolling-tiling Wayland compositor in C on wlroots, in the spirit of niri's
layout and dwl's size. Priorities, in order: no work when idle, low memory,
low latency, small code.

This file is what a change has to know and keep. The rest is in `docs/`:

| File | Read it when |
| --- | --- |
| [docs/design.md](docs/design.md) | changing a part: how each one works and why |
| [docs/testing.md](docs/testing.md) | judging what a test proves: coverage, what no test reaches, what has been seen on real hardware and what has not |
| [docs/agent.md](docs/agent.md) | changing anything of the agent: the contract between tw, `tw-agent`, the app and Firefox. How tw does its part is in design.md |
| [docs/setup.md](docs/setup.md) | a change needs a new program or a step done by hand: the owner's guide to installing tw on a machine |
| [docs/system.md](docs/system.md) | the owner asks about slimming the system around tw: services, kernel settings, replacing KDE's parts. Not tw; optional |
| [docs/g533zw.md](docs/g533zw.md) | the owner asks about memory, battery or sleep on their laptop: measurements, what was tried, what they decided |
| [docs/desktop.md](docs/desktop.md) | the same for the owner's desktop: its hardware, and sleep |
| [docs/g615lm.md](docs/g615lm.md) | the same for the second laptop the SSD boots (ROG Strix G16): its hardware, its GPUs and monitor ports, the G533ZW's settings checked there |

## Build, test, run

If `meson` is not installed, `uvx meson` is a drop-in replacement.

```sh
# Dev build: ASan + UBSan. Use this for all day-to-day work.
meson setup build -Db_sanitize=address,undefined
meson test -C build --suite tw

# Optimized build: static wlroots + LTO. Adds the budget test.
meson setup build-release --buildtype=release -Db_lto=true
meson test -C build-release --suite tw

# The owner's way to try it: a window inside their session (Mod is Alt
# there). You run it headless instead; see "Working with the owner".
./build/tw -d -s ./build/tw-term

# Install (the owner runs this themself, never you).
sudo meson install -C build-release --no-rebuild --skip-subprojects
```

Always pass `--suite tw`; without it Meson also runs the vendored
subprojects' own tests. `--skip-subprojects` keeps wlroots' headers and
library out of `/usr/local`.

`-d` turns on debug logging; tw logs a `map <app_id> <w>x<h>` line per
window and an `output <name>` line per monitor. `-i <seconds>`, `-b <seconds>`,
`-l <seconds>` and `-z <seconds>` override the dimming, screen-blanking, locking and sleep timeouts,
`-x <seconds>` how long after the last X11 program the X
server is stopped, `-m <seconds>` how long a monitor that went away is
waited for before its windows move, `-c <seconds>` how long the pointer
is still before it is hidden, and `-a <seconds>` how long a workspace takes
to slide in and the overview to open (the tests hold one still with it).

Never run `data/tw-session` from inside a desktop session to try it out: it
publishes its `WAYLAND_DISPLAY` to the user's D-Bus and systemd environment.
The one safe way is `TW_SESSION_PRINT=1 sh data/tw-session`, which prints
what it would do and starts nothing.

## Code map

| File | Role |
| --- | --- |
| `src/config.h` | All configuration, compile-time: layout, window rules, the overview, input, timeouts, programs, key and mouse bindings |
| `src/machines.h` | What depends on the machine: its outputs, and whether it is sent to sleep. An entry per machine; tw takes the one named after the board as it starts (`machine_pick()`), else the last. Then `monitors`: screens carried between machines, by make and model |
| `src/tw.h` | The server struct and every function shared between files, grouped by file in the order `main()` starts them, as below |
| `src/main.c` | Startup, options, teardown, `spawn()`, `program_find()`, `runner_run()` (a command per state, one at a time) |
| `src/output.c` | Outputs, which workspace each shows, which mode each runs in, scene layers, the frame handler and its cap on battery, VRR and tearing for a fullscreen window, outputs set by a program (wlr-output-management), a new renderer after a GPU reset or for HDR |
| `src/hdr.c` | HDR on a monitor (Mod+Shift+H, or a rule in `machines.h`), off by default: wlroots' Vulkan renderer in place of the GLES2 one while any monitor shows it, the windows' pictures taken over, the signal, and color-management-v1 for the programs |
| `src/layer.c` | Layer shell: launchers, notifications, wallpapers, bars, and their menus |
| `src/window.c` | One window: its xdg-shell client, scene nodes, size and state sent, menus (popups), title-bar mode, focus requests (xdg-activation), the window list, `tw_windows_v1` (the windows, where they are, the workspaces, and word of a volume or light key, of the lock and of HDR, for `tw-control`, `tw-shot` and `tw-clip`), recording a window, and its scaled card in the overview |
| `src/strip.c` | Where windows go: each monitor's nine workspaces and scratchpad (its desk) and what happens to them when it goes away, columns, floating dialogs and pinned windows, fullscreen, focus, `strip_arrange()`, scroll animation and swipes, what slides and zooms (only where it is drawn), the overview, and the actions bound to keys |
| `src/input.c` | Keyboards and pointers (real and virtual), bindings of keys, programs holding the keyboard, the pointer hiding, mouse buttons and the wheel, a mouse button held as Mod, pointer lock and confinement, drag and drop, moving windows and holding the strip with Mod and the mouse, touchpad settings and gestures, the hot corner and the overview's keys and pointer, lid switch, seat |
| `src/clipboard.c` | Keeps what was copied for when its program exits |
| `src/idle.c` | Dimming an OLED screen, screen blanking, locking and sleep after inactivity (`tw-sleep`), idle inhibitors and a fullscreen window holding them off, keyboards and mice let sleep while the screen is off (`tw-power away`, `back`) |
| `src/graphics.c` | What the open windows want of the graphics card (a game, a program that shares it, nothing), and the command that says so |
| `src/lock.c` | Session lock (ext-session-lock-v1): the curtain, the lock surfaces and where they go; locking by itself (`lock_now()`) and starting the locker |
| `src/agent.c`, `agent_input.c`, `agent_clip.c`, `agent_look.c`, `agent_note.c` | The agent (Mod+A): `tw_agent_v1` for the one `tw-agent` that tw started, whose program works in windows beside the user. `agent.c`: starting and stopping it, its requests in a row, the windows and menus its input opens; `agent_input.c`: clicks, keys and text to a window without the focus, lending the keyboard and the mouse, waiting for the user; `agent_clip.c`: a clipboard of its own; `agent_look.c`: when a window has come to rest, pictures of it, the outline, marks and pointer the user sees; `agent_note.c`: what the user does, told while they show something and a frame is around the screens |
| `src/power.c` | On battery: learns from udev when the power cable moves, slows the outputs, runs the power-profile command, warns on a low battery |
| `src/x11.c` | X11 display sockets; starts xwayland-satellite on the first X11 client, stops it when none is left |
| `src/layout.c` | Strip maths: column widths, stacking, scrolling, the spring; which refresh rate on battery; what the power supplies and the lid call for, and which screen is the laptop's own. Pure functions, no wlroots, unit tested |
| `apps/` | tw's own programs, each running only while needed. `common/draw.c`: a picture in shared memory, text through fontconfig and FreeType; `common/proc.c`: finding programs, starting them, and running them beside the app with a time limit; `common/file.c`: files written whole, folders made, trees removed, a new one named after the time; `common/say.c`: what an app says with `-d`; `common/surface.c`: a surface and its picture at the screen's scale; `common/box.c`: the box in the middle of the screen; `common/once.c`: one of a program at a time; `common/keys.c`, `common/seat.c`: the keyboard (repeats, dead keys and compose) and the mouse and cursor, for every app; `common/bus.c`: D-Bus messages with no library (pure, unit tested), and `common/dbus.c`, a connection to the system or session bus (unit tested). `control/`: `tw-control` (Mod+Escape), the windows and workspaces, Wi-Fi through iwd, Bluetooth through BlueZ, sound, light, battery, power mode and the session in one box (`parse.c`: reading `wpctl`, pure, unit tested). `shot/`: `tw-shot`, pictures of the screen for the Print keys, and `tw-shot-edit`, its half that has words in it (`screens.c`: the connection, the screens and their colours; `grab.c`: capturing; `choose.c`, `veil.c`: choosing a part on the frozen screens, `hud.c`: the words there; `take.c`, `save.c`, `copy.c`: saving, and leaving it on the clipboard; `scroll.c`: scrolling through a window; `edit.c`: the editor; `encode.c`: PNG, JPEG, PDF; `pick.c`: boxes, windows and pixel formats, HDR's too; `stitch.c`: one tall picture out of many; `marks.c`: what the editor draws; these four pure, unit tested; `shot.c`, `studio.c`: the two `main()`s). `clip/`: `tw-clip`, a video of the screen, a window or a part (Mod with the Print keys), made by the graphics card through ffmpeg's libraries (`clip.c`: what is recorded, and every way it ends; `take.c`: the pictures, left on the card; `film.c`: the encoders and the file; `sound.c`: `pw-record`'s sound in time; `mark.c`: the dot and the keyboard's light; `bright.c`: whether a screen is in HDR; `plan.c`: sizes, times and corners, pure, unit tested). `agent/`: `tw-agent`, between a desktop agent, tw and Firefox (`main.c`: the one thread that waits; `work.c`: what the app asks for and the steps; `hands.c`: tw's protocols; `page.c`, `helper.c`: the add-on's connection; `picture.c`: PNGs in memory; `rules.c`: where text may go, with `shell.c`, a command line taken apart; both pure, unit tested; `firefox/`: the add-on, `back.js` for tabs and `page.js` in the page). `common/json.c`: JSON read and written (pure, fuzzed). `light/`: `tw-light`, the screen's and keyboard's light for the keys, read from `/sys` and set through logind (`light.c` pure, unit tested; `set.c`: the call, which `tw-control` makes too). `sleep/`: `tw-sleep`, which sends the machine to sleep while nobody is there, once nothing holds that off, and tells a person waking it from the clock or the network. `launch/`: `tw-launch`, the launcher (Mod+D) and the screen-sharing chooser (`--dmenu`). `lock/`: `tw-lock`, the lock screen (Mod+Alt+L, the lid, idle), a client of ext-session-lock-v1 that checks the password through PAM. `monitors/`: `tw-monitors`, screens on and off, mode, scale, place, and `--apply`, which tw runs as screens come and go (`ids.c`: what a screen is called in the file it keeps, pure, unit tested). `notify/`: `tw-notify`, the list, its window and the session-bus conversation. Many have a `config.h` |
| `apps/term/` | `tw-term`, the terminal (Mod+T): `main.c` owns the window and pty; `screen.c` and `row.c` keep the grids and scrollback; `keyboard.c` handles Kitty keyboard reporting, `wayland.c` the primary selection and bell, and `cluster.c` shapes multi-code-point glyphs. The pinned libvterm parses output; `tests/term_test.c` and `tests/term.sh` cover the grid and window. [docs/design.md](docs/design.md#tw-term) |
| `apps/files/` | `tw-files`, the file manager (`quick.c`: Quick Look, the viewer inside the window): Thunar's layout, behaviour and keys (`config.h`) with no daemon. `fs.c`: folders read and sorted, sizes, dates, paths; `jump.c`: the folders the location bar offers as it is typed in (with `common/fuzzy.c`); `bookmarks.c`: the pinned folders, the file GTK shares; `apps.c`: the programs for Open With, from desktop entries; `trash.c`: the freedesktop trash; `ops.c`: copying, moving, trashing, undo as jobs in a child (these and `jump.c`, `bookmarks.c`, `apps.c` pure, unit tested); `probe.c`: what a drive that does not answer would keep the window waiting for, asked beside it; `thumbs.c`, `icons.c`: the shared thumbnail cache and the icon theme (also pure, unit tested, with `apps/common/`'s `mime.c`, `image.c`, `path.c`, `format.c`; SVGs are drawn by `rsvg-convert`, run by `common/proc.c`); `ui.c`: rectangles, text, pictures and the text field; `popup.c`: menus and dialogs drawn over the window; `look.c`: what an entry looks like; `view.c`: icons, detailed and compact lists, selection, scrolling, history; `actions.c`: the clipboard, jobs, rename, the menus; `files.c`: the window and its tabs. Drawn through `apps/common/win.c`, an xdg-shell toplevel (`box.c`'s counterpart for a window). [docs/design.md](docs/design.md#the-file-manager-tw-files) |
| `apps/view/` | `tw-view`, the viewer: a window of its own or, started by tw-files for Quick Look (Space), drawing into shared memory that tw-files copies over its view (`proto.h`: the messages; `main.c`: the two front ends; `core.c`: the files and the renderer; `text.c` and `highlight.c`: text with colours and a hex dump; `textfind.c`: search, and large files a slice at a time; `textedit.c` and `textmd.c`: an editor for the quick change (`e`; `text_parts.h`: what the four share; the text in `common/buffer.c`, a gap buffer with undo, pure, unit tested); `markdown.c`, `mdlive.c`, `mdview.c`: Markdown as a page, edited in place with the block the caret is in as its text (md4c; `markdown.c` and `mdlive.c` pure, unit tested); `pic.c`, `decode.c`, `exif.c`: pictures, decoded in a child and drawn from a pyramid; `video.c`: video and sound by libmpv's software renderer; `model.c`, `mesh.c`, `raster.c`: 3D meshes (STL, OBJ, PLY, glTF) read in a child and drawn by a software rasterizer (`mesh.c` and `raster.c` pure, unit tested); `drawing.c` and `dxf.c`: DXF drawings; `reader.c`: the child that reads a file and hands the result over in shared memory; `module.c`, `modules/`: WebP, GIF, HEIC and RAW decoders and `video.c`, each a module loaded when a file needs it, so that a renamed library costs one format (`videofiles.c`: which files are videos); `thumb.c`: `--thumbnail`; `highlight.c`, `proto.c`, `decode.c` and `exif.c` pure, unit tested). STEP is staged (needs OpenCASCADE). [docs/design.md](docs/design.md#the-viewer-tw-view) |
| `data/tw-session` | Session start script: picks the GPUs, points programs at the keyring, keeps the accessibility bus off unless `TW_A11Y=1`, runs `tw-check` |
| `data/tw-gate`, `tw-gate-run`, `tw-gate*.hook.in` | pacman's hooks: each transaction that touches tw is tried first, on an overlay of the system, by building tw and running its tests; stops pacman on a regression, installs the rebuilt tw afterwards. [docs/design.md](docs/design.md#system-updates-tw-gate) |
| `data/tw-check`, `tw.hook.in` | Names the programs and modules a system update left without a library; run at login and by a pacman hook |
| `data/tw-gpu`, `tw-power`, `tw-model`, `tw-bluetooth` | The four commands that need root. Each comes with a root helper (`*-root`), a system unit (`*@.service.in`) and a polkit rule (`*.rules`) |
| `data/` (rest) | udev rules, the Bluetooth blacklist, timer and service drop-in, the accessibility drop-in, the logind drop-in for the power key, the sleep keys and the lid, the Thunderbolt rule, the login-screen entry, the portal configuration, the D-Bus entry that starts `tw-notify`, and `post-install.sh`, which `meson install` runs to have the system read all of it |
| `protocols/` | Protocol XML that wayland-protocols does not ship: copied from the pinned wlroots, and tw's own: `tw-windows-v1.xml`, `tw-agent-v1.xml` |
| `tests/` | `firefox/run.py` tries `tw-agent` in a real Firefox, by hand; `lib.sh` starts tw headless with a private runtime directory and PATH; `client.c`, `keys.c`, `clip.c`, `capture.c` and `hdr.c` are the test programs, `agent.c` stands in for `tw-agent` and `program.c` for a program of two windows it works in, `radios.c` stands in for iwd, BlueZ and logind, `fuzz/` has libFuzzer targets for what reads files and messages; one `.sh` per area. [docs/testing.md](docs/testing.md) lists them |

How it hangs together, in one paragraph; [docs/design.md](docs/design.md)
has the rest. Each workspace is a strip of columns, each monitor has nine
of its own and its output shows one, and `strip_arrange()` is the only thing that positions windows:
call it after anything that changes a strip, the focus, a width or an
output. `focus_update()` is the only thing that sends focus events: change
`workspace->focused`, `server->active`, `server->keyboard_layer` or the
lock state, then call it. X11, the NVIDIA GPU, Bluetooth, power profiles
and notifications are all "off until needed" and, apart from `x11.c` and
the commands `power.c` and `idle.c` run, not in tw's C code at all.

## Rules

**The owner's standing instruction: ultimate memory saving, ultimate
performance, ultimate battery life.** Every feature is judged on those three
before anything else. Concretely: a feature that is not in use costs nothing
(no wakeups, no allocation that grows, no helper process), and a feature in
use says what it costs. Prefer the design that does less. Measure with the
budget test, not by guessing.

**wlroots is pinned to 0.20.x and its API changes every release.** Do not
write wlroots calls from memory. The exact source is in
`subprojects/wlroots`: read `include/wlr/` for signatures and
`tinywl/tinywl.c` for usage. Bumping the pin is its own change.
libdisplay-info, which wlroots needs, is pinned and built in the same way
(`subprojects/libdisplay-info.wrap`): its library changes name with every
release, and a system update would otherwise leave tw unable to start.

**Every `wl_signal_add` needs a `wl_list_remove` before the listener's
memory is freed or the signal's owner is destroyed.** wlroots asserts on
leftover listeners, and a listener that outlives its struct is a
use-after-free. When one object's listeners live inside another object's
struct (the decoration listeners in `tw_window`), detach them in both
destroy paths. Startup failures after listeners are attached must go through
the teardown in `main()`.

**Idle means zero wakeups.** No polling, no periodic work, no helper
threads. Anything time-based must be driven by output frame events, or be a
one-shot timer that is not re-armed per input event (see `idle.c`: input
records a timestamp, the one timer sorts out blanking and locking when it
fires), and must stop when it has nothing left to do. Waiting for something
that may never happen has to be free. The budget test enforces 0. The one
wakeup tw cannot refuse is the kernel's: on a machine with a battery, batteries and chargers announce themselves
every minute or so with nothing changed, and `power.c` has to look
([docs/design.md](docs/design.md#on-battery)). The tests run without a
battery, so the budget does not see it; keep that handler cheap.

**Do not send what has not changed.** A redundant configure wakes a client
and a redundant scene update causes a repaint. Cache the last value sent and
compare, as `window_place()` and `window_show()` do.

**Off-screen windows cost nothing.** Windows nobody can see have their scene
node disabled (no frame callbacks) and are sent the xdg `suspended` state.
Keep both when changing the layout code.

**A locked session stays locked.** While `server->locked`, no binding runs
(only VT switching), only lock surfaces get input, the agent's neither, and windows stay hidden.
If the lock client dies the session remains locked until a new one unlocks
it. Any new input path or binding mechanism must respect this, with a test.
tw never locks by itself unless the locker is installed
(`program_installed()`): a lock nobody can open is worse than none.

**Only the desktop sleeps.** The owner took sleep away on every machine: it
never woke dependably, and the machine has to stay on while Claude Code
works unattended. The desktop, which does wake, got it back when they asked
for it (`sleep_after_seconds` in `src/machines.h`, `apps/sleep/`): only while
nobody is there and nothing holds an inhibitor. Do not give a laptop a time
unasked, and leave the logind drop-in (`data/tw-logind.conf`) having the lid
and the sleep keys do nothing.

**tw knows of no program that listens.** It says that nobody is there, and
what the graphics card is wanted for; who works and who uses the card is not
in its code. A program that must not be cut off holds a systemd inhibitor.

**Stay out of the pixel business.** tw draws nothing around windows: no
borders, blur, shadows, rounded corners or text. They need custom shaders
or a font stack, and they defeat direct scanout. The three exceptions, which
the owner asked for, are flat rectangles: one darkens an OLED screen nobody
has touched for a while; in the overview, where no window is
scanned out, they frame the selected window and shade the others; and they
outline the window the agent works in, with its marks and its pointer, for as
long as it holds it.

**Keep everything else out of process.** X11 apps go through
xwayland-satellite, bars and launchers are layer-shell clients,
configuration is `config.h`. No in-process Xwayland, scripting runtime or
config parser. A helper is started when it is first needed, never at
startup, and tw checks that it is installed instead of running it to find
out. The one job taken in is keeping the clipboard (`clipboard.c`): a helper
for it cannot be started when needed, so it ran all session.

**A behaviour change comes with a test.** Layout maths goes in
`tests/layout_test.c`; anything a client can observe goes in
`tests/smoke.sh`, extending `tests/client.c` if needed; a new binding gets a
`press` line and an expectation there. Run the dev-build tests before
calling something done: a sanitizer report or a leak fails the smoke test.
In the tests tw's PATH is a private, empty directory, so it never starts a
program installed on the machine; a test that needs a locker or an X11
helper puts a stand-in there with `fake_program` (see `tests/lib.sh`).

**The tests stand between the owner and a system upgrade.** `tw-gate` runs
them as `nobody`, with no network and no session, against packages not yet
installed: a test that fails by chance holds up `pacman -Syu`. A test that
needs more than that, or that is flaky under load, is a bug.

**Budgets ratchet down.** They are the three numbers at the bottom of
`meson.build`. Raising one needs a stated reason. They do not depend on what else runs on
the machine ([docs/testing.md](docs/testing.md#the-budgets)).

**Installed paths do not change in passing.** `meson install` does not
remove what an earlier version put there, so a renamed unit, rule or
drop-in leaves its old self behind on every machine that has tw. Renaming
one is its own change, with the cleanup said in `docs/setup.md`.

**Work on `main`.** It is the default branch on GitHub and the branch CI
runs on. Check the branch before committing or pushing.

**Pushed work is finished when its CI run is green.** CI builds what a
machine here does not (every codec, none, warnings as errors), daily too,
and opens an issue when it fails. A new push to a branch cancels the run
before it, so wait for one before pushing the next.

**The docs are part of a change.** A new program or manual step goes in
`docs/setup.md`, and one outside tw that only makes the system smaller in
`docs/system.md`. How a part works goes in `docs/design.md`, not here.
Something seen on a real machine for the first time, or found to be
untestable, goes in `docs/testing.md`. A measurement or a decision about
one of the owner's laptops goes in that laptop's file, `docs/g533zw.md` or
`docs/g615lm.md`. Keep this file to what every change needs.

## Working with the owner

They are the only user, on CachyOS, and move tw between their own
machines. What they have decided, so that it is not put to them again:

- No bar, no window borders or other focus markers (but for the overview's
  frame and shade), no night light, no tray, no floating-window controls.
  Configuration stays compile-time.
- No notification daemon but `tw-notify`, no launcher but `tw-launch`
  (they want tw's own small programs in `apps/` over outside ones); no
  clipboard helper; no
  autostart of the session from the shell (they type `tw-session`).
- An OLED screen is darkened after 90 seconds without input, never under a
  fullscreen window or a video.
- The screen goes off after 5 minutes without input and locks nothing; a
  notification turns it back on (Claude Code sends one when it is done);
  the session locks after 15 minutes. On battery, frames are capped at 2 a
  second after 5 s without input, and never for videos, games or anything
  fullscreen.
- Fixes at the root: a workaround that shadows or papers over the cause was
  rejected as "hacky".
- Ordinary means over clever ones: `tw-notify` loads its font through
  fontconfig like any program; a font drawn into the binary at build time
  was taken out. Measuring and migration scripts are not kept in the tree
  once their job is done.
- System updates are plain `pacman -Syu`, guarded by `tw-gate`'s hooks.
  They declined snapshots, a rollback command, a fallback compositor and
  keeping an old tw: tw is to be reliable enough not to need them.
- No sleep on the laptops, ever: not when idle, not on lid close, not on
  a low battery. The desktop sleeps ([docs/desktop.md](docs/desktop.md)). A fullscreen window keeps the screen on. Huge pages stay on, and the list of
  kernel settings they took and declined is closed. See
  [docs/g533zw.md](docs/g533zw.md#decisions).

When they ask where the machine's memory goes, account for the whole
machine before looking at tw: [docs/g533zw.md](docs/g533zw.md#memory) has
how to split `/proc/meminfo`, how `btop`'s figures mislead, and everything
already tried. Most of what `btop` calls "used" at startup is the kernel,
and no program is behind it.

Never suspend the machine, run `sudo`, `pacman` or `meson install`, or type
their password: those steps are theirs. Give the exact command instead, and
say when a reinstall or a new package is needed. To run tw by hand, use the
headless backend in a private `XDG_RUNTIME_DIR` under `build/`, with `-b 0`,
and wrap anything that talks to D-Bus in `dbus-run-session`.
