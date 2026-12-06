#!/bin/sh
# The overview: Mod+O, the hot corner, its own keys, clicking and dragging
# its cards, fullscreen, and the lock. $3 = tw-test-keys.
#
# The geometry on the one 1280x720 headless output: the shown workspace is
# 640x360 at (320,180), the one above it is 544x306 at (368,-162), so its
# visible part is the top 144 pixels. A window of a 1/2 column is 640 wide,
# mapped to the left half of its card and 360 tall.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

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

# Mod+Page_Up and Mod+Page_Down still move between workspaces with the overview
# open, but only to those it shows: there is nothing to see on the empty
# workspace 3 below.
point=$(lines b)
press super+Page_Down
sleep 0.1
expect_state b "$on" "Mod+Page_Down to stay where no workspace with windows follows"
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
pointer_to 600 300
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
press super+o
expect_keyboard c enter "Mod+O to close it"

# Clicking a card on the workspace above switches to it and closes.
press super+2
expect_state b "$on" "b back on workspace 2"
press super+o
expect_keyboard b leave "Mod+O to show both workspaces"
pointer_to 300 300
click
expect_keyboard a enter "a click on the other workspace's card to focus its window"

# --- The hot corner -----------------------------------------------------------
# Entering the top-left pixel toggles; sitting in it does not.
sleep 0.1
before=$(keyboard_leaves a)
pointer_to 10 10
pointer_to 0 0
sleep 0.2
[ "$(keyboard_leaves a)" = "$((before + 1))" ] ||
	fail "the hot corner did not open the overview"
pointer_to 0 0
sleep 0.1
[ "$(keyboard_leaves a)" = "$((before + 1))" ] ||
	fail "the hot corner toggled again without the pointer leaving it"
pointer_to 10 10
pointer_to 0 0
expect_keyboard a enter "leaving the corner and coming back to close it"
pointer_to 10 10
pointer_to 0 0
sleep 0.2
[ "$(keyboard_leaves a)" = "$((before + 2))" ] ||
	fail "the hot corner did not open again after being left"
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
# The fullscreen window is drawn at its own size (593 wide from 30) and the
# column beside it (296 wide from 630), not under it.
pointer_to 780 360
click
expect_keyboard c enter "a click on the column beside the fullscreen window to focus it"
expect_state a "fullscreen=1" "the window to stay fullscreen"
press super+o
expect_keyboard c leave "Mod+O to open it again"
pointer_to 300 360
click
expect_keyboard a enter "a click on the fullscreen window to focus it again"
expect_state a "fullscreen=1" "the window to stay fullscreen after the overview"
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
press Escape
expect_keyboard c enter "Escape to close after the wheel"

# --- Carrying windows between workspaces --------------------------------------
# A drag carries the window's column, as Mod and the mouse do outside the
# overview. Dropped on another workspace's card it goes there beside the
# column under it; the overview stays open, and what was left behind freezes.
# Workspace 1 holds a and c, workspace 3 holds b, 2 is empty and not shown:
# a is at 141 to 461, c at 469 to 789 and b at 819 to 1139, 180 to 540 down,
# the windows 8 pixels apart and the workspaces 30.
press super+2
expect_state b "$on" "b on workspace 2"
press super+ctrl+3
expect_state b "$on" "b carried to the empty workspace 3"
press super+1
expect_state c "$on" "c focused on workspace 1"
press super+o
expect_keyboard c leave "Mod+O to open the overview to carry a window"
# The wheel goes by the workspaces the overview shows, so it skips the empty
# workspace 2.
pointer_to 640 600
press wheel:1
expect_state b "$on" "the wheel to skip the empty workspace 2 and show workspace 3"
expect_state c "suspended=1" "workspace 1 to freeze"
sleep 0.1
press wheel:-1
expect_state c "$on" "the wheel up to show workspace 1 again"
point=$(lines c)
press "move:600,360:$screen_size" down "move:700,380:$screen_size" "move:900,360:$screen_size" up
expect_state c "$on" "the window dropped on the other card to be there"
expect_state a "suspended=1" "the workspace it left to freeze"
no_keyboard_since c "$point" || fail "a drop closed the overview"
press Escape
expect_keyboard c enter "Escape to close after the drop"
press super+1
expect_state c "suspended=1" "the carried window to be off workspace 1"
press super+3
expect_state c "$on" "the carried window to be on workspace 3"

# Carried from a frozen card (another workspace) onto the shown one: it joins
# that workspace between the two columns it drops in the gap of, the overview
# stays open, and the workspace it came from has nothing drawn any more.
# Workspace 1 (a) is at 141 to 461 and workspace 3 (c, b) from 491.
press super+o
expect_keyboard c leave "Mod+O to open it again"
point=$(lines c)
press "move:300,360:$screen_size" down "move:400,380:$screen_size" "move:820,360:$screen_size" up
expect_state a "$on" "the window carried from the other card to be focused"
expect_state b "$visible" "the window already there to stay on screen"
expect_state c "$visible" "the other window already there to stay on screen"
no_keyboard_since c "$point" || fail "a drop from a frozen card closed the overview"
press Escape
expect_keyboard a enter "Escape to close on the dropped window"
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
echo "ok: Mod+O, its keys, moving, clicking, the hot corner, fullscreen, the wheel, drag, lock"
