# How tw works

For whoever changes tw. What each part does, and the reasons that are not
obvious from its code. The code's own comments have the detail; the rules a
change has to keep are in [AGENTS.md](../AGENTS.md).

- [The strip](#the-strip): workspaces, columns, outputs, scrolling, focus
- [Screen off and lock](#screen-off-and-lock)
- [X11 programs](#x11-programs)
- [HDR](#hdr)
- [Recording a window](#recording-a-window)
- [The clipboard](#the-clipboard)
- [The agent](#the-agent)
- [On battery](#on-battery)
- [The lock screen](#the-lock-screen-tw-lock)
- [The launcher](#the-launcher-tw-launch)
- [The file manager](#the-file-manager-tw-files)
- [The viewer](#the-viewer-tw-view)
- [Monitor settings](#setting-the-screens-tw-monitors)
- [The control box](#what-a-bar-would-show-tw-control)
- [Screenshots](#pictures-of-the-screen-tw-shot)
- [Screen recording](#videos-of-the-screen-tw-clip)
- [Brightness](#the-screens-and-the-keyboards-light-tw-light)
- [tw-agent](#between-the-agent-and-the-desktop-tw-agent)
- [Notifications](#notifications-tw-notify)
- [The terminal](#the-terminal)
- [The session script](#the-session-script)
- [The patches to wlroots](#the-patches-to-wlroots)
- [System updates](#system-updates-tw-gate)
- [The NVIDIA GPU](#the-nvidia-gpu-tw-gpu)
- [Bluetooth](#bluetooth-tw-bluetooth)
- [Power profiles](#power-profiles-tw-power)
- [Thunderbolt](#thunderbolt)
- [The built-in keyboard](#the-built-in-keyboard)

The compositor's code is in `src/`; its separate programs are in `apps/`,
sharing drawing and other utilities in `apps/common/`. Session scripts,
helpers, units and installation files are in `data/`.

## The strip

Two files. `strip.c` decides where windows go: the workspaces, their
columns, the focus, the view that scrolls and the key actions. `window.c`
is one window: its client, its nodes in the scene, its menus and title bar.
It carries out what `strip.c` decides (`window_place()`, `window_show()`)
and sends the client only what changed. A call to `window_focus()` includes
the arrangement. Within a larger move, `focus_only()` lets the move finish
before arranging once. Listing, searching by id and stepping an animation
walk each workspace in the same order, tiled windows first and dialogs last.
The public list skips desks whose monitor is away. A search by id can find
a window on such a desk and stops at the match. When a window maps or
unmaps, `window.c` calls `strip_add()` or `strip_remove()` through `tw.h`.

**Workspaces and columns.** There are `TW_WORKSPACES` (9) workspaces, each a
strip: a list of columns, left to right. A column (`struct tw_column`) is a
stack of windows, top to bottom, sharing the column's width and splitting
its height. It is never empty and is freed when its last window leaves
(`column_take()`). A fullscreen window is always alone in its column.
Dialogs (windows with a parent or a fixed size) are not in the strip: they
sit in the workspace's `floating` list, centred, at the size their client
chose. A tiled window is told it is tiled and is clipped to its box; a
dialog is told it is not, and is not clipped, so the shadow its client
draws around it shows. A window of a fixed size without a parent is often a game rather than
a dialog, and a game goes fullscreen: it then gets a column of its own like
any fullscreen window, and floats again when it leaves fullscreen
(`float_after_fullscreen`). A real dialog asking for fullscreen stays put.
The parent may be another program's window (xdg-foreign, versions 1 and 2):
that is how the portal's file dialog names the window it was opened from,
and wlroots makes it an ordinary parent. GTK names it only after its first
commit, when it has been told a column's size, so a parent that arrives
before the window has mapped makes a dialog of it (`handle_set_parent()`);
one that arrives later changes nothing. A dialog that may be resized and
comes out larger than the room there is is asked, once for each size it
takes, for one that fits (`window_hold()`): GTK 3 does not know the bounds
xdg-shell tells it, and its file dialog, as tall as it was on a larger
screen, had its buttons below the edge. One that settles on a smaller size of
its own is left at that.
A window is sized at its first commit for what it asked to be, so that its
first frame fits; as it maps, `strip_add()` settles its state again from
what it asks for then, since a client can change its mind in between. That
first configure carries the window's whole state (`initial_commit()` in
`window.c`): a window that unmaps and maps again would otherwise be sent
what it was last told, which wlroots keeps, and one hidden at the time
would come back `suspended` and might never draw.

**Window rules** (`window_rules` in `config.h`, `rule_find()` in `window.c`).
The first rule whose `app_id` (exactly) and `title` (a part of it) match what
the window has said by its first commit is kept in `window->rule`: found once,
in `initial_commit()`, so that the window is configured the way the rule says
from its first frame, and a program that sets its app_id or title only after
it has mapped gets none. A rule can make a window a dialog (`floating`), send
it to a workspace (`workspace`: 1 to 9, or 10 for the scratchpad) of the
focused monitor or of the one it names (`output`, matched by
`tw_output_named()` like machines.h's entries; a monitor that is not here is
the focused one), and give its column a width (`width`) or the whole output
(`maximized`) or have it open centred (`centered`, as Mod+C). `unfocused` has it open without taking the focus; `inhibit_idle`
keeps the screen on while it is on screen (see Screen off and lock). Where a
window goes is `rule_workspace()`, which `strip_initial_size()` asks too, so
that a window for another monitor is first sized for that monitor. A window
sent to another workspace or monitor opens there without taking the focus
from the one in view (`strip_add()` puts it in that workspace and leaves
`server->active` alone). `unfocused` leaves `workspace->focused` as it is,
unless nothing has it, and `workspace->tiled` unless there is none, since the
strip scrolls to that one and a new column opens beside it. A rule costs
one string comparison per rule as a window first commits.

**A pinned window** (a rule's `pin`, for Firefox's Picture-in-Picture) is a
dialog in a corner instead of the middle, and on whichever workspace its
monitor shows: `pins_follow()`, at the start of `strip_arrange()`, moves it
to that workspace's `floating` list, so that everything else finds it where
it is seen. Not while the overview is open, where it has its card on the
workspace it was on. Only the pointer gives it the focus: it opens without
it, is not what the focus passes to when a window closes (`first_floating()`)
or what Mod+B goes to, and leaves it behind when it moves on. It is hidden
under a fullscreen window, which would otherwise not be scanned out. Dropped
after Mod and the mouse carried it, it goes to the corner nearest the pointer
(`strip_drop()`).

tw has no maximized or minimized state and no window menu, and tells each
window so as it appears (`wm_capabilities`: fullscreen only). Left to
wlroots' default, a program that draws its own title bar (GTK 4) shows
buttons for them that do nothing.

**Column width.** A column has a preset (`width_idx`, cycled by Mod+R), or
a width of its own in thousandths of the output (`permille`) once Mod+= or
Mod+- has resized it by `resize_step`, which `tw_width_step()` keeps between
one step and the whole output; Mod+R from a width of its own goes to the first
preset wider than it. `maximized` overrides both and is left by a step.
**Filling** (Mod+Ctrl+F, `action_expand_width()`) gives the column the room the
other columns fully in view leave (`tw_width_fill()`, as a width of its own),
niri's expand-column-to-available-width: beside a third, two thirds; with
nothing else in view, the whole output. It rounds down so that what was in
view stays in view, and counts the view as it is going to be (`view_x`).
**Centring** (Mod+C, `action_center_column()`) sets the workspace's `view_x`
to `tw_view_center()` clamped. `tw_view_clamp()` lets a strip that fits on the
output sit anywhere on it, so a lone column can be centred; a longer strip
still never shows blank space past its ends. A workspace with no columns has
its view reset, so the next window does not open off-centre. A second press
puts `view_x` back at 0, and the usual smallest scroll then shows the column.

**The scratchpad and going back.** A desk has `TW_SLOTS` (10) workspaces:
the nine of the numbering and `TW_SCRATCH`, an ordinary strip that Mod+S
shows in place of the workspace there and, pressed again, leaves for the
one before (`desk->previous`, kept by `desk_show()` whenever the shown
workspace changes; Mod+Shift+Tab goes back to it). It has no card in the
overview: opening the overview first leaves it, and nothing can show it while
the overview is open (`workspace_activate()` refuses). Mod+Shift+S carries
the focused column there without following it (`window_carry()` with
`follow` false, so the focus stays on what is left); from the scratchpad it
carries it back to the workspace the scratchpad was opened from, and follows.
A monitor that goes away takes its scratchpad along with its other workspaces
(`desks_merge()`). Mod+Tab goes back to the window focused before the
current one (`server->previous`, set by `focus_update()` as the focus
changes, cleared as that window unmaps), on whichever workspace or monitor it
is. The scratchpad terminal (Mod+Shift+T) is `tw-term -a scratch`, which
the `scratch` rule sends there at two thirds of the width and centred (the
rule's `centered`: `column->centre`, set when the window is added and spent by
`workspace_view_fit()` the first time the workspace is arranged on an output,
which for the hidden scratchpad is when it is first shown).

**Raise or spawn** (`RAISE(app_id, command)` in a binding,
`action_raise_or_spawn()`). The focus goes to a window of that program
(exactly its app_id) wherever it is, on any monitor that is here and any
workspace, the scratchpad too; the workspace is shown for it and the pointer
follows the focus as for any key. With several windows of the program, and
one of them focused, it goes to the next in a fixed order (monitor by
monitor, workspace by workspace, each strip left to right and top to bottom,
then the dialogs), round to the first. With none, the command is started
(`spawn_installed()`). It looks at every window of the machine once per key
press and keeps nothing; a second press before a slow program has mapped
its window starts it a second time.

**Outputs.** Each monitor has nine workspaces of its own, a desk
(`struct tw_desk`), and its output shows one of them (`desk->shown`); Mod+1
to Mod+9 and Mod+Page_Up/Down go through the focused monitor's nine.
`server->active` is the workspace with the focus, always the one its desk
shows, and that desk's output is the focused output: new windows open
there. A desk is made the first time its monitor is seen and kept until tw
exits, known by the name the monitor gives itself (`"<make> <model>
<serial>"`, the same at any connector and on either laptop), else by its
connector; a second monitor alike to one in use, with no serial to tell
them apart, goes by its connector. `strip_output_enter()` and
`strip_output_leave()` in `strip.c` attach and detach it as the output
comes into use and goes out of it (unplugged, behind the lid, turned off
with the monitors tool).

A monitor that goes away is waited for: its desk is out of sight, its
windows suspended, and if it had the focus the focus falls to the oldest
other output's workspace (`desk->focus_fell`). Some monitors disconnect
themselves in standby, a while after the screens go off, and come back on
their own (the G615LM's HDMI monitor does, [g615lm.md](g615lm.md#gpus-and-monitors)):
moving their windows would be wrong. So the wait counts only while the
screens are on: `desk_timer`, a one-shot timer, is armed for
`monitor_wait_seconds` (5; `-m` sets it) when a monitor with windows is
gone, the screens are on and another monitor is there, and disarmed when
the screens go off. A monitor back in time finds everything as it was, and
gets the focus back if it is still where it fell. When the timer runs out
(`desks_merge()`), the windows go to the same-numbered workspaces of the
focused monitor, columns after its own, and each remembers its desk
(`window->home`); if the focus is still where it fell, what was in view on
the gone monitor comes into view, with its focused window. When the monitor
returns, the windows still remembering it go back (`workspace_return()`): a
column of them whole, one the user put into a column of others on its own,
and the focus goes along if it is on one of them. A window the user moves
to another workspace or monitor (`column_link()`, `window_carry()`)
forgets its home and stays. Windows that open before any output is there go
on a spare desk with no monitor, which is treated the same way.

With more than one output, a window sticking out of its output is trimmed
at the edge (the `cut_left` and `cut_right` of `window_place()`), or it
would show up on the neighbour. A monitor plugged in while the screens are
off stays off with them, with no mode yet; it holds its desk all the same
(being in use is `output_in_use()`), and its workspace waits suspended
until the screens come on. An output that is not for a desktop (a VR
headset, `non_desktop`) is left alone.

An output's scale and place come from the entry in `src/machines.h` for the
machine tw runs on, picked once as tw starts by the board name in
`/sys/class/dmi/id/board_name` (`machine_pick()` in `main.c`). Picked at startup rather than when the build is
set up, so that one installed tw is right on each machine its disk boots.
The entry names an output by its connector (`eDP-1`). A monitor that goes
from machine to machine is in `monitors`, after the machines, by the name it
gives itself in its EDID, `<make> <model>` (with its serial number to tell
two alike apart; `tw_output_named()` in `layout.c`): the same scale wherever
it is plugged in, through a dock or not, without an entry per machine and
connector. The machine's entry comes first. `tw -d` logs both names as an
output appears. An output named nowhere is at scale 1, right of the others.
What `tw-monitors` (or any program speaking wlr-output-management) sets
comes before all of that: see [Setting the screens](#setting-the-screens-tw-monitors).

**What a fullscreen window gets from the display.** With nothing else to
draw, wlroots hands a fullscreen window's buffer to the display as it is
(direct scanout). `output_draw()` in `output.c` adds two things to the
commit of each frame, from the window on screen that is fullscreen
(`output_fullscreen()`):

- A variable refresh rate (`fullscreen_vrr`), on screens that offer it
  (`adaptive_sync_supported`): the screen waits for the game's next frame
  instead of repeating the last, so a game short of the refresh rate does
  not stutter. Asked for in a frame's commit whenever the display's state
  differs from what the window calls for, tested first, and given up
  quietly if the display refuses (`output->vrr_refused`), until what is
  called for changes. The desktop never runs with it: some OLED and VA screens flicker
  in brightness as the rate swings, which is also why it can be turned off.
- Tearing, when the window asks for it (tearing-control-v1, the async hint
  a game with vsync off sends): its frame is shown at once, not at the next
  refresh. The display may refuse an early flip for one frame and not the
  next (a pointer moving over the game), so every frame that asks is tested
  and falls back to an ordinary one. A second GPU's screen (the NVIDIA
  ports) passes every test, so a commit it refuses goes again as an ordinary
  one, and after that without the change of refresh rate.

**Explicit sync** (linux-drm-syncobj-v1, in `main.c`): a client hands over,
with each buffer, the point on a timeline at which its GPU will have
finished drawing it, rather than leaving the kernel to work that out
(implicit sync). NVIDIA's driver needs it; without it programs drawing there
flicker or stutter. wlroots' scene does the waiting; tw only offers the
global, and only where the renderer and every GPU showing an output can wait
on timelines (`features.timeline`), which `tw -d` logs.

**Moving between monitors.** Mod with left or right moves the focus along
the strip and, past its end (or on an empty strip), on to the monitor on
that side; Mod+Ctrl does the same with the focused column, which comes in at
the near end of the strip there, so the opposite key brings it back.
Mod+Shift+Ctrl takes it to that monitor's workspace after the column
focused there instead. All of them come down to `window_carry()`.

With the mouse, Mod and the left button pick up the window under the
pointer and the release puts it down (`move_begin()`, `move_end()` in
`input.c`, `strip_drop()`): over another column, its column goes beside
that one, on the side of its middle the pointer is on, on whichever
monitor that is; over an empty part of another monitor, or a dialog there,
onto that monitor's workspace after its focused column. A dialog only
changes workspace. The button is tw's: the window's client hears neither
its press nor its release, and while it is held the pointer is over no
window and shows a grabbing hand. Nothing moves on screen until the
release. That keeps it to a hit test at each end and no work in between,
and draws nothing tw would have to draw itself. A move starts only when no
other button is held (a client waits for its release) and no drag and drop
is under way, never while locked, and a release after the session locked
or the window closed puts nothing down.

**The mouse's bindings.** Mouse buttons and the wheel have tables of their
own in `config.h`, matched like the keys (`binding_mods_match()`) and run
through the same `binding_run()`, so the cursor follows the focus as it
does for a key. A button bound there (`button_take()`) runs on what is
under the pointer, focused first as a click would focus it, and is tw's
from press to release: the client hears neither, which a bitmask of the
buttons taken (`buttons_taken`) remembers between the two. `mod_button`
(the G502's G6) is one more such button that runs nothing: while it is
held, `pointer_mods()` counts Mod as held for every mouse binding and for
picking up a window or the strip, so the mouse alone does what Mod and
the mouse do. It counts for the mouse only, never for keys. The wheel
(`scroll_take()`) runs a binding once a notch: libinput reports a notch as
120, a high-resolution wheel in parts of that, and `scroll_sum` adds the
parts up, starting again from nothing when the wheel turns back. Only a
wheel counts; a touchpad's scrolling has no notches and stays the
program's. A binding with a cooldown does not run again until that many
milliseconds after it last ran, by the events' own timestamps, so a free-
spinning wheel or a tilt the mouse repeats while held does not run through
all the workspaces, and nothing waits on a timer. The strip stops at its
ends for the wheel (`action_focus_column()`), where Mod+J and L go on to
the next monitor: a wheel spun past the end stays on its screen.

Mod and the middle button take hold of the strip under the pointer, the
focus going there first as for a click: `move_begin()` starts a swipe
(`strip_swipe_begin()`), each movement of the cursor moves the strip by as
much (`pointer_update()`), so what was under the pointer stays under it,
and the release ends the swipe, which settles on a column edge with the
speed the hand had, as for three fingers. It shares the window move's
state (`server->moving`): the pointer is over nothing and shows the
grabbing hand meanwhile, and no other binding runs. A lock during the
hold puts the strip back where it was taken.

**The lid.** A laptop's own screen (a connector named `eDP-`, `LVDS-` or
`DSI-`) behind a closed lid is taken out of use while another output is
there, as niri does: out of the layout, its layer surfaces closed, turned
off (`output_leave()`), and its desk goes out of sight as when a monitor is
unplugged: after the wait its windows go to the monitor. Left in, it would
keep workspaces nobody can see, and the pointer and new windows could land
there. It comes back, placed by its entry in `src/machines.h`, when the lid
opens or the last other output goes away with the lid closed, so that
there is always a screen; it gets its desk and its windows back. A screen
plugged in behind a closed lid takes over from the laptop's own at once.
`outputs_lid()` runs on each move of the lid and each output that comes or
goes, and `tw_lid_look()` in `layout.c` decides. Blanking leaves the screen
behind the lid off, and the lock does not wait for it. A VT switch takes
the lid away and gives it back (libinput drops all devices while the
session is away), and libinput reports a lid it adds only if it is closed:
so a lid tw last saw closed is taken to be open when it comes back, unless
it says it is closed in the same dispatch (an idle callback in
`new_switch()` waits for that). Otherwise a lid opened while away would
leave the laptop's own screen dark until it was closed and opened again.

**Mesa's shader compiler** is freed once the renderer exists
(`renderer_release_compiler()` in `output.c`, called wherever a renderer is
made). wlroots' GLES2 renderer compiles its four shaders while it is created
and never again, yet Mesa keeps its GLSL compiler's library of built-in
functions for the life of the process. `glReleaseShaderCompiler()`, the
GLES2 call made for this, drops it into the heap and `malloc_trim()` hands
the pages back: tw's own memory went from 14.5 to 8.8 MB, headless with the
GPU renderer. Trimming alone frees about 40 kB, and a shader compiled later
would make Mesa build the library again, costing the memory but nothing
else.

**A GPU reset** (a driver hang, a bad wake-up) takes the renderer and all
it made with it. `handle_renderer_lost()` in `output.c` hears it in the
middle of drawing a frame, so it only schedules `renderer_replace()` on an
idle callback: the old renderer cannot be freed under its own signal. That
makes a new renderer and allocator and hands them to the compositor and
every output; without that the screens would stay black until tw was
started again.
Each output that took them is asked for one frame, drawn whole, since
nothing else would repaint an idle screen (the lock screen after a bad
wake-up). If an output cannot take the new ones, the old ones are kept
until tw exits, since that output still points at them; it cannot happen
while the same backend gives the new pair the same buffer capabilities. The
pointer's image goes with the old renderer, and wlr_cursor uploads it again
only when it changes, so the cursor is attached to the output layout anew.
Every client's picture loses its texture too, and wlroots imports a
client's buffer only when it is committed. Worse than blank: the scene
damages a buffer it cannot draw on again every frame, so a screen showing
one would repaint at full rate until that client drew again, which a
wallpaper never does. So `surfaces_redraw()` walks the whole scene, hidden
windows and the lock screen included, and tells every mapped window, layer
surface and lock surface again what it was last told (the last size sent,
acked or not, so as not to undo a newer one). Clients draw on a configure;
one that answers it without a new picture stays blank, and its screen
busy, until it draws.

**Arranging.** `strip_arrange()` decides where the view of each workspace on
screen should be (`view_x`) and places everything. Call it after anything
that changes a strip, the focus, a column width, which workspace an output
shows, or an output. Nothing else positions windows. A hidden workspace is
not laid out at all until it is shown again, because sizes depend on the
output. The maths (column widths, stacking, how far to scroll) is in
`layout.c`: pure functions, unit tested.

**Scrolling.** The view glides to `view_x` on a spring, a little under critically damped (`scroll_damping`, 800 thousandths of critical: it passes its place by about 1.5% and settles back; 1000 lands dead on it).
`view_pos` is where it is drawn now; `strip_animate()` advances it once per
frame of the output showing it and stops asking for frames when it arrives.
A three-finger swipe moves `view_pos` directly and `strip_swipe_end()` picks
the column edge to settle on, nearest to where the release speed would
carry it. Past the first or last column the strip resists (`tw_rubber()`,
`swipe_rubber`: half the movement is taken at that many pixels past the end)
and springs back when let go. That speed (`tw_swipe_speed()`) is measured from the events'
timestamps; libinput sends none while the fingers rest, so fingers that
held still for 0.1 s before lifting, or between two movements, count as
stopped rather than keeping the speed they last had. A window is drawn where `view_pos` puts it,
but told to draw (not `suspended`) as soon as it is visible at either
`view_pos` or `view_x`, so the windows the view is heading for are awake
when it gets there.

**Sliding.** Columns slide to their places (`slide_ms`, 75 ms, the same on
mains and on battery; 0 turns it off). `workspace_slide()`, run by every
arrange, compares where each column goes with where it was last placed
(`tw_column.x`, `w`): a column that moved starts from where it was (`off_x`), and
one that opened or grew is uncovered from its left edge (`cut`, clipped through
the window's `cut_right`). Both shrink to nothing
along `tw_slide_left()`, ease-out, measured from `slide_start_ms`, and
`strip_animate()` steps them in the same frames as the scroll and stops
asking for frames when both are done: an idle strip costs nothing. A change
that arrives mid-slide carries on from where the columns have got to. The
windows are not resized in between: a program would redraw each frame, so
only the clip and the place change, and a column that gets narrower takes its
new size at once while its neighbours close the gap. A column cut off
entirely keeps one pixel (`window_update_clip()` would switch it off, and
a window switched on again is shown on every monitor it reaches, clipped or
not). Windows stacked in a column slide the same way up and down
(`tw_window.slide_y`, `slide_h`, `slide_off_y`, `slide_cut_y`, clipped from
below through `cut_bottom`): one that joins the stack is uncovered from its
top, the others move to their new heights. A window is clipped before it is
moved (`window_place()`), or it would be told it had entered a monitor its
cut-off part reaches. While a column is being uncovered the pointer is on
it only over the part shown: a game that confines the pointer as it opens
can lose it to a mouse moved past that part in those 75 ms. A column that came from another
workspace does not slide in: it opens there. Closing has no picture of the window to fade (no texture is
made): the columns after it close the gap.

**Motion: a workspace switch and the overview.** A workspace slides in as
the one before it slides out, following the numbers (from below going to a
higher one, the scratchpad from below; `workspace_slide_ms`, 150 ms), and the
overview's windows shrink from their places to their cards and grow back
(`overview_slide_ms`, 170 ms), the dim, the shades and the frame fading along
(as it closes the frame goes at once). 0 turns either off, and `-a <seconds>`
sets how long both take, for the tests.

The rule for input: *to the mouse and the keyboard a motion is over as soon as
it begins*. A window is where it is going to be, and one on its way out of
sight is nowhere. It holds by construction. `strip_arrange()` places every
window at its final place, exactly as it does with the motions off, and the
window keeps that as `tw_window.to`; what moves is only the drawing, `away`
from there times `tw_desk.motion.left`, which goes from 1 to 0
(`tw_slide_left()`, `tw_spot_at()`: pure, unit tested). The scene's own hit
test goes by what is drawn, so while a desk is in motion `window_at()` asks it
for everything but the windows on their way, and tests those by `to`
(`window_covers()`); the pointer's focus, clicks, the wheel, drops and a held
button all go through that or `surface_origin()`. `tw_window.seen` is whether
a window is on screen in this sense. An earlier try moved the workspaces
themselves, and clicks landed on the one going out.

Nobody asks for a motion. `motion_look()`, run by every arrange, compares what
the monitor is to show with what it showed at the last one, so a key, the
wheel, `tw-control`, an urgent window, a column carried along and the
scratchpad all get it. The windows set off from where they are drawn
(`tw_window.drawn`), so a switch turned round or taken over half way carries on
from there. The workspaces on the screen are one stack: going through several
quickly puts each new one past those still sliding out (`tw_stack_join()`), and
all of them move together. The windows of other workspaces come to their cards
from above and below the monitor, where a switch would find them. What is
already drawn and stays does not slide: a pinned window (its place is the same),
a column carried along with Mod+Ctrl, drawn over the others.

The windows going out keep drawing and are told that they are `suspended` once,
when the motion ends; turned round before that, they are told nothing. What
it costs is one step per frame of that output (`motion_step()`), a last
arrange that puts away what is out of sight, and then no frames, no scaled
buffers, no clip and nothing allocated. The screen going off, a lock and the
monitor going away end it on the spot. A fullscreen window sliding beside another
workspace is not alone on the screen: `output_fullscreen()` says none while the
desk moves, so scanout, VRR and tearing are back with the frame after the last
step.

With more than one monitor a window on its way is clipped to its own
(`tw_window.trim`, `tw_spot_trim()`), top and bottom included. `window_put()`
takes it out of the scene, changes its size, clip and place, and puts it back:
wlroots works out which monitors a window is on at every change, and one half
done would have it told that it entered the neighbour. Menus are not drawn
while their window is on its way.

**What is on screen.** A window is on screen only if its column is in view,
an output shows its workspace, the outputs are on (`!server->blanked`) and
the session is unlocked. In every other case `strip_arrange()` disables its
scene node (no frame callbacks) and sends it the xdg `suspended` state, if
its xdg-shell is version 6 or later: an older client has no such state, and
would only be woken by a configure that says nothing new.
That is the battery win of a scrolling layout: most windows are not being
drawn.

Once a hidden workspace has put all its windows away, `workspace_suspend()`
can skip it. A window joining it, a capture starting or the agent taking a
window clears that flag. It stays clear while a window is held, recorded
or moving. The desk remembers where it collected its pinned windows and
looks again when the shown workspace changes or a pin arrives. A change
of width through `strip_set_width()` and the end of a slide arrange just
that desk. The positions and widths measured at arrangement give the
length of the strip during a swipe.

**The overview (Mod+O).** Exploded, as an assembly is in a CAD drawing:
every monitor shows the workspaces of its own desk that have windows, each
with all of its windows at once, and nothing hides anything else. A workspace
(a "card" in the code) is shown as its whole strip, not the view of it: every
column left to right with `overview_gap` between them, then its dialogs, each
window at the size it really has (`workspace_explode()`). So a fullscreen
window is drawn as big as its output beside the other columns, not over them,
and columns that are scrolled out of view are there. A workspace with no
windows is not shown unless it is the one the monitor shows, which then has
a blank row the size of a window, and the scratchpad never is. The windows
sit on the dimmed background, and the workspaces are one row each, workspace order from the top, with
`overview_card_spacing` times `overview_gap` between rows. They are laid out
by `tw_overview_pack()` (pure, unit tested): all at one zoom, the largest up
to `overview_zoom` (0.5) at which every row fits the monitor, the rows
sharing their left edge and centred together. Packing them side by side was
tried and rejected: which workspace a window was on could not be told.
`overview_gap` is a fraction of the monitor's height before the
zoom. It is one state for all monitors, as in niri: `server->overview_open`,
not one per output. Clients are not resized or configured by the overview:
they keep the size they have in the workspace. `window_scale()` moves each
window's scene tree into its place and scales every node and buffer under it.
`window_uncard()` takes the card away as the overview closes, and the nodes and
buffers are put back once the window has grown to its size again.

The selected window, the focused one of the active workspace (where Return
goes), is the one thing marked. A client's own sign that it is activated
cannot be seen at this size, so tw draws one here, the only place it draws
anything on or around a window: a frame in the gap around the selected one
and a shade over every other, on all monitors (`overview_mark()`). The frame
alone was not enough between dark windows, and the shade alone hardly shows
on them. A selected workspace with no windows has its blank row framed, and
while a window is carried it is the one framed, its column left unshaded. The
frame is four flat rectangles in one tree above the cards, the shade one
rectangle in each window's own tree (`window_overview_dim()`), so it goes
where the window goes. The frame goes as the overview closes, the shades once they
have faded.

wlroots' scene has no per-node scale, but a buffer can be drawn at another
destination size, so that is what a card is: for every buffer in a window's
surface tree, `dest_size = size * zoom`, and for every node its position
scaled. wlroots resets a surface buffer's destination on each client commit
and moves subsurface nodes back, so the unscaled values are kept in
`window->overview_nodes` and re-applied before every frame
(`window_scale_apply()`). The records are in scene traversal order. Each
walk takes matching records off the old list and appends them to the new
one. In an unchanged tree the first record always matches. Leftovers are
freed without touching the vanished nodes. Position and size are scaled
again only when the zoom or the corresponding geometry changes. The walk
still checks opacity on each frame, including commits to subsurfaces.
No texture is made. A buffer's opaque region is
not scaled with it and would reach past what is drawn, leaving old pixels
there, so a card's buffers are given none; the client's next commit puts its
own back. Behind the cards is one dim
rectangle per output (`overview_backdrop_color`) in its own scene layer under all windows,
so the wallpaper and bottom layers dim while top and overlay layers stay
above. It is made when the overview opens and destroyed when it has closed.

The windows of the shown workspace of each desk stay live and keep drawing,
all of them, since all are on screen; the other workspaces' windows stay
xdg-suspended and show their last frame. Moving, resizing, closing or
carrying a column still goes through the normal actions; `strip_arrange()`
re-places everything, and scrolls the shown workspace's view to its focus at
once so that closing the overview finds it settled. The cache of scaled
nodes exists only while the overview is open.

The keyboard is the overview's: `focus_update()` gives it to no surface
unless a top or overlay layer surface asked for it, so typing reaches no
window. All configured bindings still run first and do what they do outside
it, onto empty workspaces too; on top of them, and only while the overview
has the keyboard, the unmodified Left and Right move along the strip, Up and
Down to the window above or below and past a column's end into the next row
with windows, to the column nearest across (`row_nearest()`). Return closes
where the focus is. Escape (`action_overview_cancel()`) closes and goes back:
each monitor to the workspace and scroll it had when the overview opened, and
the focus to the window it had, wherever that has since been moved (not into
the scratchpad). What was moved stays moved.
Pointer focus is the same: a top or overlay layer under the pointer can be
clicked, and everything else is the overview's. Input passes the press and
motion to the strip. Its `overview_hit()` finds the monitor, workspace and
window for a press, a click, focus or a drop. The window being carried is
also what tells input that a drag is in progress. A left click on a card (a
press that moved less than `overview_drag_threshold`) focuses its window and
closes; a click on the backdrop focuses that monitor and stays; a plain wheel
steps the workspace of the monitor under the pointer (50 ms apart), Shift or
a tilted wheel steps a column, and with Mod the wheel keeps its normal
bindings. A press that moves carries the window: its column, or the dialog
itself, is drawn above the other cards and follows the pointer (the drag
wakes it if its workspace was frozen), and nothing marks where it would land.
Should the zoom change meanwhile (a window opens), it is scaled with the rest
about the pointer. Let go, the column goes to that workspace beside the
column under the pointer, on the side its middle is on, or, over a gap or
past the last, beside the nearest column; a drop outside every card puts it
back, and the carried column's own place drops where it was. Of the empty
workspaces only a shown one has a row to drop on: Mod+Ctrl+1 to 9 carries a
column to any. `window_carry()` does the move, so the dropped window is
focused and its workspace shown; the overview stays open. A key cancels the
carry before its binding runs. The hot corner is the top-left pixel of a
monitor, entering it only (sitting there does nothing more), and it toggles
the overview. It does not open it while any monitor shows a fullscreen
window, nor does anything while a button or a card carried in the overview
holds the pointer (a drag passes over it), or under a pointer a program
keeps in its window (a game that scrolls at the screen's edge); Mod+O still
opens the overview there, as over any window.

A fullscreen window may be in the overview: `Mod+O` works over it, its
window is moved into the ordinary window layer for the duration so top and
overlay layers stay above, and `output_fullscreen()` reports none, so no
direct scanout, VRR or tearing while it lasts. On close the window is
fullscreen again. Locking and blanking close the overview; unplugging one
monitor leaves the others showing theirs.

**Focus.** Each workspace has `focused` (tiled or floating; gets the
keyboard) and `tiled` (the strip's focus, which the view scrolls to). They
differ only while a dialog is focused. Focus has two parts, both derived by
`focus_update()`:

- the active window: the focused window of the active workspace. Its client
  is told it is activated, and outside the overview tw draws nothing to mark
  it;
- the keyboard, which goes to the lock screen if locked, else to a layer
  surface that asked for exclusive focus (a launcher), else nowhere while
  the overview is open, else to the active window.

Change `workspace->focused`, `server->active`, `server->keyboard_layer` or
the lock state, then call `focus_update()`. Nothing else sends focus events.
When the keyboard moves it ends any grab first: an open menu holds the
keyboard and the pointer, and wlroots would otherwise keep them on the menu
through the change, a lock included. A drag is the exception: it is ended
only by a lock, so that a window opening during one does not make the user
drop what they carry. `lock_enter()` ends it itself, and tells its program
it was cancelled: the keyboard is nowhere during a drag and stays there
until a lock screen comes, so `focus_update()` would see no change. While a drag lasts no surface has the keyboard and
wlroots ignores a change, so when it ends (`handle_drag_destroy()`) the
keyboard goes to whatever has the focus by then, and the pointer to what is
under it. The surface that gets the keyboard is told no key is held, since
the key that changed the focus belonged to a binding and its release goes
to nobody.

The pointer's focus follows the windows, not only the mouse:
`strip_arrange()` ends with `pointer_refocus()`, which gives the pointer to
whatever is under it now (unless a button is held, but even then when the
session locks), and so does each step of a glide or a swipe. Without that,
a click or a scroll after a lock, a workspace change, a window closing or
the strip gliding went to the window that had been under the pointer
before. A held button keeps the pointer on the surface its press went to,
wherever the pointer goes (`pointer_update()`), as long as that surface is
drawn and no grab (a drag, an open menu) is in charge: wlroots has no
implicit grab and forgets the buttons of a surface the pointer leaves, so a
selection or a scrollbar dragged past a window's edge would never hear the
release. When the last button comes up, the pointer goes to what it is
over.

**Focus follows the mouse, the cursor follows the focus**
(`focus_follows_mouse` and `cursor_follows_focus` in `config.h`). The
pointer moved onto another window gives it the focus (`focus_follow()` in
`input.c`), as a click does; moved onto another output, over no window
there, it gives that output the focus, so the next window opens on it.
In the overview a card takes no hover focus, but moving onto another
monitor still focuses that monitor. Only
movement onto a window counts, as in sway: `server->hovered` is the window
under the pointer when it last moved or was last given to what is under it
(`pointer_refocus()`), and the focus follows only onto a window other than
that one. So a window that comes under a resting pointer (a glide, a window
closing) does not take the focus, and neither does the window under the
pointer after a key, a new window or a request moved the focus away: moving
within it leaves the focus where it went. Not while a button is held, a
window is carried, or a grab (a menu, a drag) has the pointer: focusing
would close the menu.

The other half keeps the two from fighting. A binding that changes which
window has the focus, or where the focused window ends up (moved, resized,
another workspace or monitor), takes the cursor to the middle of where that
window comes to rest once the view has glided (`strip_focus_box()`), or to
the middle of the focused output when it shows no window; it does that only
if the cursor is not already inside, so a wide window does not make the
cursor jump. `binding_run()` compares the focus box before and after the
binding, so a binding that changes neither (a program started, Mod+Q, which
only asks the window to close) leaves the cursor alone. The cursor stays
put while a button is held, a window is carried or a pointer lock is in
force. Each warp costs one hit test and the enter and leave events of the
windows it crosses; nothing runs while the pointer rests.

A window can ask for the focus (xdg-activation). It gets it, and its
workspace is shown, only if its token was made from an input event and
names the surface that event went to; wlroots checks that the surface had
the keyboard or the pointer. A token without an event can be made by any
client at any time, and one without a surface takes any serial the client
was ever sent, the pointer merely passing over it. tw notes which tokens
passed as they are made (`handle_new_token()`): by the time one is used its
surface is often gone, the launcher's box or the last notification closing
as the program is started or told.

A window whose request is refused is marked (`window->urgent`, a number that
grows, so that the last to ask is known), and Mod+U goes to it
(`action_focus_urgent()`): the last that asked, and pressed again the one
before. Nothing is drawn, and nobody is woken. The mark goes when the window
gets the focus or unmaps. A request made while the session is locked is kept
the same way. `tw-term` asks when a program rings the bell in the background, which is how a program in a
terminal says it is done.

**The pointer.** A client may lock the pointer in place and read raw mouse
movement instead (games, 3D editors, and X11 programs through Xwayland), or
confine it. A constraint is in force only while its window has both the
keyboard and the pointer, and the pointer is inside the constraint's
region; `pointer_constraint_update()` re-derives that after either focus
changes, after each pointer movement and when the client sets the region
(which it first knows at the commit after the request), so every focus
binding releases a lock. Taking hold only inside the region is what the
protocol asks, and wlroots cannot confine a pointer that starts outside
it: the pointer would roam free while the client thinks it confined.

**The mouse's speed** (`mouse_flat`, `mouse_speed`) is given to libinput as a
mouse appears, for every pointer that is not a touchpad and can be set. Flat,
the pointer moves in proportion to the hand: a mouse that sets its own DPI
needs nothing added.

**Hiding the pointer** (`input.c`, "The pointer's picture"). A key hides it
(`hide_cursor_when_typing`), and so does `hide_cursor_after_seconds` without
the mouse moving; the mouse, a button or the wheel shows it. What it looks
like is also kept in `server` (`cursor_surface`, `cursor_name`), because
wlroots has no way to hide the cursor and show it as it was: every picture
set goes through `cursor_set_name()` or `cursor_set_surface()`, and showing
it again sets the kept one. The delay is one timer, armed when the pointer is
shown and not per event: events only record `pointer_ms`, and the timer, when
it fires, hides the pointer or sleeps for what is left. Hidden, nothing runs.
A held button keeps it shown and the timer is not re-armed until the next
pointer event. Typing does not hide it while a button is held or a window is
carried.

**Programs that hold the keyboard** (keyboard-shortcuts-inhibit). A virtual
machine or remote desktop asks for every key while its window has the
keyboard. `shortcuts_inhibit_update()` activates the inhibitor of the surface
with the keyboard; `focus_update()` calls it as that changes, and each
inhibitor is followed so that it is called as one goes, too. While one is in
force `run_bindings()` skips every binding but Mod+Shift+Escape
(`action_shortcuts_override()`), which turns it off and on, so a program that
holds on forever can be left, and, while there is an agent, the key that stops
it. The virtual terminal switch and a locked
session are checked before it and unaffected.

**Drag and drop.** A client starts a drag from a button press; tw lets it
if the press was real (its serial) and the session is not locked, and
wlroots' drag grab then tells each window the pointer passes over. The
picture a client drags, if any, is in `drag_icon_tree`, over everything but
the lock, moved with the cursor. wlroots takes the picture's input region
away, so the hit test sees through it. Unlike a click, a drag follows the
windows as the pointer focus does (`pointer_refocus()` runs for it with
the button held): carried to another workspace, it is over what is there,
and let go over nothing it lands nowhere. A refused drag is cancelled by
destroying its data source; one without a source (a drag within one
client) cannot be, and wlroots 0.20 has no call to free it, so each such
refusal leaks the few hundred bytes of the `wlr_drag`. Only a client
starting source-less drags with stale serials hits that.

**Menus** (xdg popups) are kept on the output: tw hands wlroots the
output's box when a menu first appears and again whenever its client moves
it (`reposition`, which GTK 4 and Firefox use for menus that follow what
they belong to). A layer surface's menu is kept on its layer surface's
output. A window's menus are drawn in `popup_tree`, above every window,
dialog and top-layer surface: under its window's own tree, the menu of a
tiled window would open behind an open dialog, unseen but holding the
keyboard and the pointer. Each window's `popup_tree` follows its window's
position and visibility. A layer surface has a `popup_tree` of its own for
the same reason: in `server->popup_tree`, where a bar on the bottom layer
(waybar's default) opens its menus over the windows rather than under them,
and on the overlay layer just above its surface, since `server->popup_tree`
is below that layer. It follows the surface's position each time the
surface is configured, and its layer when that changes. A menu's own tree goes with the menu, or with what
it hangs from if that goes first (`popup_attach()`), so a menu's surface
outliving either never points at a freed or stale tree.

**Keys.** Direction keys follow one scheme: I, J, K, L are up, left, down,
right, and the arrow keys do the same. Alone they move the focus; with Shift
they go to the monitor on that side or, with none there, to the previous or
next workspace; with Ctrl the focused window or column is taken along. Left
and right, alone or with Ctrl, go on past the end of the strip to the
monitor on that side (**Moving between monitors** above). The
`DIRECTION` macro in `config.h` binds all four meanings of a key at once.
The other bindings follow niri's defaults. Bindings match on the unshifted
keysym, so Shift combinations do not depend on the layout.

Mod is Super, or Alt when tw runs in a window inside another session,
which owns Super; that is told from the backend, not from the environment.
A binding of Mod with Alt (Mod+Alt+L, lock) does not exist there: it would
be Alt+L, which is Mod+L's.

Every keyboard but a virtual one gets the same keymap, compiled once from
the `XKB_DEFAULT_*` variables. The seat sends the keymap to every client
whenever the keyboard in use has a different one, and a laptop has several
keyboards: the hotkeys and the power button are keyboards too. The seat always
has one, as it says it does: when the keyboard used last goes it gets another
that is there, and with none left one of tw's own with that keymap and no keys
(`no_keyboard`). Without, a window would hear of modifiers and never have had a
keymap to read them by, and Chromium, so every Electron program, crashes at
that. If the
variables name a layout xkeyboard-config does not have (an update renamed a
variant, or they came from another machine), tw logs an error and uses
xkbcommon's built-in default (US): with no keymap at all nobody could type,
not even a password into the lock screen, and Ctrl+Alt+F<n> would be gone.

**Levels.** The volume, brightness and keyboard-light keys run a command
from `config.h` that changes the level and then shows the new one with
`notify-send`. The volume commands read the two decimal places from
`wpctl get-volume` in the shell. The device names, step and volume limit
live in `apps/common/audio.h` for the keys and tw-control. Each sends the same tag (the `x-canonical-private-synchronous`
hint) every time, and `tw-notify` replaces the notification with that tag
rather than add one, so holding a key shows one line counting up. A level
changed any other way (a mixer, the kernel's own keys) does not show:
watching PipeWire or the backlight would take a program running all
session.

**Layer surfaces.** Launchers, bars and notifications are layer-shell
clients (`layer.c`). A new layer surface is told its screen's scale as it is
created: wlroots' scene tells a surface its scale only once it is on screen,
by which time a client has drawn it for scale 1 and has to draw again.
Windows still learn their scale the late way.

wlroots sends a layer surface a configure whenever asked, changed or not,
and every layer surface is arranged whenever one of them changes. So each
remembers what it was last arranged for (the output's box and the room
left by the surfaces before it) and is not configured again until that or
its own state changes: a notification coming and going does not wake the
wallpaper or a bar. wlroots takes a surface's exclusive zone off the room
only once the surface is mapped, after its initial commit was arranged, so
a surface with one is arranged again as it maps: a bar's room is kept from
its first frame on.

## Screen off and lock

**Idle** (`idle.c`). Three steps, each after its own time without input:
an OLED screen is darkened (`dim_after_seconds`, 90), the outputs go off (`blank_after_seconds`, 300) and the session locks
(`lock_after_seconds`, 900). Blanking is only
that: nothing is locked, programs go on working, and any input brings the
screen back. The screen is 2.4 W of an idle laptop's 6.4
([g533zw.md](g533zw.md#the-screen-and-what-a-frame-costs)), so it goes off
soon, and locking comes much later so that one is not forever unlocking.
One timer serves them all, not re-armed per input event: input records a
timestamp, and when the timer fires it does what is due and sleeps until
the next thing is. A notification turns the screen back on for another
`blank_after_seconds` (`idle_wake()`, from `layer.c`: a surface on the top
or overlay layer that does not ask for the keyboard, as `tw-notify` and
mako draw, at its first commit, and again when it asks to be taller, which
is what another notification does to a list already up; one leaving makes it
shorter and wakes nothing). With the lid closed and no monitor there is
nothing to see it on, so it turns nothing on. It is not input: locking
counts from the last input alone, so notifications never keep an empty desk
unlocked, and the screen's own clock counts from whichever came later. A
launcher asks for the keyboard and comes from input anyway. A locker that
is not installed takes the lock step out as tw starts: a lock that is due
and refused would keep the timer firing. A visible surface with an idle
inhibitor holds both off; one on a hidden workspace, or a layer surface
behind the lock curtain or on a screen that is off, does not. So does a
fullscreen window on screen (`held_shown()`), inhibitor or not: a
video or a game is watched and not typed at, and many ask for nothing (a
browser playing in fullscreen, a game through X11), so the screen went off
under them every two minutes. A fullscreen window left alone keeps the
screen lit until it leaves fullscreen or is scrolled away: the price of
never blanking a film. `strip_arrange()` re-checks after every change, so
going fullscreen, leaving it and switching workspaces are all seen. A rule can
give a window the same hold (`inhibit_idle`, `workspace_holds_idle()`) for a
program that asks for nothing and is not fullscreen: while its node is
enabled, that is, on screen. While the outputs are off every window is suspended, and the pointer
is over nothing (`pointer_refocus()`): a cursor a client chose, an animated
one included, which wlroots steps with a timer, would otherwise stay on the
dark screen. The client under the pointer gets it back as the outputs come
on. Input and an
inhibitor letting go restart the clock the same way (`idle_clock_restart()`).

**Dimming an OLED screen.** Its pixels make their own light, so a darker
picture draws less and wears them less; a backlight would shine on behind it,
so only screens that `machines.h` calls `oled` are dimmed, and a tw without one
never sets the timer for it. `set_dimmed()` lays a black rectangle of
`dim_color`'s strength over each, above everything, the lock screen too, and
destroys it after: one repaint each way, and nothing in between. Windows go on
drawing. Its clock is blanking's: what holds blanking off holds it off, a
fullscreen window above all, and a notification brightens the screen.
`window_at()` looks through the shade, which the scene would otherwise take for
what the pointer is over. A change of the screens takes it away and lays it
anew (`idle_outputs_changed()`). There is no fade, which would be frames drawn
for nobody. A picture of the screen taken by a program meanwhile shows the
shade; `tw-clip` holds an inhibitor as it records, and Print is a key.

**Sleep, on the desktop only.** Neither of the owner's laptops came back
from sleep dependably ([g533zw.md](g533zw.md#sleep),
[g615lm.md](g615lm.md#sleep)), so tw never sends those to sleep, and its
logind drop-in (`data/tw-logind.conf`) has the lid, the suspend and
hibernate keys and logind's own idea of idleness do nothing on any machine.
The desktop does come back ([desktop.md](desktop.md)), and its entry in
`src/machines.h` has a `sleep_after_seconds`.

tw knows whether somebody is there, and `tw-sleep` (`apps/sleep/`) does the
rest. After that long without input tw locks the session, turns the screens
off and starts `tw-sleep`; the next input ends it (`sleeper_stop()`). It asks
logind to suspend once nothing holds that off:

- An inhibitor for `idle` or `sleep` does, whoever holds it. That is systemd's
  own way for a program to say that it works, so neither tw nor `tw-sleep`
  knows of any of them. logind tells of each that comes or goes; nothing is
  polled. An `idle` one leaves `systemctl suspend` typed by hand alone.
- A processor at work (a load of 0.9 over the last minute) and sound that
  plays do too, for the build and the music that say nothing. Those are looked
  at only when sleep is due, and then once a minute.

It refuses on a system that runs from a USB drive: USB loses its power in
sleep, and the system its disk.

After the last inhibitor goes, and after every waking, the machine stays up
for two minutes: work often comes in pieces.

What woke it decides about the screens. The clock's alarm has just gone by
(`/proc/driver/rtc`), or the interrupt that woke the machine is of a PCI port
with a network card behind it (`/sys/power/pm_wakeup_irq`): then a program has
something to do, the screens stay dark, and `tw-sleep` sends the machine back
to sleep after. Whatever else woke it was a person: `tw-sleep` exits with 0
and tw turns the screens on, because the key that wakes a machine is not
always delivered as a key. A cause it cannot tell counts as a person: a
screen lit for nothing is better than one that stays dark in front of
somebody. Who sets the alarm and lets the network card wake the machine is
not tw's business.

While the user is on another VT tw cannot tell whether anybody is there, and
does not send the machine to sleep. If `tw-sleep` fails (no logind), tw does
not start it again before the next input. Cost: none on a machine that may
not sleep; else one process, waiting on the bus, while nobody is there.

**The graphics card, wanted for a game** (`src/graphics.c`). A language
model that runs on the desktop fills the graphics card, which a game wants
whole. tw says how things stand as windows come and go: `free`, `shared`
while a program that needs some of it is open (`graphics_sharers` in
`config.h`: Blender) and the screens are on, or `taken` while a game runs.
Blender left open overnight holds nothing back. A game is a window that is
fullscreen and neither listed in `not_games` nor saying that it shows a
video or a photo; it counts on every workspace, so that looking something up
in between does not count as the end. A game somebody is making is one in a
window too, while the screens are on: a program whose file lies in one of
`own_games`, directories of the home directory (`~/dev`). It counts from its
window's first commit, before it has drawn or loaded much.
`graphics_commands` go through the same runner as the power profile's.

`tw-model` acts on it. Its root helper writes the word to
`/run/graphics-card`, where any program may read it, and stops the model's
service (`local-llm`) while the word is `taken`: that frees the card at once,
where waiting for the model to be idle takes minutes. After, it starts the
service again, which takes nothing of the card before it is asked something.
As the word becomes `shared` it starts the service anew: Blender finds the
card empty, and the model comes back only when somebody asks it something.
`tw-model on`, `off` and `auto`, and the Model row in `tw-control`, decide by
hand until logout. `tw-model-sleep.service` stops the service before the
machine sleeps, on whichever way, and starts it after: loaded, it holds over
20 GB that the driver would have to copy out of the card and back. A service
that somebody had stopped is left alone. `tw-session` says `free` after a tw
that ended during a game.

**Keyboards and mice asleep while the screen is off.** As the screen goes
off tw runs `screen_off_command` (`tw-power away`), and as it comes back
on `screen_on_command` (`tw-power back`). `away` lets a USB keyboard or
mouse that is plugged in sleep, as the laptop's own keyboard always may
([The built-in keyboard](#the-built-in-keyboard)): awake, one polled every
millisecond keeps the processor out of its deepest sleep, and a Corsair K70
and a Logitech G502 cost the G615LM 1.6 W at idle that way
([g615lm.md](g615lm.md#battery)). Only while the screen is off, because
those two do not wake cleanly: the K70 disconnects itself as it wakes and
loses what is typed in the next 0.6 s, and the G502 wakes on a click and
not on a move. While nobody is looking, that is only the key that would
have turned the screen on, and a monitor takes as long to come out of
standby. So the first key on such a keyboard is lost and the second turns
the screen on, and a mouse needs a click and then a move. The laptop's own
keyboard and touchpad work as before. `back` wakes them all as the screen
comes on, by input or by a notification, so they are awake before they are
reached for.

Which devices, and the root helper behind it, are under
[Power profiles](#power-profiles-tw-power). The two commands run through
the same runner as the power profile's (`runner_run()` in `main.c`): one at
a time, and a screen that comes back on while `away` still runs gets `back`
after it. Each costs a process as the screen goes off or on, and `away`
starts a unit then; `back` starts one only if `away` let something sleep. A
tw that ends with the screen off, by a crash or a signal, leaves them
asleep; `tw-session` runs `tw-power back` after it if so. Only a tw that
runs the machine runs either command: one inside another session would put
the real machine's keyboards to sleep.

While the user is on another VT, tw gets no input and wlroots has taken its
outputs away, so the clock stops (`session->events.active`): nothing blanks
or locks behind the back of someone working on a text console.
Coming back counts as input, which also turns on the outputs wlroots
brings back, should the screen have been off as they left.

An output that refuses to come on, or to be set up as it is plugged in,
would otherwise stay dark until something else touched it. Input tries such
outputs again, at most once a second while it lasts, so that one that keeps
refusing does not fill the log at the pointer's rate.

**Lock** (`lock.c`). tw draws no lock screen. A lock client (`tw-lock`,
[below](#the-lock-screen-tw-lock)) asks
for the lock through ext-session-lock, or tw takes it by itself with
`lock_now()`: on Mod+Alt+L, after `lock_after_seconds` without input, and
when the laptop's own screen is left the only one behind a closed lid: the
lid closes with no monitor plugged in, or the last monitor is unplugged
while it is closed and the screens are on. A monitor may disconnect by
itself in standby once tw has turned it off, so one that goes then locks
nothing yet: the lock is owed, and taken if the lid is opened while the
monitor is still gone, as on a laptop unplugged and carried off; the
monitor coming back cancels it, and the idle lock comes as ever.
Nobody is at the machine then, which stays awake. A
docked laptop whose lid closes does not lock: the user works on at the
monitor, and its own screen goes out of use instead (**The lid** under
[The strip](#the-strip)). `lock_now()` sets `server->locked` at once, which
hides every window behind an opaque curtain, and then starts the locker,
which takes the lock over. So `locked` with `server->lock == NULL`
is a normal state: the locker has not arrived yet, or it died. A key press
in that state starts the locker again, at most once a second. A lock
surface's first picture takes the pointer if it is under it, which rests as
the locker arrives: a click reaches it without the mouse moving first.

A locker that is installed but cannot start (a library missing, PAM
refusing to load) leaves the session locked with nobody to unlock
it; `tw-check` warns of a missing library as the update that took it
finishes ([the session script](#the-session-script)). tw does not unlock by itself; any ext-session-lock client may take the
lock over and unlock it, so the way out is from a text console: start a
locker that works as the same user, with `XDG_RUNTIME_DIR` and
`WAYLAND_DISPLAY` pointing at tw's socket.

The lock client is told `locked` only once the curtain is on every screen,
as ext-session-lock requires: each output remembers its `commit_seq` as the
curtain comes down, and its `present` event for a later frame marks it shown
(`lock_confirm()`). An output that is off counts as shown. A locker that
waits for `locked` (tw-lock does) returns only once nothing unlocked can be
seen.

What a lock guarantees (no bindings but VT switching, input only to lock
surfaces, locked until a new client unlocks) is a rule in
[AGENTS.md](../AGENTS.md#rules).

## X11 programs

X11 applications are not tw's business beyond `x11.c`. It creates the X11
display sockets, sets `DISPLAY` for the programs tw starts, and on the first
connection hands the sockets to xwayland-satellite, whose windows then
arrive as ordinary xdg-shell windows. While the helper runs tw does not
watch the sockets; when it exits (a pidfd tells tw: one wakeup, no SIGCHLD
handler) tw watches them again. With no X11 program running the cost is two
listening sockets.

**Stopping it.** The helper and Xwayland are stopped again when no X11
program is connected, because many programs only ask X11 a question as they
start and would leave 25 MB of X server behind for the session. tw cannot
ask the server who is connected, and neither Xwayland's own `-terminate`
nor anything else can be passed through the helper, so
`clients_connected()` reads it off the kernel: it lists the sockets the
helper and its child have open (`/proc/<pid>/fd`) and looks each one up in
`/proc/net/unix`.

- A connection that came in through the display's sockets bears their name:
  a client.
- One that is not in that list at all came from another network namespace
  (a sandbox): counted as a client too.
- The rest are the helper's own.
- If anything cannot be read, the helper stays.

There is no event for an X11 client leaving, and looking now and then would
be polling. So tw looks at two moments only, `x11_idle_seconds` after each:
the helper's start, and any window closing (`x11_window_closed()`). A client
that leaves with no window closing is noticed at the next window that does.
A client queued behind a helper tw stopped is served by the next one, not
turned away like one queued behind a helper that died. The sockets are
non-blocking: the dead helper's Xwayland may still be accepting on them for
a moment, and turning the queue away must not leave tw waiting in
`accept()` for a connection Xwayland took first.

The helper is looked up on `PATH` before each start, not once: an update
may have moved it. It must be installed when tw starts, though, or tw opens
no X11 sockets at all.

The helper has no chance to tidy up when stopped and leaves its own socket
and lock file (`xwls-1`) in the runtime directory; the next helper takes the
same name, so they do not pile up.

## HDR

HDR10: BT.2020 colours, the PQ curve, ten bits a colour. Per monitor, off by
default, on by Mod+Shift+H (`action_hdr()`) or the `hdr` column of
`src/machines.h`. All of it is in `src/hdr.c`, but for the change of renderer
in `output.c`.

**Two renderers, one at a time.** Only wlroots' Vulkan renderer can turn one
curve and one set of colours into another; its GLES2 one cannot. So while any
monitor shows HDR everything is drawn by Vulkan, and otherwise by GLES2 as
ever. The change is made under the running session (`renderer_change()`)
rather than decided as tw starts, so that a session without HDR pays nothing:
libvulkan is not even linked, it is opened the first time (`load.c` in the
patch). `hdr_update()` brings all monitors to what is asked for, Vulkan coming
before the first and going after the last, and runs again from an idle
callback as monitors come, go or are turned on and off.

**What has to survive the change.** A GPU reset loses every picture and asks
each program to draw again; here the old renderer still works, so
`textures_carry()` takes the pictures over: a buffer in GPU memory is imported
again, one that came through shared memory is copied (the program may be
drawing in it by now). Programs are told the new renderer's buffer formats
(NVIDIA's compressed ones are GLES2's alone, and a window drawn into one would
be black); one that ignores being told freezes until it is started again.
A recording of a window ends, as at a reset. The Vulkan driver stays loaded
once it was: NVIDIA's (620.85.02) takes the process's EGL displays along as it
unloads.

**The monitor.** `output_switch()` commits the ten-bit format, the signal and
a frame drawn for it together. A monitor that refuses goes back to how it was,
and if it was the only one, so does the renderer; eight bits are not tried,
since PQ shows bands in them. The metadata says the picture was made for what
this monitor can show (its EDID, read again from `/sys`), so that it has
nothing to dim. The pointer is converted by wlroots. A second monitor stays in
eight bits and ordinary colours. A monitor that comes back on and refuses the
mode with HDR is lit without (`output_set_power()`).

**White.** Whatever is not HDR is shown with its white at `hdr_sdr_white`
cd/m2, 203 unless changed; a PQ picture passes as it is. A fullscreen window
that is itself in PQ and BT.2020 can be scanned out directly; an ordinary one
cannot while HDR is on, and is drawn.

**Programs** find color-management-v1 (version 2, parametric descriptions)
only while HDR is on, since GLES2 would ignore what they say. Those that
connect then see it; a program that was already running does not learn of it
until it is started again. Left out, because wlroots aborts on them or lacks
them: ICC profiles, custom primaries and luminances, scRGB (`windows_scrgb`).
A program that asks for those anyway is disconnected, and nothing else happens.
A window drawn in PQ is told when HDR goes off, and looks washed out until it
draws again.

| Program | HDR |
| --- | --- |
| mpv (`--vo=gpu-next`, Vulkan or OpenGL) | yes, headless on the RTX 4090 |
| SDL 3.4 | the same: it reports HDR, white and headroom |
| Vulkan programs through NVIDIA's own swapchain (620.85.02) | HDR10 surface formats offered while HDR is on |
| Proton and Wine on Wayland | should, through that swapchain; not tried |
| Godot | not tried |
| gamescope inside tw | no: it wants a description wlroots does not take |
| X11 programs, Proton's default among them | no: X11 passes no colours on |

**What a capture gets** (`tw-shot`, a recorder, OBS). Of a monitor in HDR,
through ext-image-copy-capture: `XBGR2101010` in shared memory (red in the low
ten bits), the pixels as they go to the monitor: PQ code values, full range,
BT.2020 primaries, white at `hdr_sdr_white`. Saved as if they were sRGB they
look grey and flat (`336699` comes out as `556175`, in `grim`'s picture too).
To make an ordinary picture: each channel through the PQ curve to cd/m2,
divided by the white, BT.2020 to sRGB primaries, clipped to 0..1, and to the
power 1/2.2, which gives `336699` back exactly. A program learns that it must
from the monitor's description (`get_output`, `get_image_description`: PQ, and
the white as the reference luminance). A video can keep the pixels and be
tagged BT.2020 and PQ. A window recorded by itself is always drawn in ordinary
colours and eight bits.

**What it costs**, on the RTX 4090, headless with one `vkcube`:

| | HDR off | on | off again |
| --- | --- | --- | --- |
| tw's graphics memory at 2560x1440 | 14 MiB | 42 MiB | 34 MiB |
| at 3840x2160, later in the same session | 50 MiB | 100 MiB | 82 MiB |
| tw's own memory (anonymous) | 15 MB | 25–33 MB | 24–32 MB |
| wakeups in 3 s with nothing to draw | 0 | 13 | 0 |

The wakeups are the threads NVIDIA's Vulkan driver starts (mostly `[vkps]
Update`, four times a second); tw's own thread has none. Memory does not
go all the way back, because the driver stays loaded; a new login starts from
the first column.

## Recording a window

A screen recorder (OBS's PipeWire source, a browser sharing a window) asks
xdg-desktop-portal-wlr, which offers the outputs and the windows to choose
from and records the one chosen. The windows it learns from the window list
(ext-foreign-toplevel-list): each mapped window has an entry
(`window->handle`, made in `handle_map()`, renamed with the window's title
and app_id, gone as it unmaps). That is the one part that exists whether
anyone records or not: a small allocation per window.

To record a window the portal asks for a capture source for its entry
(`handle_capture_request()` in `window.c`). The first request makes the
window a scene of its own (`window->capture_scene`) holding nothing but its
surfaces, and wlroots' scene-node source draws that scene for each frame of
the recording, so neither what covers the window nor its being scrolled off
screen shows in it. The window's client draws for that scene as for an
output and gets frame callbacks from it. The scene and source go when the
window unmaps, which ends the recordings of it, and when the GPU is reset,
since the source draws with the renderer it was made with
(`windows_capture_stop()`).

A window off screen is suspended, and a client that honours that stops
drawing, which would freeze the recording. So tw counts the recordings of
each window (`window->captures`, from the copy-capture sessions whose source
is the window's: `handle_capture_session()`), and while there are any the
window is not suspended (`window_show()`). It is not drawn on screen either
way.

Locked, nothing is recorded. The curtain does not hide a window from a
recording (its scene is the window's own), so `lock_enter()` ends every one
(`windows_capture_stop()`), `handle_capture_request()` hands a source that
records nothing while `server->locked`, and `tw_windows_v1`'s list is empty
then (titles are not for whoever asks).

The recording is at scale 1: wlroots' source renders the window at its size
in logical pixels, so on a screen at scale 1.25 a window comes out with 80%
of the pixels it shows. Recording the whole output has no such loss.

## The clipboard

On Wayland a copy stays inside its program, which hands it over when
somebody pastes, so it is gone when the program exits. Keeping it is the one
job tw took in from a helper (`clipboard.c`): a helper for it could never be
started on demand, because it has to have read a copy before its program
exits, so it ran all session.

**Reading.** When the seat's selection changes (`set_selection`) tw asks the
new source for each format it offers, one after the other, each through a
pipe of its own, and keeps the bytes. The program stays the clipboard's
owner for as long as it lives. When the source goes away tw offers what it
read as a data source of its own (`handle_takeover()`; from an idle
callback, so that every listener has first heard that the clipboard is
empty), until the next copy replaces it. The offer carries the serial of
the copy it stands in for (the seat keeps it after the source is gone):
wlroots refuses a window's copy whose input serial is older than the
selection's, and a fresh serial would refuse copies that would have
replaced the original, such as one a program makes when an action started
earlier is done. tw knows its own source by its `impl` and does not read
that one. A program that asks for an empty clipboard is obeyed:
`handle_request_set_selection()` calls `clipboard_cleared()` first, which
is how a copy taken back on purpose is told from one whose program exited.

A copy offering `x-kde-passwordManagerHint` (KeePassXC and other password
managers mark secrets with it) is not read at all: its program empties the
clipboard after a while, and a copy kept by tw would outlive that if the
program exited first.

**What keeps it small.**

- Formats with the same bytes are kept once (a text comes under five names).
- One copy may hold `clipboard_keep_bytes` (64 MB) at most, the format being
  read included; a larger one is left with its program, so no program can
  make tw grow without limit.
- Formats are read one at a time, so the most held in passing is one format
  more than what is kept.
- Nothing blocks: tw's end of every pipe is non-blocking, when it reads and
  when it serves a paste from a copy it keeps, and a paste larger than the
  reader's pipe goes on as the reader takes it (`tw_paste`). The agent uses
  the same writer with a separate list of pending writes and its own bytes.
  A paste that fits in the first write allocates nothing for the transfer.
- A paste under way holds its format until the reader has it all or closes
  the pipe, even if the copy is replaced meanwhile: cutting it would give the
  reader part of the data as if it were whole, which no program does to a
  paste it has begun. So a reader that stops reading and keeps its pipe open
  keeps that format in memory beyond `clipboard_keep_bytes` until it closes
  the pipe or tw exits. It costs no wakeup: the pipe never becomes writable.
- At most 32 pastes are under way at once (`pastes_most`); the next one ends
  the oldest. Each holds two file descriptors, and a program asking for
  paste after paste and reading none would otherwise leave tw without any,
  and so unable to take a new program's connection.
- No timer and no polling: with a copy held and nothing happening tw does
  not wake.

What that comes to, measured: 28 kB for a line of text, and 20.4 MB for a
text of 20 MB offered in five formats (`wl-clip-persist` held 98 MB for
it), back down after the next small copy. That takes a `malloc_trim()` as a
large format is freed: once one large block has been freed, glibc takes the
next from its heap, and keeps it there when it is freed.

Writing to a reader that has left would kill tw, so tw ignores SIGPIPE.
Every program tw starts gets it back through `child_reset()` (`main.c`),
which also gives it `/dev/null` for stdin rather than the console tw may
have been started from, and lets no file tw has open, its libraries'
included, through exec: a GPU device left open in a program would keep
`tw-gpu` from switching that GPU off.

**A program that dies while being read.** A pipe ends the same way when its
program has written everything and when the program died over it. The
kernel closes a dying program's files in the order of their numbers, and in
which order tw then hears of the pipe and of the connection is not certain.
When the pipe comes first, tw can have taken a format that was cut short as
read, and asked for the next one, before it learns that the program is
gone. When the connection comes first, the format on its way is dropped,
whole or not. What tells the two apart is that a dead program
never reacts to that next request. So when a source goes away while it is
being read, the newest format read counts only if something came of the one
after it (`answered`), the format on its way is dropped, and a format that
ended with no bytes is never kept.

Known, and left: the last format a program offers has none after it and is
taken as it is, so a program that dies while writing its last format in
more than one piece (over 4 kB) leaves that one cut short on the clipboard.

Known, and left: what an X11 program copied pastes as empty once that program
has exited, for as long as xwayland-satellite (0.8.3) keeps running: it goes
on offering the dead program's formats as the selection, so tw sees no
program leave. With no other X11 program that is at most `x11_idle_seconds`
after the window closed; then tw stops the helper and offers its own copy.
tw does not take the selection from the helper: it cannot tell that the X11
owner is gone, and would take it from a running program too.

## The agent

What the parts are to each other is in [agent.md](agent.md); this is how tw
does its own. None of it exists until Mod+A: then tw makes one `tw_agent`,
with a global that only the client it started can see (`agent_shows()`, which
shares the one filter wlroots allows with HDR's), and frees it when that
client goes. A window it holds has a `tw_agent_held`, with one list of
requests, done in order, and one timer that is set only while the first of
them waits for something.

[Native observation](native-observation.md) uses the held window's existing
surface listeners for layout and drawing revisions. tw-agent reads native
accessibility over a short-lived D-Bus connection when the session has opted in.
During a walk it asks for the roles and states of up to four siblings under
one deadline. All eight replies finish or the connection closes before the
walk descends. Both checks precede reading a name or visiting children.
Siblings reuse one child list per depth, freed when the walk ends.

For one Firefox look the list, new text and check for more below can share a
survey of the viewport. A different region, a mutation, scrolling or a resize
calls for a new one. Nothing keeps the survey after the reply. Element numbers
belong to ordered ranges, merged for successive batches in the same tab and
frame and dropped on tab close. To report changes tw-agent sorts temporary
indexes of the lines by number and wording and tells the changes in page order.

Pictures and file uploads write base64 into the outgoing message, reserving
space for its closing fields too. A window look only publishes its view after
capture succeeds or a native list is available. Firefox questions get their
request number at the end so the socket queue can take over the same buffer.

**Input without focus** (`agent_input.c`). Programs take a click in a window
that has no keyboard focus, so a click is an enter, a motion, a press, a
release and a leave, sent to the `wl_pointer`s the program already has. A
second seat would be cleaner and no toolkit supports it. Text needs a keyboard
enter. Where the user's own pointer or keyboard is in another window of the
same program it is taken away and given back in the same dispatch, with the
keys and modifiers the user holds: nothing of theirs can come in between, as tw
reads the user's input in another. The program sees its focus go and return
within a millisecond.

Letters are looked up in the user's keymap. For those it lacks tw makes a
keymap of just those letters, sends it, and sends the user's again after.

**The user goes first.** A key of the agent's waits while they hold one in that
program, and half a second after they last typed in that window (`user_busy()`).
A menu that opens in GTK 4 or Qt 6 takes the keys of all of the program's
windows. So a click that opens one for sure, or any while one is open, waits
until they have been still for half a second in the program, and every other
click goes right behind a key of theirs: it is some 100 ms to their next, and
the menu is there after 50. That next key closes it. GTK 4 would give that key
to the menu all the same, unless a leave and an enter come between
(`agent_keyboard_again()`).

A shortcut, Return or a button of theirs may copy something or open a window,
and a program does that in its own time. GTK 3 and Firefox copy by the last
serial they were sent, whatever it was for, and a new window names none: input
of the agent that came between would make the user's copy or window the agent's.
So all of the agent's input to that program waits half a second after one of
those, a button from when it is let go. Letters do not count: they put nothing
off but keys to the same window and what may open a menu. After five seconds of
waiting the request is answered `busy`.

**Whose doing was it?** Every event carries a serial, and a program that opens a
menu, copies, asks for a token or starts a drag names the serial of the event
it answers. tw remembers which serials it sent for the agent (`agent_serial()`;
a few dozen stretches of numbers, not each):

- *a menu* does not get the seat. wlroots has given it by the time tw hears of
  it, and `handle_grab_begin()` takes it back. What the grab would have done, close
  the menu at a click elsewhere, tw does itself (`agent_menus_close()`);
- *a copy* goes to the agent and never to the seat (`agent_clip.c`). The program
  is told that it owns the selection, as it does, and is offered the user's again
  as soon as they type or click in it. What the user has on the clipboard is
  never offered to a program while the agent works in it: it sees its own copy, or
  nothing. Any input but the wheel may paste, so the program is offered the agent's
  before each. What the user copies elsewhere meanwhile wlroots tells the program
  with the keyboard, and `lent_again()` offers it the agent's right after;
- *a drag and drop* is refused, as it takes the mouse;
- *a token* for the focus gives none. One of the user's, from another program, gives it
  to any window, also one that counted as the agent's until then;
- *a new window* names no serial. It is the agent's if the program was sent input
  in the last ten seconds and the user has not pressed Return, a shortcut or a
  button in that program since; or if it belongs to a program `start` began, told by a word in
  its environment that its children inherit. It opens beside the agent's window with
  no focus, and on the left of it if the user is to the right: nothing they see moves.

**At rest** (`agent_look.c`). tw sees every commit, so it knows when a window
stopped drawing better than any fixed wait. A part of at most 96 pixels that is drawn
for the second time in a row is a caret or a spinner and does not count. A window nobody
sees gets no frame callbacks, and would never finish what it draws: while it is held a
timer gives it some when it asks for them, up to 60 a second for three seconds after the
agent's input and ten a second after that. It is not for requests alone: Firefox's
add-on works in a page without one. A window that draws nothing asks for none, and no
timer runs.

**Pictures** are drawn by the renderer from the window's surfaces and menus into a
buffer of their own, wherever the window is, and read into the client's memory. They
are for a model that reads small letters. What is made smaller is drawn large and
halved, so every pixel is the mean of those it stands for. 640x720 take 1 to 4 ms
with the software renderer.

**Picking** starts with a frame over the part a click would take (two fifths of the window on each axis).
The first corner stays in the window where the press landed. Dragging at least three pixels on both axes
frames a rectangle clipped to that window. The overlay hides for hit testing and goes away before capture.
On release tw-agent gets either a point for element lookup or the rectangle for a single crop.
Escape and a non-left press cancel the pick.

**What the user sees** is an outline, marks and a second pointer. They are buffers in the
scene that say they are not there when the mouse asks (rectangles cannot). No picture of
a window has them, being drawn from its surfaces. While somebody records or
photographs the screen they are switched off, and half a second later on again.

Pointing borrows an existing hold without extending it. A window held
just for a pick loses its outline as soon as the last capture finishes,
even if the picture stays in the draft. Work begun meanwhile keeps its hold.

**What the user shows** (`agent_note.c`). A key or click of theirs is told to the agent only by
`say()`, and that asks `noting`, which is set where the frame is drawn and cleared where it is taken
away. The hooks sit in `agent_user_key()` and `agent_user_button()`, behind everything that a
shortcut of tw's or the lock takes. The frame is four rectangles a screen, above all but the lock
screen, and one timer runs, for the end.

**Waiting** (`agent_wait()`). A window watched only for closure needs no
rest timer. For a rest watch the helper sends the shortest quiet interval
and updates it only when that changes. A drawing moves the deadline, which
the timer checks when it fires. Locking disarms it and unlocking starts a
fresh interval. The helper keeps watched windows held without an outline.
Reading their geometry or taking pictures leaves them that way. After an
input, mark or settle, `quiet` hides the outline again without restarting
the countdown. One request clears all marks. If a request keeps a window
held past expiry, its completion wakes the loop to reconsider it.

`wait_user` and `still` both wait for the user's turn to end without typing
or lending the clipboard. Only `still` establishes a new baseline for
`only_if_still`. The lock state comes from tw at bind, lock and unlock.

Locking or pressing Mod+Shift+A ends input at once. tw releases the button
and answers pending input with `locked` or `stopped`. Only unlocking lifts
the lock. Only `resume` lifts a stop. tw enforces both itself.

**What it costs.** Nothing without Mod+A but the code (about 85 kB) and a pointer in each
window. With it some 270 kB, most of it the connection's buffers, and no wakeup while
nobody asks for anything (`tests/agent.sh` holds it to that). A click wakes tw twice.

Known, and left: what the agent copied is gone from the program once the user has worked
in it (tw-agent has it, and can `paste` it). When the agent selects text in Firefox,
Firefox itself drops what the user has selected in another of its windows, and the middle
button pastes nothing until they select again; their clipboard stays. A program that takes
more than half a second for a copy or a window of the user's may still have it taken for
the agent's. A window that a program opens by itself in the
ten seconds after the agent's input opens without focus. If `tw-agent` dies while
its program runs, the program has to be started again to have one.

## On battery

`power.c` does three things, all off one event source. What that costs on a
machine with a battery: 20 kB, and a socket that wakes tw each time a
battery or charger announces itself, which they do with nothing changed
(every 35 to 110 s on the G533ZW), to read a handful of small files. These
are the one wakeup an idle tw has, and they come from the kernel, not from
tw. On a machine without a battery, nothing.

**Knowing.** `server->on_battery` follows the kernel's own rule
(`power_supply_is_system_supplied()`): the machine has a battery, and no
supply that is not a battery is online (any `online` value but 0: a USB-C
port reads 2 while it charges at a programmable voltage). Supplies of scope `Device` belong to
a mouse or a phone and are skipped. Changes arrive through a libudev monitor
on the `power_supply` subsystem (wlroots links libudev anyway). tw does not
read what an announcement says, beyond its scope: one from a `Device` (a
wireless mouse reporting its own battery) is dropped unread. For any other
it reads `/sys/class/power_supply` again and acts only if the answer
changed, since most announcements change nothing.

A machine without a battery opens no monitor and runs no command. Neither
does a tw that is not what runs the machine, one inside another session or
on the headless backend (`server->session` is NULL): it would set the power
profile a second time, next to the session that does. The tests switch it
on all the same by pointing `TW_SYS` at a made-up machine; tw then does not
listen to the kernel, whose announcements are about the real machine (a
test that heard the real battery once warned of the made-up one).

**Slower outputs.** On battery every output runs in the slowest mode of its
preferred size that is not below `battery_refresh_hz` (60), because a
program that animates draws as often as the output refreshes. Rates count
in whole Hz, so a 60 Hz monitor is not switched to the 59.94 Hz mode it
also lists: that would blink the screen for no saving
(`tw_refresh_saves()`).
`output_mode()` is the one place that says which mode an output should be
in; a new output, an output coming back on and a change of power supply all
ask it. wlroots refuses a mode for an output that is off, so
`outputs_update_mode()` skips those and `output_set_power()` sets the mode
as it turns one on. If the output refuses it, it gets its preferred mode,
then its old one, then the first of its modes it takes:
a dock, a hub or a cable may not carry the preferred mode, and a monitor
just plugged in has no old one. A dark screen is the one failure this must
not have. Programs that set the screens are told the mode the battery's one
stands in for (`outputs_publish()`): a program hands back the mode it was
told with everything it applies, and the slow one would then be the choice,
on mains too.

**Fewer frames.** A screen's self-refresh (PSR) starts only once the
picture has stood still for about 100 ms (six frames at 60 Hz). A program
that changes it a few times a second, such as Claude Code's status line,
keeps the display engine and its link awake throughout: on the G533ZW, ten
updates a second cost 1.7 W and two cost 0.2 W
([g533zw.md](g533zw.md#the-screen-and-what-a-frame-costs)). So on battery,
once nobody has touched anything for `battery_idle_after_seconds` (5),
`handle_frame()` shows at most `battery_idle_fps` (2) frames a second per
output. A frame that comes too soon is held back with its frame-done
events, so a client that waits for those (most do) simply draws less
often, and a one-shot timer per output (`frame_timer`) shows it when its
turn comes. Input releases held frames at once (`outputs_release_frames()`
from `idle_activity()`), so typing and scrolling never see the cap. It is
off while a visible window inhibits idling (players do while playing, and
SDL and Godot games by default), while a surface on the output says it shows
a video or a game (content-type-v1, which browsers and players set;
`output_plays()` looks only when the cap would otherwise hold a frame), while
any window on the output's workspace is fullscreen, while a program holds the pointer (`active_constraint`), while
the session is locked (the curtain must show at once), and during a scroll
animation. Nothing is held when nothing changes, so an idle desktop still
wakes no one.

**The power profile.** `battery_command` runs when the cable is pulled,
`mains_command` when it is back, and one of the two at startup. They are
`tw-power saver` and `tw-power balanced`; see
[Power profiles](#power-profiles-tw-power). One runs at a time, as a child
tw watches through a pidfd for as long as it runs: a cable that moves twice
at once (a loose plug, a USB-C charger agreeing on its power) would
otherwise start two that race to the root helper, and the one that holds
could be the one for the state that went. When it exits and the state has
changed since, tw runs the command for the state now.

**A low battery.** There is no bar, so nothing shows the charge. With each
announcement `handle_change()` reads the supplies (the fullest battery's
`capacity` among them) and asks `tw_power_look()` in `layout.c` what is
due: going on battery or off it, and on battery,
`battery_warn_command` once at `battery_warn_percent`, again only after the
cable has been in. tw does not suspend a laptop on a low battery either
([Sleep](#screen-off-and-lock)); the firmware turns it off when the
battery is empty. tw does not look at the
charge as it starts, because a notification sent before `tw-session` has
told D-Bus where the session is would start the notification service
without a display; the battery's next announcement comes soon enough.

## The lock screen: tw-lock

`tw-lock` is tw's lock client, in `apps/lock/`. It speaks
ext-session-lock-v1 as any lock client would, so tw's half is the one
[Lock](#screen-off-and-lock) describes; it works under another compositor
that implements the protocol too.

It covers every screen with a black picture and draws one box in the middle
of each, with `draw.c` as the other apps draw. The box holds a picture of an
animal made of dots, and nothing else: no text. The animal fills in as
characters are typed, a share of its dots for each, a line of dots at a time
from the top, all of it at the length of the password, and goes back as
they are erased. tw-lock cannot know that length (PAM answers yes or no, and
the password is a hash in `/etc/shadow`), so it learns it: after a password
unlocks the session it keeps the number of its characters, and that is the
length at the next lock. The file is `$XDG_STATE_HOME/tw-lock`, else
`~/.local/state/tw-lock`, mode 0600, holds that number and nothing else, and
is written only when it changes. Until there is one, and if it holds nonsense,
`animal_keys` (`config.h`) is used; a new password is learned at its first
unlock. What it gives away, the length, the animal already shows to anyone
looking at the screen as it fills in. It is one of the animals in
`apps/lock/animals.h`, picked at random as tw-lock starts and again after a
wrong password, which is how a refused password shows: the animal is gone and
another stands empty. None comes round again before all the others have been
shown (a pick from the ones not shown yet, so that with 89 of them a run of
locks shows no repeat): which have been is a bit for each in
`$XDG_STATE_HOME/tw-lock-seen` (hexadecimal bytes), kept in the same way as the length below. There is no "checking", no "wrong password" and no Caps
Lock warning.

The animals are braille characters in the source (two dots by four a cell, so
an editor with a braille font shows the picture), made from Noto Color Emoji.
tw-lock reads the bits and fills a square for each dot, so it needs no font
for them, and none is opened: the lock screen draws no text at all. Like the
dots they replaced, they show only how many characters there are, and the
picture is redrawn only by a key, never by a timer. There is no blur, clock
or animation, and the pointer is told to show no cursor.

The check is PAM's: `pam_service` in `apps/lock/config.h` names the file in
`/etc/pam.d` to use, and that is `login`, the one a console login uses
(swaylock's own file only included it). So the password rules, the failure
count and the keyring handover are the machine's, not tw's. It runs in a
child of its own, one child per attempt, which writes PAM's answer to a
pipe and exits; a child that dies without writing one closes the pipe, which
is a check that failed. That is what keeps the box drawing and reading keys through
PAM's failure delay (`FAIL_DELAY` in `/etc/login.defs`, three seconds
here). **What is typed meanwhile is the next attempt**, Return and all, so
that a password typed again before the refusal is in is not half lost; the
box does not change for it until then, and Esc forgets it. A check with no
answer in 30 seconds (`check_seconds`: a network login with no network) is
ended, with what it started, and counts as refused. The password is not checked while it is empty, and both processes
wipe their copy once the answer is in; on success tw-lock sends
`unlock_and_destroy` and waits for the server to take it, as the protocol
asks before a client leaves. A password right before tw has said `locked`
(it says so only once every screen shows the curtain) waits for that: to
unlock sooner is a protocol error that would end the locker with the session
locked.

Nothing runs between keystrokes: no timer (the one that limits a check is
armed only during it), no repaint, no process but the locker. A key redraws each screen with a fresh picture. That picture is the
cost while locked: one buffer per screen as large as the screen at its
scale, and nothing else. A screen that appears while locked gets its lock
surface once the events that announced it are all handled, after the surfaces
of the screens that went are destroyed: a screen off and on again is the same
output to the compositor, which ends a locker that asks it for a second
surface.

What only a hand check can reach with the real PAM stack and real screens
is in [testing.md](testing.md#what-no-test-reaches).

## The launcher: tw-launch

`tw-launch` (`apps/launch/`) starts programs. tw runs it for Mod+D and
Mod+Space; it reads the desktop entries, shows a box in the middle of the
screen on the overlay layer, taking the keyboard, and is gone once it has
started something or Escape is pressed. Nothing of it runs in between. A
second one started while one is open ends that one and leaves, so the key
that opened it closes it: the first holds a lock on
`$XDG_RUNTIME_DIR/tw-launch.pid`, which has its pid in it.

**What it offers.** The launcher and Open With share the directory walk,
desktop entry reader and command expansion in `apps/common/desktop.c`.
They copy only the fields they keep. A link to a directory already on the
way down is skipped. Both look for the entries of `$XDG_DATA_HOME/applications` and then
of each `$XDG_DATA_DIRS`, subdirectories included (`kde/foo.desktop` is
`kde-foo.desktop`); the first of an ID wins, so a user's own entry with
`Hidden=true` hides the system's. Only applications with a name and a
command, and not those with `NoDisplay` or `Hidden`, those an `OnlyShowIn`
or `NotShowIn` keeps from `XDG_CURRENT_DESKTOP` (tw), or those whose
`TryExec` is not installed. Names are shown untranslated, without icons;
an entry's kind (`GenericName`) is shown dimmed after its name.

**Order.** What is typed matches a name, without regard to case: from its
start first, then from the start of a word in it, then anywhere in it; then
the kind and the keywords ("browser" finds Firefox); then the name's
characters in that order. Among equal matches the one started most often
comes first, then by name: `$XDG_CACHE_HOME/tw-launch` keeps a count per
entry ID, written anew once a program has started (writing waits for the
disk, and the program does not), and an entry no longer installed drops out of
it.

The ID table is temporary, freed after reading the usage counts. The
launcher sorts the visible entries by usage and name once. Each change
of query groups them by score in that order, or in input order for
`--dmenu`. Extending the query skips entries that already failed.

**Starting.** The `Exec` line is split as the specification says (double
quotes, their four escapes), the field codes for files, URLs and the icon
go, `%c` and `%k` become the name and the entry's file. A terminal program
(`Terminal=true`) is started through `terminal` in its `config.h`, `tw-term` as
Mod+T has it. One whose entry asks for the discrete GPU
(`PrefersNonDefaultGPU`, `X-KDE-RunOnDiscreteGpu`) is started through
`tw-gpu run`, or as it is where that is not installed: the launcher knows
the entry, so it needs none of `tw-gpu launch`'s looking up. The program
starts in a session of its own with an activation token made from the key
or click that picked it (`XDG_ACTIVATION_TOKEN`), so a program that
hands the start to one already running can bring its window forward.

**`--dmenu`** reads lines from stdin instead, keeps their order, and
prints the one picked (or, with nothing matching, what was typed); Escape
prints nothing and exits 1. `data/tw-portal-wlr.conf`, installed as
`/etc/xdg/xdg-desktop-portal-wlr/tw`, makes it the screen-sharing portal's
chooser, which lists the screens and the windows that way (**Recording a
window**). It is the one file tw installs outside its prefix: the portal
reads nothing else.

**Drawing** is `tw-notify`'s (`apps/common/draw.c`): a picture in shared
memory at the screen's own scale, text through fontconfig and FreeType.
The apps share the same drawing code. Within an app up to 128 small glyph
masks are kept across redraws, keyed by character, font and pixel size.
They are allocated on use, at most 512 bytes of coverage each, and
released at font shutdown. Large glyphs are drawn straight from FreeType.
`apps/common/surface.c` is what every app's surface is made of: the globals it
needs, its scale (fractional scale and a viewport), the picture handed over
and the one before it destroyed. During playback a window keeps one
mapped frame for reuse after `wl_buffer.release`. If it is still busy, the
window draws a one-shot picture as usual. Pausing, suspension, resizing
and closing drop the mapping. At 1920 by 1080 it covers about 7.9 MiB,
shared with the compositor. A surface is never destroyed while the
compositor's events are being handled: libwayland (1.26) loses a reference to
one destroyed while an event naming it waits in the queue, so a screen going,
which brings both at once, is acted on after the dispatch. The
box itself is `apps/common/box.c`, which `tw-monitors` and `tw-control` show
too. The box is the same size whatever matches, so it is configured once and
never resized; each key draws one new picture.

**Programs** are looked for and started by `apps/common/proc.c`. One that is
to outlive the app is started in a session of its own, with nothing of the
app's: SIGPIPE back to what programs expect (`tw-view` ignores it, and a
program inherits that), no file left open, and no zombie. The app learns
whether it started at all. One whose answer is wanted runs beside the app,
which goes on: a few at a time and the rest waiting, each with a time limit
after which it and what it started are ended, so that nothing that hangs
takes the app with it (nor does one that cannot be ended, reading a drive that
does not answer: it is told as overdue and forgotten). The app waits on one descriptor for all of them (an
epoll of a pidfd and a pipe each and one timer), which is silent while none
runs. `done` is only ever called from there, never from inside the call
that asked, also for a program that could not be started.

**Files** are written by `apps/common/file.c`. A file that is saved is written
to a new file beside it, put on the disk and renamed over it, so that it is
whole or as it was, never half written or empty after a power cut. A link is
followed and the file it names replaced, since settings are often kept in a
folder of their own and linked to; the file keeps its mode and, where that can
be given, its owner, and missing folders above a new one are made, the user's
alone. The new file's name is short whatever the old one's. A tree being
deleted is followed into no link and onto no other drive, and a folder in it
that may not be written to or read, as a Go module cache has them, is made so
first.

**Keys and the mouse** are the same code in every app that has them
(`apps/common/keys.c` and `seat.c`; `tw-notify`, with no keyboard, links only
the second, and no xkbcommon with it). Keys repeat by a timer the
compositor's repeat settings set, armed only while a key is held; a repeat
that came due while the app was busy (a slow command) is handed on once, not
made up for, or a key let go a second ago would go on working. Shift and the
other keys that do not repeat leave a repeating one alone. With Ctrl or Alt
held a letter is handed on in lower case, so that Caps Lock does not take a
shortcut away. Dead keys and the compose key put characters together from the
locale's table, read when the first such key is pressed and not before. A
wheel is counted in notches; a finger, which sends many small distances, is
added up and counted in the app's own steps. Down and across are told apart:
in `tw-files` a notch is a row of icons, three of the detailed list or a
column of the compact view, which runs across and so takes a tilted wheel or
a sideways swipe too, and the Open With list follows the wheel.

## The file manager: tw-files

`tw-files` (`apps/files/`) is a file manager laid out and behaving as the
owner's Thunar did, which is the reason it exists: the owner likes Thunar's
interface and not what it costs. Thunar here has no trash, no drives and no
thumbnails without `gvfs` and `tumbler`, and `tumblerd` alone stays at 55 MB
resident. `tw-files` does those itself, as plain files and programs, and has
no daemon: it runs while a window is open and does nothing between two
events (one `poll` with no timeout; the timers are one-shots).

With `--pick-folder` or `--pick-files`, Select Folder or Open Files
(Ctrl+Return) returns the selected paths on stdout, each terminated by NUL.
With no selection Select Folder returns the folder shown. Return enters a
folder as usual. Cancel, Escape or closing the window returns no paths.
A caller discards the result on a nonzero exit status.

**The parts.** `apps/common/win.c` is an ordinary xdg-shell toplevel the
compositor sizes, with its surface from `surface.c`, the clipboard, and keys
and the mouse from `keys.c` and `seat.c`. It shares connection setup, picture
allocation and teardown with `box.c` in `frontend.h`. Both use `watch.h`
for the display, key repeat, timer and descriptors the app watches. Each
handles its own close requests. What it has on the clipboard is
written to each program that asks as that one takes it, from the same `poll`
(four at once at most), so one that stops reading holds nothing up and one
that leaves is a write that fails (`SIGPIPE` is ignored; what is started gets
it back). A paste is waited for, and is had whole or not at all: its owner
may say nothing for a second, take three in all, and give 16 MiB. A drag from
another program that passes over the window is not taken: its offer is never
accepted, and is destroyed only as the drag leaves, as destroying it sooner
cancels the whole drag. `box.c` is a fixed overlay for one-line questions. `fs.c` reads a
folder and sorts it as Thunar does (folders first even when descending;
names without regard to case and with numbers as numbers; a link to nothing
shown as the link it is), and writes sizes ("1.5 KiB"), dates ("Yesterday
at 09:08") and paths; it knows nothing of Wayland, and
`tests/files_test.c` runs it alone. `ui.c` draws in logical pixels over the
picture of the moment: filled and rounded rectangles blended over what is
there, text that is cut with "…", wrapped, or cut at its start, and the
one-line text field the location bar and the type-ahead box use. `view.c`
is one view of a folder: icons, the detailed list and the compact list, the
zoom of each, the selection, the scrolling, the history for Back and
Forward, and the maths of where each entry is. `files.c` is the window: the
toolbar, the location bar, the side pane, the status bar, and what a key or
a click does.

**Asking the drives.** Whether any trash holds something, how much room the
folder shown has and whether the pinned folders are there can all wait for
ever on a drive whose server has gone. Each is asked by a process of its own
(`probe.c`: forked twice, so that nothing ever waits for it), which answers
through a pipe the window watches. Until it does, the trash looks as it
looked, the status bar leaves the free space out and every pinned folder is
shown; there is one open question about the trash at a time. Opening the trash
or a folder of such a drive still waits for it.

**The rubber band** begins at a place among the entries, not on the screen:
what scrolls away under it stays selected. Its other corner is the pointer,
kept to where entries show; held at or past an edge there, a one-shot timer
scrolls the view on, faster the further past, until it is at the end. If the
pointer is taken from the window with the button still down (another
workspace is shown), the drag is over.

**Fields.** The location bar, a name being renamed and the lines of the
dialogs and lists are one kind of field (`ui.c`): the arrows, Home and End,
with Ctrl a word at a time (also Backspace and Delete), Ctrl+A, C, X and V,
and a click, with Shift to select up to it, puts the caret there. What is
pasted is its first line. The viewer's find and replace bar takes the same
keys, but no click.

**Where one is.** A folder is shown by the name it was reached by, cleaned of
`.` and `..` (`path_clean()`) and not resolved: Up from a folder entered
through a link leads to where the link is. What must know that two names are
one folder (a paste into the folder copied from) compares device and inode.
A folder removed while shown gives way to the nearest one above that is
there, and Back and Forward pass over folders that cannot be shown any more.

**Reading a folder.** One no-follow metadata lookup suffices for a regular
entry. Only a link gets a second lookup, and a broken link keeps the first
result. Ordinary names share blocks freed with the folder. A reload builds
a temporary hash table of the previous entries and checks full keys on
collisions. The trash uses the stored name and trash root together.
The search bar scores the full path only when its last component fails.
It makes copies only for candidates that can enter the result list.
A bulk job decodes complete lines in place. Only the incomplete tail
moves, once per batch. The parent alone keeps the undo steps.

**Idle.** Nothing is polled. A folder is watched with one inotify descriptor
on the folder shown; a burst of changes is one reload 150 ms after the first
(`reload_ms`). Each reload puts the watch on whatever has the folder's name
now, so one removed and made again goes on being watched. A reload is a merge
(`folder_merge()`): an entry that was there
before, by its name, or in the trash by what it is stored as, keeps its id,
whether it is selected and, if its file is as it was, its thumbnail and type;
whatever points at an entry (the cursor, a name being edited, the last click,
Quick Look's list) holds the id and finds it again however the order changed.
A name being edited whose file went is let be, and a cursor whose entry went
stays where it was, on what took its place. The place scrolled to is kept. The
window draws only when something changed: the pointer moving to another
entry, a key, a change in the folder. Only the entries in view are worked
out. The Size column counts a folder's entries only if the column and row
are visible. The status line can ask for the same count. Both use the
entry's real path, including in the trash. A failed count, like a successful
one, lasts until the next folder read.

**Layout.** Everything is in logical pixels, from `config.h`: the toolbar,
which is the location bar alone (no Back, Forward, Up or Home buttons, no
pencil: their keys stay, and so do the mouse's back and forward buttons), the
side pane 145 px wide that a drag on its edge resizes, the view, the status
bar. **A click anywhere on the bar starts the search for a folder** (below),
and typing `/` or `~` in the view does too; the path is shown on the bar as
a label and is not clickable. **The side pane collapses**: dragged under
`side_collapse` (60 px) it becomes a rail `side_rail_width` (44 px) wide with
the icons alone, headings as thin lines, and the name of the one under the
pointer in a small tooltip beside it (drawn from the pointer's position, so
nothing is timed); dragged out again it is as wide as the pointer. Icons are
laid out in as many columns as fit, and the room left over is shared out
between the cells, so the grid fills the window evenly instead of leaving a
bare strip on its right. Typing letters in the view looks for a name
(Thunar's type-ahead), cleared by a timer 1.5 s after the last letter. The
detailed list drops its Type column below 620 px and its Size column below
420, so the name keeps room.

**Keys like tw's.** Alt+I, J, K, L are Up, Left, Down, Right, as Mod+I J K L
are tw's directions (Mod itself never reaches a program: tw takes it); Ctrl
goes with them as with the arrows. With Shift they are what Mod+Shift is in
tw, a step to another place: J and L are Back and Forward, I is the parent
folder, K enters the folder or opens the file. It is one function
(`direction_keys()`) in front of every key, so it works in the location bar,
the menus and Quick Look (Alt+J and L flip through the pictures) as the
arrows do. Plain letters stay the type-ahead.

**Searching for files** (Ctrl+S). The bar becomes a search for files below the
folder shown: an index of what is there (not hidden, eight levels, 60 000
entries, 80 ms at most, nearest first, made when Ctrl+S is pressed and let go
of when the bar shuts) is matched fuzzily by name and by path, and the list
shows the best ten with the path below the folder and the letters that
matched. Return goes to the folder of the one chosen with it selected, or into
it if it is a folder. A very large tree is searched as far as the 80 ms
reached.

**Finding a folder** (`jump.c`, `common/fuzzy.c`). While the location bar is
a text field it offers up to ten folders for what is typed, in a list under
it, best first, with the letters that matched in the accent colour. A name
with no slash (`dpr`, `tax 24`) is looked for in an index of the folders
below the home folder (four levels, no hidden ones, no links, no
`node_modules`, at most 20 000 and at most 40 ms of looking, nearest first)
and below the folder shown if that is elsewhere; the folders pinned or been to
count for more, a name matched in its last part counts for more than one
matched across the path (`devtw` finds `dev/tw`), and shallow beats deep. A
path being typed (`~/dev/t`, `/etc/sy`, `../b`) is taken as far as its last
slash and the last part is matched against the folders in it, fuzzily, with
the ones it begins like first, hidden ones only when it begins with a dot.
Up, Down and the pointer choose, Tab takes the choice (or the best) into the
field with a slash to go on from, and Return goes to the choice; with none, to
what is typed if it is a folder, else to the best offered. The fuzzy score
(`fuzzy_score`: letters in order, a run, the start of a name or of a word
after a separator or a capital score; a long gap and a long name cost a
little) is also what the Open With panel filters by. **The index is made when
the bar opens and let go of when it shuts**: nothing is kept, polled or
watched while the bar is not there.

**Pinned folders** (`bookmarks.c`). The side pane's own entries are the home
folder, the folders of `places` in `config.h`, Trash and the file system. The
rest are `~/.config/gtk-3.0/bookmarks`, the file Thunar and every GTK file
chooser share, so what is pinned in one is pinned in all. Ctrl+D pins the
folder shown or lets it go; the menu of a folder (or of the empty space) has
Add to Sidebar and Remove from Sidebar; a right click on a pinned entry offers
Open, Open in New Tab and Window, Rename (a label after the path, as GTK
writes it) and Remove, a middle click opens it in a tab. The file is written
whole (`file.c`); lines that are not local folders
(a network address) are kept as they were, and one that could not be read
whole is not written. A pinned folder that is gone is
not shown and not forgotten.

**Open With** (`apps.c`). The menu of what is selected has Open With: the
programs for the type of the first file, then Other Application, which opens
a panel with a line to type in and every program, filtered fuzzily
(`picker_*` in `popup.c`). The programs are the desktop entries under
`XDG_DATA_HOME` and `XDG_DATA_DIRS` (not hidden, for this desktop, `TryExec`
there), read when the menu is opened and let go of at once. As in the
launcher, a hidden entry still masks later entries with the same ID.
The default is
first, as the `mimeapps.list` files give it (the user's, then the system's,
those named for the desktop before the others), then the entries that name
the type, then those that name a type it is a kind of, that type's default
first among them. The `Exec` line is read as the Desktop Entry Specification
says (quotes, `%f %F %u %U %c %k`; the rest dropped), run without a shell;
one that takes a single file is run once for each; `Terminal=true` goes
after `terminal_command` in `config.h`. Double click still goes to
`xdg-open`, unless no program at all is listed for the type: then that is
said and the panel opened, since `xdg-open` would fail with nothing to show
for it. **Make it the default:** the panel has a box under the list (Tab or
a click ticks it) that, when the program is picked, makes it the one for the
file's type: the line `type=id;` of `[Default Applications]` in
`~/.config/mimeapps.list` is put in place of the one there, the rest of the
file left as it was (written whole, `file.c`). That is the file `xdg-open`,
browsers and other file managers read, so it holds everywhere, and the next
Open With menu lists the program first.

**Icons** (`icons.c`, `mime.c`, `look.c`). An entry's type is from
shared-mime-info (the user's `~/.local/share/mime` and the system's, **added together**: a user's database that `update-mime-database` made empty must not hide the system's, which it once did, leaving every file `application/octet-stream` and so with no thumbnail): the name's glob patterns (the heaviest
that matches, then the longest; `*.tar.gz` before `*.gz`, `*.md` before the light `readme*`; one that minds case is not also taken from the line that lists it again without the flag, or `*.C` would have every `.c` file; one name hardcoded, `*.cppm`, a C++ module interface, as `text/x-c++src`, which no glob gives yet), and for a name no
pattern knows the first 4 KiB (ELF, `#!`, the common picture formats, text).
The icon is the first name the theme has of: a particular one for the user's
own folders (`user-dirs.dirs`: `folder-documents`, `folder-download`), the
`icons` file's for the type, the type's own name (`image-png`), those of the
types it is a kind of, the generic one (`image-x-generic`). The theme is the
one in `~/.config/gtk-3.0/settings.ini` (`gtk-icon-theme-name`), else
`icon_theme_fallback` in `config.h`; it is read as the Icon Theme
Specification says: `index.theme`, the directory whose size is nearest,
`Inherits`, then hicolor. A PNG is read as it is. **An SVG is drawn by
`rsvg-convert`**, a program of librsvg run in the background once for each
icon and size, into a cache of PNGs
(`~/.cache/tw-files/icons/<md5 of the file and size>.png`, drawn again when
the SVG is newer; one that could not be drawn is not tried again, whether or
not that could be saved there) that every later start reads: no SVG code is in `tw-files`
and a pending icon waits for the drawing to finish before looking in the
cache again. This is not the vendored nanosvg the plan named:
Breeze's icons use `<use>` and CSS (`.ColorScheme-Text`, `currentColor`),
which nanosvg does not read, so its folders would come out black and its
pages without a body, and librsvg is already installed. Without
`rsvg-convert` an SVG icon is not shown and a stand-in is drawn instead. The
folder and the page, drawn as rounded rectangles, are those stand-ins too,
for the first moments of a folder before its icons are drawn.

**Thumbnails** (`thumbs.c`) are the freedesktop Thumbnail Managing Standard,
so the cache is Thunar's and tumbler's: `~/.cache/thumbnails/<class>/<md5 of
the file's URI>.png`, with the URI written as GLib writes it (what a path may
hold stays as it is), the class `normal` (128), `large` (256), `x-large` or
`xx-large` by the size of the box asked for; good while its `Thumb::MTime`
and `Thumb::Size` say the file is as it was. A miss is made by the program of
the `.thumbnailer` file for the type (`$XDG_DATA_HOME` and each
`$XDG_DATA_DIRS`' `thumbnailers/`, `TryExec` checked, `%i %u %o %s` filled
in), into a temporary name beside it; the picture it made is read and
written again with `Thumb::URI`, `Thumb::MTime`, `Thumb::Size` and
`Thumb::Mimetype` added, which most thumbnailers do not write, and renamed
into place. One that fails (or takes over 30 s) leaves a mark in
`fail/tw-files/`, so it is not run again for that file; where the mark cannot
be saved either (a full disk, a cache that is not writable) none is started
until the folder is left, or each redraw would start it again. A file in the
thumbnail cache gets no thumbnail, as the standard says: each would be a new
file that needs one, without end. They run three at a
time (**Programs**, above), only for the entries drawn. An entry holds
its thumbnail, scaled to the box, until it is more than a screen from
view. A screenful either side of the window is asked for ahead too
(`look_prefetch()`: only the missing ones are started, the cached are not
read), so that thumbnails are there by the time they are scrolled to; not
the whole folder. Another folder or tab shown lets go of those not yet
started, so its own do not wait behind them; one turned away because 256
wait already is asked for again as others finish. Nothing runs when nothing
is being made.

**Tabs.** A tab is a `struct view` of its own (its folder, history, zoom,
sort, selection, scroll), so each is a whole view and the one shown is
`view` in `files.c`/`actions.c`. The bar appears under the toolbar, beside the
side pane, only while there are two or more: the title is the folder's name,
a close mark on each, a plus after the last. Ctrl+T opens one on the folder
shown, with its settings; Ctrl+W closes the tab (the window with the last);
Ctrl+PageUp/PageDown and Ctrl+Tab/Ctrl+Shift+Tab move between them;
Ctrl+Shift+P and a middle click open a folder in a tab behind, Ctrl+Shift+O
in a window of its own (another `tw-files`). A tab behind holds no pictures
(`look_release()`) and is read again when it is shown; only the one shown is
watched. Split view (F3) is not done yet.

Ordinary menu items carry the same action as their key binding. The menu
handles its own targets, including Paste Into Folder and Open With. Open
also checks that the selection still exists before acting on it.

**Custom actions and Properties.** Thunar's `uca.xml` is `custom_actions` in
`apps/files/config.h`: a name, a command run by `/bin/sh` with `%f` (the one
file or folder, or the folder shown when nothing is selected), `%F`, `%n` and
`%d` filled in and quoted, and which selections it is offered for. The one
the owner had, "Open Terminal Here", runs `tw-term` in the
folder, and has Alt+T: an action with a key runs on it for the folder shown,
whatever is selected. Alt+Return (or Properties in the menus) shows a dialog: kind,
location, size (a folder's item count), modified and accessed times,
permissions as text and octal, owner and group, a link's target, a folder's
free space; for several items their number and the size of the files. It is
read-only for now: permissions are not edited from it.

**Cost.** Measured headless with the release build on a folder of 1040 files
(40 of them pictures, thumbnails made by glycin and the icons drawn by
`rsvg-convert` as it went): 12.6 MB resident, of which 2.6 MB is its own and
the rest the shared libraries (FreeType, fontconfig, libpng); 13.2 MB after
scrolling through the whole folder in the icon view; no wakeups at all over
5 s when idle. Thunar was 52.9 MB with `tumblerd` at 55 MB beside it
([g533zw.md](g533zw.md)).

**The trash** (`trash.c`) is the freedesktop.org Trash specification 1.0 and
nothing else, so that what `tw-files` trashes is found by Thunar and
`gio trash` and the other way round, with no `gvfs`. The home trash is
`$XDG_DATA_HOME/Trash` (`files/`, `info/`); a file on another filesystem goes
to that filesystem's own, `$topdir/.Trash/$uid` where an administrator made
`.Trash` right (a folder, not a link, sticky) and `$topdir/.Trash-$uid`
otherwise, found as the highest folder on the file's device. Such a trash,
which others may have made first, counts only if it and its `files/` and
`info/` are folders of the user's own and not links: emptying through a link
would empty what it points to. Nothing is ever
copied between filesystems: where no trash can be made, trashing fails with
`EXDEV` and the window says Shift+Delete deletes it for good. The name is
taken by creating `info/<name>.trashinfo` with `O_EXCL` before anything
moves, so two programs trashing a "notes" at once cannot both have it
(`name`, `name.2`, ...); the `Path=` in it is percent-encoded, absolute in
the home trash and from the topdir in the others, and `DeletionDate=` is
local time. Restoring makes the folders above the place again and never
replaces. `directorysizes` is not kept (it is a cache other programs
rebuild) and is removed when the trash is emptied. Emptying removes an info
file only once its file is gone: what could not be removed stays listed. The
Trash place in the
side pane is a view of every trash there is (`TRASH_PATH`, `trash://`): the
home one and, from `/proc/self/mountinfo`, those of the mounted
filesystems, each thing named as it was and dated as it was trashed; Restore,
Delete and Empty Trash (which asks, with Cancel first) are in its menu. It
is watched through the home trash's `info/` folder. `$TW_MOUNTINFO` names
another file to read in place of `/proc/self/mountinfo`, as tw's `$TW_SYS`
does for `/sys`: the tests give an empty one, so emptying a trash in a test
cannot reach a trash on the machine's own drives.

**Jobs** (`ops.c`). Copying, moving, trashing, deleting, linking, making,
restoring: a job is a list of steps run one after another in a forked child,
so nothing a big copy does stops the window, and there are no threads. The
child tells the window what it did on a pipe (progress at most every 100 ms,
each step done, errors) and asks when a name is taken (Skip, Skip All, Keep
Both, Replace, Replace All, Cancel) and waits for the answer; SIGTERM
cancels. Each message is one line. The child escapes the three fields into
one buffer and the window splits the line before decoding them in place.
One job runs at a time, the others wait their turn (eight at most),
each started with an owner of its own that comes back with it: what the card
calls it, and whether it was an action, an Undo or a Redo. The card says how
many wait; its Cancel and Escape end the one running and the next goes on
(while the location bar or a name being typed is there, Escape ends that).
Closing the window while any is left asks first (Keep Open, Stop and Close),
and the window closes by itself if the work ends while it asks. A question
that comes while another is on the screen goes over it, and the other is
back once it is answered; questions take the keys and clicks before Quick
Look does. The child ignores `SIGPIPE`, so that a window that has gone is a
failed write and a half-copied file is still taken away. With
`$TW_FILES_JOB_GATE` naming a file, a job's work waits until it is there:
the tests hold jobs with it.
A file is copied to a temporary name beside the target and renamed over it,
so a copy cut short leaves nothing and a replaced file is replaced only by a
whole one. Where nothing was there to ask about, a name that another program
has taken meanwhile is not taken over (`RENAME_NOREPLACE`, and a look first
on a filesystem without it): the job says so and the source stays. Where the
filesystem can share the blocks (`FICLONE`) no bytes move, else
`copy_file_range`. A name too long to add to gives way, in the temporary
name, a "(copy 1)" and the trash. Mode and times come across; a folder merged
into another asks about each name in it unless Replace All was chosen.
**A folder is never removed to make room**: a file or a link that meets one
is refused (`EISDIR`, Keep Both still works), whatever was answered, as `cp`
does. A folder is never copied into itself, nor replaced by something inside
it, which would go with it, nor takes the place of a file it holds, and a
link never takes the place of what it leads to, which would leave it leading
to itself; all are told by device and inode, so a link on the way changes
nothing. A move is a `rename`; across filesystems, and onto a folder that is
there, it is a copy and then a delete of what was copied, by a list made as
it is copied (about 150 bytes a file, in the child, until it is done): **what
was skipped stays where it was**, with the folders that hold it, and so does
what came or was written to meanwhile, such as a download still going on,
which is said. A file is copied to its end and not to the size it had, as it
may be growing, and what is in `/proc` says 0. A copy of another user's
program does not keep what has it run as its owner. A folder whose
listing fails half way is an error and not its end, so that move deletes
nothing. The copy is written out to its drive (`syncfs`) before anything is
deleted; the card says so, and where it fails the original stays.
Deleting (`file_remove_tree()`) goes by descriptors and not by paths, so that
a folder exchanged for a link meanwhile leads nowhere else, and Cancel stops
it between two files: what is gone by then is gone.

**Undo** (Ctrl+Z, Ctrl+Shift+Z, ten deep). Each step the child did is told
back as it was done, and what undoes it is made from that: a copy or a link
by *trashing* what was made, a move by moving back, a trashing by restoring,
a new folder by `rmdir` (which fails if something was put in it, and which
undoing again makes anew), a restoring by trashing again. Nothing undo does loses anything, which is why a
copy is not undone by deleting; a replacement and a permanent delete are not
recorded, since what they overwrote cannot be had back. Undoing makes the
steps for redoing, the other way round.

**Menus and dialogs** (`popup.c`) are drawn into the window's own picture, as
overlays that take the keys and the mouse, and not as xdg popups or separate
windows: one surface and nothing else to size, place or free, and a menu is
kept inside the window. A menu acts on what was selected when it opened: a
job that ends under it, or under a dialog or a name being edited, does not
select what it made, and an entry that has gone takes nothing in its place.
A menu has at most two levels (Arrange Items opens
one) and keys: arrows, Return, Escape. A dialog has a title, wrapped text,
an optional field and up to six buttons, with Escape and Return picking one.
Rename is in the view, over the name, with the part before the extension
selected (not for a folder); Return makes it a move, so it can be undone.
**Clipboard**: copying offers `x-special/gnome-copied-files` (`copy` or `cut`
and the URIs), `text/uri-list` and the plain paths, so cut and paste work
with Thunar and browsers; a paste reads the first of those it finds. A cut
is emptied from the clipboard once pasted, as Thunar does. Pasting in the
folder a thing came from copies it as `name (copy 1)`.

**Keys** are `bindings` in `apps/files/config.h`, the table from the owner's
`~/.config/Thunar/accels.scm`; a key matches only with exactly its modifiers
held. The mouse back and forward buttons go back and forward.

## The viewer: tw-view

`tw-view` (`apps/view/`) shows a file: the one given and the others in its
folder, which the arrow keys go through. Text with colours, pictures, video and
3D meshes and DXF drawings are done; STEP is staged in the plan the
owner approved, one renderer at a time. It runs only while it is looked at.

In the editor, the line starts after the last change share one byte
offset. Moving the edit to another line adjusts only the line starts
crossed. Repeated typing on the same line changes one offset. LF saves
write the two spans on either side of the gap directly. CR LF saves
expand line breaks a block at a time. Exact searches check the two spans
and the matches that could cross the gap.

Upright pictures reuse horizontal sampling weights for the duration of
one redraw. An aligned pixel at unit scale needs just one sample. Mesh
lighting happens after culling and viewport rejection.

On Markdown pages, selecting text and placing the editing caret share
the search for the nearest word. Within it, a single pass adds character
advances up to the pointer, as in a text field. No widths are kept between
clicks.

**One viewer, two ways of being shown.** `core.c` is the viewer: the list of
files, the one shown, a renderer for it (`struct renderer` in `core.h`:
`open`, `draw`, the keys, the mouse, `info` for the panel on `i`). It tries
video, pictures, models, drawings and audio in that order, then text with
its hex dump. Only the media player needs a MIME type to choose. For
`.ts` and `.mts` it checks the first 389 bytes for transport stream sync
bytes instead of relying on the name. `main.c` is the two front ends. `tw-view file`
has a window of its own (`apps/common/win.c`). `tw-view --embed=FD` has none:
tw-files started it for Quick Look (Space) over a `SOCK_SEQPACKET`
socketpair, and it draws into two pictures in shared memory (memfds, handed
over once as `SCM_RIGHTS` with their size) that tw-files copies over its
view area. A message is a datagram (`proto.h`): to the viewer the list of
files (a memfd of NUL-ended paths), the size, keys, the mouse, and "the
picture you gave is free again"; from it "this picture is ready", a title, a
cursor, "the file now shown is the Nth" (tw-files moves its selection), "I am
done", the text for the clipboard and a request for what it has (answered with
a memfd of it, as the viewer has no connection of its own to take it from),
and whether there are changes not saved; to the viewer, too, that its window
is being closed over them. "The Nth" counts in the list as it
was sent: tw-files keeps those entries' ids and finds each by it, since
either side's list may have changed since (a folder read again, a picture
deleted). Wayland cannot share a surface between processes, so this is
what embedded has to be; tw-view's memory (decoders, a text mapped into
memory) never joins tw-files, and it is gone when Quick Look is.

`proto.c` writes the list and reads it within the bounds of the file. It
also handles clipboard text in both directions. The receiver closes the
descriptors after handling the message. The socket and the viewer's file
readers share the descriptor handling in `rights.h`.

When the socket fills, each end keeps up to 64 messages in order and watches
for room to write only while something waits. A queued descriptor has its
own copy, closed when the message goes or the connection ends. Pointer
motion can be dropped. Consecutive resizes replace one another, and keys
and scrolling stop at 48 queued messages to leave room for buffer releases
and closing. The viewer waits for the queue to drain before drawing again.
Each new pair of pictures has a generation number. A late release of an old
picture cannot free the same slot in a newer pair.

The embedded loop uses the same descriptor watches as a window,
with its socket in place of the Wayland connection. Image, mesh and DXF
readers use `load.c` for whole files, each with its own size limit and room
for the terminators its parser needs.

**Frames.** The viewer draws only when something changed (a key, the mouse, a
timer) and only into a picture the file manager is not showing: the one on
show is the viewer's again when the next arrives, so there are two, no frame
is torn and none is copied twice. tw-files does not draw the view that the
picture covers. A button pressed over the viewer is its own until it is let
go: the motion and the release are sent wherever they are, and if the pointer
is taken away with it down (another workspace shown) a release is made for
it, as `tw-view` does in a window of its own, so that a drag in it ends. While
the window cannot be seen (another workspace, the screen off or locked: the
xdg `suspended` state) nothing is drawn, only what was never shown at all:
`win.c` sees to its own window, and tw-files tells the viewer inside it with
`VP_SUSPENDED`. A video plays on, each frame taken from mpv unrendered
(`MPV_RENDER_PARAM_SKIP_RENDERING`), as mpv waits for them and would fall
behind the sound; an animated picture's timer stops until it is drawn again.
With nothing to do both processes are in `poll` with no timeout.

**Text** (`text.c`, `textfind.c`: search and the work on a large file;
`highlight.c`; `text_parts.h` is what they and the editor share). The file is read as it is wanted, with
`pread`, **never mapped**: a mapped file that another program makes shorter
ends the viewer with SIGBUS at the next byte past its new end (a log being
rotated), and with `pread` that is a short read. A line is copied out when
it is drawn, and the index of where lines start is built a megabyte at a
time; searching reads in blocks that overlap by a needle's length so that a
match across two is found. At each key and each scroll (never on a timer, so
idle stays zero) the file's size, time and inode are compared with what was
read, and if they differ, or a read came up short, it is read again, in
the place the person was, with "The file changed: shown again" in the status
line. A line is
found only when it is scrolled to (the first 64 MB are split at once), so a
log of a gigabyte opens at once and Home and End still work. End, a line far
down and a search of such a file take a while, so they are **done a slice at
a time** (20 ms, then the viewer's one-shot timer): the window answers
between slices, says how far it is, and Esc, another key or the wheel gives
the work up. No thread and no child, and nothing is armed once it is done;
the colours of a line need what is open from the lines before it (a block
comment, a triple-quoted string), which is a state number kept for each line
as far as it has been needed. One tokenizer and a table of languages (C, C++,
Python, GDScript, Lua, Rust, Go, JavaScript and TypeScript, JSON, shell,
GLSL and Godot shaders, Meson, Make, CMake, CSS, HTML and XML, Markdown, diffs,
and settings files: TOML, YAML, INI, `.desktop`, `.tscn`), chosen by the name
and, failing that, a `#!` line; no grammar library. Files over 16 MB are not
coloured. A file with a NUL or mostly not UTF-8 is a hex dump. A pipe or a
device is not opened at all, and a `.ts` or `.mts` file is video only if it
begins as a transport stream does (they are TypeScript's names too). Keys:
arrows,
j/k, PageUp/Down, Home/End, g/G, `w` wraps (Markdown does by default), `l`
line numbers, `/` searches as it is typed (smart case; `n` and `N` go on),
Ctrl+G goes to a line, Shift with the arrows or the wheel scrolls sideways.
Ctrl+plus, Ctrl+minus and Ctrl with the wheel (a touchpad's scroll gathers into
steps) make the text bigger or smaller through 22 sizes from 6 to 64, Ctrl+0
sets it back (the plain +, - and 0 too when not editing); the size is the
lines', the numbers' and the caret's, stays for the next file, and is in the
status line when it is not the first.
The colours are VS Code's Monokai (`config.h`: the background `#272822`,
keywords, operators and preprocessor lines pink, types and built-ins cyan,
strings yellow, numbers and constants purple, called names green, comments
`#88846f`); an operator is its own class, drawn in pink where a language has
them as symbols.
The code is set on a grid of columns in the picture's own pixels (a column is
a fraction of a pixel wide), so a long comment does not drift.

**Editing text** (`e`; `textedit.c`, `textmd.c`: help with writing Markdown,
`common/buffer.c`). A small editor for the quick
change, in the same pane as the viewing: `e` (or a double click on the text)
reads the file again, as it is on disk now, into a **gap buffer**
(`buffer.c`: the bytes, an index of where the lines start, undo and redo, the
modified state, CR LF held as LF and written back as it was, and in a file
that mixes it with LF each CR LF still one break; no Wayland and
no drawing, `tests/buffer_test.c` runs it with 4000 random edits checked
against a string, so a text editor of its own would take it unchanged) and
the same drawing, colours and line numbers show it, with a caret (solid: a
blinking one would be a wakeup every half second), a selection and the line
the caret is on. **What it does:** typing, Backspace and Delete (with Ctrl by
the word), the arrows with Shift to select and Ctrl to go by the word, Home
(first the first character that is not a blank), End, Page Up and Down,
Ctrl+Home and End, Ctrl+A, Ctrl+C, X and V through the system clipboard,
Ctrl+Z and Ctrl+Shift+Z or Ctrl+Y (typing and Backspace in a row are one step,
a word at a time; a replacement, a paste, a Replace All and an indented block
are each one), Return keeping the indentation (and one level further after
`{ ( [ :` in code), Tab and Shift+Tab (a level in or out, on every line of a
selection; the file's own style, tabs or spaces and how many, is read from its
first lines), Ctrl+F to find (the match is selected; F3 and Shift+F3 go on),
Ctrl+H to replace every match, Ctrl+G to go to a line, the mouse (click, drag,
double click for a word, triple for a line, Shift to extend), Ctrl+S to save and
Esc to leave. `E` runs `editor_command` of `config.h` (a terminal editor)
on the file instead, for what this is too small for.

**Editing Markdown, on the page** (`mdlive.c`, `markdown.c`, `mdview.c`; Obsidian's
and Typora's "live preview"). A Markdown file is edited in the one view that
shows it: every block is the page except **the block the caret is in, which is
its text, as written**, in its place, with the marks (`#`, `**`, `[ ](  )`, the
list mark, `>`) dim and the words still bold, italic, linked or code, so that
the page does not jump into a different kind of picture and back. **Which
block** is a run of whole lines found from the text alone (`md_region()`: a
paragraph, a heading, one list item with its continuation lines, a quote's
lines, a fenced code block from fence to fence, a table, or a blank line,
which is a place to write between blocks); the page's own blocks whose first
words are in those lines are left out and the text put where the first of them
was, so a heading, an item (its bullet is the text's own mark then), a quote
(its bar likewise) and a blank line each come out right, and a block the
reading and the lines do not agree on is put before the next one rather than
lost. Prose is set in the prose font by `md_live_box()`: `md_styles()` tells
marks from words by a small scanner of the line (heading level, quote, list
and task marks, code spans, links and images, emphasis in the CommonMark way
with runs and flanking, escapes), the row breaks at a space and **every blank
is kept**, and each piece is an item with its place in the text (`MI_EXACT`),
as the page's own words are now too (a run knows where it is in the source),
which is what lets the caret, the selection and a click be found on the page
by measuring the item. Code and tables are in the code font, cut at the width,
a fence's lines dim, code coloured. The editing is the buffer's (the same keys,
undo, clipboard and saving); this only draws and answers where things are:
`mdview_live_set()` (the text, the caret, the other end of the selection),
`mdview_live_offset_at()` (a click), `mdview_live_vertical()` (Up, Down, Page
Up and Down by rows of the page, keeping to a column in pixels, into the next
block, which then becomes the text), `mdview_live_row_bounds()` (Home, End),
`mdview_live_reveal()`. A click on a task's box ticks it (in the text, until
saved), Ctrl and a click follows a link, a double click selects a word and
three a line; the selection is a range of the text and is drawn over the page's
words and the block's alike. The page is laid out again when the text changes
or the caret goes to another block, not when it moves inside one, and is
made from the buffer when the buffer's revision (`buffer_revision()`) is not
the one it was made from. Nothing is drawn while nothing happens: the call
that gives the page the caret does not ask for a drawing (it did once, in
every drawing, and the viewer drew forever; the test now watches for it).
**Ctrl+P** goes between this and the source (the file's text on a grid,
word-wrapped, with the page beside it in a window `md_split_min` wide or
more) and back. In the source the row breaks at a space too (`wrap_layout()`),
which is what prose wants and is no worse for code. A tab in a fenced block
being edited takes one column where the page gives it four.

Help with the writing, in Markdown files only: Return in a list or a quote
goes on with its mark (a number one more, a box not ticked) and on an empty
item takes the mark away; Tab and Shift+Tab move a line of a list one level in
or out, the caret staying in its words; Ctrl+B and Ctrl+I put `**` and `*`
round the selection or take them away (with none, a pair, the caret between);
Ctrl+K makes the selection a link with the address `https://` selected to be
typed over; an address pasted over words makes them a link.

**What it will not do, and what it keeps.** Only text that is valid UTF-8 with
no NUL, in a file of up to `edit_max` (16 MB) with no line longer than
`line_max`, that the person may write; anything else says why and stays as it
was. The file is saved whole (`file.c`, as every app saves: a new file renamed
over the old, a link followed, mode and owner kept), and written over in place
only if a new file may not be made beside it; any other failure, a full disk
say, leaves it as it was. The byte order mark, CR LF, and a missing final line
break are kept. If the file has changed on disk since it was read, Ctrl+S asks (Y
overwrites), and so it does if the file is gone (Y writes it again, with the mode
it had). A Replace All, and lines indented or outdented together, are put in the
text as one change from the first line or match to the last: a change for each
would move everything after it every time, seconds of it in a large file. Leaving with changes asks (S saves, D throws them away, Esc goes
on). While there are changes the title has a bullet, tw-files does not close
the viewer when a click lands elsewhere, closing the window asks the same
question (over Quick Look too: the viewer asks, and tw-files stays), and **if
the viewer ends all the same (tw or tw-files gone, or it is told to with TERM,
HUP or INT, as at poweroff or when its terminal is closed) the text is written
to `$XDG_STATE_HOME/tw-view/recovered/<name>.<time>`** (a long name cut to 200
bytes, and `-2`, `-3` after the time if there is one already), so nothing typed is
lost. A second such signal kills a viewer that is stuck.
Not done: a second caret, a split, line wrap while editing a very long line
(a line over 64 KB is refused), tab stops of other widths, spelling, anything
that needs to know the language beyond its colours: the buffer is shared
code, and a `tw-edit` for those would be a front end on it.

**Markdown as a page** (`markdown.c`, `mdview.c`; read by `md4c`, which is
small, knows CommonMark with tables, task lists, strikethrough and
autolinks, and is built into the viewer from a pinned source,
`subprojects/md4c.wrap`). A `.md` file up to `md_max` (2 MB) opens
as a page, not as source (but not one of more than half a million blocks,
which md4c makes of a small crafted table, giving every row every column; one
being edited on its page that outgrows that goes to the source): `s` goes between them, `e` edits the source (the page
comes back, at the line the caret was on, when the editing ends). `markdown.c`
turns the text into blocks and runs of styled text (no Wayland: `tests/view_test.c`
runs it with a font of one width) and sets them out for a column of the width
given as a list of things to draw at places on a page: pieces of text in a
face and size and colour, and rectangles. Paragraphs are filled to the column
(a word longer than it is cut), headings are sized, lists, task boxes and
quotes are indented with their marks, code blocks are panels coloured by
`highlight.c` by the language after the fence, tables get the width their text
wants or are shrunk to fit with the cells wrapped, and a picture on a line of
its own is drawn (as wide as it is, at most the column, at most 40 lines
high): decoded in a child as the picture renderer does, boxed down there to
twice the column's width, three at a time, **only when it first comes on the
screen**, then laid out again where it was; a picture that is not local
(`http://`) is never fetched, as nothing in tw talks to a network, and one
that cannot be read stays its description in the text; a click on one opens it
in a viewer. The prose is set in fontconfig's `sans-serif` with its bold
and italic, the code in the viewer's own monospace; `draw.c` holds several
fonts for it (`font_add()`, `font_use()`, each with its own size and advances).
`mdview.c` draws what is on the screen from where it is scrolled to (a scrollbar,
the page's text size following Ctrl+plus and minus and Ctrl+wheel, the column
centred and at most `md_column` wide), follows a link (`#anchor` scrolls to
the heading with that name, as GitHub names them; a file beside this one opens
in a viewer; anything with `://` or `mailto:` goes to `xdg-open`, as the
pointer, a hand over a link, shows), and finds text in the words of the page
(`/`, `n` and `N`, as for source). **The words can be selected** with the mouse (a
double click for a word, three for a line), Ctrl+A, and copied with Ctrl+C: the
selection is a range of the page's plain text, which the layout writes in
reading order as it sets the words out (so a link is its words and a wrapped
line is one line), and the item under the pointer says where in it a point
is. The layout is done again only when the width, the
text size or the file changes, and keeps the place by the source line at the top.
No part of it runs while nothing happens.

**Pictures** (`pic.c`, `decode.c`, `exif.c`). PNG, JPEG (libjpeg-turbo; CMYK
too), WebP and animated WebP, GIF (frames composed with their disposal),
HEIC and AVIF (libheif), camera RAW (libraw: the preview the camera kept if
it is over a megapixel, else a half-size development), SVG (`rsvg-convert`,
drawn 2048 wide so zooming in has pixels), and what ffmpeg reads of the rest
(JPEG XL, the first frame; BMP, TIFF, ICO, TGA, DDS, EXR, PSD, JPEG 2000...).
Each library is a build option, on unless it is turned off
(`meson.options`; `HAVE_*` in the code), and one that is missing stops the
build. The picture is always turned upright by its Exif (or the format's own
flip) and handed on as frames of `0xAARRGGBB`.

**Formats in modules** (`module.c`, `modules/`). libmpv, libraw, libheif,
libwebp and giflib are not linked into `tw-view`: each format is a small
shared module (`view-video`, `view-raw`, `view-heif`, `view-webp`,
`view-gif`, under `<libdir>/tw/view/`) that is `dlopen`ed when the first such
file is opened, a picture's in the decoder child. A library's file name
carries its version, and a system update that moves one on keeps whatever
links it from starting: linked in, any of these took the whole viewer with it
(libjxl did, which is why JPEG XL goes through the `ffmpeg` program, rebuilt
by the system along with it). As a module it costs its own format alone, which
says "This format needs tw rebuilt" and the loader's reason. It is also what
keeps the viewer small: showing a text file it maps 16 libraries and not 214,
and its private memory is 1.9 MB instead of 18.5. A module is looked for
beside the program (the build tree), then where it is installed; the viewer
exports its symbols for the modules to call (`export_dynamic`). libraw's
structures are read directly, so `view-raw` also refuses a libraw of another
release than the one it was built from. libpng and libjpeg-turbo keep their
names from release to release and are linked.

**A decoder runs in a child**, a fork of the viewer that closes every
descriptor but its end of a socketpair and dies with its parent
(`PR_SET_PDEATHSIG`): a file that crashes a decoder or takes seconds costs
the viewer nothing, and no thread is needed. It writes the pixels into a
memfd and sends it with the size, the frame delays and the Exif text; the
viewer maps it read-only (shared memory, so the child's copy is not paid
twice). While the current picture is shown the next, the one before and the
one after that are decoded (two at a time, files under 96 MB, the pictures held
kept under 384 MB: what has been gone past goes first, the oldest first, then
what was read ahead, the furthest first), so the arrow key finds the next picture
ready. Once one that was read ahead has had to go, no more are read ahead until
another picture is shown: it would be read again to push out another, for as long
as the viewer is open, which large photographs did. A picture that is decoded for the first
time shows "Reading the picture…" for as long as it takes.

**Drawing** is one pass over the screen's pixels at any zoom: a level of a
pyramid (the picture at 1/2, 1/4, ... made in one box-filtered pass when it
is first wanted, the last one kept) at least as big as the screen wants,
sampled bilinearly (nearest from 4x up, for pixel art), turned by hand in
quarter turns, over a chequerboard where there is transparency. Fit (a small
picture is not blown up), 100% (a picture pixel to a screen pixel), fill; `+`
and `-`, the wheel (about the pointer), a double click (fit and 100% by
turns at the point), dragging and Shift with the arrows move and zoom it;
`r` and Shift+`r` turn it, `p` pauses an animation (frames are driven by one
timer, re-armed per frame, and only while one is shown), `Delete` puts the
file in the trash (`trash.c`, shared with tw-files) and shows the next. `i`
shows the information panel: format, size, depth, transparency, frames, and
the camera, lens, time, focal length, aperture, exposure and ISO from the
Exif (read from the TIFF structure with every offset checked against the end
of it). Colour is sRGB as stored: there is no colour management and no HDR.
The picture is not drawn again while nothing happens (the first version asked
for a new frame for every frame it drew; `tests/view.sh` now waits and checks).

**Cost.** Measured headless with the release build on a 48-megapixel JPEG:
0.35 s to the first picture; 270 MB resident while it is shown, of which 190 MB
is the picture itself in shared memory and the rest the pyramid level on screen;
the next 48-megapixel picture decoded ahead is another 190 MB (the 384 MB
cache holds two). That is the price of full-size zoom and instant flipping;
decoding a reduced size first (JPEG can at 1/2, 1/4 and 1/8) and the full one
when zoomed in is the way to make it smaller, and has not been done. Nothing
runs while idle (0 context switches in 3 s).

**Video and sound** (`video.c`, a module; `videofiles.c` says which files are
its) are libmpv's software renderer drawing into the
viewer's own picture (`bgr0`, straight into the shared memory in Quick
Look), so one path serves a window and the file manager. mpv decodes (`hwdec`
`auto-copy` in `config.h`: by the graphics chip when it can, the frames
copied back) and plays the sound; its own controls, scripts and the owner's
mpv settings are all off, the controls are the strip at the bottom (play
state, a seek bar, time, volume). With sound alone there
are no frames, and mpv says where it has got to many times a second: the window
is drawn again only when the second shown or the bar's end has moved. (`TW_VIEW_AO`
names mpv's audio output in place of `config.h`'s, for the test, which has no sound
card.) mpv calls two thread-safe callbacks when an
event or a frame is waiting; they write an eventfd the viewer's loop is
already polling, so a paused video runs nothing (3 context switches in 3 s over
all of mpv's 35 threads, none in the viewer's own) and a playing one runs on
the frames. Keys: `p` or `k` (Space too in a window of its own; in Quick Look it
closes) pause, `,` and `.` seek 5 s, Shift+Left and Right 10 s, Up and Down and the
wheel the volume, `m` mute, `[` and `]` the speed, `l` loops, `Home` goes to the
start, `f` is fullscreen (own window), a click on the picture pauses and a
double click is fullscreen, a click or drag on the bar seeks (by keyframes
while dragging, exactly when let go). With `keep-open` the file pauses on its
last frame at the end and `p` plays it again. While one plays the viewer
asks for the screen to be kept on and for the window to be marked as video
through `win_video()` in `win.c`. It creates the idle inhibitor and content
type only when playback first needs them, using whichever protocols are
available. In Quick Look the viewer sends `VP_INHIBIT` and tw-files makes
the same call on its own window, so tw neither blanks the screen nor caps
the frames on battery. Audio files play the same way and show their cover. A
1080p30 clip (software-rendered) costs 225 MB resident and about a quarter of
a core in the viewer's thread, the decoders' threads on top.

**3D meshes** (`model.c`, `mesh.c`, `raster.c`). STL (binary and text), OBJ
(quads and polygons as fans, negative indices, normals, `mtllib` colours,
vertex colours), PLY (text and binary of both byte orders, vertex colours, up
to 128 values said of each vertex and what has more refused,
and a cloud of points when there are no faces; one that is cut off shows what
is there and says so) and glTF and GLB (an own JSON
reader, accessors with strides, normalised and integer types, buffers in the
file, in a data URI or beside it, the node hierarchy's matrices or
translation, rotation and scale, base colours; no textures, animation or
skins). The file is read in a child, as pictures are, which hands over the
corners (position, normal, colour) in a memfd; whatever the format, a mesh
is that. A corner without a normal gets the average of the faces that meet
there and lean within 40 degrees of its own, found by welding corners that
are the same place to a millionth of the mesh's size (so a rounded surface is
smooth and a cube's edges are sharp, and the noise in the last digits of a
printer's text does not open seams): glTF and OBJ normals are used as given.
Up is Z for STL and PLY, Y for OBJ and glTF (`u` flips it).

**The rasterizer** draws triangles itself: a depth buffer (of 1/depth), Gouraud
shading with a light from above left of the viewer, both faces lit (the back
ones less), a perspective or orthographic camera that orbits, tilts, moves
and zooms, edges over the surface (`w`, up to 600 000 triangles), back faces
off (`b`), the three axes in the corner (`a`). A mesh with a million triangles
is read in 0.23 s and held in 72 MB of shared memory. While it is turned
or moved only every Nth triangle is drawn if there are over 250 000 and
nothing is smoothed; 180 ms after the last move (one one-shot timer) it is
drawn whole, at twice the size and brought down. Keys: the mouse turns, the
right or middle button or Shift moves, the wheel zooms; 1 to 6 are the
front, back, right, left, top and bottom, 7 a corner, `f` fits, `o` flips
perspective and orthographic, Shift with the arrows turns by 15 degrees. The
information panel has the triangles, the size of the box, the surface and, if
it closes, the volume. STEP and IGES (OpenCASCADE) are not done: that needs
the 157 MB package, which is not on this machine.

**Drawings** (`drawing.c`, `dxf.c`). The text form of DXF, read in a child:
lines, polylines (new and old, with bulges as arcs), circles, arcs,
ellipses, splines (through their fit points, else along their control
points: a curve is not worked out), the edges of 3D faces, points, the blocks
that INSERT and DIMENSION put in (by their base point, scaled, turned, with
the blocks in them, which may be defined later), what is drawn facing away
mirrored (an extrusion of -1; one at another angle is drawn flat), colours
from the entity or its layer by AutoCAD's colour index made for a dark
background. Text, hatches and the like are counted ("Not shown") and not
drawn; a binary DXF and DWG are refused with the reason. The segments (up to
8 million) are handed over in shared memory and drawn with Wu's antialiased
lines, only those that touch the window; the mouse pans, the wheel zooms
about the pointer, `f` fits, `+` and `-` zoom, Shift with the arrows moves.
`$INSUNITS` is read for the size's unit. Layers cannot be switched off yet.
The child plumbing the pictures, models and drawings share is `reader.c`:
a fork that closes everything but its end of a socketpair and dies with the
viewer, an answer and a memfd back. A `struct reader` owns the child and
its socket. It registers the socket with `core_watch()` and removes the
watch before closing the socket and reaping the child, whether an answer
arrived or the viewer moved on. The viewer treats every reply as untrusted.
`reader_map()` seals the memfd
against shrinking and growing (a child made it with `MFD_ALLOW_SEALING`, or it
is refused), checks that it holds what the answer says, with the product of
the sizes checked for overflow and held to a limit, and maps it read-only; so a
child that is compromised or crashed half way costs the viewer a refused file,
not a SIGBUS or a read past a map. Its contents can still change under the
viewer, so they are only ever pixels and numbers. The child has no core file
and cannot gain privileges (`PR_SET_NO_NEW_PRIVS`); no seccomp filter, since
it starts `ffmpeg` and `rsvg-convert`, and loads format modules. `ffmpeg` is
told to read files only (`-protocol_whitelist file`), so a playlist cannot send
it to the network, and dies with the child. The video player (libmpv) is
set to follow no references (`access-references`) and to open nothing but
files (`protocol_whitelist`), for the same reason: a file named `.mp4` that
holds a playlist, or a session description that would have it listen on the
network, is refused. mpv's own scripts and its clipboard are off: they were
six threads and a second connection to the compositor for each video. tw-files treats the viewer's
pictures in Quick Look alike (`handed_over()` in `quick.c`: sealed, as big as
claimed, a side no more than 16384).

**Thumbnails by the viewer** (`thumb.c`). `tw-view --thumbnail -s SIZE file out.png`
is a thumbnailer in the freedesktop.org sense, with no window and no
compositor, and `data/tw-view.thumbnailer` (installed to `thumbnailers/`)
names the types: a model (STL, OBJ, glTF) is drawn from a corner, smoothed, a
drawing (DXF) fitted to the picture, and the first lines of source or text
are set in their colours. tw-files
makes them through its own `thumbs.c`, Thunar through tumbler, both into the
shared cache. Pictures and videos stay with `glycin` and `ffmpegthumbnailer`.
PLY has no entry in shared-mime-info and so no thumbnail.

**In tw-files** (`quick.c`): Space on a selected file opens it (a space goes
into the type-ahead instead when some name has one there), Escape or Space
closes it, Left and Right move through the folder's files and the selection
follows, Enter opens it in a window of its own. While it is open the keys,
the wheel and the mouse over the view area go to it; a click anywhere else
closes it and is what it would have been. Changing folder closes it.

## Setting the screens: tw-monitors

**In tw** (`output.c`, "The monitors tool"): programs may set the outputs
through wlr-output-management, which wlroots implements; tw publishes how
the outputs are after every change of the layout (`outputs_publish()`) and
takes or refuses what a program asks (`outputs_configure()`). It takes an
output on or off, a mode the output offers (any size and rate for one that
offers none: headless, or tw in a window), a scale and a place; the
transform and the variable refresh rate stay tw's. It refuses anything
that would leave no output on outside a closed lid, and a mode the output
does not pass a test commit with. What it takes is kept with the output
(`output->chosen`) until the output is unplugged, so that tw's own commits
keep it: the screens coming back on after idleness, the slower mode on
battery (which starts from the chosen mode, not the preferred one), the
lid. An output turned off is out of use just as the laptop's own screen is
behind a closed lid (`output_in_use()`): out of the layout, its desk out
of sight as when a monitor is unplugged, its layer surfaces closed (`output_leave()` takes the reason).
It does not count for the lid either, and if it is all that is left, it
comes back on (`outputs_lid()`): there is always a screen. The laptop's own
screen behind a closed lid is published as off too, and a program sending
that back chooses nothing about it. What a program asks is held to what no
sum can overflow on: a scale up to 16, a place within a million pixels of the
origin, a size up to 65536 (`output_scale_max` and the others in `output.c`);
more is refused as a whole. `tw-monitors` ignores a kept scale outside that,
since it reads the file back at every start.

tw saves none of it. As the session starts and whenever an output comes or
goes, and as the lid opens, it runs `monitors_command`
(`tw-monitors --apply`) once, on an idle callback, so that a dock bringing
two monitors at once runs it once (`outputs_restore()`). That program is gone again a moment later; nothing
of it runs in between.

**The program** (`apps/monitors/`) shows the box: the screens drawn as they
are placed, the picked one outlined, and a row each for which screen, on,
mode, scale and place. A place is a side (right, left, below, above) of
another screen that is on; a new mode or scale keeps the screen on the same
side. Return sends the whole configuration; the screens then go back as
they were unless Return keeps it within `keep_seconds` (10), since a mode a
screen cannot show leaves nothing to read on it. Return held down is one
Return, so the one that applies does not go on to keep. A change taken only in part
goes back too (sent again, five times at most, if the screens changed before
it came, and said to be done only once it is), and so does one still unanswered when a screen is plugged in
or unplugged, for the screens that remain. A screen that was off as the box
opened has said no scale or mode, and is turned on at scale 1 in the mode it
asks for. A key that comes before
tw has answered waits for the answer: a configuration sent before it would
carry an old serial and be cancelled. A setting that has not been changed in
the box follows the screen when something else sets it (tw's own `--apply`,
just after a monitor is plugged in), so that Return sends only what was
chosen. If tw closes the box (its screen was turned off or unplugged), it
opens again on another, or, with none on, once one is: tw closes at once a
box for which it has no screen.

**What is kept** is `$XDG_CONFIG_HOME/tw-monitors`, written by the program,
not read by tw: a block per set of screens plugged in together, a line per
screen (name, on or off, mode, scale, place, between tabs). A screen goes by
`<make> <model> <serial>`, as `monitors` in `machines.h` names it, so a
monitor is known at any connector and through a dock; one without a make
and model by its connector, and of two plugged in that would be called the
same (a model that gives no serial) each has its connector added
(`ids.c`). `--apply` finds the block whose screens are
exactly those plugged in and sends it if the screens differ from it; a mode
the screen no longer offers keeps the one it has. One cancelled because the
screens changed before tw took it (another run set them) starts over from how
they are now, five times at most. Keeping a change writes
that block anew and leaves the others; the file is replaced whole
(`file.c`); if it cannot be written, the box says so. A screen that is off and was not turned off by the
change being kept keeps the line it had (`-`, nothing said of it, if it had
none): a laptop's own is off behind its lid without anyone having chosen so. A desktop entry, `Monitors`, lets the launcher
start the box.

## What a bar would show: tw-control

`tw-control` (`apps/control/`) is what a bar and its menus give on other
desktops, in one box on Mod+Escape: the windows and workspaces, the time and date, Wi-Fi, Bluetooth,
volume, the output sound plays through, the microphone, the screen's
brightness, the battery, the power mode, the monitors box, and
locking, logging out, restarting and powering off. Like the
launcher it runs only while it is open and the key closes it again
(`only_one()` in `once.c`). A row is left out when there is nothing
behind it: no battery, one sound output. The box looks for the Bluetooth
and monitor commands once when it opens, so moving through the rows costs
no search of `PATH`. Reopen it to pick up a change to those commands.
It has no keyboard light: see
[The built-in keyboard](#the-built-in-keyboard).

**Windows and workspaces** are the first row, and its page lists each
monitor's workspaces that have a window on them or that it shows, with the
windows under each (the program's short name, the title, and a note for the
focused window, a dialog or the workspace shown); the cursor starts on the
focused window, and is put there again when the list asked for as the page
opened arrives, unless a key has been pressed by then. Return on a window goes there, on a workspace shows it, and
the box closes. What `ext-foreign-toplevel-list` has for a window is its name
and nothing of where it is, and `wlr-foreign-toplevel-management` has no
workspaces either, so tw has a protocol of its own for this
(`protocols/tw-windows-v1.xml`, `tw_windows_v1`, in `window.c`). A `list`
request is answered with a snapshot (a `monitor` event for each, a `window`
event for each, `done`) built from `strip_each_window()`, the same walk that
Mod+B uses, and nothing is kept for the client but its place in a list, for
`levels_changed` (below): no listener per window, no event as a title
changes. From version 3 a window on screen is followed by a `place`, where it
is in its monitor's pixels, and the snapshot names the monitor with the focus
(`active`): `tw-shot` needs both. From version 4 a window comes with its
`identifier` in ext-foreign-toplevel-list, by which it is recorded, and
`locked` is said, unasked, as the curtain comes down, and `colors` as a monitor
goes in or out of HDR: `tw-clip` ends then. The box asks as it opens and each time the page is
opened, so a window that opens while it is up shows the next time. `focus`
and `show` are honoured only from the client that has the keyboard, and not
while locked (`windows_may_go()`): the proof of a user's hand that
xdg-activation asks a token for, without one. A window has an `id` from a
counter, never reused, that `focus` names it by. It lists at most 64 windows
on 4 monitors.

**Where each thing comes from.** Most rows read a short command each time
something changes: `wpctl` for sound (the outputs from `wpctl status`) and
`tw-power` for the power mode. The battery is read from
`/sys/class/power_supply` (time left from energy and power, or charge and
current), and the screen's light from `/sys/class/backlight`, set by asking
logind over the box's own connection
([the lights](#the-screens-and-the-keyboards-light-tw-light)). Changing the
sound or the power mode runs the command that tw's own keys run. Every one
of those runs beside the box (`proc.h`), which goes on taking keys: the
box waits 300 ms for the first answers, which as good as always come far
sooner, then opens, and a row still unanswered says "reading…", and after 3 s
"cannot read wpctl". A change is shown at once; one runs at a time, what is
asked for meanwhile is added up into the next, and the programs are asked how
things stand once none is left. A change just asked for as the box closes has
a second to be made. Bluetooth and the power mode wait for a system unit:
they are left to finish however soon the box closes.
`wpctl` writes for people, and a release may write something else: its
output is read by pure functions (`apps/control/parse.c`) tested against
what it prints, and a program that is there but says what cannot be read
keeps its row, which says "cannot read wpctl"; a backlight that says what
is no level, "cannot read the backlight". A row goes only where there is
nothing to show: no program, no microphone (`wpctl` prints nothing), no
backlight.
Bluetooth goes on and off through `tw-bluetooth`, and BlueZ
is not asked anything while no adapter is in `/sys/class/bluetooth`: with
the driver unloaded, a call would only start the Bluetooth service.

**Wi-Fi and Bluetooth devices** come from iwd and BlueZ over the system bus,
through `apps/common/dbus.c`: one connection, calls matched to their
replies, and the signals both send when anything changes. A bus that goes,
as in a restart, leaves those rows saying there is nothing, and the box
otherwise as it was. Each change asks
again for all of it (`GetManagedObjects`, and iwd's `GetOrderedNetworks`
for the networks in range, strongest first), one question at a time with
one more if more changed meanwhile, so a burst of signals while BlueZ looks
for devices costs one answer at a time. Opening the Wi-Fi list asks iwd to
scan and registers an agent, which is how iwd asks for a network's
password: the password is typed on the box's last line, shown as dots, and
handed back in answer; it is cleared once answered. A Return still held from
picking the network does not answer it. Each connection and pairing under way
keeps the name, and for Bluetooth the device, it was asked for with: another
may be picked before it is answered. Each list holds 64: with more about, the
user's own (connected, paired, known) take the places of strangers. Opening the Bluetooth
list registers an agent for pairing without a PIN (`NoInputNoOutput`) and
looks for devices until the list is closed; a device found is paired,
trusted and connected by one Return. Both agents and the looking go with
the connection when the box closes.

**The session.** Lock runs `tw-lock`, which locks the session and takes the
password; restart and power off go
through `systemctl`. Logging out stops tw as Mod+Shift+E does, by SIGTERM
to the compositor, whose process the Wayland socket names
(`box_compositor_pid()`). Logging out, restarting and powering off ask for
Return, or a click, a second time. Return held down does not count as the
second, and the question is dropped as soon as anything else is turned to:
another key, a click on another row, the wheel.

**Lists that change while looked at** (Wi-Fi networks, Bluetooth devices)
keep the rows they have where they are, put what is new under them, and keep
the cursor on what it was on: sorted anew, another network would be under it
as it was about to be picked. A look at iwd is put aside until it is whole,
so the list on screen never has half an answer in it. With the Bluetooth
list open, looking for devices starts again when the radio comes back.

**The volume and light keys** are tw's (`action_set_level()`). While
something is bound to `tw_windows_v1`, tw watches the command and says
`levels_changed` when it ends, and the box asks `wpctl` and reads the
backlight again. With the box closed nothing is watched: it costs nothing. A level
another program changes while the box is up is not followed.

**The wheel** goes down a list. On the first page it changes what is under
the pointer, as Left and Right do, but switches nothing on or off (Wi-Fi,
Bluetooth, the microphone): a wheel passes over rows it does not mean.

## Pictures of the screen: tw-shot

For a PDF the PNG is written inside the output stream itself. Its IDAT
chunks are compacted in place and the reserved length filled in before
writing the remaining objects. A scrolling capture visits occupied row
hash slots when voting and sweeps whole rows when ranking cells.

`apps/common/snapshot.c` reads the output names and modes and the window
list for both tw-shot and tw-clip. It keeps only the last window's id, flags
and monitor for the placement and identifier that follow it. The chooser
keeps the placements it needs. The recorder takes just its target and also
listens for the session locking and the monitor changing colour mode.
The snapshot reader checks each identifier and placement against the
current window before passing it on. `common/session.c` owns the Wayland
capture source, session and frame. The caller chooses the buffer and whether
to keep the session for another frame. `common/choice.c` writes and reads
the single line that `tw-shot choose` sends to tw-clip.

| Key | What it runs |
| --- | --- |
| Print | `tw-shot pick`: draw a part or click a window, change it, then edit it, save it or scroll through it |
| Ctrl+Shift+Print, Ctrl+Print | `tw-shot screen`, `tw-shot window`: at once |
| Shift+Print | `tw-shot region`: a part or a window, taken as the button is let go |

It is tw's own (`apps/shot/`) because `grim` and `slurp` either saved a picture
or copied it, and let the screen go on under the choice of a region. It is two
programs. `tw-shot` takes the quick ones and links no font, which would add
half a millisecond to its start; `tw-shot-edit` (`studio.c`) has whatever has
words in it, and `tw-shot pick`, `scroll` and `edit <file.png>` become it. Where
it was not built, Print does what Shift+Print does. Neither takes anything while
the session is locked (`screens_capture()`).

**Taking it** (`grab.c`). One frame of the screen through
ext-image-copy-capture, in its own pixels and without the pointer, in
whatever format the renderer reads fastest; `pick_row()` turns each row into
0xRRGGBB as it is written or stitched, so there is never a second copy of a 4K
picture. A window is cut out of the picture of its screen, where tw says it
is (`place`), with whatever lies over it: capturing the window by itself
gives it at scale 1, blurred on a scaled screen.

**A screen in HDR** gives PQ and BT.2020 ([HDR](#hdr)). Where tw offers
color-management-v1, which is while HDR is on, each screen is asked for its
description (`screens.c`). Both tw-shot and tw-clip use `common/white.c`
to read the transfer function and reference white (203 cd/m² if omitted
for PQ). `pick_row()` takes what one in PQ gives to sRGB by
the white it names: everything that is not HDR comes back as its program drew it,
and what is brighter than white is white. The frozen picture is shown with that
same description, so its pixels go back to the screen unchanged.

**Choosing a part** (`choose.c`, `veil.c`). Every screen is taken first, and each
picture is then shown on its own screen as an overlay layer surface: the buffer it
was captured into, handed back. What is chosen is what was there when the key was
pressed. The shade, the line around the choice and its handles are single-pixel
buffers on subsurfaces that the compositor stretches, so a drag draws nothing
and moves rectangles, once a frame at most; a mouse that rests wakes
nobody. A drag stays on the screen it began on. A click, which is a drag
shorter than `drag_threshold`, takes the window there, a dialog before what is
behind it. The same key ends it (`once.c`).

After Print the choice is held: its edges, corners and middle can be pulled
(`pick_grip()`, `pick_pull()`), the arrows move it and with Shift size it, Ctrl
by ten, and its size in pixels stands beside it. The words and the bar of
buttons (`hud.c`) come a frame after the picture, so that the font is not waited
for. Return edits, Space saves and copies, S scrolls, Escape lets go of it and
then ends.

**For other programs**, `tw-shot choose` is the choice alone. It saves nothing,
and says one line on stdout, `region <output> <x> <y> <width> <height>` or
`window <id> <output> <x> <y> <width> <height>`, in the output's own pixels with
the id of `tw_windows_v1`; it ends with something else than 0 if nothing was
chosen.

**Scrolling through a window** (`scroll.c`). The wheel is turned over the window
with a virtual pointer, a picture is taken when it has come to rest, and
`stitch.c` finds out how far the page went. First up to the top (Shift+S begins
where the page is), then down in steps of just under half the window, so that
each place is seen twice at different heights. Every third step is a notch
shorter: two places that are always compared with each other do not tell which
of them stands still. Between turns the mouse rests on the one pixel at the
bottom right that the cover keeps for itself, or what lights up under it would
be in every picture; at the end it is put back. A window that one notch takes by
more than half its height is scrolled as by a touchpad. It ends when two turns
move nothing, at a key (or the key that began it), after `scroll_seconds`, at
`scroll_rows` rows or `scroll_pixels` pixels, or if the window moves, goes, or
the session is locked; what there is by then is kept.

*Stitching.* A picture is looked at in cells of 8 pixels by one row, each a hash.
Rows that are there only once vote for how far the page went, in strips 64 pixels
wide, so that a sidebar or a video spoils its own strips and no other; the vote is
then checked against everything that changed. The pictures are put where their
content says, never where the wheel should have taken them, and one that cannot
be placed is refused: after waiting for it, and going back and taking a shorter
step, the capture ends there and says so. What stands still over the page (a
header, a button, the shadow of either) is known by its place in the window, not
by one step, since a blank looks the same everywhere: each place gains trust when
what was there turns up where the page took it, and loses it when not. Of each
row two samples from different heights are kept for four windows' height, and in
the end the one from the more trusted place is taken. A scrollbar is cut off.

It cannot tell an advertisement that changes as it is passed from the page, and a
page that loads more as it is scrolled is as long as it was when it got there. A
page all alike (an empty table) is refused rather than guessed at.

**The editor** (`edit.c`, `marks.c`). A window of `apps/common/win.c`, maximized by
a rule in `config.h`. It is the same program started again with the picture's
memory and nothing else, so that the other screens' pictures are gone. A mark is
never changed but replaced, and the history shares them. They are drawn at
whatever scale is shown, and once more, in strips, at the picture's own as it is
saved.

| Keys | |
| --- | --- |
| V A L R E P H T N B C | move, arrow, line, box, ellipse, pen, highlighter, text, numbers, hide, crop |
| 1 to 6, [ and ] | colour, width |
| Ctrl+Z, Ctrl+Shift+Z | undo, redo |
| F | what it is saved as: PNG, JPEG, PDF |
| Ctrl+C, Ctrl+S | copy, save |
| Return | save, copy and close |
| wheel, Ctrl+wheel, + - 0 | pan, zoom |
| Escape | leave; asks only if something was not saved or copied |

*Hiding* (B) does not blur. The squares are made of the two colours that most of
what was there had, roughly, and of chance: two different texts come out as the
very same picture, so there is nothing to recover from it.

**What it costs**, release build, headless with the software renderer, a screen of
3840x2160: 40 ms from the start of the program to the frozen picture, as before
there was an editor, and 84 ms to the words over it; `tw-shot screen` is done in
85 ms (88 before). While choosing, `tw-shot-edit` has 2.4 MiB of its own beside the
screens' pictures (32 MiB each at that size); the editor has 60 MiB with a whole
such screen in it, which are that picture and its own window. Scrolling took 15 s
for a page of 16679 rows in Firefox and 19 s for 57035 rows in `less`.

A PDF (`encode.c`) is one page with the picture in it, written by hand; a JPEG
needs libjpeg-turbo, as `tw-view` does.

**Saving it.** The PNG is made in memory, put on the clipboard and written to
the pictures folder (`user-dirs.dirs`, else `~/Pictures`), whole or not at
all, under a name made with `O_EXCL` so that two in one second keep both. The
copy is given through data-control, and `copy_leave()` waits until tw has
read it: not only written to the pipe but taken out of it, since tw drops what
it was still reading of a program that is gone. From then on tw keeps it
([the clipboard](#the-clipboard)). The exit status is 0 only for a picture
that was saved, and the key's command shows the notification on that.

## Videos of the screen: tw-clip

Mod+Print runs `tw-clip screen`, Mod+Ctrl+Print `tw-clip window`,
Mod+Shift+Print `tw-clip region` (`apps/clip/`); any of them again ends the
recording (`once.c`). It is a program that runs while it records and no
longer: no daemon, no instant replay, no window of its own.

**The pictures stay on the card** (`take.c`). It captures through
ext-image-copy-capture into buffers it made on the compositor's own device,
and hands the same buffers to the encoder. tw is asked for the next picture
when one is due, 60 times a second at most, and answers when the screen has
changed: a still screen has nobody woken for pictures. The next is asked for
a quarter of an interval early, or a screen as fast as the video would give
every other one; when it is due is counted on from when the last one was
(`plan_due()`), so a 144 Hz screen gives 60 and not 48. A picture the card
has no room for is left out, not waited for; when that has gone on for five
seconds there is no memory for them, and the recording ends and says so. While a screen is recorded
wlroots draws it whole for every frame, pointer included: a fullscreen game
is not scanned out directly then. A window is recorded by itself, without the
pointer and at scale 1, wherever it goes ([above](#recording-a-window)).

**Who encodes** (`film.c`) follows the card that drives the screen, by its
driver's name: `h264_vulkan` on NVIDIA's, `h264_vaapi` on any other, and
`libx264` from shared memory where neither works. Vulkan is not so much as
started for an Intel screen: looking for its devices would wake a laptop's
NVIDIA card. ffmpeg's libraries are linked rather than its program run:
an `ffmpeg` child takes pictures through a pipe only, which is every pixel
through main memory twice. Measured on the RTX 4090, a headless screen of
2560x1440 at 240 Hz with mpv's test pattern moving all over it, other work on
the machine (which costs the slower ways more pictures):

| | processor, of a core | pictures a second | own memory | on the card |
| --- | --- | --- | --- | --- |
| dmabuf, `h264_vulkan` (what it does) | 5–23% | 59; 49–52 loaded | 230–265 MB | 200–250 MB |
| shared memory, `libx264` | 240–270%; 92–103% loaded | 55–57; 21–23 loaded | 135–150 MB | – |
| shared memory, a pipe, an `ffmpeg` child with NVENC | 30–64%, only seen loaded | 41–58 fed to it | 740–790 MB | 610–770 MB |

"Loaded" is a load average of 45 and more on 32 threads. Most of the memory is NVIDIA's Vulkan driver, and goes with the program.

**Colours.** The screen's values are taken as they are and marked BT.709.
libplacebo's filter turns the pictures into the encoder's on NVIDIA; the one
in ffmpeg 9.1 swaps red and blue of a picture that has blue first, so
`scale_vulkan` puts red first before it, and the `render` test looks at the
colours. A screen in HDR is captured in ten bits, PQ and BT.2020, and
made an ordinary video there, which every browser and chat plays: a shader of
ours in the same filter goes through the curve to light, divides by the
screen's white, turns BT.2020's colours into sRGB's, cuts off what is brighter
and takes the power 1/2.2. Windows come out exactly as without HDR.
libplacebo's own conversion takes white for 203 cd/m2, and its curves that
keep highlights make a desktop grey. By VA-API or the processor such a screen
is refused, with a word about why, rather than recorded in wrong colours.

That a screen is in HDR is not to be read from ten bits, which an ordinary one
may have too: `bright.c` asks through color-management as the recording begins.
Later that says nothing: a program that runs already hears of it only the
first time, and the formats a capture is offered are those of before. So tw
says it (`colors` in `tw_windows_v1`, from `output_switch()`), before the first
picture of the other kind, and the recording ends with its file finished;
another screen doing so changes the renderer under it, and it goes on. A
window recorded by itself ends with either, as its source does.

**A file that is whole at any moment.** It is an MP4 in fragments of two
seconds, each put on the disk as it is written, by a thread, as `fdatasync()`
may take long; at the end it is made an ordinary MP4 with its index. Killed,
or with the power gone, it plays up to the last fragment. The muxer puts what
follows a fragment right behind it, so the last picture of each has to have
its true length, or everything after a screen that stood still is too early:
`film.c` keeps the last picture back until the next one is there, and ends the
fragments itself, and `clip.c` gives the last picture again every two seconds
while nothing new comes. That is a packet of 40 to 200 bytes, and all that a
still screen costs besides its sound. The end is only begun with the room for
it reserved: it overwrites what makes a file without one play. A recording
ends by itself with 512 MB left on the drive.

**A crash is survived** (`main()` in `clip.c`). Encoding on the card has its
driver in the program: ffmpeg's Vulkan encoder does not check that it got its
memory, and died of that on a card that a language model had filled. So a
process that does nothing else waits for the one that records. If that dies
before the first picture it is started again with the processor encoding;
later, the file is cut back to its last whole fragment and the notification
says so; in the first two seconds there is none, and the file is removed. A
crash after the file is finished, as the driver is let go of, leaves it as it
is. One that hangs instead is killed by the key, pressed again five seconds
after it was told to end. A card without room usually says it, and the processor takes over
without a second try.

**Sound** is `pw-record`'s, a child that writes to a pipe: what the default
output plays, or with `with_microphone` that too. Linking PipeWire would bring
its threads and its loop for the same. What arrives is put where the clock
says it belongs if it is more than 100 ms off, and follows what came before
otherwise (`plan_sound()`); a stream that stops leaves silence, not a stop.

**How it is said that a recording runs.** A red dot in the middle of the
screen for the 0.4 s before the first picture, while the encoder gets ready;
it is gone before that picture is asked for. After that nothing may be in the
picture. Of a window or a part, a small dot stays in a corner of the screen
that is not recorded; of a whole screen, on another screen if there is one.
And the Scroll Lock light of the keyboard is on for as long as it records
(set through logind, as `tw-light` does), which is the one sign there is with
a single screen. Caps Lock or Num Lock pressed meanwhile puts it out: the
keyboard is then sent all three of its lights as xkb has them. At the end a notification says where the file is, how long
it is, and why it ended if it was not the key.

**The screen stays on** while it is recorded, and with it the session unlocked
and the machine awake, and on battery nothing is held to two frames a second:
what goes on by itself is what one records and leaves alone. It is an ordinary
idle inhibitor (`mark_awake()`). That counts only while its surface is on a
screen, so it has one of a single clear pixel, which can be on the screen that
is recorded.

**It ends** with the key, SIGTERM, tw going, the window or the screen going,
the lock (tw tells it before the curtain comes down, which is therefore not
in the video, and tells a program that starts behind it at once), the drive filling up or the encoder failing; each time the
file is finished, and what cannot be is cut back to the last whole fragment.
A window or a screen that changes its size goes on, fitted into the size the
video has; for a part of a screen, which is then not where it was, it ends.
The name is given back before the file is finished, so that a press meanwhile
begins the next recording.

## The screen's and the keyboard's light (tw-light)

The brightness keys run `tw-light screen 5%+ --print`, the keyboard-light keys
`tw-light keyboard 1+ --print` (`src/config.h`). One invocation finds the
device, sets it and reads back its brightness for the notification.
It is tw's own because what it replaced is one more program
whose output and permissions an update can change, for very little: reading
two numbers under `/sys` and making one call.

**Which light** (`apps/light/light.c`, pure): of several backlights the
firmware's, then a platform's, then the graphics driver's own, as the
kernel's documentation asks; the keyboard's is the LED named
`*::kbd_backlight`. **Setting it** (`set.c`) is
`org.freedesktop.login1.Session.SetBrightness` on the caller's session,
which logind allows whoever is at the seat: no udev rule, group or setuid.
`tw-light` runs for that one call. `tw-control` uses the same two files and
its own bus connection. The recorder asks `set.c` to set every Scroll Lock
indicator. These short-lived requests share a monotonic deadline across all
replies, three seconds for tw-light and half a second for the indicators.

## Between the agent and the desktop: tw-agent

What it is for, who may use it, its lines and its limits are in
[agent.md](agent.md). How it is made (`apps/agent/`):

**One thread waits, others do.** The main thread (`main.c`) is in `poll()`
over tw, the app, the socket of the add-on and what is copied, without a time
limit but where something the owner waits for is to be looked at (`show.c`). Each request of the app gets a thread that is written as if it were
alone, `click`, then `settle`, then `look`, and ends with the answer. One
lock is held by whoever runs; a thread that waits for an answer gives it up.
So nothing is shared by accident, two windows are worked in side by side, and
at rest there is one thread that does not wake. Requests for the same window
or tab take turns in the order they came. Waking Firefox can give up the
lock while the add-on connects. The worker checks for a stop again with
the lock held before it queues a message to the add-on. The same check guards
a program launch and the first input after waiting for a window's size.
A stopped request cannot use an approval that arrived with the stop.

Workers waiting for a turn, an approval or a click have no timer. They
recheck their condition when input arrives or another worker lets them
through, including when it asks the owner or finishes waking Firefox.
The clipboard pipe has its own place in the poll set. A reader waits for
the copy to finish with one two-second deadline, even across partial reads.

The channel checks each line before dispatch, even when the last read
contains several lines. The limit excludes the newline and is 16 MiB from
the app and 64 MiB from Firefox. A longer line closes the channel.
The worker table pairs each verb with its conversation requirement. When
checking a shell command, the rules find the program after wrappers once
per command, including commands inside a shell string.

**Window identity and lists.** For one window, `identify` replies with its
workspace, focus, app ID and title in one event. A zero workspace means
that the window is gone, its monitor is disconnected or the session is
locked. Only native accessibility keeps the title. A workspace badge, a
pick, a recorded step or an ordinary row each ask about one window.

Each full listing binds its own `tw_windows_v1` object at version 3 for
the duration of the request. Destroying it discards any late events for
that worker. When waking Firefox, one snapshot suffices to check a previous
miss and choose where to press the key. A Wayland sync confirms that tw
has processed a request to start noting the owner's actions.

**Pictures and changes.** For a capture of at least 2 MiB, tw-agent seals
the file against shrinking so tw can read pixels straight into it. This
saves up to 6.125 MiB of temporary storage. Smaller pictures keep the
ordinary write path, which was faster at 640 by 720 with the software
renderer. A picture for the app goes into the answer as Base64 directly.
A change watch compares the dimensions and RGB values of the patch,
ignoring the unused byte of XRGB. It never encodes a PNG.

**Changes on demand.** An observation starts counters on a held window.
A single pending `notify_change` serial is enough per window because the
helper takes requests for one window in order. The compositor compares the
requested revisions as the wait begins, so it cannot miss a change between
a look and the wait. After the first meaningful drawing or layout change,
a one-shot idle callback reads the complete observation once the commit
listeners have finished. Its reply includes the new counters and geometry.
A stop, lock or window close cancels that callback and answers with the
reason. On timeout the helper cancels the wait and requests one final
observation to include drawing at the deadline.

**Conversation state.** The app's talk name selects a home window and event
queues in Firefox. The helper sends an explicit empty name for the default
conversation. An omitted scope lets the owner's own pointing and summon
requests identify tabs across conversations. The helper uses a separate, short-lived number to
tag input. tw carries it with queued input and its Wayland serials, so
a late copy is attributed to the input that caused it. An input in
another scope is offered an empty clipboard and primary selection, even
when the same client owns both windows. The helper checks the selection
again after a question to the owner. A new
conversation cannot inherit clipboard rights from an evicted one.

**The add-on is asleep** (`firefox/`, plain JavaScript, no build). Its
background script is an event page: Firefox loads it when its key comes, and
drops it half a minute after tw-agent has gone. Nothing is put into a page
before the agent asks about that page, or the owner shows something. A key and not a socket or a timer, as an
extension can listen to neither without running all day. That it runs is no
secret from the owner: `about:addons` lists it.

**The list is made where the page is** (`page.js`), in one walk over the
elements, through shadow roots and what a component is given to show, in
milliseconds for an ordinary page. A set holds the shadow roots. Each
walk drops disconnected roots once, and sleep clears the set. What the walk leaves out matters as much as what it finds: what
cannot be seen, what lies behind an open dialog, text (which `show` `text` has),
and everything below the fold of a long page but for a line that counts it.
Names come in the order a screen reader takes them. Many pages draw buttons
without saying so: what has the hand as its cursor and nothing in it to press is
listed as one.

**A click is a real one** when it can be. The page says where the element is,
scrolls it into view, checks that nothing lies over it, also in the frames around
it, and tells afterwards where the click landed: "it was sent" is never reported as
"it worked". Firefox drops clicks for a page it drew less than a tenth of a second ago,
and one that closes a list of its own; a click no page has heard of is sent again, twice at
most. Fields are set by script, because that needs neither the focus nor the tab in
front, and through the setter of the element's class, because React keeps its own on
the element and takes no notice of a value it saw itself. Then they are read back.

**At rest** means: for 100 ms no change of the page, no request open that began
after the step, no page loading. What changes the same place again and again, a
clock, a spinner, a list made anew every 50 ms, stops counting after the third time.

**Which window is which.** Firefox does not know what tw calls its windows, and
tw knows only their titles. A new one gets a mark in front of its title for a
few milliseconds, once.

**Pointing** (`point.js`, `what.js`, `pointing.js`; `point.c`). What is framed is drawn in a closed shadow root in a popover that takes no pointer,
so that the page is hit as ever and lays out nothing anew; it is drawn when the pointer goes to another element and on scrolling, and never by itself. The
owner's own events are told from a script's by `isTrusted`, and from the agent's by what the agent has under way. Development
builds leave on each element which component it came of: `what.js` reads that through
`wrappedJSObject`, calls none of the page's functions, and stops after so many steps, as a page can make it endless.

**What it costs**: nothing while it does not run. Running, 0.4 MB of its own and
0.2 MB for its helper, no wakeups while nobody asks. A look at a page of 25
fields takes 7 ms, one at 1,500 links 50, a picture 12.

## Notifications: tw-notify

`tw-notify` shows notifications. It is a program of its own in
`apps/notify/` that shares no code with tw and talks to it as any
layer-shell client would. It is kept small by running only while there is something to show
and by speaking D-Bus itself.

**It runs only while there is something to show.** Its D-Bus service file
makes the session bus start it when a program sends a notification or asks
for its capabilities, and it exits `linger_ms` (one second) after the last
notification has closed or the last question was answered. Leaving must not
lose a notification that is on its way, so it first gives up its name on
the bus (`ReleaseName`) and exits when the answer to that arrives, after
answering whatever came with it: whatever
was sent before the bus took the name away has been delivered by then, and
whatever is sent after starts a new `tw-notify`. One that arrived in
between is shown, and the name asked for again; if a new `tw-notify` has
taken the name by then, both show a list until the old one's notifications
have closed. That is left as it is: it needs a notification to arrive in
the few milliseconds of the hand-over.

**Any program may replace or close a notification by its id**, as the
specification allows: `notify-send -r <id>` and scripts that close one with
`gdbus` are new programs each time. The program that last sent or replaced
a notification is the one told of its click and its closing. Ids go on from
the time of day in milliseconds, so a new `tw-notify` does not hand out an
id an earlier one gave, and a program holding an old id does not reach
somebody else's notification by accident. They stay below 2^31, wrapping
there: libnotify keeps an id in a signed int, and `notify-send -r` aborts
on one that does not fit. A notification may instead carry a tag (the
`x-canonical-private-synchronous` hint, which most servers take), and
replaces the one with the same tag; the level keys use it (**Levels**
under [The strip](#the-strip)). A tag longer than 63 bytes counts as none,
since two cut to the same length could replace each other.

**It speaks D-Bus by itself.** The connection is `apps/common/dbus.c`, the
one `tw-control` uses, and the messages are read and written by
`apps/common/bus.c`, with no D-Bus library: the login line, `Hello`,
`RequestName`, the four methods of `org.freedesktop.Notifications`, `Ping`
(with or without its interface named), an empty `GetAll`, `Introspect`, and
the signals. Everything read off the socket is checked against the bytes
that are there, and a `Notify` body must be exactly what its signature
says, to the byte; a variant, in the header or in a value, holds exactly
one complete type; `bus.c` reads it (`bus_notify_read()`), so the unit test
reads it with the code that runs. `tests/bus_test.c` is mostly about
messages that are cut short or damaged. A message that cannot be read is
passed over: a call among them gets `InvalidArgs` back if its header got as
far as its sender, and a big-endian one, which is not read, is passed over
by its length. The connection never waits for an answer: a reply goes to the
function that asked, however many are waiting, and a bus that goes is told to
the app while its socket can still be taken out of the app's loop. Only a message whose length cannot be told (another version
of the protocol) ends `tw-notify`; that and every other failure it cannot
go on from (no memory, no picture) close its notifications first, so their
programs are told. A protocol error from the compositor is written to
stderr.
Signals go to the program that sent the notification and to nobody else.

**Text.** The font is `font` in `apps/notify/config.h`, found through
fontconfig and drawn with FreeType (`apps/common/draw.c`, which
`tw-launch` draws with too), so any character some installed font
has is shown: fontconfig's fallback list is walked for each character a
font lacks. Colour (emoji) and bitmap fonts are passed over, since their
pictures come in fixed sizes, and so are the pictures some outline fonts
(CJK ones such as WenQuanYi) carry for small sizes, one bit per pixel: only
outlines are drawn. Both libraries are opened with the first
picture, not at startup, so a program that only asks for the capabilities
costs no font. With fonts loaded `tw-notify` holds about 3 MB of its own,
most of it fontconfig's list of fonts; it is gone a second after the last
notification. There is no bold, no markup and no right-to-left text.

**The window.** The list is one layer surface on the overlay layer, top
right, drawn into a shared-memory picture that `tw-notify` unmaps as soon as
the compositor has it. On a screen with a fractional scale the picture is in
the screen's own pixels (fractional-scale and viewporter), its size rounded
up so that it is a whole number of logical pixels. The overlay layer is
above fullscreen windows, so a game does not hide the battery warning, and
below the lock screen, so a locked session shows none. When its monitor is
unplugged the compositor closes the surface, and the list opens again at
once on a monitor that is left; with none left the compositor closes it
before its first configure, and it comes back as soon as a monitor is
plugged in. So a warning that does not expire is not left out of sight. Over
the list the cursor is the default arrow, named through cursor-shape on
each enter; otherwise it would keep what the window below set, a hidden
one included.
When the compositor itself goes, `tw-notify` tells the programs their
notifications are gone (reason 1, expired) and exits.

At most `max_shown` notifications are listed. The oldest goes to make room
for a new one, but not a critical one while another could go: the battery
warning is sent once and does not expire.

A click closes the notification under it. A click while the list is
changing (a new picture not yet on screen) is let go, since it would be
matched against the new layout while the old one is shown. A left click on
one whose program
listed the action `default` first gets an activation token from the
compositor for that click and sends it on (`ActivationToken`, then
`ActionInvoked`), which is what lets the program bring its window forward
under tw's rule that only a token made from input may take the focus.
`GetCapabilities` says `actions` for that reason and because Chromium falls
back to drawing its own notifications when a service does not list it.

The service file is installed under `/usr/local/share`, which D-Bus reads
before `/usr/share` with the first to claim a name winning, so tw's entry
beats another notification service's without that one being removed.

## The terminal

### tw-term

Mod+T, the scratchpad, the launcher, the file manager and the viewer use
`tw-term` in `apps/term/`. Each window has one process with one
thread, plus the shell or command. There is no server to start at login.
The first picture gives `forkpty` the actual grid size, so the
shell can lay out its first prompt immediately. Later sizes go through
`TIOCSWINSZ`. The master is nonblocking. `main.c` reads up to 256 KiB per
turn before checking Wayland again. A blocked write waits for POLLOUT.
The queue can grow to 17 MiB to take the window library's largest paste
(16 MiB) with its delimiters and is freed when empty. A pidfd tells the
window when the command ends, even if a descendant still has the pty open.

The pinned libvterm decodes UTF-8 and escape sequences and handles
cursor, keyboard and mouse modes. Its state callbacks write directly to
the grids in `screen.c`. The alternate grid is allocated on first use.
Each grid is a ring of row pointers. A full scroll changes the first
row and clears the incoming rows. A scroll inside vertical margins moves
row pointers. Inserting or deleting characters through the right margin
of a plain ASCII row shifts just the written bytes. Styled or rectangular
moves still copy cells. A nonselective erase writes one blank span per
row, including the background colour. Selective erase checks protection
one cell at a time.

`row.c` stores ASCII as bytes, with zero for an unwritten column, and
ordinary Unicode as code points with a marker for the second column of
a wide character. Up to 32 non-default style ranges follow the text
in the same allocation. Overlapping style edits, more ranges or a
multi-code-point glyph switch that row to individual cells. These hold
three code points inline. Longer clusters allocate a tail. Only rows
that have had such a tail need a scan to count or free the extra storage.
Looking at a row never expands it.
The drawing path reads ASCII with foreground changes straight from the
row, looking up each colour once per range.

Rows leaving the primary grid move into history by pointer. The ring
holds up to 4096 rows or 8 MiB, counting reserved space and combining
characters. An incoming row can reuse an evicted allocation.

The program can change the window title. Repeated titles stay local. The terminal has no OSC
clipboard callback. Only an explicit paste takes text from Wayland, checks UTF-8,
removes control characters except tabs and line breaks and asks the terminal library for
brackets if the program requested them. Copy grows the text as needed.
The clipboard reader leaves room for one byte beyond the limit to tell
an exact fit from an oversized paste. On exit, all clipboard readers
together have half a second to finish.

`win.c` lets this window ask for a frame callback with a commit. A burst
of output before the callback changes the grid without drawing another
picture. The initial picture that starts the pty is released when the
first output replaces it. After that, up to two reusable buffers each
remember which rows have changed since their last use. Only that span is
painted and damaged. A fresh buffer or a one-use picture when both are busy
takes a full repaint. Adjacent identical compact rows can share the work of
drawing glyphs. The window copies the preceding strip only when neither
row has a cursor or selection. Moving an invisible cursor alone causes
no repaint. While suspended the window drops both
mappings and drains the pty without drawing. There is no blink timer or idle frame loop. The settings live
in `apps/term/config.h`.

Selection and search count cells from the oldest row. An incoming line
holds the view still while a selection is made or history is being read.
When a row is evicted, the selection moves with the text or ends if it
lost an endpoint. Search scans the stored rows and the live grid on a
query edit or a step, with one prefix table and one cell index per byte
of the query (up to 256 bytes). It makes no copy of history. In the
alternate screen only that screen is searched. The prompt overlays a
row away from the match, so the pty keeps its size. Zoom changes the
grid, invalidates both pictures and tells the pty the new size.

Copy, search and Ctrl+click join soft wraps. On resize, `screen.c` reads
the history and primary grid in order, breaking each logical line at the
new width. A height change moves rows by pointer. On a width change,
complete lines that already fit can also move by pointer. Reflow keeps
wide cells together and tracks the cursor, a pending wrap and prompt
marks even while the primary screen is hidden. The alternate screen
keeps its rectangular layout.

The patch in `subprojects/packagefiles/libvterm/` exposes the cursor, line
metadata and a read-only view of the current pen. The screen copies the
pen when storing a style. The parser scans printable ASCII eight bytes
at a time within the read buffer, handles tabs, soft wraps, CRLF,
backspaces, short cursor addresses and one- or two-parameter SGRs
between runs. Split or more complex sequences use the usual parser.
ASCII repeats are bounded by the margin and written in blocks. Unicode
runs of equal width use the decoder buffer directly. Mixed widths use
up to 128 columns of scratch space with markers for wide tails. A cluster
that fits can be written in one go. At a margin or a read boundary the
parser can extend a glyph it has already written. Empty non-final string
fragments leave the initial flag for the first payload byte, so an OSC 133
prompt mark can cross reads.

At the bottom of a full scrolling region with the default background,
a CRLF exposes an empty row. The parser passes up to 128 complete ASCII
lines that fit their rows to `putlines` together. The grid rotates and
applies both history limits for every line. Only the rows present before
the batch can carry prompt and continuation marks. The parser moves
their metadata once per batch and remembers the last glyph for repeat
and combining characters. Each pty read reports one span of changed rows.

The parser uses utf8proc to group characters across reads, with room for
ten code points per cell. Single characters go directly to the shared
glyph cache. A fixed-pitch face supplies the cell width from its metrics
before the first glyph is loaded. After measuring the first face, the terminal releases the
fontconfig lookup tables. The first character missing from that face
reopens the fallback list. This saves memory on plain text and costs a
lookup on first fallback.
`cluster.c` opens HarfBuzz and FreeType faces on demand for combining
characters and colour emoji. Shaping stays within one cell or wide pair.
A 32-entry cache keeps the pixels before and after shaping, allocated on
demand for cells of up to 1024 pixels (at most 256 KiB of pixel data).
A hit requires the same characters, size, baseline, colour and original
pixels, including any overhang from the previous cell. Larger glyphs
draw directly. There is no IME or image protocol.

The child sees `xterm-256color` and true colour. Applications can opt into
the [Kitty keyboard protocol](https://sw.kovidgoyal.net/kitty/keyboard-protocol/).
Each screen has a stack of flags. `keyboard.c` remembers presses to match
releases. A keyboard switch can send the same layout again. The shared
key handler maps only the latest pending layout. The first key or
nonzero modifier state pays for compiling it. It keeps a copy of the
compiled layout's source up to 256 KiB, so an exact match needs just
a fresh modifier state. Changing layouts stops key repeat and compose.
Synchronized output (DEC mode 2026) holds drawing while the
pty keeps draining. A one-shot timer releases a forgotten hold after a
second. `wayland.c` offers the selection on PRIMARY and requests activation
on a bell. Ctrl+click passes a visible HTTP or HTTPS URL to `xdg-open`
as one argument. Ctrl+Shift+N starts another instance in the child's
working directory via procfs. [Terminal keys](setup.md#tw-term).

## The session script

`data/tw-session` starts tw as a login session, from a login screen's entry
or typed on a text console. It publishes the session to the user's D-Bus
and systemd, so it is never run inside another desktop to try it out;
`TW_SESSION_PRINT=1 sh data/tw-session` prints what it would do instead.

What it does besides starting tw:

- **Picks the GPUs**; see [the NVIDIA GPU](#the-nvidia-gpu-tw-gpu).
- **Points programs at the keyring.** It sets `GNOME_DESKTOP_SESSION_ID`,
  without which Chromium and Electron programs use no keyring at all (their
  `safeStorage` reports `basic_text`) and cannot keep a login. The keyring
  itself is not tw's business: the user's systemd starts it and its PAM
  module unlocks it at login.
- **Keeps the accessibility bus off** unless `TW_A11Y=1` is set. It exports
  `NO_AT_BRIDGE` for GTK 3 and `GTK_A11Y` for GTK 4. The programs tw starts
  inherit that, but the one that started the bus at every login is the
  file-dialog portal, a GTK 3 program that systemd starts, and such
  programs only see what `dbus-update-activation-environment` hands on. So
  the names to hand on are kept in one list (`service_env`), which the
  startup command passes along with where the session is.

  Telling the toolkits is not enough for Chromium and Electron programs,
  which ask the session bus for the accessibility bus's address as they
  start; the session bus then starts the bus's launcher, which stays. So
  `tw-a11y.conf` adds `ConditionEnvironment=!NO_AT_BRIDGE` to the bus's
  user unit: it starts only where systemd has not been handed that
  variable, and the caller is told at once that there is no such service.
  With `TW_A11Y=1`, `tw-session` also takes the variable back from systemd,
  which remembers what an earlier session told it for as long as the user
  is logged in anywhere.
- **Hands on `DISPLAY` only if it is tw's.** Only the startup command,
  which tw runs, knows whether tw opened an X11 display. Without one, a
  `DISPLAY` an earlier Plasma session left in systemd would send the
  programs D-Bus and systemd start to an X server that is gone, so it is
  taken back: `dbus-update-activation-environment` cannot unset a variable
  and is handed `DISPLAY=` (an empty one, which Xlib reads as none), then
  systemd unsets it.
- **Takes it all back when tw exits.** systemd keeps what it was handed
  for as long as the user is logged in anywhere (the user manager outlives
  a logout by `UserStopDelaySec`, or for good while anything of the session
  is left), and Plasma imports systemd's environment as it starts: it
  would run with the accessibility bus off and its programs kept off the
  NVIDIA GPU. So the script does not `exec` tw but waits for it (one idle
  shell, about 300 KB, no wakeups), and then has systemd unset every name
  in `service_env` and `DISPLAY`. A `trap` on `HUP` and `TERM` keeps the
  shell until tw is gone when the session is ended from outside. D-Bus's
  own copy cannot be unset and stays; it reaches only the services D-Bus
  starts without systemd.
- **Says what a system update broke**, by running `tw-check`
  (`data/tw-check`): each of tw's programs and `tw-view`'s modules is put to
  `ldd`, and any that misses a library, a library version or, for the
  programs, a symbol is named with it, along with how to build tw again. A
  broken `tw-lock` gets a warning of its own: tw still finds it installed and
  would lock to a curtain nobody can open. The same goes for its password
  check: the script walks the PAM service the locker names, through what it
  includes, and looks that every module is there and finds its libraries
  (`tw-check pam` for that alone). It does not ask PAM to check anything: a
  made-up wrong password counts against the account, and enough of them lock
  it. pacman runs the same script after
  upgrading or removing packages (`data/tw.hook.in`, installed in
  `/etc/pacman.d/hooks`), which is when the owner can still act on it with
  the session up; nothing watches for it in between. Before that comes
  [the trial of the update](#system-updates-tw-gate), which should leave
  it nothing to say.
- **Runs `~/.config/tw/autostart`**, if there is one, once tw is up.

If seatd or logind goes away while tw runs, wlroots loses the seat and
with it every GPU and input device, which nothing can bring back. tw then
exits with status 1 (`handle_session_destroy()` in `main.c`) rather than
stay up with a black screen and no keyboard, so the login ends and can be
started again.

The desktop portals are not the script's: `tw-portals.conf`, installed for
xdg-desktop-portal, has screen capture and screenshots (for programs that ask
the portal for one, which takes `grim` and `slurp`) served by the wlr
backend and everything else (file dialogs) by the GTK one.

Nor is the power key. logind powers the machine off at a short press
unless a desktop takes the key over, as KDE does to ask first. tw asks
nothing, and on the G615LM, whose power key sits beside the USB ports, a
press while plugging a mouse in ended the session. `tw-logind.conf`,
installed for logind, makes a short press do nothing and a press held for
five seconds a clean power-off. On a laptop whose firmware cuts the power
after four seconds, that clean power-off never comes; `systemctl poweroff`
always works. Because it is logind's setting, it holds at the text console
too. The same file has the lid, the suspend and hibernate keys and being
idle do nothing ([Sleep](#screen-off-and-lock)).

`data/post-install.sh` is what `meson install` runs last: it has systemd,
polkit, udev, logind and the installing user's systemd read the new files,
and does nothing for a staged install.

## The patches to wlroots

The pinned wlroots carries three patches of tw's, in
`subprojects/packagefiles/wlroots/`. Two are for four things any program could
do that ended it, and with it the session. `popup-checks.patch`: a menu moved
before it is first shown or after it is hidden (an assertion), and a bar
given a menu whose window has gone (a null pointer).
`foreign-output-checks.patch`: a window made the parent of another
(xdg-foreign) after it had given up being a window while its surface stayed
(used after it was freed), and a screen's mode that a program had let go of,
or was never told of because it came while the screen was off, named to it
as the current one (an assertion; a wild pointer in a release build). None
can be guarded against from tw, since wlroots fails before telling it.
The third, `hdr.patch`, is what [HDR](#hdr) needs and is listed at its top; it
is the largest and the first to look at when the pin moves.
`meson.build` refuses a copy of wlroots without them. Upstream had none of
these fixes when this was written; moving the pin means looking again.

## System updates: tw-gate

An update of the system must not leave tw broken, and the owner keeps plain
`pacman -Syu`. So tw puts itself in the way of every transaction, with
pacman's own hooks: one before it (`data/tw-gate.hook.in`, `AbortOnFail`),
which tries it on tw and can stop it, and one after it, which installs what
was tried. By then pacman has downloaded the packages and nothing is changed.

A hook is told the names of the packages a transaction touches, not what
becomes of each. So one more runs first, for removals alone
(`data/tw-gate-removing.hook.in`): pacman hands it only the packages on their
way out, those replaced or in conflict among them, and every other name is a
new package that has to be in the cache. A name asked for as
`repository/name` is looked up in that repository.

**What is tried** (`data/tw-gate`). A transaction that touches a package
owning something tw's programs or modules load (asked of `ldd` each time, not
listed by hand), one they read or load as they run (Mesa, the keyboard
layouts, PAM, PipeWire and so on) or one tw is built with. The new package files are
found in pacman's cache (`pacman -Sp`, or the files given to `-U`), and the
files that go away by comparing each package's list with the installed one.
A removal by hand is not built: it is refused if tw loads or is built with
what is removed.

**The copy of the system** (`data/tw-gate-run`). In a mount namespace of its
own, overlays on `/usr` and `/etc`: the new packages are unpacked into the
upper directories, the files that go are removed (but for those another new
package brings, as when a package is split), and `ldconfig` is run.
Configuration comes from the packages as pacman will put it there: a file
changed by hand (asked of `pacman -Qii`) is kept, since the new one only
lands beside it. No package scripts run. Nothing outside sees any of it, and the namespaces take
it, and every process started, with them. In there tw is built as `nobody`
from the kept source, installed into a staging directory, and its test suite
run, the budget test aside. The hook has no network, and needs none: the
subprojects are part of the copy.

**The question is whether the update breaks tw**, not whether all is well.
A test that fails is run once more (one that then passes is named and does
not stop anything). What still fails is run again on the system as it is,
and only what passes there stops pacman; likewise a build that fails there
too does not, as long as the installed tw still loads in the copy
(`tw-check`). Packages that would leave the lock screen unable to check a
password (`tw-check pam` in the copy, where it passes on the system) stop
pacman whatever the tests say. A new library name is not a failure at all: tw is built against
it and installed afterwards. Anything that keeps the trial from coming to an
end stops pacman, with how to go past it (`tw-gate allow`), and so does
Ctrl-C.

What passed is kept whole or, on a full disk, stops pacman. It is installed
file by file, each written beside the old one, brought to the disk and
renamed over it, so a full disk or the power going leaves the old file whole;
what was built is then kept, for `tw-gate post` to be run again.

**What root installs** is built from `/var/lib/tw/source`, copied there by
`meson install` and writable by root only, with that build's options. If it
cannot be copied none is kept (`tw-gate forget`), and upgrades go untried: the
copy before it would put an older tw over the one just installed. A
working tree, which any program of the user's can write, is never built by
the hook: that would hand every such program root at the next upgrade.

**What it costs:** nothing until pacman runs, then a build and the tests:
about 5 s and 60 s on the G615LM. The tests wait on timers (blanking, the
lock, the frame cap) and their wall time is that of the longest, so the ones
that waited most are split in several (`idle`, `power`) to run side by side.
Each package is read once as it is laid over the copy. `/var/log/tw-gate.log`
says how long each step took (reading the transaction, making the copy,
building, the tests): where a try is slow, look there first.

**What it cannot try:** the kernel, and the NVIDIA driver, whose libraries
work only with the module of their own version (the `render` test skips
itself then). A package's install scripts and later hooks do not run in the
copy.

## The NVIDIA GPU: tw-gpu

On a laptop that also has an Intel (or AMD) GPU the NVIDIA GPU is off until
something needs it, and none of this is in tw's C code.

**Off** means its kernel driver is unloaded and the GPU is off the PCI bus
(`remove` on the device; the root helper leaves the port's path in
`/run/tw-gpu-off`, and scans that port to bring the GPU back, removing the
note only once the GPU is back: without it the machine would pass for one
with no NVIDIA GPU). The driver goes module by module, and before the
core `nvidia` whatever else holds it, by what the kernel lists as its
holders: a module a driver release adds would otherwise keep it loaded for
good. Unloading alone is not enough: NVIDIA's libraries load the driver through their setuid
`nvidia-modprobe` as soon as a program asks about the GPU, which `btop` and
`fastfetch` do, and modprobe's configuration cannot refuse it (kmod ignores
`install` commands for a module with soft dependencies, which `nvidia`
has). With no NVIDIA GPU on the bus the driver itself refuses to load.

**`tw-session`** does three things for this. A GPU, for it, is any display
controller on the PCI bus (class `0x03`): VGA, but also 3D (`0x0302`),
which is what the NVIDIA GPU of many laptops calls itself and which has no
`boot_vga` file. The first GPU is the one with the built-in panel connected
(eDP, LVDS, DSI); without one (a desktop), the one the firmware showed the
boot screen on (`boot_vga`), or else the first that is not NVIDIA's. The
panel comes before `boot_vga` because the kernel picks the boot VGA device
among VGA controllers only: a laptop whose integrated GPU is of another
class (`0x0380`, some AMD ones) has it on the NVIDIA GPU. It names the GPUs tw may use in
`WLR_DRM_DEVICES` whenever the machine has a second GPU, be it loaded,
without its driver, or switched off, because wlroots opens a GPU that
appears later only when that variable is unset; so the GPU can come and go
under a running tw. It keeps programs on the first GPU
(`__EGL_VENDOR_LIBRARY_FILENAMES`, and `VK_LOADER_DRIVERS_DISABLE='*nvidia*'`,
which goes by the driver manifest's name and so survives a Mesa update
during the session), so that none of them grabs the NVIDIA GPU while it
is on for another. It hands the same two on to D-Bus and systemd for the
programs they start (the portals), and takes them back from systemd on a
login that does not set them. And once tw is up it runs
`tw-gpu login`, unless a monitor is on the NVIDIA GPU; what that says goes
to the journal (`journalctl -t tw-gpu`). With `TW_ALL_GPUS=1` it does none
of this, but brings back a GPU that `tw-gpu` switched off earlier in the
boot, with `tw-gpu run true` before tw starts: `on` would leave it kept on
for the sessions after.

**`tw-gpu run <program>`** switches the GPU on, starts the program with
NVIDIA's offload variables, and switches it off afterwards. `tw-launch`
starts the desktop entries with `PrefersNonDefaultGPU=true` or KDE's
`X-KDE-RunOnDiscreteGpu=true` through it. For another launcher there is
`tw-gpu launch`, through which that launcher starts everything: it does
the same for such entries and otherwise just runs the program. It reads
the entry the launcher names in `DESKTOP_ENTRY_PATH` (fuzzel sets it), and
without that looks the desktop ID up as the specification says,
each dash standing for a dash or a directory (`kde-foo.desktop` may be
`kde/foo.desktop`).

Who still needs the GPU is tracked with one lock file: every program
started by `run` inherits a shared lock on it, and the switch-off
(`settle`), arranged before the program starts and in a session of its own,
waits for the exclusive lock. So there is no counter to get out of step.
One `settle` waits at a time (a second lock, `tw-gpu.settle`, held only
while waiting): a program that stays all session, Steam, would otherwise
gather one waiting for each game started beside it.

The root helper leaves a GPU alone that any program has open (it reads
`/proc/*/fd`), and then one `tw-gpu retry` waits for that to end: it looks
at the driver's use counts every five seconds and tries again when they
have changed. That is the only polling in all of this. It runs only while
the GPU is on although nothing asked for it, and gives up after ten minutes
in which nothing changed: something that keeps the GPU open all session (a
monitoring program) would otherwise keep it waking every five seconds. The
next `run` or `off` tries again. It is also what waits for a login screen,
which keeps the GPU open for some seconds after tw has the screen.

NVIDIA's own daemons keep the driver open too, and are not counted as
users: `nvidia-powerd` and `nvidia-persistenced` are stopped before the
driver is unloaded and started again with the GPU, each if it is enabled.
Before the GPU leaves the bus, its other NVIDIA functions (its sound, on
some a USB-C controller) are allowed to sleep: the slot loses power only
when every function on it is asleep. While the GPU is off, those other
functions' `link/clkpm` in sysfs must not be read: kernel 7.3.4 frees the
link's power state along with the GPU but keeps the file, and reading it
crashes the reading program with a NULL dereference in the kernel
(`clkpm_show`). That was seen on the G615LM, from a probe that read every
`/sys/bus/pci/devices/*/link/*`. Nothing tw runs reads that file. A
program killed there may never release the file, and the next `tw-gpu on`
re-creates it, so reboot before using the GPU again.

The helper leaves alone a GPU that another driver than NVIDIA's has
(nouveau), and one whose driver is no longer on the disk: after a kernel
update the running kernel's modules are gone until the next boot, and a
driver unloaded then could not be loaded again. `tw-gpu` then keeps it on
and says to reboot. A machine with no NVIDIA driver installed at all is
told apart by the running kernel's own modules still being there, and is
told so instead. `tw-gpu` also keeps the GPU on whenever tw has it open,
and `off` says so: when `WLR_DRM_DEVICES` names it, or names no GPUs in a
tw session (`XDG_CURRENT_DESKTOP=tw`; one GPU, or `TW_ALL_GPUS=1`), so that
wlroots opened them all. Outside a tw session (Plasma, a text console) it
goes ahead, and the root helper leaves the GPU on if anything has it open.

Switching on has a trap: the kernel announces the GPU before a driver can
bind to it, udev loads the driver in answer, that load fails ("probe
routine was not called"), and a load made right then fails with it. The
helper runs `udevadm settle` first and tries the load up to five times.

Switching needs root: `tw-gpu` starts `tw-gpu@on.service` or
`tw-gpu@off.service`, which a polkit rule allows, and those run
`tw-gpu-root`. The two units could run side by side, so the helper takes
a lock (`/run/tw-gpu.lock`) and does one thing at a time. When a unit
fails, `tw-gpu` says which journal to read. `tw-power` and `tw-bluetooth`
are built the same way; `tw-power`'s lock does not order two profiles (tw
runs its own one at a time), it keeps one set by hand at the same moment
from mixing with tw's.

A udev rule (`72-tw-gpu.rules`) lets an NVIDIA GPU whose driver is
unloaded power down. CachyOS's `71-nvidia.rules` forbids that; tw's sorts
after it and wins. `tw-gpu` takes the GPU off the bus anyway, so the rule
matters for a driver unloaded by hand or a GPU that could not be removed.

## Bluetooth: tw-bluetooth

Bluetooth is handled like the NVIDIA GPU: off until asked for, with none of
it in tw's C code. `bluetoothd` otherwise runs all day, because systemd
starts it whenever the kernel has an adapter (udev gives every Bluetooth
device a wish for `bluetooth.target`), whether the radio is blocked or not.
So off is not a stopped service but a driver that is not loaded: with no
adapter nothing starts the service, the stock `bluetooth.service` stays
enabled as shipped, and the Bluetooth modules are out of the kernel too.

**The blacklist is also the list.** `tw-bluetooth.conf`, installed into
`modprobe.d`, blacklists the adapter's driver (`btusb`). A blacklist stops
what udev does at boot, loading by the device's alias, and not a load by
name, so the same file is the list of what `tw-bluetooth on` loads: the
root helper reads the names out of it. An adapter on another bus (UART,
SDIO) has a driver the file does not name and is there from boot; once
`off` has unloaded it, `on` has to know it. So the helper keeps every
module it unloads in `/run/tw-bluetooth-unloaded` and loads those too.

`on`, `off` and the timer's `idle` are three units, which systemd would run
side by side; the helper takes a lock first, so the timer running out
during an `on` waits for it, and then does nothing: an `idle` whose note is
less than five minutes old comes from a timer the `on` has just started
over. `tw-power`'s helper takes a lock too.

**On** leaves `/run/tw-bluetooth`, loads the drivers, waits for an adapter,
lifts the radio's block and starts `tw-bluetooth-idle.timer`. It lifts the
block a second after udev has settled, not at once, because systemd puts
the block back to what it was when the adapter was last there
(systemd-rfkill) and would undo it; once it has seen the block lifted, "not
blocked" is what it puts back from then on.

`on` also starts the service itself at the end, since an adapter that was
there already (an earlier `off` that could not unload its driver) brings
no event that would start it. Without bluez there is no service to start:
the adapter is on all the same, and the helper says what is missing.

**Off** stops `bluetooth.service` and unloads every module that holds the
Bluetooth core and then the core, in up to five passes half a second apart:
the sound service keeps a Bluetooth socket open until it has seen the
daemon go.

**The service cannot simply be stopped.** When `bluetoothd` leaves the bus,
WirePlumber calls it to take back what it had registered, and the system
bus starts a service that is called while it is not running (the calls that
take leave have auto-start on, unlike the one that looks for it). Without
more, the service was running again 7 ms after it had stopped, held `bnep`
and the core, and `off` failed; or it was started while the helper was
unloading, and its first socket made the kernel load the core again after
`off` had reported success. So `tw-bluetooth-service.conf` adds
`ConditionPathExists=/run/tw-bluetooth` to `bluetooth.service`: the service
starts only while Bluetooth is switched on. That is why `on` leaves the
note before it loads the driver, and `off` removes it before it stops the
service. A start that the condition refuses is one line in the journal.

**Off by itself.** Bluetooth goes off when nothing has been connected for
ten minutes, with no process waiting for that. The kernel keeps each
connection as a device next to its adapter (`hci0:256`); a udev rule starts
the timer over whenever one is removed, and when the timer runs out the
helper (`idle`) switches off unless a connection exists, or a Bluetooth
module it would unload is no longer on the disk for the running kernel
(after a kernel update, until the next boot; a driver the file names that
is not loaded here does not count). Both only while
`/run/tw-bluetooth` is there, so a machine that has Bluetooth on from boot
(built with `-Dbluetooth=false`, or before its first reboot) is left alone.
A second udev rule lets a USB adapter sleep (`power/control` to `auto`),
which its driver would do as it loads and nobody does with the driver kept
away. It finds the adapter by its Bluetooth interface, which every adapter
has, and sets the whole device: a chip that is Wi-Fi and Bluetooth in one
often does not call itself a Bluetooth device as a whole.

Two other designs were weighed and dropped. Following the radio's block
(`rfkill unblock` starts the daemon, `block` stops it) needs no root
helper, but leaves the modules loaded and has no clean way to start: a new
adapter is unblocked until systemd blocks it again, so the daemon would
start and stop at every boot. Running WirePlumber's Bluetooth half as a
second instance only while Bluetooth is on would take 2.9 MB off its line
in `btop`, of which 0.28 MB is memory in use, for a whole second
WirePlumber while Bluetooth is on.

## Power profiles: tw-power

A profile is three settings in `/sys` that only root may write, the same
three power-profiles-daemon writes before it stays for the session:

| Profile | Platform profile | Each CPU's `energy_performance_preference` | `energy_perf_bias` |
| --- | --- | --- | --- |
| saver | `low-power`, or `quiet` where a machine has no such | `power` | 15 |
| balanced | `balanced` | `balance_performance` | 6 |
| performance | `performance` | `performance` | 0 |

Under the `performance` governor intel_pstate and amd-pstate refuse every
preference but `performance`, so `saver` and `balanced` move such a CPU to
`powersave` first, as the daemon does. A CPU with no preference to set
(acpi-cpufreq, or either driver in passive mode) keeps its governor: there,
`powersave` means its lowest speed all the time. Nothing else in cpufreq or
intel_pstate moves with the daemon's profiles, and ASUS's
`throttle_thermal_policy` follows the platform's profile by itself.

`tw-power` has them written by a root helper through a oneshot unit, the
way `tw-gpu` does its switching, and nothing stays running. The three
helpers' units give up after 90 seconds, so a driver that hangs cannot
hold every later start forever, and are never refused for starting too
often, nor is the Bluetooth timer: a loose cable or a device dropping in
and out starts them many times. A
machine that lacks one of the settings is not given it, and a setting that
already reads as wanted is not written.

`tw-power away` and `tw-power back` go through the same helper and lock,
for the keyboards and mice while the screen is off
([Screen off and lock](#screen-off-and-lock)). `away` lets sleep
(`power/control` `auto`) each USB device that the firmware does not call
built in (`removable` is not `fixed`: the laptop's own keyboard is
`tw-keyboard.rules`' and always may), that can wake the machine (bit 5 of
`bmAttributes`), that is kept awake now (`power/control` `on`), and that
has a boot keyboard or boot mouse interface (HID class 03, subclass 01,
protocol 01 or 02). It lists each in `/run/tw-power-away`, and `back`
wakes only those, and only when the list is there; `tw-power back` starts
no unit without it. So a device somebody let sleep by hand stays so, a
headset's volume buttons are left alone, and a device plugged in while the
screen is off is awake already.

## Thunderbolt

Thunderbolt devices are let in by a udev rule (`tw-thunderbolt.rules`, the
one in the kernel's own guide) instead of boltd, which runs from boot only
to approve them. Where the kernel's DMA protection is on
(`iommu_dma_protection` reads 1) boltd approves every device without asking,
and the rule does the same as the device appears. Where it is off the rule
does nothing. [setup.md](setup.md#thunderbolt-a-dock-without-a-daemon) says
how to tell and when to keep boltd.

## The built-in keyboard

A laptop's own keyboard is often a USB device, and the kernel keeps a USB
device awake unless told it may sleep. Awake, it is polled every few
milliseconds, and on both of the owner's laptops that alone kept the
processor out of its deepest idle state (package C10). Letting it sleep took
the idle G615LM from 7.37 to 6.29 W and C10 from none to 56% of the time
([g615lm.md](g615lm.md#battery)), and the G533ZW from 8.36 to 6.45 W and
C10 from none to 78% ([g533zw.md](g533zw.md#before-and-after)). `tw-keyboard.rules` tells the kernel so
for a keyboard that is built in: one on a port the firmware calls `fixed`,
with a boot-keyboard interface (HID class 03, subclass 01, protocol 01) in
udev's `ID_USB_INTERFACES`. It sleeps two seconds after the last key (the
kernel's default delay), and the next key wakes it and is not lost. A
keyboard or mouse plugged in is left awake while the screen is on: the two
the owner uses (a Corsair K70 and a Logitech G502) lose input as they wake
([g615lm.md](g615lm.md#battery)). tw lets them sleep while the screen is
off instead ([Screen off and lock](#screen-off-and-lock)).

What it breaks: on both ASUS laptops the keyboard's light is set through
the kernel (`asus::kbd_backlight`), whose `hid-asus` driver sends the level
to the keyboard without waking it first. While the keyboard sleeps the
send is refused (`Asus failed to set keyboard backlight: -113` in the
kernel log, -113 being what the USB core says of a suspended device), so
`tw-light` changes the number and not the light. It sleeps whenever
the typing is on another keyboard. The keyboard's own Fn keys work, since
it handles them itself, awake from the key press; `tw-control` has no
keyboard-light row for that reason. Waking the device before the send is
the driver's to do.

The rule applies as the keyboard appears, which is at boot; after an
install, `echo auto | sudo tee /sys/bus/usb/devices/<keyboard>/power/control`
does the same until then.
