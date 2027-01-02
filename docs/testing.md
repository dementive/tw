# What is tested, and what has only been seen

Three kinds of evidence stand behind tw, and this file keeps them apart:
what the tests check on every run, what no test can reach, and what has
been seen to work on real machines (the ASUS ROG Strix laptops
[G533ZW](g533zw.md) and [G615LM](g615lm.md), and the
[desktop](desktop.md)). Add to the last part whenever something is
seen for the first time, and take things off the "not seen yet" lists.

## Running the tests

```sh
meson test -C build --suite tw           # dev build: ASan + UBSan
meson test -C build-release --suite tw   # optimized build: adds the budget test
```

Always pass `--suite tw`; without it Meson also runs the vendored
subprojects' own tests. In the dev build a sanitizer report or a leak fails
the test that caused it. So does a window that hears of the keyboard before it has a keymap. The compositor tests run side by side, but for
`x11`, which runs alone and first (the reasons are in `meson.build`); the
suite takes about a minute, the longest of its tests (`files`, `gpu`).

GitHub runs the suite without the budget test on every push to `main` and daily
(`.github/workflows/test.yml`), on Arch Linux with the packages
[setup.md](setup.md) names, as a user and not root, in three builds: the
dev one, the optimized one, and one with every format of `tw-view` turned
off and no `tw-clip`, all with warnings as errors. The daily run is there to show a system
update that breaks tw before a laptop is rebuilt. A run of `main` that
fails opens an issue, which the next passing one closes.
`tests/notify.sh` measures its notifications in Noto Sans, so it passes
only where that is the font for `sans-serif`. GitHub stops a scheduled run
after 60 days with no push to the repository; a push or the Actions tab
starts it again.

A test that points at a window must first know the window is there: a
click made while it is still sliding into place goes elsewhere, and under
load the slide takes long. `tests/edit.sh` waits for the viewer to say
where the pointer is (`point`).

The compositor tests start tw on the headless backend with the software
renderer, in a private runtime directory, with a PATH that holds nothing but
the test's own stand-ins (`fake_program` in `tests/lib.sh`) and with no
power supplies. So they need no GPU and no seat, start no program installed
on the machine, and cannot touch the session they are run from. tw starts its
programs in sessions of their own, so each stand-in writes down its process id,
and the test ends what is left of them, also when it fails or is told to end;
after `kill -9` nothing does. The script
tests run each script against a made-up machine: a directory standing in for
`/sys`, and stand-ins for `systemctl`, `modprobe` and the like.

| Test | What it covers |
| --- | --- |
| `layout` | `src/layout.c`: column widths, stacking, scrolling, the spring, the column slide's easing (ends, never goes back, ease-out), a window on its way (at its start, its place and half way, taken over from there; the part of it on its monitor), the stack workspaces slide in, the spring under critical damping (passes its target once, settles, the same at any frame rate) and the rubber band's resistance, the overview's packing (cards in rows and centred at one zoom, the largest that fits; empty workspaces left out; no overlap or overflow, a card wider than the screen, the zoom clamp, edge-rounding mapping, the card under a point), the refresh-rate choice, what the power supplies call for (the cable moving, a low battery), the lid decisions, which connector is the laptop's own, an output rule naming a connector or a monitor by make, model and serial |
| `agent-rules` | `apps/agent/rules.c`: ordinary jobs, played line by line (what the owner said, what was read where, what is opened, written, run or pressed), that pass without a word, and attacks, in the open and coded, each refused or asked about, both also with files, commands and pages that the agent has from elsewhere; what may be typed at a prompt or started, outside of the walls of the app, and what the owner has to have said for it; a command line taken apart, one that is being written with keys in a terminal, and any rubbish for both; which site an address belongs to, how private a page is, and memory that stays bounded |
| `agent-helper` | `tw-agent` against a tw, an app and a Firefox that the test plays: windows, a picture in the line itself and its shape, a part of it, places turned into pixels also in a menu that sticks out, a row that ends at the first failure, a window of another size, the owner busy, the stop key; Firefox started and its add-on woken, a stranger at its socket sent away, Firefox's shadow taken off a place, what was read held back from an address and a command, also what the app read and what it asks about (`may`, with a question to the owner), a tab closed, a Firefox that goes and comes; the rules of each conversation for itself, `lost`, `stop` and `forget`, with a question open too; a command that comes into a terminal in pieces, by keys and out of the clipboard; a page without the focus; asleep while nobody asks; the app's own window, which is not looked at or worked in; marks and what is arranged, also behind a locked screen; an add-on that does not come; what the owner shows, passed on while tw notes it and at no other time, with nothing of a window of Firefox's; what is waited for: a window at rest without a wakeup, a text, a place that changes, a program in a real terminal, windows closed; gone with the app, nothing left over. And JSON and the shape of pictures |
| `control-parse` | `apps/control/parse.c`: `wpctl get-volume` and `wpctl status` as PipeWire 1.6.12 printed them (sinks told from sources, clients and Video's own sinks), and text that is neither refused |
| `sound` | that a recording of `tw-clip` has the tone the speakers play, and the volume keys and `tw-control`'s sound rows against the installed `wpctl`, PipeWire and WirePlumber: a pair of the test's own with made-up speakers, headphones and microphone, WirePlumber on its `policy` profile, which opens no sound card, and the test failing before it changes anything if other devices show; what each key sets and what its notification says, no louder than 100%, the rows, muting, the level and the default output changed from the box; skipped where those programs are not installed |
| `shot-parts` | `apps/shot/`'s boxes, clicks and scales, pixel formats, HDR's colours back to sRGB on the values tw sent a screen, the PNG, JPEG and PDF, the line of `user-dirs.dirs`; made-up pages stitched, with a header, a sidebar, a see-through button, a video, tiles half a pixel apart, lines all alike, and one that cannot be placed; the editor's marks, that two texts hidden give the same picture, and its history |
| `shot` | `tw-shot` and its keys on two screens: the screen and the window with the focus, a part drawn either way and past the screen's edge, frozen while a window closes behind it, a click on a dialog and on a window, Return; by colour and size; each saved whole, two in a second both kept, the clipboard's bytes the file's, the notification; Escape, a right click, the key again and a folder that cannot be written, all saying and saving nothing; the user's own folder; a screen at scale 1.25; `tw-shot choose` |
| `shotedit` | `tw-shot-edit` behind the Print key: a part pulled and moved by arrows, Space, Escape; keys in the middle of a drag and held down; the editor's box, crop, hiding, undo and redo by the colours in what is saved; the copy; what it asks and when it does not; JPEG and PDF; a file opened; nothing taken by any command while the session is locked |
| `shotscroll` | a test window with a made-up page and a header, scrolled through and compared with the page pixel by pixel; the mouse put back; a key that stops it; a page that is something else each time given up; one that does not scroll |
| `record-parts` | `apps/clip/plan.c` and `apps/common/choice.c`: the video's size and where a picture of another size goes in it, 59 to 61 pictures a second from screens of 60 to 255 Hz, sound put in time, the corner for the dot, what `tw-shot choose` may say, round trips for both chooser replies |
| `record` | `tw-clip` and its keys, with the processor encoding and a stand-in for `pw-record` (a tone, in time) and, but for one part chosen with the mouse, for `tw-shot choose`; each video decoded from end to end: size, length, colours before and after a change, and the tone. The screen, one that stood still for longer than a fragment and then changed (the change is where it belongs), a window that changes its size and one that closes, a part, a screen that changes its size, the key and SIGTERM, a press while the last one is being finished, `kill -9` (what is left plays; right after it began, nothing is left; after the file was finished, it is whole), no memory for a second picture, the screen staying on meanwhile, one begun behind the lock, a file that cannot grow, the lock (no curtain in the picture), tw going; the clipboard's two forms, the notification, the user's own folder, the Scroll Lock light through a stand-in for logind; skipped where ffmpeg has no H.264 encoder |
| `light` | `apps/light/light.c` against made-up devices: which backlight and which keyboard light are taken, levels read, what `5%+`, `1-` and the like ask for (a coarse device still moving, a least level that going down stops at), wrong requests and devices that say no level refused, reading back the selected device |
| `monitors-ids` | `apps/monitors/ids.c`: what a screen is called in the file kept: by make, model and serial, by connector without them, and two alike told apart by connector |
| `hardening` | what the build did to the programs, not what it was asked: `tw`, `tw-lock` and `tw-view` position independent, with read-only relocations done at start (`-z relro -z now`) and no executable stack. A toolchain that drops one fails here |
| `soak` | a hundred rounds of a window, a dialog and a layer surface coming and going: tw has no more descriptors open afterwards than after twenty rounds before, and, in a build with no sanitizer (whose allocator keeps what is freed), no more than 256 kB more memory held |
| `bus` | `apps/common/bus.c`: messages written and read back, cut short, damaged; nothing may be read past its end; big-endian ones passed over by their length; what a broken header still says; `Notify` bodies read to the byte by the same `bus_notify_read()` tw-notify uses; strings, signatures and 16-bit numbers as tw-control reads them |
| `dbus` | `apps/common/dbus.c` against a bus that is the test: a hundred calls waiting at once all answered; those waiting when the bus goes told so, and the app told with the socket still open; a bus going while what it sent is being handled, one of the handlers making a call; a session bus at an abstract name; a call with no connection told at once, an expired deadline with messages ready |
| `smoke` | everything a client can observe: no file tw was handed open reaching a program it starts; sizes, focus, every key binding (the level keys with stand-ins for `wpctl`, `tw-light` and `notify-send`), workspaces, layer surfaces (and no configure to one that nothing changed for), fullscreen, the lock, command-line options, a clean exit; no window told a binding's key is held; windows offered fullscreen and nothing else; focus requests with a made-up token or one naming no surface refused, and Mod+U going to the windows that made them, the last first, each once, and one whose token names a window gone since granted; a window of an xdg-shell without `suspended` configured no more for being hidden and shown |
| `columns` | windows sharing a column, floating dialogs; a dialog that maps again drawn in front; a game that goes fullscreen without the focus leaving it where it was, and getting it when the dialog in front closes; a game of a fixed size going fullscreen in the strip and floating again after, and one that asks to start fullscreen and changes its mind before its first frame; a tiled window's menu drawn above a dialog; a hidden window that unmaps and maps again as a dialog told it is neither suspended nor tiled from its first configure; a dialog's client-drawn shadow not cropped (the pointer reaches it); Mod+= and Mod+- resizing a column by a tenth from a preset, from a width of its own and from maximized, and stopping at a tenth and at the whole output; Mod+R from a width of its own; Mod+C centring a lone column and putting it back, and a window opened beside one; Mod+Ctrl+F filling what a third leaves (two thirds, a pixel short), and taking the whole output when the other columns are out of view; a window leaving a column keeping its width; fullscreen asked for by a window out of sight, and granted |
| `dialogs` | a dialog whose parent is another program's window (xdg-foreign) floating, named before the first commit or only after it, as GTK does, and a made-up name tiled; a dialog higher than the screen asked to fit it, one of a fixed size not, and one that then takes a smaller size of its own left at it; a window that gives up being one while it is another's parent; a pinned window: its corner, no focus as it opens, on every workspace without the focus coming along, nothing left to it when the last window beside it closes, hidden under a fullscreen window and back, in the overview, dropped into another corner and keeping it |
| `pointer` | pointer focus, click to focus; focus following the pointer onto another window but not within the one a resting pointer was left over, nor onto windows a glide carries under it, nor while a button is held; a focus key taking the cursor to the middle of the window it focuses; pointer lock, confinement, which waits until the pointer is inside its region; a window opening under a resting pointer gets it, and so does one the strip glides under it, its motion closed by a frame; the window under the pointer loses it while the screens are off and gets it back; a lock screen appearing under a resting pointer gets it, and a click without moving reaches it and no window; the window under the pointer gets it back as the session unlocks, with nothing in between; and an open menu gives the keyboard up to the lock screen; a menu its client moves off the screen is kept on it; drag and drop between two windows, and a drag carried to an empty workspace landing nowhere, the keyboard following the focus once it is over; a button held as the session locks keeps nothing on the window behind the curtain; a held button keeps the pointer on its window past the edge, and the release reaches it; the menu of a bar on the bottom layer drawn over the window below the bar, and getting the pointer there; the pointer hidden by a key and shown by the mouse, hidden after a second still (`-c 1`) and not while a button is held; a program holding the keyboard (keyboard-shortcuts-inhibit) getting Mod+Q and Mod+1 until Mod+Shift+Escape lets go, and again after it is pressed twice; a program that gives the shortcuts up while it keeps the keyboard leaving the bindings to work at once; tw going on after a program moves a menu before showing it or after hiding it, and gives a bar the menu of a window that has gone; the cursor staying with a column moved while the columns still slide; a window leaving fullscreen staying in view under the pointer; a button pressed on a window and let go on its menu, which hears it; a virtual keyboard that goes with a modifier down, the window told it is up; the keyboard used last going while another stays with Shift held, a window opened then hearing that Shift, and one opened with no keyboard there at all; a lock ending a drag at once, its program told it was cancelled |
| `mouse` | the wheel: without Mod reaching the window under the pointer, with Mod a column a notch, two notches in one event two columns, Mod+Shift through the workspaces with the cooldown making two notches at once one step, the tilt along the strip with Mod and to the next and previous workspace with Mod+Shift, no window hearing any of it; a button held as Mod (G6) with no key held; Mod and the middle button holding the strip and dragging it both ways, the focus staying, no window hearing the button; Mod and the right button cycling the width; the back button reaching the window without Mod and going left with it; G9 starting the launcher; while locked, Mod and the wheel and G9 reaching the lock screen and running nothing |
| `hotplug` | screens really unplugged: a `tw` run as a window inside the test's own, its two screens being that one's windows, `TW_PANEL` naming one a laptop's own: the panel, turned off, coming back when the other screen is unplugged, with its windows; every screen unplugged, keys then taken, a window still reached, and a clean exit; `tw-monitors` with a change waiting to be kept as a screen is unplugged, still taken back, and then every screen unplugged from under it, after which it waits for one and does not ask again, which it waits through without opening box after box (counted in its `WAYLAND_DEBUG`) |
| `outputs` | two monitors: nine workspaces each, Mod and a number and Mod+Page_Up/Down staying on the focused one, focus and columns between them, the focus following the pointer onto a window on the other monitor and onto an empty one, a key to the other monitor taking the cursor there, also by Mod and Mod+Ctrl past the end of the strip and back, and across an empty strip, but not Mod and the wheel; Mod and the left button carrying a window to an empty part of the other monitor and beside a column there, nothing moving when let go on itself, the window never hearing that button, a plain drag still reaching it, and nothing moving while locked; a window on one monitor told nothing while workspaces, a bar and fullscreen change on the other; a rule sending a window to a monitor, and to a workspace of it, without taking the focus; a bar keeping its room on its own monitor only, from the frame it maps, and giving it back as it goes; columns gliding in from past one edge and out over the other never drawn on the monitor beside theirs; opening the overview without a window being drawn on the other monitor on the way to its card |
| `sleep` | `tw-sleep` against a made-up logind, `/sys` and `/proc`: refusing on a system that runs from USB; asking for sleep at once when nothing holds it off, and again two minutes (one second here) after a waking by the clock and by the network, ending with 0 when a person woke the machine, also with an alarm still to come; inhibitors for `idle` and `sleep` holding it off and others not, the processor at work, sound playing, a refusal not repeated at once, the bus going; tw with a stand-in: never on an unknown machine or a laptop, the lock first, the screen dark, a key ending it and starting the clock over, the screen on for a person, a failure not repeated before the next input |
| `graphics` | what the windows want of the graphics card: a fullscreen window taking it, also from another workspace, and giving it back as it closes or leaves fullscreen; a fullscreen browser not; Blender sharing it, fullscreen too, and a game taking it from Blender and giving it back; a program in `~/dev` taking it in a window, and one beside `~/dev` or listed as no game not; Blender holding nothing while the screens are off; the end of tw |
| `rules` | window rules (a dialog by app_id, by app_id and title, another title tiled; a window for the scratchpad opening out of sight at its rule's width without taking the focus; a maximized rule, an unfocused one for a tiled window and for a dialog; Mod+B going to a window of a program on another workspace, on to the next of two (the pinned one passed over), round again, and starting the program only when none is left); the scratchpad (Mod+S there and back, a window opened in it, Mod+Shift+S putting a column away without taking the focus and bringing it back, the overview leaving it and refusing it while open); Mod+Tab and Mod+Shift+Tab to the previous window and workspace, also from an empty workspace and with the window gone |
| `motion` | a workspace sliding in and the overview's windows on their way, held at their beginning (`-a 600`: ten minutes long) so that nothing depends on time: the pointer, clicks, the wheel and a drop with Mod reaching the windows coming in where they are going to be, and never one on its way out, though it is what is drawn there; the same onto an empty workspace; a switch turned round, telling no window to stop drawing; many in a row by key and wheel; a window opened, one closed on its way in and out; the screen going dark and a lock ending it; a dialog going along, a pinned window staying, under the pointer too; a card clicked where it is going to be, keys, Escape and the scratchpad while the overview opens and closes. Running and ending (`-a 1`): each window told once that it is out of sight, at the end, and no more than that; a column carried along not hidden; switches and overviews taken over; direct scanout off during one and back after it; two monitors one above the other, no window told it entered the wrong one, and the lower showing nothing of what slides out of the upper; a monitor turned off in the middle |
| `overview` | Mod+O taking the keyboard (typing reaches no window) and giving it back; plain Up/Down going to the column nearest across rather than the one a workspace remembers; Return keeping the focus and Escape going back (to a window that was moved meanwhile, to the workspace of one that closed, into the scratchpad); Mod+Page, Mod+Shift+direction and Mod+Ctrl moves going onto empty workspaces; Mod+Ctrl moving a column while open, the card following the strip; a click on a card focusing its window and closing, on the backdrop focusing the monitor and staying open, on another workspace's card switching to it; no pointer focus on a card; the wheel moving the workspace of the monitor under the pointer, empty ones included, and Mod+wheel keeping its binding; a fullscreen window showing the column beside it (awake, and clicked to focus it) instead of covering it; a drag dropping its column on a window on another workspace (from a frozen card), between two columns beside the nearer, and off every card (nothing moves); the overview staying open after a drop and the dropped window getting the keyboard on close; the hot corner opening on entry only, not re-toggling while the pointer sits in it, re-arming after it leaves, not opening over a fullscreen window while Mod+O still does, and closing an overview that one is a card of; pixels of a headless screen showing a fullscreen window, the column beside it and the other workspace's row each where their cards are and nowhere else, on the second opening too, and a carried window shrinking with the rest when more open; nothing of a dialog left beside its card, though it calls a part of itself opaque; a dialog carried and put back going under the focused one again; a card carried across a notification keeping the grabbing hand; locking with it open and the window getting the keyboard and pointer back; the wheel on a monitor with two workspaces, a click on the other monitor's card and a drag carrying a window to the other monitor's card (all in `outputs`); the hot corner leaving a confined pointer alone |
| `idle` | screen blanking and inhibitors with a two-second timeout; a notification turning the screen back on and a launcher not; blanking that locks nothing; `tw-power away` as the screen goes off and `back` as it comes on, one after the other when the screen comes on while `away` runs, and neither as tw starts; a notification list that grows waking the screen again, and one that shrinks not |
| `idledim` | an OLED screen darkened after a second without input, by the colour it shows; a key, a notification and a video that begins by itself making it bright; never under a fullscreen window or a visible inhibitor; a window opened under the shade hearing of the pointer; the screen going off after it and coming back bright; a screen that is no OLED left alone |
| `idlerules` | (`idle`'s other halves, `idlelock` and `idlefull` too, apart so that the suite waits for the longest of them) a window a rule says keeps the screen on (`inhibit_idle`) doing so while it is on screen and not once it is gone; a launcher not; manual power-off; an abandoned lock with no locker installed: stays locked, the missing locker is not run, and another lock client takes over and unlocks |
| `idlelock` | locking on idle input between blanking and locking starting the lock clock over, locking after a longer timeout, a notification not putting the lock off, the locker restarted; with blanking off, the lock coming again after each unlock |
| `idlefull` | a fullscreen window on screen holding blanking and locking off, and not once scrolled away or out of fullscreen; of two fullscreen windows beside each other, the one on screen holding it on; tw never running `systemctl` (a stand-in) |
| `lock` | `tw-lock` against a PAM stack of the test's own: the screen with the keyboard going while locked, the lock going on on the other with nothing leaked; both screens given a lock surface, the keyboard to the lock screen; Return with nothing typed checking nothing; the animal empty at first, partly drawn after two characters, more after four, empty after erasing them, whole after a long password and empty after Ctrl+U; the length of the password that unlocked kept in a file only its owner reads, and the next lock drawing half the animal after half that many characters; six wrong passwords in a row, after an earlier lock, giving seven different animals (the log says how many marks a picture showed; what the animals look like is only a look at them); a wrong password refused and the session still locked; a check that dies without an answer counting as refused; the right one unlocking and the window behind coming back; on screens made to draw once in ten seconds, a password right before tw has said the session is locked unlocking once it has; a second locker refused while the test client holds the lock; a password typed while another is being checked unlocking once that is refused, Esc forgetting what was typed meanwhile; a check that never answers given up and the next made; a screen turned off and on again while tw-lock is stopped, which then gets its new lock surface and unlocks |
| `capture` | the window list as windows map and close; recording a window at its size and colour, a window being recorded not suspended when scrolled off screen and suspended once nobody records it, a recording ending as its window goes (`tests/capture.c` is the recorder) |
| `x11` | the X11 sockets, starting the helper on demand and stopping it when unused, a helper that dies, fails or is uninstalled, taking over the display a killed tw left behind, a pipe where a lock file goes, with a stand-in helper |
| `clipboard` | a copy outlives its program; an emptied clipboard stays empty; a copy marked secret is not kept; long copies, slow and vanishing readers, the size limit, programs that die or do not answer while being read; a window copying with an input serial older than tw's offer; readers that never read, no more of them held than the limit |
| `agent` | the agent, with stand-ins for `tw-agent` and its program (`tests/agent.c`, `program.c`): that no other client sees its protocol; no wakeup while it holds a window and asks for nothing; clicks, double clicks, the wheel, drags, keys and text (letters no keymap here has, 600 at once) into one window of a program with the user in the other, whose keyboard, pointer, held key and modifiers come back; menus: the user's seat not taken, closed by a click beside, Escape or the user's key, not opened while they type, the user's own as ever; input kept back for half a second after a shortcut or a button of theirs, and given up after five; a copy and a window of the user's staying theirs in a program that takes its time, also when its window is held only after they pressed the key; both clipboards kept apart, whatever pastes, with a copy made elsewhere meanwhile, one source given for both and destroyed, and a long text still being read when the next is copied; a text with a zero in it refused; what opens beside with no focus, a dialog too, and with it when the user calls it from another program or opens it with a key of tw's, however long it takes, also from what was once started for the agent; a program that pastes what it owns itself told that it cannot, so that the user's copy is not taken for the agent's; the window the user speaks to the agent in, which it has no hands in and which comes forward after the stop key too; X11 windows left alone beside the user's, and letters their keymap lacks refused (only where Xwayland runs); a token that takes the user nowhere; rest told in time, with a caret blinking; a window on a workspace nobody sees; pictures by their pixels, made smaller, past the window's edge, with a menu, without marks, and none of tw's marks in other programs' pictures and recordings; pick, start, arrange, show; stop in the middle of a drag and from within a program that holds the shortcuts, resume, the lock; two drags at once, and a program that gives up its pointer in one; a window, a program and a `tw-agent` that die; a program started by somebody else |
| `agentnote` | what the user shows the agent (`agent_note.c`): nothing told without the app's window, in it, behind the lock, and after each of the ways it ends, with the frame around the screen looked at; letters told as text and once; and a window waited for, seen or not |
| `windows` | `tw_windows_v1`, the protocol behind tw-control's list: the snapshot (the monitor and the workspace it shows, windows by workspace with the strip before the dialogs, the focused window and dialogs flagged, ids that differ); a client without the keyboard asking to go to every window and to a workspace moving nothing, and neither does the lock screen while the session is locked. Going somewhere for a client that has the keyboard is in `control`; a title too long for one message cut short between letters, and the list still complete |
| `power` | what tw makes of the power supplies it finds as it starts, and the command it runs; which entry of `src/machines.h` it takes, by the board name, and for an unknown board or none |
| `powercap` | the frame cap on battery (`power`'s other half, apart for its waits): an animating window held to 2 frames a second after 5 s without input, the full rate back at a key press, and no cap under a window keeping the screen on |
| `powercap2` | the rest of that: no cap under a window saying it shows a video, for a fullscreen window, also one asking for tearing, and on mains |
| `view-parts` | `apps/view/`: reader watch cleanup on reply and cancellation, the language of a file by its name and its `#!` line (case, `env`, `python3.11`, the names without an extension); the colours of a line in C (keywords, types, functions, numbers, strings with escapes, constants, directives and `<file>`, a block comment over three lines), Python (a triple-quoted string over lines, decorators), Lua (a long comment), JSON (keys), shell (variables), CSS (properties, colours), HTML (tags, attributes, comments over lines, entities), Markdown (headings, a fence that holds over lines, inline code, emphasis, links), diffs and settings files; the messages between tw-files and the viewer: a key with its text, clipboard text and an empty reply, a list of paths and a missing terminator, two descriptors passed and the memory behind them shared, a title cut short not in the middle of a character, a datagram too short, a text that claims to be longer than it is, the end of the conversation told from silence; the eight Exif orientations turning a marked pixel (and every frame) to where it belongs, an Exif block in both byte orders with the camera, exposure and date read and every shorter piece of it read without reading past the end, wrapped as a JPEG and as a HEIF, numbers too long to write out cut; a 16 x 8 picture with a white block decoded from PNG, JPEG, WebP, GIF, AVIF, HEIC and (where `ffmpeg` is) JPEG XL, an animated GIF with its frames and delays, an interlaced GIF with its rows in order, a JPEG on its side turned upright with its camera read, one cut short, empty, not a picture, missing and every seventh-byte piece of a PNG refused without a crash, an SVG through `rsvg-convert` where it is installed; meshes: a cube as binary STL (twelve triangles, the area and the volume, sharp edges kept, every corner's normal a unit along one axis), one cut short refused, text STL, empty and not-a-mesh refused, OBJ with quads, negative indices, a normal, a material's colour and a face naming a vertex that is not there, PLY in text and in binary of both orders with every third byte's piece of it read without reading past, a point cloud, one cut off (only the points that are there, and said to be cut), glTF with a base64 buffer, a node's translation and a base colour, a GLB with four components per vertex colour, JSON cut at every fifth byte, nested three hundred deep, and an accessor that claims a million vertices of a twelve-byte buffer; smoothing across a 10 degree crease and not across a 45 degree one; the rasterizer: a cube in the middle and not in the corners from the front and from a corner, culled and with the wire, smoothed, every hundredth triangle, and the near of two triangles hiding the far whichever is drawn first; DXF: a line, a circle, an arc, a closed polyline, a block inserted moved and doubled in size and a text counted and not drawn, colours by layer and by entity, `$INSUNITS`, a bulge of one drawing a half circle, the old POLYLINE with its VERTEX and SEQEND, a drawing with nothing in it, a binary one and one that is not DXF refused, every seventh byte's piece of a drawing read without reading past; Markdown: blocks, bold, italic, code, a link, entities, a fenced code block with its language, tasks with where the box's character is, paragraphs filled to a column with no line wider and every word there in order, a word longer than the column cut, headings found by the name a link gives them (a repeated name numbered), the way between a place in the source and a place on the page, a table shrunk to fit, a list in a quote, a tab in code, an image's description, and four hundred pieces of random punctuation and bytes through the reader and the layout; an image with no description and no other text, a small table of more cells than a page may have refused; a picture on a line of its own set in a box as wide as the column and no wider than it is, one not yet known in a box of its own, one that cannot be shown left as its description; the block being edited: which lines it is for a paragraph, a heading, a blank line, a list item with a second line, a quote, a table and a fence (a blank line inside it, the closing fence, one never closed, one indented in a list and one opened on an item's own line), marks told from words (headings, bold, italic, code that is not emphasis, links and their addresses, strike, escapes, task boxes, a quote's mark, no emphasis in a word or between blanks, three marks), the block set out as items that cover every byte of it once, in order, none wider than the column, the page laid out with it in place and not also as the page, a blank line, a list item, a quote and a fence each placed once, the page's own words knowing their place in the source, and three hundred pieces of random text through the region and the layout; and `tw-view` run as tw-files runs it, over a socketpair, with a model in a view lower than its status line, a picture moved or filled with no room for it, and a click on text that has shrunk and not been drawn since, a full Quick Look socket, ordered delivery, bounded input and closing queued descriptors |
| `term-screen` | The grid without Wayland. Whole reads versus byte-at-a-time input through history eviction, split prompt marks, single and compound SGRs, tabs, dense style ranges, overlapping ASCII shifts, coloured erases, long repeats, mixed-width runs, combining marks with wrap disabled, insertion and deletion through wide characters, scrolling inside margins, pending wraps on return from a resized alternate screen, split and repeated titles, a split UTF-8 character, true colour, wide and combining characters, alternate screen, selection, resize and reflow, resizing and copying a full history ring, clearing history, comparing adjacent rows, compact rows with overwrites and gaps, DEC line drawing, hidden cursor motion, repeat before text and at the margin, resizing the primary grid behind the alternate screen, styled rows restored from history, word and row selection, searches in both directions across soft wraps, eviction of a match, filtering paste, overwriting wide cells, split emoji and flags, reflow across the history boundary, a wrapped link, keyboard flag stacks and synchronized output queries |
| `term` | A shell on a real pty under headless tw. Initial size, typed and erased letters, 10,000 lines drained while hidden with no paint, a status reply, redraw on return, a 104 KiB bracketed clipboard paste held while the child is blocked, searching history and copying a match after a resize, zooming in, out and back, search and zoom keys staying out of the pty, bell urgency and Mod+U, prompt jumps, keyboard negotiation and Ctrl+I press and release, synchronized drawing and its timeout, Ctrl+click, PRIMARY paste, another shell in the changed directory and the command's exit status |
| `ui-field` | `apps/common/ui.c`'s text field drawn at scales from 120 to 240 with a text longer than itself: the end of it there, left of the caret, not cut. An overlong name is cut between characters. Clicks and extended selections land at UTF-8 boundaries at each scale. Measuring and drawing wrapped text agree at each line limit. A descriptor watch replaced after polling ignores the old result, and dispatch stops when the app quits |
| `buffer` | `apps/common/buffer.c` alone: lines of a text with and without a final break, a line in one piece wherever the gap is, text with a NUL or not UTF-8 (a cut character, a surrogate) refused, a change that would cut a character in two refused, CR LF held as LF and written back as it was (a mix kept as it is, each CR LF in it still one break to the line ends, the moving and a double click), undo and redo (typing and Backspace and Delete in a row one step, a replacement one, a group one, redo ended by a change, the modified state through save and undo past it), moving by character and by word, finding (case, backward, across the gap), 4000 random edits and undo cycles checked against a plain string with every line's start and end, and 200 000 lines with 2000 edits in them; the revision changing with every change, undo and redo |
| `edit` | `tw-view` as an editor, standalone on a headless tw: `E` starting the editor with SIGPIPE not ignored; a dead key making one character with the next, and nothing with one it makes none with; a key held while Shift is tapped going on repeating; `e` starting it, typing and Ctrl+S writing the file, undo and redo, a selection typed over, Return keeping the indentation, Backspace, Delete and Tab, the clipboard (copy, paste, cut), Escape asking and D throwing the changes away with the file untouched, Replace All as one step (with matches side by side and at both ends, and replaced by nothing), lines selected indented and outdented as one step, a file removed while it is edited written again only after Y and with its mode, a file that was gone and is back read before a double click edits it, unsaved text of two files of one name in one second and of a file with a very long name both kept, a word another program copied pasted into the replace bar, a file changed on disk not overwritten until Y, CR LF, no final break and the mode kept, End in a file that mixes line breaks staying before the CR (in the source and on a Markdown page), a program that asks for a long copy and never reads it not holding the editor, ones that leave without reading or after a little not ending it, a paste of 17 MiB and one that comes a byte at a time refused whole, a binary file and Latin-1 text refused, a double click starting it, a window closed with changes asking first (and the changes written to the recovered folder if tw itself goes, or the viewer is sent TERM or HUP); a paste that outgrows what a page takes turning the page to the source; Markdown: a list continuing on Return (bullets, numbers one more, boxes not ticked, a quote's mark) and ending on Return in an empty item, Tab and Shift+Tab on a list line, Ctrl+B and Ctrl+I wrapping the selection and taking the marks off, Ctrl+K making a link with its address selected to be typed over, an address pasted over words making a link, a page edited in place: Down into the next block, a click putting the caret where it was clicked, a blank line between blocks written in, Ctrl+P to the source and back, and nothing drawn while nothing happens. A file with a name as long as one may be, saved by a new file in its place; Tab and Shift+Tab over several lines of a file with mixed line breaks leaving each line its own |
| `view` | `tw-view` in a window of its own on a made-up folder: the file given and its neighbours in name order, Right and Left through them and round the ends, a binary file shown as bytes, scrolling, searching and wrapping and going to a line in a long file, the information panel, Escape ending it with status 0 and no sanitizer report, an error page for a file that is not there, a TypeScript `.ts` file shown as text (and, with `ffmpeg`, a transport stream as video), a pipe refused instead of waited for and left out of the folder's files and of thumbnails, a file taken away and made again shown anew; nothing drawn again while nothing happens; pictures: decoded in a child and shown, the keys that zoom, turn and fit, a drag ended by a release of its own when another workspace takes the pointer, a damaged picture refused with a message and the viewer going on, the pictures either side decoded ahead, four too large to be held at once each read ahead once and not over and over, fourteen gone through faster than they decode with none refused, a Delete the trash cannot take saying why, Delete putting a picture in the trash and showing the next; models: a tetrahedron read in a child and shown, every key that moves the camera or switches a mode, nothing drawn again once still, the next model and a damaged one refused with the viewer going on; drawings: the plan read and drawn, panned and zoomed, nothing drawn again once still, a binary one refused with the viewer going on; `--thumbnail` of a model, a drawing and a text making PNGs and of a binary file and a damaged model making none; formats in modules: `tw-view` linking none of their libraries, and a copy of it with modules beside it that will not load refusing a WebP and a video with the module and the reason named while it goes on to show a PNG; video, where `ffmpeg` can make a clip: music drawing the window only about once a second, the clip loads, pauses with nothing drawn while paused, takes the seek, volume, mute and speed keys, ends a drag along the seek bar let go above it, leaves with `f` the full screen tw put it in, plays to its end and plays again from the start, and ends cleanly with no sanitizer report; a file made shorter in place, longer, and replaced by another while it is shown (read again, the viewer still running: a mapped file would have ended it), and a match across the end of a block of a file with one very long line found; Ctrl+= and Ctrl+minus changing the size of the text a step each, Ctrl+0 and the plain minus, and Ctrl with the wheel; a Markdown file shown as a page, found in, its source shown with `s` and the page again, edited with `e`, and one with CR LF and a byte order mark edited and saved with both kept; a picture in a Markdown page decoded in a child and drawn; the words of a page selected and copied with Ctrl+A and Ctrl+C and pasted into the text being edited; a 96 MB file: End goes to its end, a slow search is given up with Esc, and what is at its end is found; a click in the find bar puts the caret there; a window titled with its file from the start; text dragged from another window over the viewer and back, the viewer living and the drag not ended there; on another workspace a video drawn no more and playing on to its end, drawn again once back, and an animation going on again, its timer not set and a video's frames taken undrawn meanwhile |
| `files-fs` | `apps/common/proc.c`: programs found; ones run beside the test: their output and status, one over its time ended with what it started, one that cannot be killed not waited for, one at a time in order, one that cannot start told later, a cancelled one not told, and one that ends while a fork that never execs holds what is watched told once, the descriptor quiet after. `apps/common/path.c`: paths cleaned of `.`, `..` and doubled slashes, a relative one from the current folder; `apps/files/fs.c` alone: names sorted without regard to case and with numbers as numbers ("2" before "10", "a1" before "a01"), folders first whichever way it is sorted, a link to nothing still listed, the dot files counted apart, sizes written ("0 bytes", "1 byte", "1.5 KiB", "200 GiB"), dates (today, yesterday, this year, other years), paths joined and split, a folder that is not there; `apps/files/trash.c`: the escaping of paths, a file trashed with its info file written first (`Path=` escaped, `DeletionDate=`), the same name trashed again getting `name.2`, a folder with a link to its own parent and a link to nothing moved and not followed, restoring (never over what is there, the folders above made again), deleting, emptying, and a file on another filesystem (`/dev/shm`) going to `.Trash-$uid` at its top with a path from there, and a mounted trash (a folder named as a mount) whose `files/` or `info/` is a link left alone by listing and emptying; something emptying cannot remove keeping its info file, to be listed and emptied later, and an info file with nothing to go with it removed (not as root); `apps/files/ops.c` run as jobs in a child: a copy keeping its mode and time and undone by trashing, names of the greatest length (also of two-byte letters) given shorter copy and link names, copied, and trashed twice and restored, a taken name answered Skip, Replace (not undoable), Keep Both and Cancel, a folder with a link and a deeper folder copied whole, a folder copied into itself refused, a folder merged onto another with Replace All, a move undone by moving back, a move across filesystems (`/dev/shm`), a trashing undone by restoring and that undone by trashing, a new folder undone by `rmdir` that refuses once something is in it, a link, deleting, two jobs queued, a second job started while one runs, each told by the owner it was started with, the one running cancelled alone and the next going on, all of them cancelled and their owners handed back, a move onto a folder that is there with files skipped (what is skipped stays where it was, also with Skip All), and a folder never replaced by what is inside it, nor copied into itself through a link, nor removed for a file or a link of its name (Replace and Replace All, move and copy), a file never replaced by the folder that holds it nor by a link that leads to it, a link never by itself, a folder whose listing fails half way (the test stands in for `readdir`) not deleted by the move, an empty new folder's undoing redone, and a name taken while a file or a link is half way to it left as it is (the test stands in for a call the copy makes on the way); `image.c`: a PNG written with text chunks read back with them, a clear corner kept, a picture fitted to a box by its longer side, what is not a PNG refused, and one cut short too with nothing leaked (the test is built optimised for this); `mime.c` against a database of the test's own: the longest pattern, a heavier one before a longer, case, a case-sensitive pattern and its unflagged twin, the comment with its entities, the icon names in order, a type being a kind of another, files by mode, by name and by content; `thumbs.c`: MD5 against its known values, the URI as GLib writes it, the class folders, a thumbnailer started and its picture written where the standard says with the text chunks it needs, not started twice while it runs, one turned away because 256 wait asked for again and not given up, those waiting let go on leaving, made again once the file changed, a bigger box in another class, a failing one marked in `fail/` and not run again, nor when the mark cannot be saved (until the folder is left), none made of a file in the thumbnail cache, giving up; `icons.c` against a theme of the test's own that inherits another: the nearest size, a scalable directory, the parent, hicolor, the first of several names, and an SVG drawn once by a stand-in `rsvg-convert` and found drawn by the next start, one that fails and cannot be marked not drawn again; the fuzzy score (letters in order, runs and word starts winning, a long pattern or text cut, not run past), the files a search finds (by a few letters of a name or of its path, hidden ones left out) and the folders the location bar offers (by name across a path, spaces ignored, hidden and `node_modules` left out, a known folder first, a path typed a part at a time, a dot asking for hidden ones, the letters marked), the bookmarks file (read, written whole, escaped, labelled, a foreign line kept, no file no bookmarks), desktop entries (hidden overrides, nested IDs, a directory link back to an ancestor, escapes, missing and other-desktop ones left out, the default first, a kind of text, quotes, empty arguments, long URIs and `%u`, `%F` and `%U` made into a command), the default taken from the user's lists, the system's and the one for this desktop in their order, a program that is not there passed over, a kind's default going for what is a kind of it, a program made the default in `mimeapps.list` (a new file, a line replaced with the others kept, a line added at the end of its group, a file with no group or no final break) and a user's empty subclasses and a long glob file without a final newline not hiding the system's. `apps/common/file.c` through its callers: a linked `mimeapps.list` and bookmarks file written through the link, keeping their mode, also a link to a file not there yet; folders made where there are none; a trash with folders that may not be written to or read emptied (as root, which CI may be, permissions stop nothing and these checks prove nothing). A second reading of a folder, and of the trash with two of a name, merged with the first: ids, selection and what was worked out of unchanged files carried over, a failed item count cached until refresh |
| `files` | `tw-files` on a headless tw against a made-up tree: a program that asks for the copied files and leaves at once not ending it; a click among many selected leaving that one selected; one of two things of one name in the trash staying the only one selected as the trash is read again; Quick Look selecting the file it shows after new files moved the entries, and after a picture was deleted inside it; Ctrl+A, Ctrl+Shift+I and Escape selecting, Ctrl+H hiding the dot files and showing them, typing a name selecting it, Return entering it, Alt+Left, Alt+Right, Backspace, Alt+Up and Alt+Home moving through the history, the three views and the zoom steps, the location bar taking a relative path and `~/`, a few letters in the location bar finding a folder below the home folder (`dpr` for `deeper`) and a path completed a part at a time (`~/tree/sb`), Alt+L moving the cursor and Alt+Shift+I, J and L going to the parent, back and forward, Ctrl+S searching below the folder shown (`inn` finding the folder of `inner.txt`), a click on the bar starting a search for a folder, the side pane dragged down to its icons and out again, Ctrl+D pinning the folder shown into `gtk-3.0/bookmarks` and again letting it go, Open With running the stand-in program for a text file from the menu and, by name in the panel, from "Other Application", the box in that panel making the program the default for the type, a click on a place in the side pane, a new file in the folder noticed, a folder that does not exist falling back to home, Ctrl+W ending it with status 0 and no sanitizer report; copy and paste in one folder (`name (copy 1)`), Undo and Redo, a cut pasted into another folder and Undo moving it back, Delete moving a file to the trash with an info file that says where it was and when, Undo restoring it, F2 renaming in place, Ctrl+Shift+N making a folder from a dialog, Shift+Delete asking and Escape keeping the file, the Trash in the side pane, Restore from its menu, and Empty Trash asking first (Cancel the default) and then emptying; against a trash of the test's own and no mounted drives (`$TW_MOUNTINFO`); and Quick Look: Space starting a tw-view inside the window that draws a frame, the file shown, Right and Left through the folder, Escape closing it, no viewer left running, a video drawn inside the window by the player, no frame of it drawn while the window is on a workspace out of sight, and ended with it, and Space with nothing selected doing nothing; a folder of sixty pictures longer than the window having thumbnails made for more than the visible ones and not for all of them; a thumbnail made for a picture with a stand-in `.thumbnailer`, a MIME database and a cache of the test's own, put in the cache the standard names and the thumbnailer run once; tabs: Ctrl+T, a folder entered in the second tab, Ctrl+PageUp and PageDown showing each where it was, a click on a tab, Ctrl+W closing one and showing the one left, Ctrl+Shift+P opening the selected folder in a tab behind; editing in Quick Look (`e`, typing and Ctrl+S reaching the file through the window, Ctrl+A, C and V through the file manager's clipboard, a click elsewhere not closing a viewer with changes not saved, nor closing the window, which the viewer asks about), Alt+Return showing the properties, and the custom action "Open Terminal Here" picked from the menu of the empty space with a click running its command (a stand-in `tw-term`) with the folder shown. A folder just entered read once; renaming going on through a reload that moves the entries, and ending when its file goes; the cursor moving to what takes a deleted file's place; a Ctrl rubber band keeping what was selected through a reload in the middle of it; the folder shown removed with those above it leading to the nearest one left, Back passing over folders that are gone, and Up from a folder entered through a link leading to where the link is; a file nothing is set to open saying so and offering the programs there are, the one picked given the file; a notch of the wheel moving the compact view one column, as does a tilted wheel, and the list of programs following the wheel; the thumbnail of a folder gone to made while many of the one left still wait; a window that opens and goes on although the list of drives never answers, with the free space of its folder said and a bookmark of a folder that is not there left out; 30,000 names copied at once; a rubber band that keeps what a wheel scrolls away under it, scrolls by itself while held past the edge, and ends when another workspace takes the pointer; a name renamed a word at a time with Ctrl and the arrows, Backspace and Delete, cut and pasted twice, replaced by the first line of what another program copied, and a click at the far end of the location bar putting the caret there; with jobs held by `$TW_FILES_JOB_GATE`: a paste queued behind an Undo named as waiting on the card and Ctrl+Z after both undoing the paste and then the copy before, closing during a copy (asked by the compositor or by Ctrl+Q) asking, kept open, closing by itself once the work is done, or stopped at once, a New Folder question left standing under a job's conflict and the conflict standing under the question closing asks, and a conflict that comes over Quick Look answered with Return; a menu's Open entering a folder, a paste ending under a menu leaving Move to Trash on the file the menu was opened on, Escape in the location bar and on a typed name leaving the job running, "Paste Into Folder" for a folder gone under the menu pasting nothing, a release with a menu open ending the rubber band, a new tab while a band is held, a folder replaced while shown still watched, and a drag in Quick Look that leaves it going on there and let go outside it, or ending as another workspace takes the pointer |
| `launch` | `tw-launch` against made-up desktop entries: Ctrl+U with Caps Lock on; a touchpad's sixty pixels moving the selection two entries; which it offers (hidden ones, another desktop's, `TryExec` not installed, links, one hidden by the user's own entry, one in a subdirectory, an entry's actions not read), the order with nothing typed and by how often each was started, the kind and keywords finding a program, Return with nothing matching, BackSpace, Ctrl+U, Escape; the command it starts (field codes, quotes), through `tw-gpu run` and through the terminal; a second launcher closing the first; `--dmenu` printing the line picked, and nothing on Escape. A start counted where there is no cache folder yet; counts of an entry whose ID has a space, and of those after it; folders nested until an ID is as long as is held |
| `monitors` | screens set from a program and `tw-monitors`: listed as they are; a program that lets go of the modes it was told of; going back sent again when the screens changed just then; a pinned window back on its screen without the focus; what was kept put back as tw starts (a window laid out at the kept scale), a screen turned off and on again, nothing kept for these screens, every screen off refused; the box applying a scale, keeping it in the file, going back on Escape and by itself after 10 s, the last screen on kept on; a screen that was off as the box opened turned on; a screen something else turned off not kept as off when another is changed; a scale set by something else while the box is up shown and not undone by Return; a settings file that cannot be written said so; a screen turned off with windows on it: the focus falling to the other, everything as it was if it comes back within the wait (`-m`), nothing moving while the screens are off however long, its windows going to the same-numbered workspaces after the wait with what had the focus in view, and back when it is turned on again, the focus staying where the user put it. The settings file linked from elsewhere and written through the link; a workspace coming back with the column that had the focus still the one the keys act on; a screen that left showing its scratchpad coming back to a workspace while the overview is open; one screen swapped for another in one go, what was in view coming into view on the new one; a screen turned off in the overview leaving no dim behind on the one that moves into its place, seen in a picture of that screen; a screen turned off with the overview open over it, Escape then showing and focusing what the screen left was showing; dialogs that come over from a screen that stays away going under the focused one; a Return held down applying a change and not keeping it |
| `control` | `tw-control` against stand-ins for `wpctl`, `tw-power`, `tw-bluetooth`, `systemctl`, `tw-lock` and `tw-monitors`, and a made-up battery and backlight, with the real `tw-light` behind tw's keys and `tests/radios.c` standing in for logind (where `dbus-daemon` is there; no light is changed without it): a level asked of logind, one it refuses said so and the row put back, no row without a backlight; a `wpctl` that answers nothing, the box opening with the rest and the row saying so; a change that hangs not keeping the box from closing; Bluetooth switched on after the box has gone; a key held while a slow `wpctl` runs not having its repeats played back once let go; every row, Left, Right and Return on each, the list of windows and workspaces with Return going to a window and showing a workspace, the power mode as a job, Bluetooth switched on, the cursor on the focused window of the list asked for as the page opens, a window before it having closed, restart asking twice and Escape stopping it, a held Return, the wheel and a click elsewhere each not answering the question, rows saying they cannot read a `wpctl` that prints something else or fails, or a backlight that says no level, and no row for a microphone that prints nothing, lock, the session row staying put when the monitor command disappears, the monitors box, one box at a time, the system bus going while the box is open, which then waits without spending processor time (skipped without `dbus-daemon`), logging out stopping tw cleanly; Mod+Escape starting it is in `smoke`; the wheel over Bluetooth and the microphone switching nothing, and going down a list; the outputs found after a very long `wpctl status`; the volume and light keys followed by an open box; against `tests/radios.c` on a bus of its own (where `dbus-daemon` is there): networks and devices keeping their rows and the cursor as lists change, a Wi-Fi password asked for and handed over, not answered by a Return held from picking the network, "Connecting to" staying until it is done, a second network picked meanwhile and each answer naming its own, a second device picked while one pairs, the first still being the one trusted and connected, and looking for devices again once Bluetooth is back |
| `notify` | `tw-notify` on a private session bus and a headless tw: the screen under the list and the pointer being turned off, the list shown on the other with nothing leaked; started on demand, expiry, clicks, the cursor set over the list, leaving; another program replacing and closing a notification by its id, as `notify-send -r` does, or by its tag, as the level keys do; an urgent one kept when the list overflows; ids that fit libnotify's signed int; tags too long to keep whole kept apart; notifications closed when tw goes |
| `gpu` | `tw-gpu`, its root helper, and `tw-session`: the GPU choice (by the built-in panel, also when the NVIDIA GPU is the boot VGA device beside an integrated GPU that is not VGA-class; a second GPU that is a 3D controller; no GPU with `boot_vga`, by vendor), `TW_ALL_GPUS=1` bringing back a GPU switched off earlier, what it passes on to services and takes back from them, at the start and once tw has exited (also when a signal ends the session), a tw that cannot start for want of a library, named by `tw-check`; one switch-off waiting however many programs run beside one that stays; a GPU left on when nouveau drives it, when tw has every GPU open (and `off` saying so; outside a tw session no GPUs named does not count), and after a kernel update; a GPU that does not come back stays known; the wait for a GPU kept open giving up; a failed unit told apart from a GPU in use, and no driver installed from a kernel update; NVIDIA's two daemons not counted as use; the GPU's sound function let sleep; a module the helper has no name for that holds the driver; `on` and `off` in the root helper one at a time (`flock`); desktop entries in subdirectories and by `DESKTOP_ENTRY_PATH`; `tw-session` running `tw-power back` after a tw that ended with keyboards and mice let sleep, and not otherwise |
| `model` | `tw-model` and its root helper: a game, back in the editor, the model let go of as a program opens that shares the card, by hand and back to automatic during a game, sleep during a game and without one, a service somebody had stopped left alone, a refusal tried again, words it does not know |
| `profile` | `tw-power` and its root helper: the three profiles, machines that lack a setting, the performance governor, and kept where a CPU has no preference to set, nothing written twice, refusals, two at once waiting for each other (`flock`); `away` and `back` on a made-up desk: the plugged-in keyboard and mouse let sleep and woken, and the built-in keyboard, a webcam, a disk, a keyboard that cannot wake the machine, a headset's buttons and a mouse let sleep by hand left alone; no unit for `back` with nothing asleep, nor a list from `away` with nothing to let sleep; a device gone before `back` |
| `bluetooth` | `tw-bluetooth` and its root helper: off at boot, on, off by itself and by hand, a program that still has Bluetooth open, the timer running out during an `on`, every way switching on can fail, staying on after a kernel update, an adapter whose driver is not btusb coming back on, a driver the file names for another machine not keeping Bluetooth on, the helper one at a time (`flock`). Of the udev rules only that udev accepts them, not that the sleep rule finds an adapter |
| `thunderbolt` | that the Thunderbolt rule is still the kernel guide's and udev accepts it |
| `keyboard` | that the keyboard rule still touches only a built-in keyboard (a `fixed` port, a boot-keyboard interface) and udev accepts it |
| `install` | `data/post-install.sh`: what it reloads after a real install, that a staged or rootless one reloads nothing, that a source that cannot be kept for tw-gate leaves none, and that it removes what an option now off left, and nothing outside the prefix |
| `check` | `data/tw-check` against a made-up install and a stand-in `ldd`: silent when all is found and with no `ldd`; a module with a library gone, `tw-lock` with one too old (and the warning not to lock) and `tw` with a symbol gone each named with how to build again; made-up PAM stacks, with a module missing or missing a library found through includes, optional lines for modules that are not there passed over, and the service looked at being the one `tw-lock` uses; the programs asked about symbols and the modules not; nothing else in the directory looked at |
| `upgrade` | `data/tw-gate` against a made-up install, stand-ins for pacman and ldd, real package files of a few bytes and a stand-in for `tw-gate-run`: nothing tried with no source kept; the source copied without history or builds, readable by all, with the build's options; an unrelated package not tried; a good upgrade tried with every new package and the files that go, the result installed only afterwards; replaced and conflicting packages (those the removal hook names) taken out of the copy, one with a newer version in the repository too, one installed again not, and the names forgotten by the next transaction; `repository/name` looked up in that repository; an install that cannot write a file keeping the old one and what was built; Ctrl-C ending a trial under way; configuration changed by hand marked to be kept; packages that would break the password check stopping pacman; a file given to `-U` by a name relative to where pacman was started; removals refused or not without a build; `pacman -U`; a build or a test the upgrade breaks stopping pacman, one that fails anyway not, a flaky one named; a trial that does not end, no copy of the system and a package missing from the cache stopping pacman; `allow` letting one through |
| `render` | tw with the GLES renderer on a graphics card, drawing a window that a recorder reads back, and a video of it by `tw-clip`, colours checked, encoded on the card where that works (the last line says by which); skipped where there is no card, or an NVIDIA one whose libraries and kernel module differ |
| `hdr` | with the software renderer, HDR asked for and refused with nothing changed; then on a graphics card with Vulkan (skipped without): Mod+Shift+H turning it on for one of two monitors, a window that does not draw again keeping its picture, its colours in what a capture gets, the other monitor as before; the monitor described to programs with a made-up EDID's brightness; `tw-test-hdr abuse`, malformed and unsupported requests each refused and tw going on; a PQ picture reaching the screen unchanged and white at 203 cd/m2; off and on under that window and under a notification; the screen off and on; the lock screen, and the keys doing nothing while locked; the monitor taken out of use bringing the usual renderer back; a video of that screen by `tw-clip`, which has the window's own colours and ends as HDR goes off or on |
| `budget` | release build only: idle wakeups and memory, see below |

The clipboard, `tw-notify`, `tw-power`, `tw-bluetooth`, the
accessibility part of `tw-session` and the Thunderbolt rule were each
checked by breaking the code one way at a time and seeing a test fail
every time; so were the newer focus, lock, inhibitor, menu and fullscreen
tests, the recorded window kept awake off screen, and the video window
uncapped.

A wait is up to 20 seconds, and a test that needs two programs to overlap
makes them wait for a file of its own, not for a time: under load
(`--repeat 8 --num-processes 40` is a good shake) times are guesses. A
`sleep` in a test is for looking whether something that must not happen
does; before something that must, wait for what the program says.

A check that a test repeats must be a function or a command that reads
anew each time: `wait_until "..." test "$(count ...)" -gt 1` reads once,
before `wait_until` starts, and passes or times out on that one reading.

## Native window observation

`meson test -C build --suite tw agent-native` runs a GTK 3 fixture in a
private headless compositor and D-Bus session. It checks native lists and
query filtering, omission of hidden and protected controls, two processes
with the same window title, references for marking and picking, a guarded
click, stale-reference refusal, and appearance and disappearance checks.
Neither a label cut off inside a UTF-8 character nor a stale parent can
prove that text disappeared.
The fixture is skipped without GTK 3, PyGObject, or the AT-SPI bus. The
`agent` test covers compositor revisions, lock refusal, and the absence of
idle wakeups after observation without these dependencies. It also checks
that both a future drawing and a change already present return an observation,
that a plain wait leaves the input guard intact, and that window details
are withheld while locked. It checks the lock and unlock events and a
rest watch resuming on unlock.

`agent-helper` rejects cross-conversation clipboard reads and pastes and
an invalid expectation before the first click. It checks that an ordinary
row uses one targeted lookup and no desktop list. A change carries its
own observation, a timeout gets one final read, and adding a second watch
leaves the rest countdown alone. It checks fragmented socket reads, formatted
text across buffer growth, base64 padding and room for the end of a picture
reply without growing the buffer, the shrink seal for large pictures and a change
watch ignoring the unused XRGB byte. It delivers Stop during
a window listing, on receipt of a window's initial size, during Firefox
startup and alongside approval of a command. It checks that expected text, a title or an
address appearing during approval prevents a second submission. The compositor test
switches conversations in one client and checks both a paste button and a
paste shortcut.

With Node available, `node tests/firefox/cancel.mjs` exercises the background
script with controlled replies. It checks cancellation and conversation
ownership, contiguous element numbers, frame boundaries and the gaps left
by closed tabs.

## tw-agent in a real Firefox

```sh
tests/firefox/run.py            # all of it, ten minutes: at scale 1, and what points at something at 1.25 and 1.5
tests/firefox/run.py --scale 1  # at one scale alone, four minutes
tests/firefox/run.py form menus # some of it
tests/firefox/run.py --scale 1 scoped_browser browser_inspection browser_expect
TW_TEST_FIREFOX=owner-first tests/firefox/run.py   # with a Firefox that the owner has open
```

It is not in the suite, which runs without a Firefox: run it after a change in
`apps/agent/` and after an update of Firefox. It copies `/usr/lib/firefox` into
the build directory, puts the add-on where an install would, starts a tw without
a screen and Firefox with an empty profile, and does jobs on the pages in
`tests/firefox/pages/`, served on 127.0.0.1 in a network of its own with nothing
else in it: forms, a form that keeps its fields as React does (React itself is not
used), editors with and without a model of their own, menus, frames, shadow roots,
sliders and spin buttons that each hear something else, dialogs and alerts, lists
without end and texts that come late or never, 1,500 links, a page that is made anew all the
time, new windows, downloads, files, another zoom, a page with orders planted in it,
rows that become other mails, places in a picture of before something moved, a list whose entries come late, a frame far down, fields that a page saves
or takes back when they are left, a button that asks for a file or slides under another, a page that Firefox has let go of,
a private window of the owner's, 6,000 rows, fields and buttons that are drawn by something else, a text of many parts, a page held fast behind a dialog, the preview of a print,
what the owner does by hand told as steps, with fields for a password and a card, and nothing before and after; a text, a place and an end waited for in a tab behind another;
tabs closed, Firefox closed and started again with a changed add-on, and the owner typing in
another window all the while. Then what must not happen: what was read in a mail pasted, keyed, dragged or put as a
file into a stranger's page, also in a frame, behind a `#` or to a host called `mail`; a password at a site with a similar name; a
button that pays by a drag or its access key, and a `confirm()` answered, a sum that changes while the owner is asked; a code entered on a pad of buttons, a number
out of a drawing, a frame that takes the cursor behind a click; the tools for developers, `about:` and files by the line for addresses; the owner going to another tab in the middle of a
row; a page with a title like the mark on a window; a page that can free nothing after it was looked at. The unnamed conversation cannot list, read or inspect a named conversation's tabs.
The page checks cover both an already matching title or address and a change caused by a click. No website and no login is tried.

Its processes are in a namespace of their own, whose first ends with `run.py`, whatever ends that: nothing it
starts outlives it.

## Terminal measurements

An early release-mode screen test with six code points per cell fed 100,000 plain 80-character ASCII lines
with CRLF into a 90×35 grid. With full cells, history held 2,614 rows
in 8,385,712 bytes. With compact rows it held the full 4,096 rows in
360,448 bytes (352 KiB). These are row allocations including their headers,
excluding allocator overhead, the pointer ring, live grid and pictures.
Styled output still reaches the byte limit first on long lines.

With an earlier release build on headless tw at 640×720 (70×35 cells), one
`tw-term` running a shell waiting for a line had one thread and no change
in voluntary context switches over three idle seconds. Its PSS alone was
about 8,000 KiB with both buffers in use and 4,450 KiB after suspension.
These include a share of libraries and pixels. The budget test measures
the compositor separately. In another headless run fish without its config
ran a command and Vim with `-u NONE` wrote a file. With the new default shell hooks,
Ctrl+Shift+Up found an earlier prompt in both fish and Bash after
`seq 100`. A headless capture with Noto Color Emoji showed a joined
woman technologist, the British flag, a skin tone, a heart and an accented
letter. The paste fuzz target covers the clipboard filter only.

### Original comparison with Foot

Before the hardening pass, one local run on the headless release compositor with a 640×720 column,
default fonts and four workers for Foot. Each terminal ran the same raw
pty workload in a private home. Times vary with scheduling and frame timing.

| Measure | tw-term | Foot standalone | Foot server |
| --- | ---: | ---: | ---: |
| Key to changed pixel, median / p95 (ms) | 17.5 / 25.9 | 30.7 / 37.9 | 32.4 / 38.2 |
| 100,000 lines (ms) | 87.3 | 20.4 | 17.9 |
| 300 unpaced screen rewrites (ms) | 13.63 | 2.46 | 1.65 |
| Terminal CPU for 300 paced rewrites (s) | 0.41 | 1.77 | 1.74 |
| PSS, one window (KiB) | 7,483 | 11,606 | 12,579 |
| PSS, five windows (KiB) | 18,537 | 44,353 | 18,865 |
| PSS, ten windows (KiB) | 30,336 | 82,993 | 28,898 |

For 32 keystrokes spaced by random 40–80 ms pauses, the clock ran from
starting the virtual keyboard tool until the capture client saw the
background change. That includes the tools and compositor. A physical
keyboard and display add their own delays.

The two bulk times are medians of three runs ending at a terminal status
reply. Lines were 60 ASCII characters and CRLF. Each rewrite cleared the
screen and wrote 28 rows of 58 characters. The terminal can combine
several writes in a single frame. For the CPU run the writer waited
16.67 ms between rewrites, about 5.05 seconds overall. PSS sums the
terminal processes or the server alone from `smaps_rollup`, excluding
workload children and launchers. At five and ten windows some were
off screen. The figures describe these workloads only.

### Before and after the terminal hardening pass

The previous release binary and the new one ran the workload above on the
same local headless compositor. Each column gives the median of three
runs, with nine samples for each unpaced bulk time. The earlier Foot run
is separate. Times vary with machine load and frame timing.

| Measure | Before | After |
| --- | ---: | ---: |
| New virtual keyboard to changed pixel, median / p95 (ms) | 15.14 / 24.12 | 13.52 / 19.17 |
| Connected keyboard to changed pixel, median / p95 (ms) | 2.75 / 4.64 | 2.23 / 3.89 |
| 100,000 lines (ms) | 85.1 | 42.2 |
| 300 unpaced screen rewrites (ms) | 6.06 | 12.70 |
| CPU for 300 paced rewrites, repeated rows (s) | 0.36 | 0.12 |
| CPU for 300 paced rewrites, numbered rows (s) | 0.37 | 0.21 |
| PSS, one fresh window (KiB) | 7,492 | 4,406 |
| PSS after both typing tests (KiB) | 6,107 | 4,606 |
| PSS, five windows (KiB) | 19,468 | 9,434 |
| PSS, ten windows (KiB) | 30,257 | 16,305 |

Starting a keyboard for each key includes compiling and sending the
layout. The second test instead kept one virtual keyboard connected and
sent 64 keys through it, timing from signalling the helper to the
changed pixel. Neither test measures a physical display. The numbered
workload makes adjacent rows differ in the first three characters, so
copying pixels from the row above cannot help. Fresh windows have no
scrollback and only the initial output. A second reusable buffer, bold
fonts and fallback faces can all raise memory use during real work.

The last run of the new build coincided with a spike in other work.
Its 100,000-line times ranged from 106 to 223 ms, against 35 to 48 ms
in the other two runs. The table keeps all samples. Sharing libraries
with other processes also changes the fraction charged to each window.

The short unpaced bursts above got slower. In a second check the child
sent 12,000 rewrites continuously without keyboard input. Two runs of
the earlier binary took 110 and 112 ms, and the new one took 116 and
107 ms. This gives no clear winner for sustained full-screen output.
The terminal's voluntary context switch count then stayed still for
three idle seconds.
Headless captures of plain, styled and repeated rows with emoji matched
the previous binary byte for byte at the original size, after zooming and
after returning from another workspace with the slide finished.

### Compact live rows and deferred keyboard setup

Five more rounds on the same headless setup, rotating the order of the
previous release build, the new build and Foot in server mode with four
workers. The table gives the median of the five results in each column,
including the run with heavy background load. Bulk times use all 15
samples per column. The final two rounds include a fix to character
repetition and its fixed-size buffer. None of the workloads sends REP.

| Measure | Previous | New | Foot server |
| --- | ---: | ---: | ---: |
| New virtual keyboard to changed pixel, median / p95 (ms) | 12.47 / 20.48 | 11.64 / 21.47 | 14.34 / 35.57 |
| Connected keyboard to changed pixel, median / p95 (ms) | 2.37 / 3.88 | 2.12 / 3.58 | 2.68 / 5.80 |
| 100,000 lines (ms) | 42.73 | 23.42 | 20.13 |
| 300 unpaced screen rewrites (ms) | 8.92 | 4.45 | 2.29 |
| CPU for 300 paced rewrites, repeated rows (s) | 0.12 | 0.11 | 1.12 |
| CPU for numbered rows (s) | 0.35 | 0.19 | 1.60 |
| CPU for coloured build messages (s) | 0.27 | 0.23 | 1.35 |
| PSS, one fresh window (KiB) | 4,426 | 3,436 | 11,537 |
| PSS after both typing tests (KiB) | 5,207 | 5,039 | 9,898 |
| PSS, five windows (KiB) | 12,151 | 10,386 | 17,821 |
| PSS, ten windows (KiB) | 19,395 | 16,703 | 27,870 |

The coloured workload wrote 28 different lines per update, each with an
ANSI-coloured row number, a task and a changing filename and percentage.
The key workload switches the background on a clear screen. It includes
the first layout compilation, but no text rasterization. Fresh windows
have yet to compile a layout or render a shell prompt.

Comparing within each round, fresh PSS fell every time, by a median of
12% at both one and ten windows. The paired median saving was 44% on
100,000 lines and 19% on numbered-row CPU. Repeated-row CPU was tied
by that measure, with a clock resolution of 0.01 s. Connected keyboard
latency fell in three of five rounds. Its new medians ranged from 1.43
to 7.24 ms. The small latency differences need a real display check.

Captures with styled text, repeated lines, a coloured background, wide
characters and emoji again matched byte for byte before and after zoom
and on return to the workspace. Switching the virtual keyboard from US
to German and back produced the expected letters. With that text workload
idle, the terminal had one thread and no change in voluntary context
switches over three seconds.

### Where the terminal spends its time

The default fonts above gave different grids in the same window. Foot
1.29.0 had 106×45 cells and tw-term had 70×35. In a second comparison on
the i9-13900K, both reported 70×35 after the window settled. Foot ran
as a server with four workers, `font=monospace:pixelsize=15`,
`line-height=20px`, `pad=4x4` and `scrollback.lines=4096`. Foot rounds
the combined grid up to a power of two. The same requested history
length therefore gives different capacities. tw-term also has a byte cap.

The machine was busy enough that elapsed time sometimes varied tenfold.
The figures below are **millions of user-space instructions on the
terminal's main thread** per workload, rounded. They measure the work
in that thread only. They exclude kernel time, Foot's rendering workers,
the writer and the compositor. A single instruction can copy many bytes.
These ratios cannot be read as elapsed time, total CPU or energy savings.

| Input | tw-term at e1301a6 | Foot 1.29.0 |
| --- | ---: | ---: |
| 100,000 rows of 60 ASCII characters with CRLF | 215 | 303 |
| 300 clear-and-rewrite operations on the primary screen | 10.7 | 24.5 |
| Same rewrites on the alternate screen | 23.8 | 24.5 |
| 100,000 rows of `ok` with CRLF | 158 | 42 |
| 6.2 MB of ASCII without line breaks | 2,725 | 300 |
| 100,000 rows with a red prefix and plain text | 1,460 | 340 |
| 100,000 rows of 30 wide characters (界) | 2,941 | 1,215 |
| 10,000 rows scrolling the alternate screen | 62 | 30 |
| 10,000 rows scrolling lines 2 through 34 | 61 | 31 |
| Ten copies of the C sources and headers in apps/term | 293 | 40 |
| Same sources after expanding tabs | 90 | 45 |
| Ten copies of the coloured Git diff adding apps/term | 397 | 54 |

The writer used a raw pty, hid the cursor and waited for a status reply
before the measurement. The terminal's main thread and writer ran on
separate performance cores. `perf stat` counted `cpu_core/instructions/u`
on the main thread across five repetitions after warmup. Each repetition
held drawing with DEC 2026 while writing, waited for a status reply,
released the hold and waited for another reply. Drawing can occur between
repetitions. Trials with normal drawing also showed the large increases
on wraps, tabs and colour. The two original throughput leads for Foot
did not consistently recur with matched grids.

The line tests used 100 lines per write, the wrap test 6,200 bytes per
write, and the rewrites the same 28×58 payload as above. The coloured
line was red `warn`, a reset, a space and 55 x's. File inputs used CRLF,
one copy per write, in C locale order. The diff was
`git show --format= --color=always e1301a6 -- apps/term`.

Three controls narrow down the cost.

* Going from 70 to 71 printable characters before CRLF multiplied
  tw-term's instruction count by 6.3 and Foot's by 1.08. A pending wrap
  takes tw-term out of the ASCII path. The ordinary decoder can then
  process up to 1,024 code points before the next chance to use it.
* A tab followed by 52 x's took 6.7 times the instructions of eight
  spaces and the same text in tw-term. Cursor-forward by eight gave the
  same increase. A gap or a change of style expands the row. In a separate
  `perf record` run on the sources, about 60% of user-cycle samples were
  in `sb_pushline_from_row` and 10% in `pack`.
* On the alternate screen about 83% of sampled cycles during scrolling
  landed on libc's `rep movsb`. Each one-line scroll moved 34 × 70 × 52
  bytes of cells. The primary screen already rotates on a full scroll.

### Terminal with its own grid

On 2 January 2027 the same matched-grid test compared the previous
release build at `e6455a6`, the new grid and Foot 1.29.0. These are again
millions of user-space instructions on the main thread per workload,
averaged over five repetitions. The source input includes the new row
code and was identical for the three binaries in this run.

| Input | Previous | New grid | Foot |
| --- | ---: | ---: | ---: |
| 60 ASCII characters and CRLF | 215.5 | 131.1 | 303.7 |
| Primary rewrites | 10.7 | 8.2 | 24.5 |
| Alternate rewrites | 23.8 | 8.2 | 24.5 |
| Two characters and CRLF | 158 | 73.1 | 42.4 |
| Wrapped ASCII | 2724.5 | 130.1 | 300.8 |
| Tab and 52 characters | 1450.1 | 171.3 | 285.9 |
| Red prefix | 1460.4 | 275 | 340.3 |
| Wide characters | 2941.4 | 589.3 | 1215.6 |
| Alternate scroll | 62.2 | 11.7 | 30.4 |
| Scroll inside margins | 60.5 | 17.6 | 31.6 |
| Current C sources | 363.7 | 47.5 | 49.8 |
| Coloured Git diff | 397.7 | 85.2 | 54.5 |

The new grid reduced the instruction count in all twelve cases. Foot
still used fewer instructions on two-character lines and the coloured
diff. The difference on source was small. The new grid avoids converting
rows to cells for history, including after a tab, and keeps processing
ASCII in runs after a wrap. Scrolling the alternate screen and scrolling
within margins no longer copy the contents of each row.

A separate run allowed drawing throughout nine repetitions. After
150 ms at rest, private clean plus private dirty memory from
`/proc/PID/smaps_rollup` was as follows, in KiB. Each tw-term started
fresh. Foot reused the same four-worker server across inputs, so its
figures include any memory it kept from earlier windows.

| Input | Previous | New grid | Foot server |
| --- | ---: | ---: | ---: |
| 60 ASCII characters and CRLF | 5084 | 4928 | 16436 |
| Wrapped ASCII | 5140 | 5016 | 16504 |
| Red prefix | 13056 | 5052 | 16308 |
| Wide characters | 15452 | 8084 | 17756 |
| Two characters and CRLF | 4960 | 4832 | 16340 |
| Current C sources | 5032 | 4948 | 16380 |
| Coloured Git diff | 13764 | 6140 | 16588 |

The writer timed through receipt of the status reply. The median for
wrapped ASCII fell from 129 ms to 10.6 ms. Wide text took 219 ms versus
107 ms for Foot despite the lower instruction count. Load changed sharply
during the run, with Foot taking 17 ms for plain lines and 165 ms for
the same byte count wrapped. These timings cannot establish a general
speed ranking or tell when pixels reached a monitor.

### Batching terminal lines and style changes

The two remaining instruction gaps at `06ff298` had different causes.
On 100,000 rows of two characters and CRLF, switching to the alternate
screen reduced the count from 73.0 to 58.5 million in tw-term and
from 42.2 to 41.8 million in Foot. History accounted for part of the
difference. The coloured diff contained 8,604 SGRs per copy. Removing
them brought the ten-copy test down to 42.1 versus 41.2 million.
Replacing them with resets of the same byte length still took 81.8
versus 54.9 million. This pointed to the cost of interrupting the
text parser even when the resulting style never changed.

The same 70×35 comparison on 2 January 2027 after batching follows.
Each count is in millions per repetition, averaged over five runs
after warmup. The first three columns of numbers count user-space
instructions on the main thread. The last two count user-space CPU
cycles on that thread. The source input was the same for all binaries.

| Input | `06ff298` | New | Foot 1.29.0 | New cycles | Foot cycles |
| --- | ---: | ---: | ---: | ---: | ---: |
| Two characters and CRLF | 73.1 | 27.9 | 42.7 | 10.2 | 27.6 |
| Coloured Git diff | 86.7 | 46.5 | 54.6 | 25.3 | 22.2 |
| 60 ASCII characters and CRLF | 131.3 | 35.5 | 303.7 | 13.4 | 112.9 |
| Primary rewrites | 8.2 | 4.4 | 24.5 | 2.2 | 8.7 |
| Alternate rewrites | 8.3 | 4.5 | 24.7 | 2.2 | 8.7 |
| Wrapped ASCII | 131.6 | 84.2 | 300.9 | 32.1 | 109.5 |
| Tab and 52 characters | 171.4 | 117.5 | 286 | 46.1 | 109 |
| Red prefix | 275 | 139.7 | 340.4 | 53.3 | 124.3 |
| Wide characters | 589.3 | 590.3 | 1215.7 | 235.9 | 413.1 |
| Alternate scroll | 11.8 | 2.4 | 30.5 | 1.3 | 10.7 |
| Scroll inside margins | 17.7 | 13 | 32 | 5.2 | 13.2 |
| Current C sources | 48.3 | 37.1 | 49.9 | 20.1 | 18.9 |

The new build used fewer instructions than Foot on all twelve inputs.
Wide text was essentially unchanged from the previous build. Foot used
fewer cycles on source and the diff. In particular, the diff still had
about 102,000 branch misses per repetition versus 39,000 in Foot.
In a separate 25-repetition sample of user-space branch misses,
`on_text` accounted for about 30% of samples on the diff and 39% on
source. Sampling identifies where to look, without isolating the cost
of any one branch. The comparison coincided with heavy machine load.
It measures neither time to display nor total CPU across rendering workers. Short lines now take
fewer instructions with both history limits in place, so the live grid
and history retain their separate rings.

## Fuzzing

What reads files and messages from outside has a target in `tests/fuzz/`:
Exif, meshes, drawings, Markdown, D-Bus messages, file types, desktop
entries, JSON, the paste filter of tw-term, the messages between tw-files and tw-view (with descriptors, as a
peer may send any number) and what `wpctl` prints. They are not part of the
test run: build and run them by hand after changing one of those readers,
with clang. CI builds and runs each for a minute, from nothing, on every
run (the `fuzz` job), which keeps them building and finds what a new change
made easy to find; the long runs from a kept corpus are still by hand. Not
fuzzed yet, and worth it: the picture decoders' modules, the trash and
bookmark files, the thumbnailer files, and `reader_map()`'s caller, once
split out of each viewer's `ready()`.

```sh
CC=clang meson setup build-fuzz -Dfuzz=true
ninja -C build-fuzz fuzz-mesh
mkdir -p build-fuzz/corpus-mesh   # kept between runs; a few real files help
build-fuzz/fuzz-mesh -max_total_time=300 -timeout=20 -rss_limit_mb=3000 \
	-artifact_prefix=build-fuzz/ build-fuzz/corpus-mesh
```

A finding is written beside the corpus; give the target that file to see it
again, and put the case in the reader's unit test with the fix. On
2026-12-05, minutes to a quarter of an hour each, they found a leak, two
loops that would not have ended and undefined number conversions, all in
the mesh readers, and a null pointer given to `qsort()` for no desktop
entries. A drawing can take a second or two under the sanitizers and
700 MB, up to the segments it may hold.

`gcc -fanalyzer` (`meson setup build-fa -Dc_args=-fanalyzer`) and
`scan-build` over the same two commands' build were gone through on
2026-12-05; what either still reports then was read and found harmless
(allocation failures, and paths the code does not allow).

## The budgets

The three numbers at the bottom of `meson.build`, checked on the release
build with three clients mapped and X11 support waiting for its first
client:

| Budget | Now | Measured |
| --- | --- | --- |
| idle wakeups in 3 s | 0 | 0 |
| own memory (allocated, and what is in memory of the program file) | 2500 kB | 2288 to 2412 on the desktop PC; without the agent's code and the seat's own keymap 1960 to 1964 |
| of which allocated by tw | 1170 kB | 1124 to 1128, of which 320 are the keymap: a tw without a keyboard, as the tests' is, has one too since 2026-12-29, as every tw with a keyboard always had |

They ratchet down; raising one needs a stated reason.

**Neither figure depends on the neighbours.** The pages of shared libraries
are left out: PSS divides each among the processes that map it, and the same
tw read 1.9 MB with five others beside it and 4.3 MB alone. The test prints
PSS too, without a limit: a library that is new in tw shows only there. The
program file's part moves by up to 100 kB with what the kernel reads ahead.
To tell what a change costs, build the previous commit too and compare.

**The budget is not what tw holds at a real login.** The tests' software
renderer never loads the GPU driver, which is most of tw's memory on a real
screen, and the screen's buffers are shared memory that no process is
charged for. [g533zw.md](g533zw.md#what-is-left-and-what-was-not-done) has
the figures from a real login.

## Known noise

With a GPU renderer, LeakSanitizer reports small leaks at exit from inside
the GPU driver (seen with the NVIDIA driver and the libdbus it loads).
They are not tw's. The tests use the software renderer, where the report
must be empty.

## What no test reaches

- **The agent with a graphics card.** Its pictures were compared with the software
  renderer only: the GLES2 one needs a render node, and there is no software one here
  (`vgem`, a module only root can load). By hand, on a machine with a card:
  `tw_renderer=gles2 WLR_RENDER_DRM_DEVICE=/dev/dri/renderD128 meson test -C build --suite tw agent`.
- **The agent in real programs.** Tried by hand on 2026-12-29, headless, with the user typing
  in a second window of the same program at 100 ms a key: foot, GTK 4 and Qt 6 (entries, text, menus, drop-downs,
  the clipboard, new windows), Electron 42 and Firefox with an empty profile (the same in a page, and `<select>`). All of the
  user's letters arrived. A click in Firefox comes to rest after half a second: it goes on drawing the whole
  page for that long. The outline and the pointer were looked at in a tw inside a tw.

- **Hardening changes of 2026-12-13 that only a real machine, or a race, can
  show.** `tw-gate-run` now unshares the network as well (`--net`): CI's
  `pacman-hooks` jobs are its test, and it has not run on a laptop. Trash
  folders must be the user's own and no link (`own_folder()` in `trash.c`):
  nothing here has a second user or a mounted drive to try it on. The
  move that must not replace a name that appeared meanwhile
  (`RENAME_NOREPLACE` in `ops.c`) and the file that became a pipe between
  looking and opening (`O_NONBLOCK`) are races a test cannot make. A second
  `fork` that fails in `spawn()` is logged and not tried.
- **Not done, on purpose.** A lock client is accepted from any program
  (the takeover of a lock that was abandoned is how a crashed `tw-lock` is
  replaced), so a program that is quick can take the lock tw has put up
  before `tw-lock` arrives and unlock it itself; checking the peer's
  executable would break using another locker and about a dozen tests that
  stand a test client in. A refused drag with no data source leaks its
  `wlr_drag` (wlroots has no call to free one, and the way round it starts a
  drag); the root helpers' units have no sandboxing options (`ProtectSystem`
  and the like), which would be tried with `systemd-analyze security` on a
  machine, not guessed.
- **A real light.** `tw-light`'s call is tried against a stand-in for
  logind. The real one was asked on 2026-12-05 for a device that does not
  exist, and answered that: the method and the session are right. No real
  backlight or keyboard light has been set by it yet.
- **Real sound devices.** `sound` makes its own: what `wpctl status` lists
  for real cards, Bluetooth headsets and their profiles is only the recorded
  output in `control-parse`.
- **Scrolling through real programs.** Tried headless, at scales 1 and 1.25, each
  picture looked at: Firefox (a long page with a header, a sidebar, a floating
  button and smooth scrolling), `less` in foot (3000 lines), `tw-files` (400
  files as icons), `tw-view` (all of `design.md`). Not tried: Chromium, Electron
  and GTK or Qt programs, a page that loads more as it is scrolled, and any of it
  on a real screen with the graphics card, where frames come at another pace.
- **Pictures of a screen in HDR.** Tried headless with the graphics card: saved,
  edited and scrolled ones have the colours the window drew, and the frozen
  picture reaches the screen unchanged. Not on a monitor that shows HDR.
- **Recording on real hardware.** `render` records with the card where there
  is one, on a headless screen, and falls back to the processor without
  failing. Tried so on the desktop's RTX 4090 only. Not seen: a laptop's
  Intel graphics (`h264_vaapi` has not run at all, here or in CI), and that
  its NVIDIA card stays asleep meanwhile; a real monitor's picture formats; a
  screen in HDR on a real monitor (`hdr` records a headless one; HDR turned on and
  off during recordings of another screen and of a window was tried by hand); the dot; the Scroll Lock light of a real keyboard; a session's own PipeWire
  (`sound` makes one); the power going.
- **Screenshots on a real screen.** The `shot` test passes with the GPU
  drawing too (`tw_renderer=gles2`, by hand; the driver's own leaks fail a
  sanitizer build), on headless screens. Not seen: a real monitor's formats,
  how the shade looks, a fullscreen game taken.
- **The mouse's speed.** A headless tw has no libinput device, so nothing
  shows that the flat profile and the speed reach one.
- **Real programs' dialogs and bells.** `dialogs` and `smoke` use the test
  client. By hand, in a headless tw: the GTK portal's file dialog
  (xdg-desktop-portal-gtk, GTK 3) floats and is held to the screen's height,
  and foot's bell marks its window for Mod+U.
- **A real PAM stack.** `tw-check pam` passed on the owner's system; that it
  catches what a broken update does there is shown only with made-up stacks.
- **pacman running the hooks** is not in the suite. CI's `pacman-hooks` jobs
  do it (`.github/upgrade-test.sh`), on Arch and on CachyOS, as root in a
  throwaway container: a
  library renamed by a package is built for and the rebuilt tw installed, the
  same rename without the rebuild of another library that asks for the old
  name stops pacman on the tests that fail (video, through libmpv), a
  package that takes a library's headers away stops pacman with nothing
  changed, one that moves them to another package does not (nor does that
  package's replacement by one in conflict with it), a removal is refused, `allow` lets one through. Not yet seen on a
  real machine, nor with an NVIDIA card. `tw-check`'s
  report as it looks among pacman's own lines. A format module after a real
  library rename: the tests stand a broken file in for it.
- **How a workspace slide and the overview's zoom look.** What input does during
  one, how it ends and that nothing crosses to another monitor is tested
  (`motion`), and pictures from the middle of slowed-down ones were looked at
  (one and two headless monitors, flat colours). Headless has no display to
  miss: whether 150 and 170 ms read as quick, whether every frame is made at
  the monitor's rate (nine busy workspaces zooming at 4K above all), a client's
  text shimmering as it is scaled, the step from the last drawn frame back to
  direct scanout, VRR or tearing under a game, and what it costs a laptop's
  battery wait for a real screen.
- **How a column slide looks and costs.** The easing is unit tested, and the
  suite sees where columns end up, but 75 ms is shorter than anything the
  tests can sample reliably, so no test sees a column half way. Where what
  the mouse is over depends on it, a test waits for `tw -d` to say an output
  is `at rest` (`wait_settled` and `glide` in `lib.sh`); the scroll tests
  still sleep. That the
  motion reads as juicy rather than as lag, that clipped programs do not
  flicker as they are uncovered, and what the extra frames and the later
  self-refresh cost on the laptops' batteries, have not been looked at or
  measured. The budget test, in a release build, was not run for it. Two steps of
  `mouse.sh` and `pointer.sh` were made independent of how far a glide or a
  slide has got (they raced it), so G9's focus of the window under the pointer
  is no longer tested there, and no other test clicks a tiled window to see the focus follow (the overview's tests click cards).
- **How the overview looks.** Its boxes and input are tested, and a few
  pixels: where a fullscreen window, a column and a second row are drawn and
  where they are not. Not compared: the dim against the wallpaper, scaled
  client subsurfaces, a dialog's shadow beside its neighbours, a fractional
  output scale, and the 1-pixel hot corner on an inner monitor of a
  multi-monitor layout. Headless screenshots with foot, mpv and Firefox,
  drawn by an RTX 4090, were checked by hand (December 2026); nine busy
  workspaces have not been seen on a small panel.
- **A fullscreen window drawn huge over the others in the overview.** The
  owner has seen it, as soon as the overview opens, and it has not been
  reproduced: not with the test client, not with the programs above, on the
  software renderer or the card, headless. What headless cannot show is the
  display's own part (direct scanout, VRR, tearing on a real connector).
  Wanted when it happens again: a screenshot (Print works in the overview),
  a photograph of the screen if the screenshot looks right, and `tw -d`'s log.
- **The pointer being hidden, and a virtual machine holding the keys.** The
  tests see tw's own state (`tw -d` logs "pointer hidden" and "pointer shown",
  and the client is told "shortcuts active" and "inactive"), not that the
  cursor plane is empty on a real screen, that every cursor shape (theme,
  client surface, a game's own) comes back as it was, or a real virtual
  machine (QEMU, virt-manager) getting Mod+key and the way out working with
  it. The new bindings (Mod+=, Mod+-, Mod+C, Mod+Tab, Mod+S and their Shift
  forms) and the rules in `config.h` wait to be used on the laptops; the
  scratchpad terminal now runs as `tw-term -a scratch`.
- **Explicit sync, the variable refresh rate and tearing.** The headless
  backend and the software renderer have no timelines and no adaptive sync,
  so tw offers no linux-drm-syncobj there and `output_draw()` never asks
  for VRR; and headless takes every tearing flip, so the tests show only
  that a fullscreen game asking for tearing goes on getting frames, not
  that a refused flip falls back, nor a commit refused after its test passed,
  as a second GPU's screen may. All three wait to be seen on the laptops:
  `tw -d` logs whether explicit sync is offered and each VRR change.
- **Window recording through the portal and OBS.** `tests/capture.c`
  speaks the protocols xdg-desktop-portal-wlr does, with shared-memory
  buffers; the portal, PipeWire, GPU buffers and a window on the NVIDIA GPU
  are untested.
- **tw-lock with the real PAM stack, a real password and real screens.**
  The test points `TW_LOCK_PAM_CONFDIR` at a stack of its own, `pam_exec`
  running a script, so `pam_unix`, `pam_faillock`, `oo7` and the failure
  delay are not exercised, and neither is the real "Wrong password" wording
  (that stack refuses with a system error). Headless screens have one scale
  and no transform and cannot be plugged in while locked, so a fractional
  scale, a rotated screen and a screen that appears during a lock wait to be
  seen on the laptops. So does one turned off and on as the lock starts,
  whose old surface must go before the new one is asked for
  (`screens_follow()`): that was fixed by reading the code.
- **tw-launch with the real portal, key repeat and the mouse.** The test
  gives `--dmenu` the lines xdg-desktop-portal-wlr gives it but does not run
  the portal (seen working on the G615LM, below); keys are pressed and let go at once, so they never repeat;
  and no test clicks or scrolls in the box. How it looks was checked from a
  screenshot of a headless tw.
- **tw-monitors on real screens.** Headless screens have one mode, no
  refresh rate and no make or model, cannot be unplugged and have no lid,
  so these are untested: picking a mode, a screen known by its name, the
  file's block for one set of screens among several, a monitor plugged in
  running `--apply`, and a screen turned off while the lid closes. The click and
  the wheel in the box are untested too. Of the lid: that a change made or
  put back while it is closed leaves the laptop's screen to come on as it
  opens, and that one kept off stays off then. A change waiting to be kept
  going back after a screen is plugged in, or refuses part of it, was fixed
  by reading the code: nothing here can cause either (unplugging one is
  `hotplug`). Nor can a screen come back after every one has gone, so the box
  opening again then is untested.
- **tw-control with iwd and BlueZ.** The tests have only stand-ins for the
  two (`tests/radios.c`), which answer what the box asks and no more, so
  pairing, the Bluetooth agent, and what the real daemons say are untested;
  so are choosing
  among real outputs, a real suspend from the box, and the click and the
  wheel. Seen by hand, headless against the G615LM's own system bus and
  PipeWire, nothing changed: iwd's networks listed with their strength, the
  network in use, the battery's time left, the volume and microphone.
- **Monitors by name.** Headless outputs give no make or model, so only the
  matching (`tw_output_named()`) is tested, in `layout`.

- **Freeing Mesa's shader compiler.** The tests draw with the software
  renderer, for which `renderer_release_compiler()` does nothing. It was
  checked by hand: the release build headless with `WLR_RENDERER=gles2`,
  an empty `PATH` and a private runtime directory, `RssAnon` read after 3 s,
  three runs each: 14.5 MB before, 8.8 after, drawing unchanged.
- **Touchpad gestures.** The headless backend has no touchpad and no way
  to inject gestures,
  so the gesture handlers in `input.c` and the swipe functions in
  `strip.c` (`strip_swipe_*`, `workspace_snap()`, and with it a dialog
  keeping the keyboard through a swipe) are untested glue. Keep them thin,
  and put anything with logic in `layout.c`.
- **Popups of windows with a client-drawn shadow, and popups that outlive
  what they hang from.** The test client does neither, so two things rest
  only on reading wlroots' source: where a menu is kept on screen for a GTK
  window with a shadow, and that a menu's surface left behind by a closed
  window, or given a new menu, points at no freed or stale scene tree.
- **The G502 HERO itself.** The tests press the buttons tw expects for G6
  and G9 (`BTN_MOUSE + 5` and `+ 6`) through a virtual pointer. On the
  owner's mouse `ratbagctl` was seen to save "button 6" and "button 7" for
  them, and the speeds and lights with them ([setup.md](setup.md#the-mouse-a-g502s-own-buttons));
  that they arrive as those two codes was read from the kernel's HID input
  code, not seen. Also not
  seen: how fast the mouse repeats a tilt held down, and so whether the
  tilt's cooldown (400 ms) makes one tilt one step; a high-resolution
  wheel sending parts of a notch (the G502 HERO, on the kernel's generic
  driver, sends whole ones); and the strip held with a real hand, whose
  speed at the release decides where it settles.
- **A workspace changing during a swipe**, a swipe the session locks
  during, and the cursor theme taken from `XCURSOR_THEME` and
  `XCURSOR_SIZE`: untested.
- **Physical keyboards and nesting.** The tests type through virtual
  keyboards, which bring their own keymap, and run headless, so the shared
  keymap of real keyboards, the fall back to xkbcommon's default layout when
  the `XKB_DEFAULT_*` one does not compile (`keymap_compile()` in
  `input.c`), and Mod being Alt in a window (with Mod+Alt bindings left
  out) are untested.
- **An animated cursor on a dark screen.** The `pointer` test checks that
  the window under the pointer loses it as the screens go off, which takes
  away its cursor; no test client sets an animated cursor, so the wlroots
  timer that steps one is not seen by the budget test.
- **HDR on a real monitor.** Headless monitors take any signal (a patch of
  tw's), so what is not seen: a monitor accepting it over HDMI or DisplayPort,
  how long it goes black, that it is told the right brightness, that the
  colours look right, a game in HDR scanned out directly on a real connector
  or with VRR, a VT switch and the monitor unplugged while in HDR. A monitor
  that refuses and a GPU reset while in HDR were each tried once by breaking
  the code by hand: the first went back, the second kept HDR. Without
  libvulkan (hidden by hand) HDR is refused and nothing else changes.
- **A GPU reset.** The software renderer is never lost, so
  `handle_renderer_lost()` in `output.c` has never run, nor the frame it
  asks of each output (which follows what sway does), nor
  `surfaces_redraw()`, which ends the repaint loop a picture without a
  texture starts. Nor can a headless output
  be one that is not for a desktop (`non_desktop`).
- **The lid switch.** A lid cannot be emulated, so the handler in
  `input.c` is untested, and so is what `outputs_lid()` in `output.c` does
  as it closes: the laptop's own screen leaving the layout
  and coming back, its workspace and layer surfaces, blanking passing it
  over, and the lock not waiting for it or putting its lock surface on
  another screen. Nor is a notification leaving the panel dark with the lid
  closed and no monitor (`idle_wake()`). What decides (`tw_lid_look()`, `tw_connector_builtin()`)
  is unit tested in `layout_test.c`, and `lock_now()` through locking on
  idle. Closing the lid with a monitor plugged in has not been tried on
  the G533ZW, nor has a lid opened while on another VT (the switch coming
  back with no event, `new_switch()`).
- **Modes.** A headless output takes no mode of a list (wlroots asserts),
  so nothing here picks one: not the battery's slower mode, nor that a
  program is told the mode it stands in for, so that applying anything on
  battery neither fails nor leaves the screen at 60 Hz on mains.
- **A screen out of use, unplugged or plugged in.** tw telling programs
  such as `tw-monitors` of a screen that is turned off or behind the closed
  lid as it goes, or as it arrives, is untested: the tests cannot unplug a
  screen that is off, and have no lid.
- **Plugging in an output.** `hotplug` unplugs screens; nothing here can
  plug one in. What unplugging shares with a screen turned off is tested in
  `monitors` (the desk out of sight, the wait, the windows going over and
  back); a monitor known by its make, model and serial, and two alike told
  apart by connector, are not, since headless outputs have none. Also
  untested: a monitor plugged in while the screens are off (and two of them
  each taking a workspace of their own), and `tw-notify` showing its list
  again on a monitor plugged in after its own went away. Nor does a test
  see that columns coming over from a screen that stays away open where
  they go instead of gliding there from their old places: what a client is
  told does not differ, and the glide is over in a moment.
- **A leak in libwayland.** 1.26.0 leaks a proxy when it hands over an
  event naming an object destroyed since the event arrived (seen with a
  small program of a client and a server). `hotplug`'s inner tw meets it now
  and then as a screen is unplugged, and suppresses leaks of surface proxies,
  which nothing of tw's makes. A program of tw's own could lose the same 96
  bytes to the same race.
- **The lock being presented.** That `locked` waits for the curtain to be
  presented is seen only in that it still arrives: the headless backend
  presents every frame at once.
- **A machine that really sleeps.** `sleep` has a made-up logind. The desktop
  has slept and woken by clock and network, but `tw-sleep` itself, a keyboard
  wake and a sleep with the model loaded have not yet been seen there
  ([desktop.md](desktop.md#sleep)). The tests do not prove that the model's
  service stops on a real suspend (`tw-model-sleep.service`).
- **logind's drop-in.** That the lid and the sleep keys do nothing is
  logind's doing (`data/tw-logind.conf`); no test reaches it.
- **Switching VTs.** The headless backend has no session, so the idle clock
  stopping while the user is on another VT, and coming back turning the
  screens on, are untested (`handle_session_active()` in `idle.c`).
- **An output refusing to come on.** Headless outputs never refuse, so
  input trying one again (`outputs_power()` in `idle.c`) is untested, and
  so are `output_set_power()` falling back from a refused mode to the first
  mode the monitor takes, and a program that asked for the screen being told
  it failed.
- **Refresh rates.** Its outputs have no modes, so of the battery mode only
  the choice is tested (`tw_refresh_saves()`), not the loop over an
  output's modes in `output_mode()`, nor `outputs_update_mode()`, nor the
  mode half of `output_set_power()`.
- **What the frame cap saves.** A headless output has no self-refresh, so
  `tests/power.sh` shows the frames held back, not the watts. The cap's
  exceptions for a program holding the pointer and for the lock screen are
  not tested; those for a window keeping the screen on and a fullscreen one
  are.
- **A power supply changing.** Only the kernel can announce one, so the
  part of `handle_change()` in `power.c` around the decision is untested:
  that a mouse's battery announcing itself is passed over, and that a
  profile command started while
  another runs waits for it and is the one for the state at that moment.
  The decision itself (`tw_power_look()`: going on battery and off it, the
  warning) is unit tested, and `tests/power.sh` covers what tw
  does with the state it finds as it starts.
- **Losing the seat.** The headless backend has no session, so tw
  exiting when seatd or logind goes away (`handle_session_destroy()` in
  `main.c`) is untested; it rests on reading wlroots'
  `backend/session/session.c`.
- **A GPU appearing** while tw runs with `WLR_DRM_DEVICES` unset (tw
  started without `tw-session`) makes wlroots open it
  (`backend/drm/monitor.c`); that path has never been run.
- **The window side of the clipboard.** `tests/clipboard.sh` copies and
  pastes through the data-control protocol, as clipboard tools do, and not
  the way windows do it (`wl_data_device`, which wants a window that has
  the keyboard). The two meet inside wlroots, before tw's code. The one
  window copy it makes (`client.c --copy-late`) checks the serial tw's own
  offer carries.
- **What a notification looks like.** `tests/notify.sh` reads what
  `tw-notify` says it does (`-d`) and what `dbus-monitor` sees on the bus,
  not the screen; the text layout is tested only for not crashing. The
  test's bus is dbus-daemon, not dbus-broker. Not reached there: a monitor
  unplugged under the list (the headless outputs stay), a message whose
  header tw-notify cannot read (dbus-daemon checks every header first;
  `bus_test.c` covers the reading), a click while the list is changing,
  and a `Ping` that names no interface (neither busctl nor gdbus sends one).
- **Real hardware behind the scripts.** `tests/gpu.sh`, `profile.sh`,
  `bluetooth.sh`, `thunderbolt.sh` and `keyboard.sh` cannot show that a
  real GPU, kernel, adapter, dock or keyboard does what the made-up machine
  does, nor that the polkit rules let the units be started. `tests/x11.sh` proves tw's half of the
  hand-over, not that the real helper works with tw.
- **That a move to another drive is on that drive** before the original
  goes (`syncfs`): the tests move between two filesystems, but nothing can
  show what would be left if the power or the cable went.
- **A tw-files window gone in the middle of a copy.** That the job's child
  then takes away the half-copied file (it ignores `SIGPIPE`) depends on
  the moment the window goes; no test holds a copy there.
- **The power key.** `tw-logind.conf` is logind's to obey, and the tests
  run no logind. `tests/install.sh` shows only that the install has logind
  read it.

## Seen on a real machine

What has been seen to work outside the tests, and what has not been seen
yet, on CachyOS. Entries are from the G533ZW unless they name another
machine; dates are given where known. Take a line out of the last column
once it has been seen; the figures that go with these are in [g533zw.md](g533zw.md) and
[g615lm.md](g615lm.md).

| Area | Seen | Not seen yet |
| --- | --- | --- |
| Compositor | | the G502 HERO's wheel, tilt, thumb buttons and the strip held with the middle button, and G6 and G9 after `ratbagctl`; windows moved between real monitors, by Mod+Ctrl past the end of the strip and with Mod and the mouse; drag and drop between real programs; a GTK 4 or Firefox menu that moves; the shared keymap with the laptop's hotkeys; the keyboard-light keys reaching tw (the G533ZW's keyboard announces them), and the kernel not also stepping the light |
| Session | login from a login screen and from a text console, keyring unlocked in both; on the G615LM after a reboot, its own entry of `src/machines.h` picked (its panel at 1.25, the screenshot 2048x1280 logical); a boot with no login manager; Chromium and Electron keep their logins (`GNOME_DESKTOP_SESSION_ID`); the accessibility bus stays off (systemd logs the unmet `ConditionEnvironment=!NO_AT_BRIDGE`); lock and unlock through the edited `/etc/pam.d/login`; `meson install` reloading systemd, polkit and the user's systemd; the built-in libdisplay-info giving the same make and model as the system's for the panel's EDID, read from `/sys` | `exec tw-session`; the rebuild hint in `tw-session`; Plasma after a logout from tw starting without tw's variables in systemd (`systemctl --user show-environment`); a login on the build with libdisplay-info built in (wlroots reads the EDID as the DRM backend starts); on the real screen, a click or an open menu while locked; the G533ZW's entry picked at a real login on it; a short press of the power key doing nothing (`tw-logind.conf`) |
| Dimming an OLED screen | | on the desktop's G60SD, and there with HDR on |
| X11 | with xwayland-satellite 0.8.3 and Xwayland 24.1: both stopped after `xdpyinfo` once the idle time ran out and started again on the next; kept up by `xprop -spy`, by a sandboxed client (`bwrap --unshare-net`), by an open `vkcube --wsi xcb`; in the real session, gone 43 s after the Claude app's start-up connection | |
| Clipboard | in a headless tw with real programs: a copy from foot outliving foot and pasted into another foot; `wl-copy --foreground`; a PNG byte for byte; `wl-copy --clear`; no wakeup while holding a copy; a copy from an X11 program through xwayland-satellite 0.8.3, kept, and offered and pasted once tw had stopped that helper | the installed build in daily use; copies from Chromium, GTK or Qt |
| Battery | announcements of an unchanged battery and charger every 35 to 110 s, acted on only when something changed; a made-up battery running down with real announcements: one warning, and none on the charger; at a login on battery, the panel at 60 Hz from its first modeset and power-saver; at a login on mains, `tw-power balanced` without a password prompt; on the G615LM, its built-in keyboard asleep by hand (`power/control` `auto`): the USB controller in D3hot, package C10 56% of the time, and the first key typed after it slept not lost; and `tw-keyboard.rules` putting it to sleep after a boot, on the G615LM and on the G533ZW (C10 78% there); a Corsair K70 and a Logitech G502 let sleep by hand on the G615LM, and the K70 losing 0.6 s of typing as it wakes ([g615lm.md](g615lm.md#battery)); on the G533ZW, the screen going off 30 s after the last input with Claude Code working on, and the frame cap taking the display's interrupts from 18–20 a second to 11 before that | the panel changing mode while tw runs, and whether the screen blinks; a USB-C charger as a supply; the root helper writing the real `/sys`; a real suspend from a low battery; a wake-up told from the clocks; what the frame cap saves on a real screen in watts, and whether a video, a game or typing ever notices it; locking after 15 minutes at a real login; Claude Code's hooks turning the screen back on through `tw-notify`; `tw-power away` and `back` with the real screen, the root helper and the polkit rule, and what they save |
| HDR | nothing on a screen yet. Headless on the RTX 4090 (driver 620.85.02), 2026-12-24: `vkcube`, mpv with OpenGL and Vulkan (a PQ film passing unchanged, an ordinary one converted), foot, an SDL 3.4 program; mpv and `vkcube` drawing on through the change both ways; the Samsung G60SD's EDID offering PQ and BT.2020, 400 cd/m2 | all of it on a real monitor; Proton, Godot |
| Notifications | `notify-send`, `busctl` and `dbus-send` all agree with `bus.c`; wrapping, the urgent border, one picture per change; under dbus-broker, tw's entry in `/usr/local` winning and each start a transient unit of its own; with fontconfig, in a headless tw: Latin, Greek, Cyrillic, Japanese and symbols, each from the first font that has them | the fontconfig build on a real screen at 1.25; a notification from the Claude app and its window coming forward after a click; a monitor going away under the list |
| NVIDIA GPU | RTX 3070 Ti, driver 620.70: the polkit rule; load and unload; the GPU in D3cold off the bus; Vulkan and OpenGL from it into a tw drawing with Intel, on Wayland and X11; `tw-gpu launch` from fuzzel; off the bus, `nvidia-smi`, `fastfetch` and `btop` refused and the GPU left off; ten switch-ons in a row; a GPU in use left alone and off once let go; at login, waiting for the login screen to let go; on the G615LM (RTX 5060, same driver), a monitor on it, plugged in at login, through a USB-C hub, with tw drawing on Intel, and one plugged into its HDMI during a session that had it open | a window on the real screen drawn by the GPU; suspend while it is off; a machine whose GPU is a 3D controller; a machine whose first GPU has no `boot_vga`, or one whose NVIDIA GPU has it beside the panel's GPU; the guard after a kernel update, and the message with no driver installed; `nvidia-persistenced` stopped and started with the GPU; a GPU whose slot stayed powered for want of its sound function sleeping |
| Bluetooth | a boot with the blacklist: no adapter, no module, no `bluetoothd`, the USB device asleep; `off` in 0.13 s with the service's restarts refused; `on` in 1.25 s with the service, the radio, the timer and WirePlumber all following; a program calling the service while off refused; on the G615LM (BE200, `8087:0036`), the sleep rule after a boot: the adapter asleep with `control` at `auto` and no driver | going off by itself; a device connecting, and a connection ending and starting the timer over (no device is paired on that machine); an adapter not on USB; a Wi-Fi and Bluetooth chip that does not call itself Bluetooth as a whole device (both laptops' adapters do, so the rule's match by interface is not what was tested) |
| Launcher and screen sharing | on the G615LM after an install and a new login: `tw-launch` from Mod+D starting programs; OBS's screen-sharing chooser through the portal and `tw-launch --dmenu`; Mod+Shift+E ending the session | a window recorded while scrolled off screen, and at what size; key repeat and the mouse in the launcher; a program started through `tw-gpu run` from it; explicit sync, VRR and tearing with a game on the NVIDIA GPU; a monitor picked by name from `monitors` |
| Thunderbolt | udev accepts the rule; nothing more | any device at all; whether a dock's USB ports and display outputs work before it is approved |

tw does not suspend either laptop: sleep did not come back dependably
([g533zw.md](g533zw.md#sleep), [g615lm.md](g615lm.md#sleep)). Sleep was
enabled for the desktop later; see [desktop.md](desktop.md#sleep). Not seen
yet on a real machine: the lid closing and nothing sleeping under the new logind drop-in, and the screen
staying on under a fullscreen video in Firefox and a fullscreen game.

The real runs found faults the made-up machines had not, and each is in a
test now: the GPU switched off at the first login before the login screen
had let go of it; `btop` loading the driver again two seconds after it was
unloaded, which is why the GPU leaves the bus; udev's own driver load
colliding with the helper's; and, in the clipboard, the kernel closing a
dying program's pipe before its connection to tw, the other way round from
what the first version assumed.
