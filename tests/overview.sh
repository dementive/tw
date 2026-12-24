#!/bin/sh
# The overview: Mod+O, the hot corner, its own keys, clicking and dragging
# its cards, fullscreen, and the lock. $3 = tw-test-keys, $4 = tw-test-capture.
#
# The geometry on the one 1280x720 headless output: a window of a 1/2 column
# is 640 by 720, there are 15 pixels between windows and 60 between rows, and
# the margin is 30. Each workspace with windows, and the one shown, is a row;
# the zoom is 0.5 or whatever fits them all.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

on='activated=1 suspended=0'
visible='activated=0 suspended=0'
frozen='activated=0 suspended=1'

# no_keyboard_since <name> <point>: no keyboard enter reached the window.
no_keyboard_since() {
	! since "$1" "$2" | grep -q '^keyboard enter'
}
# no_keys_since <name> <point>: no key reached the window.
no_keys_since() {
	! since "$1" "$2" | grep -q '^key '
}
# keyboard_leaves <name>: how many times it has lost the keyboard.
keyboard_leaves() { grep -c '^keyboard leave' "$run_dir/$1.log" || true; }
leaves_are() { [ "$(keyboard_leaves "$1")" = "$2" ]; } # <name> <count>

start_tw

# --- Mod+O and the keys -------------------------------------------------------
start_client a
expect_keyboard a enter "the first window to get the keyboard"
press super+2
start_client b
expect_state b "$on" "b on workspace 2"

press super+o
expect_keyboard b leave "Mod+O to take the keyboard for the overview"
expect_state b "$on" "the active window to stay activated"
point=$(lines b)
press x
sleep 0.1
no_keys_since b "$point" || fail "typing in the overview reached the window"

# Plain Up shows the workspace above and freezes the one left; it does not
# give a window the keyboard.
point=$(lines a)
press Up
expect_state a "$on" "Up to show workspace 1"
expect_state b "$frozen" "workspace 2 to freeze"
no_keyboard_since a "$point" || fail "an arrow gave a window the keyboard"
press Down
expect_state b "$on" "Down to show workspace 2 again"
expect_state a "suspended=1" "workspace 1 to freeze again"

# Mod+Page_Up and Mod+Page_Down move between workspaces as outside the overview,
# onto the empty workspace 3 below too.
point=$(lines b)
press super+Page_Down
expect_state b "$frozen" "Mod+Page_Down to show the empty workspace 3"
press super+Page_Up
expect_state b "$on" "Mod+Page_Up to come back from it"
press super+Page_Up
expect_state b "$frozen" "Mod+Page_Up to show workspace 1"
expect_state a "$on" "workspace 1 to be shown"
press super+Page_Down
expect_state b "$on" "Mod+Page_Down to come back"
no_keyboard_since b "$point" || fail "a workspace binding closed the overview"

# Escape closes and gives the keyboard back; Return does the same.
press Escape
expect_keyboard b enter "Escape to close"
press super+o
expect_keyboard b leave "Mod+O to open it again"
press Return
expect_keyboard b enter "Return to close"

# --- Moving things while it is open ------------------------------------------
# a and c share workspace 1 in two columns; moving c's column left and right
# still follows it, and the card follows the strip.
press super+1
start_client c
expect_state c "$on" "c to open beside a"
press super+o
expect_keyboard c leave "Mod+O to open the overview"
press super+ctrl+Left
expect_state c "$on" "Mod+Ctrl+Left to move the column and keep its focus"
expect_state a "$visible" "the other column to stay visible"
press super+ctrl+Right
expect_state c "$on" "Mod+Ctrl+Right to move it back"
press Escape
expect_keyboard c enter "the keyboard to come back to the moved column"

# --- The pointer --------------------------------------------------------------
# No pointer focus on cards; a click selects and closes.
press super+o
expect_keyboard c leave "Mod+O to open the overview"
point=$(lines c)
pointer_to 750 200
sleep 0.1
no_keyboard_since c "$point" || fail "a card took the keyboard by itself"
! since c "$point" | grep -q '^pointer enter' ||
	fail "a card took the pointer by itself"
click
expect_keyboard c enter "a click on a card to focus it and close"

# A click on the backdrop only focuses that monitor: the overview stays open.
press super+o
expect_keyboard c leave "Mod+O to open it again"
point=$(lines c)
pointer_to 100 100
click
sleep 0.2
no_keyboard_since c "$point" || fail "a backdrop click closed the overview"
expect_state c "$on" "the backdrop click to leave the window active"

# A press on a notification keeps its release when the pointer has left it by
# then, and only then does the pointer leave.
start_client note --notification
note_pid=$last_client_pid
press "move:1100,40:$screen_size" down "move:600,360:$screen_size" up
expect_line note "button 272 released" "a notification to hear the release made beside it"
wait_until "the pointer to leave the notification after the release" \
	last_line_matches note pointer '^pointer leave'
kill "$note_pid"
wait "$note_pid" 2>/dev/null || true
press super+o
expect_keyboard c enter "Mod+O to close it"

# Clicking a card on the workspace above switches to it and closes. Workspace 1
# is the upper row (a at 355 to 637, c at 643 to 925, 30 to 347 down), workspace
# 2 the lower (b, 373 to 690 down).
press super+2
expect_state b "$on" "b back on workspace 2"
press super+o
expect_keyboard b leave "Mod+O to show both workspaces"
pointer_to 450 200
click
expect_keyboard a enter "a click on the other workspace's card to focus its window"

# --- The hot corner -----------------------------------------------------------
# Entering the top-left pixel toggles; sitting in it does not.
sleep 0.1
before=$(keyboard_leaves a)
pointer_to 10 10
pointer_to 0 0
wait_until "the hot corner to open the overview" leaves_are a $((before + 1))
pointer_to 0 0
sleep 0.1
[ "$(keyboard_leaves a)" = "$((before + 1))" ] ||
	fail "the hot corner toggled again without the pointer leaving it"
pointer_to 10 10
pointer_to 0 0
expect_keyboard a enter "leaving the corner and coming back to close it"
pointer_to 10 10
pointer_to 0 0
wait_until "the hot corner to open again after being left" leaves_are a $((before + 2))
press Escape
expect_keyboard a enter "Escape to close the hot corner's overview"

# --- Fullscreen ---------------------------------------------------------------
press super+shift+f
expect_state a "fullscreen=1" "Mod+Shift+F to go fullscreen"
point=$(lines a)
pointer_to 10 10
pointer_to 0 0
sleep 0.2
no_keyboard_since a "$point" || fail "the hot corner opened over a fullscreen window"
expect_state c "suspended=1" "the other column to be out of sight behind the fullscreen window"
press super+o
expect_keyboard a leave "Mod+O to work over a fullscreen window"
expect_state c "suspended=0" "the overview to show the column beside the fullscreen window"
# The fullscreen window is drawn at its own size (214 to 777) and the column
# beside it (784 to 1066), not under it.
pointer_to 900 200
click
expect_keyboard c enter "a click on the column beside the fullscreen window to focus it"
expect_state a "fullscreen=1" "the window to stay fullscreen"
press super+o
expect_keyboard c leave "Mod+O to open it again"
pointer_to 400 200
click
expect_keyboard a enter "a click on the fullscreen window to focus it again"
expect_state a "fullscreen=1" "the window to stay fullscreen after the overview"
# The corner closes an overview that a fullscreen window is a card of.
press super+o
expect_keyboard a leave "Mod+O to open it over the fullscreen window"
pointer_to 10 10
pointer_to 0 0
expect_keyboard a enter "the hot corner to close the overview"
press super+shift+f
expect_state a "fullscreen=0" "Mod+Shift+F to leave fullscreen"

# --- The wheel ----------------------------------------------------------------
press super+o
expect_keyboard a leave "Mod+O to open the overview"
point=$(lines a)
pointer_to 640 360
press wheel:1
expect_state b "$on" "the wheel down to show the next workspace"
expect_state a "suspended=1" "the workspace left to freeze"
sleep 0.1
press wheel:-1
expect_state a "$on" "the wheel up to come back"
sleep 0.1
press hold:super wheel:1
expect_state c "$on" "Mod and the wheel to focus the next column"
no_keyboard_since a "$point" || fail "Mod and the wheel closed the overview"
press Return
expect_keyboard c enter "Return to close after the wheel"

# --- Carrying windows between workspaces --------------------------------------
# A drag carries the window's column, as Mod and the mouse do outside the
# overview. Dropped on another workspace's card it goes there beside the
# column under it; the overview stays open, and what was left behind freezes.
# Workspace 1 holds a and c, workspace 3 holds b, 2 is empty and not shown:
# a is at 355 to 637 and c at 643 to 925, 30 to 347 down, and b under a, 373
# to 690 down.
press super+2
expect_state b "$on" "b on workspace 2"
press super+ctrl+3
expect_state b "$on" "b carried to the empty workspace 3"
press super+1
expect_state c "$on" "c focused on workspace 1"
press super+o
expect_keyboard c leave "Mod+O to open the overview to carry a window"
# The wheel goes workspace by workspace, as the keys do, the empty one too.
pointer_to 640 600
press wheel:1
expect_state c "suspended=1" "the wheel to show the empty workspace 2"
sleep 0.1
press wheel:1
expect_state b "$on" "the wheel to show workspace 3"
sleep 0.1
press wheel:-1
sleep 0.1
press wheel:-1
expect_state c "$on" "the wheel up to show workspace 1 again"
point=$(lines c)
# The way there goes over the hot corner, which does nothing to a card held.
press "move:784,190:$screen_size" down "move:700,300:$screen_size" "move:0,0:$screen_size" \
	"move:420,530:$screen_size" up
expect_state c "$on" "the window dropped on the other card to be there"
expect_state a "suspended=1" "the workspace it left to freeze"
no_keyboard_since c "$point" || fail "a drop closed the overview"
press Return
expect_keyboard c enter "Return to close after the drop"
press super+1
expect_state c "suspended=1" "the carried window to be off workspace 1"
press super+3
expect_state c "$on" "the carried window to be on workspace 3"

# Carried from a frozen card (another workspace) onto the shown one: it joins
# that workspace between the two columns it drops in the gap of, the overview
# stays open, and the workspace it came from has nothing drawn any more.
# Workspace 1 (a) is the upper row, workspace 3 (c at 355 to 637, b at 643 to
# 925) the lower.
press super+o
expect_keyboard c leave "Mod+O to open it again"
point=$(lines c)
press "move:496,190:$screen_size" down "move:500,300:$screen_size" "move:639,530:$screen_size" up
expect_state a "$on" "the window carried from the other card to be focused"
expect_state b "$visible" "the window already there to stay on screen"
expect_state c "$visible" "the other window already there to stay on screen"
no_keyboard_since c "$point" || fail "a drop from a frozen card closed the overview"
press Return
expect_keyboard a enter "Return to close on the dropped window"
press super+1
expect_state a "suspended=1" "workspace 1 to be empty and a to be on workspace 3"
press super+3
expect_state a "$on" "a to be on workspace 3 after c"

# Dropped in the gap between two columns of the card it is on, a column goes
# beside the nearer one: workspace 3 is c, a, b at 153, 481 and 808, and b
# dropped at 475, in the gap after c, goes after c, so a is third.
press super+o
expect_keyboard a leave "Mod+O to open the overview to reorder the columns"
press "move:950,360:$screen_size" down "move:700,380:$screen_size" "move:475,360:$screen_size" up
sleep 0.1
pointer_to 950 360
click
expect_keyboard a enter "a click where the third column is to find a there, after b moved"

# Dropped off every card (the backdrop), nothing moves and nothing closes.
press super+o
expect_keyboard a leave "Mod+O to open the overview once more"
expect_state b "$visible" "b to stay on screen in the overview"
point=$(lines b)
a_point=$(lines a)
press "move:600,360:$screen_size" down "move:300,260:$screen_size" "move:100,160:$screen_size" up
sleep 0.1
since b "$point" | grep -q '^configure' &&
	fail "a window dropped on the backdrop moved"
no_keyboard_since a "$a_point" || fail "a drop on the backdrop closed the overview"
press Escape
expect_keyboard a enter "Escape to close after the backdrop drop"
pointer_to 640 360

# --- The lock -----------------------------------------------------------------
fake_program tw-lock "exec '$client_bin' --lock >>'$run_dir/locker.log' 2>&1"
locker_locks() { grep -qx locked "$run_dir/locker.log" 2>/dev/null; }
press super+o
expect_keyboard a leave "Mod+O to open the overview once more"
point=$(lines a)
press super+alt+l
wait_until "the locker to lock" locker_locks
expect_state a "suspended=1" "the session to lock with the overview open"
press Return
wait_until "the locker to unlock" grep -qx unlocked "$run_dir/locker.log"
expect_keyboard a enter "the keyboard to come back after unlocking"
# The overview did not survive the lock: the window gets the pointer again.
wait_until "the pointer to reach the window" \
	sh -c "tail -n +$((point + 1)) '$run_dir/a.log' | grep -q '^pointer enter'"

stop_tw

# --- Windows as big as one can claim -------------------------------------------
# Two dialogs a billion pixels wide, as a client can have with a viewport,
# side by side are wider than an int holds: the overview lays them out
# without its sums overflowing (a report of the sanitizers fails this).
start_tw
start_client a
start_client big --huge
start_client bigger --huge
press super+o
expect_keyboard bigger leave "Mod+O to open the overview with huge dialogs"
press Escape
expect_keyboard bigger enter "Escape to close it again"
stop_tw

# --- A dialog carried and put back ---------------------------------------------
# It goes back under the focused dialog: left drawn over it, the pointer moved
# to their middle would hand it the focus. The unfocused one is the card on
# the right.
start_tw
start_client under --fixed
start_client over --fixed
press super+o
expect_keyboard over leave "Mod+O with two dialogs"
press "move:720,360:$screen_size" down "move:300,200:$screen_size" "move:100,100:$screen_size" up
press Return
expect_keyboard over enter "Return to close after a dialog was put back"
point=$(lines under)
over_point=$(lines over)
pointer_to 640 360
wait_until "the pointer to reach a dialog" \
	eval "since over $over_point | grep -q '^pointer enter' || since under $point | grep -q '^pointer enter'"
since under "$point" | grep -q '^keyboard enter' &&
	fail "a dialog put back stayed over the focused one"
stop_tw

# --- Up, Down and Escape ------------------------------------------------------
# Workspace 1 holds p and q, workspace 2 holds r, s and t. The rows share a left
# edge, so p is over r and q over s, and q is the nearest to t.
start_tw
start_client p
start_client q
press super+j
expect_state p "$on" "p to be what workspace 1 remembers"
press super+2
start_client r
start_client s
start_client t
expect_state t "$on" "t focused on workspace 2"

press super+o
expect_keyboard t leave "Mod+O to open the overview"
press Up
expect_state q "$on" "Up to go to the column nearest across, not the remembered one"
press Down
expect_state s "$on" "Down to go to the column under, not the remembered one"
press Escape
expect_keyboard t enter "Escape to go back to where the overview was opened"
expect_state t "$on" "t to have the focus again"

press super+o
expect_keyboard t leave "Mod+O to open it again"
press Left
press Return
expect_keyboard s enter "Return to keep where the focus went"
press super+l
expect_state t "$on" "t focused again"

# A Mod key moves a column in the overview as it does outside it, onto an empty
# workspace too, and Escape keeps the move: it follows the window.
press super+o
expect_keyboard t leave "Mod+O to move a column"
press super+ctrl+Page_Down
expect_state t "$on" "Mod+Ctrl+Page_Down to carry the column to the empty workspace 3"
expect_state r "suspended=1" "workspace 2 to be left"
press super+shift+k
expect_state t "suspended=1" "Mod+Shift+K to show the empty workspace 4"
press super+shift+i
expect_state t "$on" "Mod+Shift+I to come back"
press super+Page_Up
expect_state s "suspended=0" "workspace 2 shown"
press Escape
expect_keyboard t enter "Escape to follow the window that was moved"
press super+2
expect_state t "suspended=1" "the column to have stayed on workspace 3"
press super+3
expect_state t "$on" "t to be on workspace 3"

# The window it was opened from closes: Escape goes back to its workspace.
start_client u
u_pid=$last_client_pid
expect_state u "$on" "u beside t"
press super+o
expect_keyboard u leave "Mod+O from a window that will close"
press super+Page_Up
expect_state t "suspended=1" "workspace 2 shown"
point=$(lines t)
kill "$u_pid"
wait "$u_pid" 2>/dev/null || true
sleep 0.2
press Escape
expect_keyboard t enter "Escape to go back to the workspace of the closed window"

# Opened from the scratchpad, Escape goes back into it.
press super+s
start_client v
expect_state v "$on" "v in the scratchpad"
press super+o
expect_state v "suspended=1" "the overview to leave the scratchpad"
press Escape
expect_keyboard v enter "Escape to go back into the scratchpad"
stop_tw

# --- What is drawn ------------------------------------------------------------
# The tests above find cards where tw says they are. These look at the screen:
# a fullscreen window covers its own card and nothing else, and the selected
# window is framed while the others are shaded.
# pixel <x> <y> <rrggbb> <what>: what the screen shows there, looked at again
# until it does: a picture may be of the frame before. A blended colour may be
# rounded either way.
grab() { # <x> <y>: sets got
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$capture_bin" screen HEADLESS-1 \
		"$1" "$2" >"$run_dir/pixel.log" 2>&1 &
	pixel_pid=$!
	wait_until "a picture of the screen" grep -q '^frame ' "$run_dir/pixel.log"
	got=$(sed -n 's/^frame [0-9x]* //p' "$run_dir/pixel.log" | head -n 1)
	kill "$pixel_pid" 2>/dev/null || true
	wait "$pixel_pid" 2>/dev/null || true
}
near() { # <rrggbb> <rrggbb>
	# A frame that failed says no colour, which would count as black.
	[ -n "$1" ] || return 1
	for bits in 16 8 0; do
		off=$(((0x$1 >> bits & 255) - (0x$2 >> bits & 255)))
		[ "${off#-}" -le 2 ] || return 1
	done
}
pixel() {
	looks=0
	grab "$1" "$2"
	while ! near "$got" "$3"; do
		looks=$((looks + 1))
		[ "$looks" -le 200 ] || fail "$4: $got at $1,$2, not $3"
		sleep 0.05
		grab "$1" "$2"
	done
}
coloured() { # <name> <rrggbb> [client mode]
	TW_TEST_COLOR=$2
	export TW_TEST_COLOR
	name=$1
	shift 2
	start_client "$name" "$@"
	unset TW_TEST_COLOR
}
start_tw
coloured red ff0000
coloured green 00ff00
press super+j super+shift+f
expect_state red "fullscreen=1" "the first window to go fullscreen"
press super+2
coloured blue 0000ff
press super+1
expect_state red "$on" "back on workspace 1"
press super+o
expect_keyboard red leave "Mod+O to look at the cards"
# red 214 to 777 and green 784 to 1066, 30 to 347 down; blue 214 to 496, 373
# to 690 down. The first is selected: framed, 2 pixels wide, and the others
# shaded.
frame=80bfff
pixel 400 200 ff0000 "the fullscreen window"
pixel 900 200 008c00 "the column beside it, shaded"
pixel 212 200 $frame "the frame left of the selected window"
pixel 777 200 $frame "the frame right of it"
pixel 780 200 000000 "past the frame, which is thin"
pixel 400 28 $frame "the frame above it"
pixel 400 347 $frame "the frame below it"
pixel 782 200 000000 "the gap between them"
pixel 400 360 000000 "the gap between the rows"
pixel 400 500 00008c "the other workspace's row, shaded"
pixel 600 500 000000 "beside the other workspace's row"
pixel 100 200 000000 "beside the fullscreen window"

# Opened again, with windows that have drawn nothing since, it is the same.
press super+o
expect_keyboard red enter "Mod+O to close it"
press super+o
expect_keyboard red leave "Mod+O to open it again"
pixel 782 200 000000 "the gap between them, the second time"
pixel 600 500 000000 "beside the other workspace's row, the second time"

# The frame and the shade follow the selection, along a row and down to the next.
press Right
pixel 900 200 00ff00 "the column Right selected"
pixel 400 200 8c0000 "the window it left, shaded"
pixel 1066 200 $frame "the frame right of the second column"
pixel 212 200 000000 "no frame left of the first"
press Down
pixel 400 500 0000ff "the window Down selected"
pixel 900 200 008c00 "the column it left, shaded"
pixel 212 500 $frame "the frame left of it"
# An empty workspace has no window to mark: its row is framed. There are three
# rows now, so all are smaller; the blank one is 360 to 545, 482 to 690.
press super+Page_Down
pixel 358 580 $frame "the frame left of the empty row"
pixel 450 580 000000 "the empty row"
press super+Page_Up super+Page_Up
pixel 900 200 00ff00 "back where Right left workspace 1"

# Closed, nothing stays shaded: the fullscreen window was, with the column
# beside it selected.
pixel 400 200 8c0000 "the first window, shaded"
press Return
press super+j
expect_state red "$on" "the fullscreen window focused again"
pixel 400 200 ff0000 "no shade after closing"
press super+o
expect_keyboard red leave "Mod+O to open it for the drag"
pixel 400 200 ff0000 "the fullscreen window selected"

# A window carried as others open is drawn at the new zoom, not left at the
# size it was picked up at.
# The button is held until the end of the test, however slow the machine.
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$keys_bin" \
	"move:900,190:$screen_size" down "move:900,600:$screen_size" pause:600000 up &
drag_pid=$!
client_pids="$client_pids $drag_pid"
pixel 1040 600 00ff00 "the carried window at the pointer"
# Opened with no key, which would end the drag.
for i in 1 2 3; do
	coloured more$i ffff00
done
# The row is now 3900 wide, so the zoom is 1220 / 3900 and the carried card 200
# by 225 about the pointer (818 to 1018), where it was 282 by 317 (784 to 1066).
pixel 900 600 00ff00 "the carried window still at the pointer"
pixel 1040 600 000000 "the carried window to have shrunk with the rest"
stop_tw

# A dialog that draws a see-through shadow and says the window inside it is
# opaque, as a GTK one does. Its card is 150x100 at 565,310; around it, where
# the dialog was at full size, the backdrop is drawn again.
start_tw
# Animating, so that every buffer of the screen has had it, and so that each
# commit, which puts the region back, is followed by the card scaling it anew.
coloured gtk ff0000 --shadow-clear 300x200 --animate
pixel 722 360 ff0000 "the dialog"
press super+o
expect_keyboard gtk leave "Mod+O over the dialog"
pixel 640 360 ff0000 "its card"
pixel 722 360 000000 "beside its card"
pixel 640 417 000000 "below its card"
stop_tw

# A card carried across a layer surface and back is in a grabbing hand all the
# way, not the arrow that comes with leaving a surface.
start_tw -d
start_client a
start_client note --notification
expect_line note "layer configure 300x80" "the notification to be shown"
press super+o
expect_keyboard a leave "Mod+O for a drag over a notification"
point=$(lines tw)
# Looked at with the button still held: the drop gives the arrow back.
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$keys_bin" \
	"move:480,360:$screen_size" down "move:1130,40:$screen_size" "move:600,500:$screen_size" \
	until:"$run_dir/looked" up &
drag_pid=$!
client_pids="$client_pids $drag_pid"
shapes() { since tw "$point" | sed -n 's/.*\] cursor //p' | tr '\n' ' '; }
wait_until "the pointer to have crossed the notification" \
	sh -c "grep -q '^pointer leave' '$run_dir/note.log'"
[ "$(shapes)" = "grabbing " ] || fail "the cursor of a carried card was: $(shapes)"
touch "$run_dir/looked"
wait "$drag_pid" || fail "the drag failed"
[ "$(shapes)" = "grabbing default " ] || fail "the cursor after the drop was: $(shapes)"
stop_tw

# --- The hot corner and a confined pointer ------------------------------------
# A pointer a program keeps in its window (a game scrolling its map at the
# edge) reaches the corner of the screen there without opening anything.
start_tw
start_client held --confine-pointer
pointer_to 50 50
expect_line held "pointer confined" "the window to confine the pointer"
point=$(lines held)
pointer_by -500 -500
wait_until "the pointer in the corner" last_line_matches held pointer "pointer motion 0 0"
pointer_by 5 5
wait_until "the pointer out of the corner" last_line_matches held pointer "pointer motion 5 5"
since held "$point" | grep -q '^keyboard leave' &&
	fail "the hot corner opened under a confined pointer"

stop_tw
echo "ok: Mod+O, its keys, moving, clicking, the hot corner, fullscreen, the wheel, drag, lock, Escape, what is drawn"
