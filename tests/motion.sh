#!/bin/sh
# A workspace that slides in as another slides out, and the overview's windows
# on their way to their cards and back (strip.c, "Motion"). Only what is drawn
# moves: the first half holds a motion at its very beginning (-a 600: ten
# minutes long), where everything is still drawn where it was, and does what a
# person does without waiting. The second has them run and end.
#
# $3 = tw-test-keys, $4 = tw-test-capture, $5 = tw-monitors.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
monitors_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")

on='activated=1 suspended=0'
awake='activated=0 suspended=0'
hidden='suspended=1'
# untouched <name> <point> <what>: the mouse has not reached it since.
untouched() {
	! since "$1" "$2" | grep -q '^pointer enter\|^button\|^axis\|^pointer motion' ||
		fail "the mouse reached a window on its way out: $3"
}
# never_since <name> <point> <regex> <what>
never_since() { ! since "$1" "$2" | grep -Eq "$3" || fail "$4"; }
rested() { # <rests before> <what>
	wait_until "$2 to come to rest" rests_above "$1"
}

# The screen going dark ends whatever moves, and a key brings it back: how a
# held motion is got over with. The key wakes the screen and goes no further.
settle() { press super+shift+p x; }

# --- The mouse during a slide ----------------------------------------------------
# a and b are on workspace 1, c and d on 2. Going to 2, the picture is still of
# 1; the mouse is already on 2.
start_tw -d -a 600
coloured a ff0000
coloured b 00ff00
press super+2
coloured c 0000ff
coloured d ffff00
settle
pointer_to 300 300
wait_until "the pointer on c" last_line_matches c pointer 'pointer (enter|motion) 300 300'
press super+1
expect_keyboard b enter "the focus on workspace 1 at once"
# The key takes the pointer along, to the middle of b.
wait_until "the pointer on what workspace 1 has there" \
	last_line_matches b pointer 'pointer enter 320 360'
wait_until "c to have lost the pointer" last_line_matches c pointer 'pointer leave'
pixel 300 500 0000ff "workspace 2, still drawn"
expect_state c "$awake" "c to go on drawing on its way out"

# Moved, clicked and turned over the picture of c and d: a and b have it.
point_c=$(lines c)
point_d=$(lines d)
press "move:900,400:$screen_size"
wait_until "the pointer on b" last_line_matches b pointer 'pointer motion 260 400'
press "move:200,650:$screen_size" click wheel:1
expect_keyboard a enter "a click to focus the window that is going to be there"
expect_line a "button 272 released" "the click to reach it"
wait_until "the wheel to reach it" grep -q '^axis 0' "$run_dir/a.log"
untouched c "$point_c" "moved, clicked, scrolled"
untouched d "$point_d" "moved, clicked, scrolled"
never_since c "$point_c" '^keyboard|^configure' "c was told something half way"

# The other way before that has ended: c and d turn round, and no one was told
# to stop drawing meanwhile.
press super+2
expect_keyboard d enter "the focus back on workspace 2"
wait_until "the pointer on d" last_line_matches d pointer 'pointer enter 320 360'
never_since c "$point_c" "$hidden" "a window that turned round was told to stop"
wait_until "a to have lost the pointer" last_line_matches a pointer 'pointer leave'

# To a workspace with nothing on it: nothing is under the mouse, whatever is
# drawn there, and a click changes nothing.
press super+3
expect_keyboard d leave "nothing to have the focus on an empty workspace"
wait_until "the pointer to leave d" last_line_matches d pointer 'pointer leave'
point_c=$(lines c)
point_a=$(lines a)
press "move:310,310:$screen_size" click wheel:1
start_client e
expect_keyboard e enter "a window opened during a slide to have the focus"
untouched c "$point_c" "on an empty workspace"
untouched a "$point_a" "on an empty workspace"

# Quickly through several, with the wheel and with keys, and back.
press hold:super+shift wheel:-1 hold:
expect_keyboard d enter "the wheel to go back to workspace 2"
press super+1 super+2 super+3 super+4 super+3 super+1
expect_keyboard a enter "workspace 1 after going through several"
wait_until "the pointer on a" last_line_matches a pointer 'pointer enter'
wait_until "d to have lost the pointer" last_line_matches d pointer 'pointer leave'
expect_state e "$awake" "e to go on drawing on its way out"

# Dropped with Mod held, by where the windows are going to be: a goes to the
# right of b.
press super+2
expect_keyboard d enter "workspace 2"
press super+1
expect_keyboard a enter "workspace 1"
press hold:super "move:200,300:$screen_size" down "move:600,300:$screen_size" \
	"move:1100,300:$screen_size" up hold:
press "move:200,320:$screen_size"
wait_until "b to be the first column" last_line_matches b pointer 'pointer (enter|motion) 200 320'
press super+j
expect_keyboard b enter "Mod+J to go to it"

# A window that closes on its way out, and one on its way in.
press super+2
expect_keyboard d enter "workspace 2 again"
press super+1
expect_keyboard b enter "workspace 1 again"
press super+q
expect_line b closed "Mod+Q to close the window coming in"
expect_keyboard a enter "the focus on the one beside it"
stop_tw

# A workspace on its way out closes all its windows; the screen goes dark; the
# session locks: nothing is left of a motion.
start_tw -d -a 600
start_client a
start_client c
c_pid=$last_client_pid
press super+2
start_client b
press super+1
expect_keyboard c enter "workspace 1"
press super+2
expect_keyboard b enter "workspace 2"
kill "$c_pid"
wait "$c_pid" 2>/dev/null || true
expect_state a "$awake" "a to go on drawing on its way out"
press super+shift+p
expect_state a "$hidden" "what was on its way out to be put to sleep with the screen"
expect_state b "$hidden" "the rest to be too"
press x
expect_state b "$on" "the screen back on"
last_line_matches a configure "$hidden" || fail "a motion went on after the screen was off"
press super+1
expect_keyboard a enter "workspace 1, sliding in"
expect_state b "$awake" "b to go on drawing on its way out"
start_client locker --lock
expect_line locker locked "the session to lock"
expect_state b "$hidden" "what was on its way out to be put away by the lock"
expect_state a "$hidden" "what was on its way in to be too"
stop_tw

# --- Dialogs and pinned windows ----------------------------------------------------
# A dialog slides with its workspace; a pinned window is on every one and stays
# where it is, under the mouse too.
start_tw -d -a 600
coloured under 0000ff
coloured dialog ff0000 --fixed
TW_TEST_COLOR=00ff00 TW_TEST_OWN_SIZE=200x100 TW_TEST_APP_ID=firefox \
	TW_TEST_TITLE=Picture-in-Picture start_client pip
expect_state pip "$awake" "the pinned window to be shown"
settle
pointer_to 640 360
wait_until "the pointer on the dialog" last_line_matches dialog pointer 'pointer (enter|motion) 150 100'
point=$(lines pip)
press super+2
wait_until "the pointer to leave the dialog" last_line_matches dialog pointer 'pointer leave'
pixel 640 360 ff0000 "the dialog, on its way out"
pixel 1200 650 00ff00 "the pinned window, where it was"
pointer_to 1200 650
wait_until "the pointer on the pinned window" last_line_matches pip pointer 'pointer enter'
never_since pip "$point" 'suspended=1|^output' "the pinned window was told of a switch"
press super+1
pixel 1200 650 00ff00 "the pinned window, back on workspace 1"
stop_tw

# --- The overview's windows on their way --------------------------------------------
# Two workspaces: the cards are where overview.sh has them, a and b in the first
# row and c below, while the picture is still of the workspace.
start_tw -d -a 600
coloured a ff0000
coloured b 00ff00
press super+2
coloured c 0000ff
press super+1
expect_keyboard b enter "workspace 1"
settle
point=$(lines c)
press super+o
expect_keyboard b leave "Mod+O"
pixel 100 100 ff0000 "a, still at its size"
press "move:450,500:$screen_size" click
expect_keyboard c enter "a click on a card's place, long before it is there"
since c "$point" | grep -q '^button' && fail "the click that chose a card reached its window"
# Closed again at once: the pointer is over the window that is there.
wait_until "the pointer on c" last_line_matches c pointer 'pointer enter'
press super+o
expect_keyboard c leave "Mod+O again, while it closes"
press Up
expect_state a "$on" "the keys to know the rows"
press Escape
expect_keyboard c enter "Escape to go back while everything is on its way"
expect_state c "$on" "c to be focused"

# Into the scratchpad and out of it, and the overview from it.
press super+s
start_client s
expect_keyboard s enter "the scratchpad"
press super+s
expect_keyboard c enter "back from the scratchpad"
press super+s super+o
expect_keyboard s leave "the overview from the scratchpad"
press Escape
expect_keyboard s enter "Escape to go back into it"

# A window that opens, and one that closes, as the windows go to their cards.
press super+o
expect_keyboard s leave "the overview"
start_client late
late_pid=$last_client_pid
kill "$late_pid"
wait "$late_pid" 2>/dev/null || true
start_client locker --lock
expect_line locker locked "the session to lock over an opening overview"
expect_state c "$hidden" "nothing to be drawn behind the lock"
stop_tw

# --- The end of it --------------------------------------------------------------------
# Each window is told once that it is out of sight, after it is, and nothing
# else; at rest nothing is left.
start_tw -d -a 1
coloured a ff0000
press super+2
coloured b 0000ff
expect_state a "$hidden" "a out of sight"
wait_settled
at=$(rests)
point_a=$(lines a)
point_b=$(lines b)
press super+1
expect_state a "$on" "a back"
expect_state b "$hidden" "b to be put to sleep at the end"
rested "$at" "the slide"
pixel 300 30 ff0000 "workspace 1 in place"
pixel 300 690 ff0000 "all of it"
states() { since "$1" "$2" | grep -c '^configure'; }
[ "$(states a "$point_a")" -le 2 ] || fail "a was told more than its new state: $(since a "$point_a")"
[ "$(states b "$point_b")" = 2 ] || fail "b was told more than that it lost the focus and is hidden: $(since b "$point_b")"
since b "$point_b" | grep -m1 '^configure' | grep -q "$awake" ||
	fail "b was put to sleep before it was out of sight"
never_since a "$point_a" '^output leave' "a left the monitor on its way in"

# The column carried along (Mod+Ctrl+Page_Down) goes on being drawn, and is
# told nothing.
at=$(rests)
point_a=$(lines a)
press super+ctrl+Page_Down
rested "$at" "a column carried along"
expect_state b "configure 640x720 $awake" "b beside the carried column"
never_since a "$point_a" "$hidden|^output leave|^keyboard leave" "a carried window was hidden on its way"

# Taken over again and again, it still ends, once, in the right place.
at=$(rests)
press super+1 super+3 super+2 super+1 super+2
rested "$at" "a switch taken over many times"
expect_keyboard a enter "workspace 2"
pixel 100 30 0000ff "b in place"

# The overview, there and back, and turned round half way.
at=$(rests)
press super+o
rested "$at" "the overview"
at=$(rests)
press super+o super+o super+o
rested "$at" "the overview closed"
expect_keyboard a enter "the overview closed"
pixel 100 30 0000ff "b back at its size, unshaded"
stop_tw

# --- Fullscreen --------------------------------------------------------------------------
# A fullscreen window's buffer goes straight to the screen again as soon as it
# is in place, and not while another workspace is beside it.
start_tw -d -a 1
start_client full --fullscreen
expect_state full "fullscreen=1" "a fullscreen window"
scanned() { grep 'Direct scan-out' "$run_dir/tw.log" | tail -n 1 | grep -q "$1"; }
wait_until "direct scanout" scanned enabled
press super+2
wait_until "no scanout on its way out" scanned disabled
expect_state full "$hidden" "it to be out of sight"
start_client other
at=$(rests)
press super+1
expect_state full "$on" "the fullscreen window back"
rested "$at" "the slide"
wait_until "direct scanout again" scanned enabled
at=$(rests)
press super+o
rested "$at" "the overview"
wait_until "no scanout in the overview" scanned disabled
at=$(rests)
press super+o
rested "$at" "the overview closed"
wait_until "direct scanout after the overview" scanned enabled
stop_tw

# --- A monitor above another ---------------------------------------------------------------
# What slides out of one toward the other is cut off at the edge: no window is
# ever told it is on the wrong monitor, and the other one shows nothing of it.
export WLR_HEADLESS_OUTPUTS=2
config=$run_dir/config
mkdir -p "$config"
printf 'HEADLESS-2\ton\t1280x720@0\t1.00\t0,0\nHEADLESS-1\ton\t1280x720@0\t1.00\t0,720\n' \
	>"$config/tw-monitors"
stacked() {
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$config" \
		"$monitors_bin" --apply || fail "tw refused a monitor above the other"
}
screen_size=1280,1440
for time in 1 600; do
	start_tw -d -a $time
	stacked
	pointer_to 640 300
	press super+1
	coloured top1 ff0000
	press super+2
	coloured top2 00ff00
	coloured topdialog ffffff --fixed
	pointer_to 640 1000
	pointer_by 1 1
	coloured low1 0000ff
	press super+2
	coloured low2 ffff00
	coloured lowdialog 00ffff --fixed
	expect_line top1 "output enter HEADLESS-2" "the upper monitor's window"
	expect_line low1 "output enter HEADLESS-1" "the lower monitor's window"
	if [ "$time" = 600 ]; then
		# Held: the lower monitor goes back to 1, its workspace 2 going down,
		# and the upper one as well, its own going down toward the lower.
		press super+1
		expect_keyboard low1 enter "workspace 1 on the lower monitor"
		pointer_to 640 300
		pointer_by 1 1
		wait_until "the focus on the upper monitor" last_line_matches topdialog pointer 'pointer (enter|motion)'
		press super+1
		wait_until "workspace 1 on the upper monitor" last_line_matches top1 pointer 'pointer (enter|motion)'
		# A monitor turned off in the middle of it.
		env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --screen-off 1 ||
			fail "tw refused turning a screen off during a slide"
		expect_state top2 "$hidden|$on" "tw to go on"
		stop_tw
		continue
	fi
	for key in super+1 super+2 super+o super+o super+1 super+2; do
		at=$(rests)
		press $key
		rested "$at" "the lower monitor after $key"
	done
	pointer_to 640 300
	pointer_by 1 1
	wait_until "the focus on the upper monitor" last_line_matches topdialog pointer 'pointer (enter|motion)'
	for key in super+1 super+2 super+o super+o super+1 super+2; do
		at=$(rests)
		press $key
		rested "$at" "the upper monitor after $key"
	done
	for name in top1 top2 topdialog; do
		grep -q '^output enter HEADLESS-1$' "$run_dir/$name.log" && fail "$name was drawn on the lower monitor"
	done
	for name in low1 low2 lowdialog; do
		grep -q '^output enter HEADLESS-2$' "$run_dir/$name.log" && fail "$name was drawn on the upper monitor"
	done
	stop_tw
done
# Nor is a pixel of it drawn there: half of workspace 2 has gone down out of the
# upper monitor, and the lower one, on an empty workspace, is black.
start_tw -d -a 5
stacked
pointer_to 640 300
coloured top1 ff0000
press super+2
coloured top2 00ff00
wait_settled
press super+1
screen=HEADLESS-2
pixel 300 360 ff0000 "workspace 1, half way in"
screen=HEADLESS-1
grab 300 100
while [ -z "$got" ]; do grab 300 100; done # a frame that failed says nothing
[ "$got" = 000000 ] || fail "the lower monitor shows $got of the upper one's window"
stop_tw
echo "ok: the mouse during a slide, turned round, closing, lock, dark, pins, the overview, its end, fullscreen, two monitors"
