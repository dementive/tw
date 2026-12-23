#!/bin/sh
# Setting the screens from a program (wlr-output-management) and tw-monitors:
# what it lists, what tw takes and refuses, screens turned off and on, what
# was kept put back as tw starts, and the box changing, keeping and going
# back. Two headless screens, as in outputs.sh: HEADLESS-2 on the left with
# the focus, HEADLESS-1 on the right. Headless screens have one mode and no
# make or model, so modes and names are not covered here.
#
# $3 = tw-test-keys, $4 = tw-monitors, $5 = tw-test-capture.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
monitors_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
capture_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")
export WLR_HEADLESS_OUTPUTS=2
screen_size=2560,720

config=$run_dir/config
kept=$config/tw-monitors
mkdir -p "$config"
# monitors <arguments>: tw-monitors with the test's settings file.
monitors() {
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$config" \
		"$monitors_bin" "$@"
}
listed() { monitors --list | grep -qx "$(printf '%s' "$1" | sed 's/ /\t/g')"; } # <line, tabs as spaces>
keep() { printf '%s\n' "$@" | sed 's/ /\t/g' >"$kept"; } # <line, tabs as spaces>...

# tw puts back what was kept for these screens as it starts, through
# tw-monitors --apply on its PATH.
fake_program tw-monitors "exec /usr/bin/env XDG_CONFIG_HOME='$config' '$monitors_bin' \"\$@\""
keep "HEADLESS-1 off" "HEADLESS-2 on 1280x720@0 2.00 0,0"
start_tw
wait_until "the kept settings to be put back as tw starts" listed "HEADLESS-1 HEADLESS-1 off"
listed "HEADLESS-2 HEADLESS-2 on 1280x720@0 2.00 0,0" || fail "listed: $(monitors --list)"
# A window there is laid out at that scale: half of 640x360.
start_client a
expect_state a "^configure 320x360 " "a window laid out at scale 2"

# Turned on again, beside the other, from what is kept.
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused to turn a screen back on"
listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.00 1280,0" || fail "listed: $(monitors --list)"
expect_state a "^configure 640x720 " "the window laid out at scale 1 again"

# Nothing kept for another set of screens, and every screen off, change nothing.
keep "HEADLESS-1 off" "HEADLESS-3 off"
monitors --apply || fail "tw-monitors failed with nothing kept for these screens"
keep "HEADLESS-1 off" "HEADLESS-2 off"
! monitors --apply 2>/dev/null || fail "tw took turning every screen off"
listed "HEADLESS-2 HEADLESS-2 on 1280x720@0 1.00 0,0" || fail "listed: $(monitors --list)"
rm "$kept"

# A program may let go of the modes it was told of. The next change was looked
# for among them, and ended tw (the patches to wlroots).
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --release-mode ||
	fail "tw did not outlive a program that had let go of the screens' modes"
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --refresh 0 ||
	fail "tw refused to put the screens' rate back"
listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.00 1280,0" || fail "listed: $(monitors --list)"

# Two at once, as when tw runs it while another does: the one told that the
# screens have changed meanwhile goes again from there. Held up, tw tells both
# how the screens are before it takes either's word.
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.25 0,0"
kill -STOP "$tw_pid"
monitors --apply -d 2>"$run_dir/first.log" &
first=$!
monitors --apply -d 2>"$run_dir/second.log" &
second=$!
sleep 0.2
kill -CONT "$tw_pid"
wait "$first" || fail "one of two tw-monitors --apply at once gave up"
wait "$second" || fail "one of two tw-monitors --apply at once gave up"
listed "HEADLESS-2 HEADLESS-2 on 1280x720@0 1.25 0,0" || fail "listed: $(monitors --list)"
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused to set the scale back"
rm "$kept"

# The box: Down to Scale, Right to the next scale, Return applies, Return
# keeps. Then a change undone with Escape, and one undone by itself.
box() { # <name> [settings folder]: the box, saying what it does in $run_dir/<name>.log
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="${2:-$config}" \
		"$monitors_bin" -d 2>"$run_dir/$1.log" &
	box_pid=$!
	client_pids="$client_pids $box_pid"
	wait_until "the box to have the keyboard" grep -qx keyboard "$run_dir/$1.log"
}
said() { grep -qx "$2" "$run_dir/$1.log"; }
box one
press Down Down Down Right Return
wait_until "the change to be applied" said one applied
listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.25 1280,0" || fail "listed: $(monitors --list)"
press Return
wait_until "the change to be kept" said one kept
grep -qx "$(printf 'HEADLESS-1\ton\t1280x720@0\t1.25\t1280,0')" "$kept" || fail "kept: $(cat "$kept")"
# From here it is kept elsewhere and linked to, as a folder of settings has it.
mkdir -p "$config/dots"
mv "$kept" "$config/dots/screens"
ln -s dots/screens "$kept"
press Right Return Escape
wait_until "Escape to go back" said one back
wait_until "the screen back at 1.25" listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.25 1280,0"
grep -q '1\.50' "$kept" && fail "a change undone was kept"
# A Return held down applies and does not go on to keep: its repeats answer nothing.
applies=$(grep -cx applied "$run_dir/one.log")
press Right long:Return:1500
wait_until "the held Return to apply" sh -c "[ \$(grep -cx applied '$run_dir/one.log') -gt $applies ]"
[ "$(grep -cx kept "$run_dir/one.log")" = 1 ] || fail "a held Return kept the change it applied"
grep -q '1\.50' "$kept" && fail "a held Return wrote the change down"
press Escape
twice_back() { [ "$(grep -c '^back$' "$run_dir/one.log")" = 2 ]; }
wait_until "Escape to go back once more" twice_back
wait_until "the screen back at 1.25 again" listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.25 1280,0"
press Right Return
sleep 10
thrice_back() { [ "$(grep -c '^back$' "$run_dir/one.log")" = 3 ]; }
wait_until "an unanswered change to go back by itself" thrice_back
wait_until "the screen back at 1.25" listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.25 1280,0"

# The screens change by something else just as Escape goes back: refused for
# coming too late, it is sent again, and not said to be done before it is.
# Held up, the box has Escape and that change to read at once.
other=$run_dir/other
mkdir -p "$other"
printf 'HEADLESS-1\ton\t1280x720@0\t1.50\t1280,0\nHEADLESS-2\ton\t1280x720@0\t1.50\t0,0\n' \
	>"$other/tw-monitors"
applies=$(grep -cx applied "$run_dir/one.log")
press Right Return
wait_until "the change to be applied" sh -c "[ \$(grep -cx applied '$run_dir/one.log') -gt $applies ]"
kill -STOP "$box_pid"
press Escape
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$other" "$monitors_bin" --apply ||
	fail "tw refused a change by something else"
kill -CONT "$box_pid"
fourth_back() { [ "$(grep -c '^back$' "$run_dir/one.log")" = 4 ]; }
wait_until "going back to be done" fourth_back
listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 1.25 1280,0" ||
	fail "said to be back as it was: $(monitors --list)"

# With the other screen off, the one left cannot be turned off.
press Tab Up Up Right Return Return
wait_until "HEADLESS-2 to be off" listed "HEADLESS-2 HEADLESS-2 off"
# The box was on it: it opens again on the other, and keys pressed before it
# has the keyboard back go nowhere.
wait_until "the box to be back" sh -c "[ \$(grep -cx keyboard '$run_dir/one.log') = 2 ]"
press Tab Right
wait_until "the last screen kept on" said one "status: One screen stays on."
press Escape
wait_until "the box to leave" sh -c "! kill -0 $box_pid 2>/dev/null"

# A screen that was off already as the box opened, which has said no scale of
# it, is turned on.
box two
press Tab Down Right Return
wait_until "a screen off from the start to be turned on" said two applied
wait_until "it to be on" sh -c "env XDG_RUNTIME_DIR='$run_dir' WAYLAND_DISPLAY=wayland-0 '$monitors_bin' --list | grep -q '^HEADLESS-2	HEADLESS-2	on	.*	1\\.00	'"
press Return
wait_until "that to be kept" said two kept
press Escape
wait_until "the box to leave" sh -c "! kill -0 $box_pid 2>/dev/null"
[ -L "$kept" ] || fail "the link to the kept settings was replaced by a file"
grep -q "$(printf '^HEADLESS-2\ton\t.*\t1\\.00\t')" "$config/dots/screens" ||
	fail "the file linked to was not written: $(cat "$config/dots/screens")"

# A screen turned off by something else (a laptop's lid does it to its own) is
# not what a change to another keeps: its line stays as it was.
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused both screens on"
printf 'HEADLESS-1\toff\nHEADLESS-2\ton\t1280x720@0\t1.00\t0,0\n' >"$other/tw-monitors"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$other" "$monitors_bin" --apply ||
	fail "tw refused turning a screen off"
box three
press Tab Down Down Down Right Return
wait_until "the change to the screen left to be applied" said three applied
press Return
wait_until "it to be kept" said three kept
grep -q "$(printf '^HEADLESS-2\ton\t.*\t1\\.25\t')" "$kept" || fail "the change was not kept: $(cat "$kept")"
grep -qx "$(printf 'HEADLESS-1\ton\t1280x720@0\t1.00\t1280,0')" "$kept" ||
	fail "a screen turned off by something else was kept as off: $(cat "$kept")"
press Escape
wait_until "the box to leave" sh -c "! kill -0 $box_pid 2>/dev/null"

# --- Set by something else while the box is up -----------------------------------
# As tw's own --apply does for a monitor just plugged in. The box follows what
# it has not changed itself: Return then sends nothing, and a step is from what
# the screen is now.
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused both screens at scale 1"
box four
printf 'HEADLESS-1\ton\t1280x720@0\t2.00\t1280,0\nHEADLESS-2\ton\t1280x720@0\t1.00\t0,0\n' \
	>"$other/tw-monitors"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$other" "$monitors_bin" --apply ||
	fail "tw refused scale 2"
wait_until "the box to hear of it" grep -q '^screen HEADLESS-1 .* scale 2\.00 ' "$run_dir/four.log"
press Return Down Down Down Right Return
wait_until "a change to be applied" said four applied
wait_until "a step from the scale the screen has" \
	listed "HEADLESS-1 HEADLESS-1 on 1280x720@0 2.50 1280,0"
press Escape
wait_until "Escape to go back" said four back
press Escape
wait_until "the box to leave" sh -c "! kill -0 $box_pid 2>/dev/null"

# A change that cannot be written down is not said to be kept.
mkdir -p "$run_dir/unwritable/tw-monitors"
box five "$run_dir/unwritable"
press Down Down Down Right Return
wait_until "a change to be applied" said five applied
press Return
wait_until "to be told it was not kept" said five "status: Could not be kept."
press Escape
wait_until "the box to leave" sh -c "! kill -0 $box_pid 2>/dev/null"

# --- A screen that goes away, and comes back ------------------------------------
# Each screen has nine workspaces of its own. Turned off with the monitors
# tool, a screen goes as an unplugged one does: its windows wait for it while
# the screens are on for -m seconds, then go to the same-numbered workspaces
# of the focused screen, and back to it when it returns.
stop_tw
rm -f "$kept"
on='activated=1 suspended=0'
visible='activated=0 suspended=0'
hidden='suspended=1'
right_off() { keep "HEADLESS-1 off" "HEADLESS-2 on 1280x720@0 1.00 0,0"; monitors --apply; }
right_on() { keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"; monitors --apply; }
entered_since() { since "$1" "$2" | grep -qx "output enter $3"; } # <name> <point> <screen>
start_tw -m 5
start_client l1
press super+shift+l
start_client r1
press super+2
start_client r2
expect_line r2 "output enter HEADLESS-1" "a window on the right screen's workspace 2"
# left: l1 on 1   right: r1 on 1, [r2] on 2

# Back before the wait is over, nothing has moved, and the focus that fell
# to the other screen goes back with it.
point=$(lines r2)
right_off
expect_state l1 "$on" "the focus to fall to the screen left"
expect_state r2 "$hidden" "the window of the screen that went to be out of sight"
right_on
expect_state r2 "$on" "the screen back in time to get its focus back"
entered_since r2 "$point" HEADLESS-2 && fail "a window moved although its screen came back in time"

# While the screens are off the wait stands still, as when a monitor drops
# off in standby: nothing moves, however long they stay off.
press super+shift+p
right_off
sleep 6 # longer than the wait
entered_since r2 "$point" HEADLESS-2 && fail "a window moved while the screens were off"

# With the screens on, after the wait, the windows come over: r2 to
# workspace 2, in view and focused since the focus stayed where it fell, r1
# to workspace 1, out of view.
press x
wait_until "the windows of the screen that stayed away to come over" entered_since r2 "$point" HEADLESS-2
expect_state r2 "$on" "the window that had the focus to be in view and focused"
expect_state r1 "$hidden" "the other window to wait on workspace 1"
press super+1
expect_state l1 "$on" "Mod+1 to show workspace 1 of the screen left"
expect_state r1 "$visible" "the window that came over to be on workspace 1 there"

# Turned on again, the screen gets them back, showing the workspace it
# showed; the focus stays where the user put it.
point=$(lines r1)
right_on
wait_until "the windows to go back to their screen" entered_since r1 "$point" HEADLESS-1
expect_state r2 "$visible" "the screen back to show its workspace 2"
expect_state r1 "$hidden" "its workspace 1 to be out of view"
expect_state l1 "$on" "the focus to stay where it was"

# A workspace comes back as it was left: the column the keys act on is the one
# that had the focus, not the first.
stop_tw
rm -f "$kept"
start_tw -m 1
press super+shift+l
start_client c1
start_client c2
start_client c3
press super+j
expect_state c2 "$on" "the middle column to have the focus"
point=$(lines c2)
right_off
wait_until "its windows to come over" entered_since c2 "$point" HEADLESS-2
point=$(lines c2)
right_on
wait_until "its windows to go back" entered_since c2 "$point" HEADLESS-1
press super+f
wait_until "Mod+F to widen the column that had the focus" \
	last_line_matches c2 configure "configure 1280x720 activated=1 suspended=0"

# A screen that left showing its scratchpad and returns with the overview open
# shows a workspace instead: the overview has no card for the scratchpad.
stop_tw
rm -f "$kept"
start_tw -d -m 30
press super+shift+l
start_client p1
press super+s
expect_state p1 "$hidden" "the scratchpad to cover the right screen's window"
right_off
wait_until "the right screen to go" grep -q 'desk HEADLESS-1 out of sight' "$run_dir/tw.log"
press super+o
right_on
back() { [ "$(grep -c 'output HEADLESS-1: desk HEADLESS-1, workspace' "$run_dir/tw.log")" -ge 2 ]; }
wait_until "the right screen to come back" back
press super+l Return
expect_state p1 "$on" "its window to be in view, and focused as before the scratchpad"

# One screen taken for another in one go, as tw-monitors does: what was in view
# comes into view on the new one, once the old one has been waited for.
stop_tw
rm -f "$kept"
start_tw -m 1
keep "HEADLESS-1 off" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply
wait_until "one screen to be off" listed "HEADLESS-1 HEADLESS-1 off"
start_client v1
press super+2
start_client v2
keep "HEADLESS-1 on 1280x720@0 1.00 0,0" "HEADLESS-2 off"
point=$(lines v2)
monitors --apply
wait_until "the windows to go to the new screen" entered_since v2 "$point" HEADLESS-1
expect_state v2 "$on" "workspace 2 to come into view there, its window focused"

# Turned off with the overview open over it, Escape goes back to what the
# screen left was showing, and the keys go there.
stop_tw
rm -f "$kept"
start_tw -m 30
start_client e1
press super+2
start_client e2
press super+1 super+shift+l
start_client e3
expect_line e3 "output enter HEADLESS-1" "a window on the right screen"
press super+o
expect_keyboard e3 leave "Mod+O to open the overview on the right screen"
right_off
press super+2
expect_state e2 "$on" "Mod+2 to show workspace 2 of the screen left"
press Escape
expect_state e1 "$on" "Escape to show and focus workspace 1 again"
expect_keyboard e1 enter "the shown window to get the keyboard"
expect_state e2 "$hidden" "the window left on workspace 2 to be out of sight"

# Dialogs that come over from a screen that stays away go under the focused
# dialog: the pointer moved to their middle leaves the focus where it was.
stop_tw
rm -f "$kept"
start_tw -d -m 1
start_client f1 --fixed
press super+shift+l
start_client f2 --fixed
expect_line f2 "output enter HEADLESS-1" "a dialog on the right screen"
press super+shift+j
expect_state f1 "$on" "the focus back on the left screen's dialog"
right_off
wait_until "the dialog of the screen that stayed away to come over" \
	grep -q 'its monitor is still gone' "$run_dir/tw.log"
f1_point=$(lines f1)
point=$(lines f2)
press "move:10,10:1280,720" "move:640,360:1280,720"
wait_until "the pointer to reach a dialog" \
	eval "since f1 $f1_point | grep -q '^pointer enter' || since f2 $point | grep -q '^pointer enter'"
since f2 "$point" | grep -q '^keyboard enter' &&
	fail "a dialog that came over lay over the focused one"

# A screen turned off in the overview takes its dim with it: left behind, it
# would lie over the screen that moves into its place, dimming that one twice.
stop_tw
rm -f "$kept"
start_tw -m 30
press super+shift+l
spawn_client bar --bar-menu
expect_line bar "menu shown" "a bar on the right screen"
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$capture_bin" screen HEADLESS-1 900 10 \
	>"$run_dir/screen.log" 2>&1 &
client_pids="$client_pids $!"
pixel() { sed -n 's/^frame [0-9x]* //p' "$run_dir/screen.log" | tail -n 1; }
colour_is() { [ "$(pixel)" = "$1" ]; }
wait_until "a picture of the screen" grep -q '^frame ' "$run_dir/screen.log"
bright=$(pixel)
press super+o
wait_until "the overview to dim the bar" eval "! colour_is $bright"
sleep 0.4 # the dim fades in
dim=$(pixel)
[ "$dim" != "$bright" ] || fail "the overview did not dim the bar"
keep "HEADLESS-1 on 1280x720@0 1.00 0,0" "HEADLESS-2 off"
point=$(lines screen)
monitors --apply
wait_until "one screen to be off" listed "HEADLESS-2 HEADLESS-2 off"
wait_until "a picture of the screen that stays, where the other was" \
	eval "since screen $point | grep -q '^frame '"
sleep 0.2
colour_is "$dim" || fail "the screen that stays is dimmed $(pixel), not $dim: the other's dim was left on it"

stop_tw

# A pinned window goes with its screen's others and back, and is not what the
# screen it returns to focuses: only the pointer gives it that.
start_tw -m 0
start_client left
press super+shift+l
TW_TEST_APP_ID=firefox TW_TEST_TITLE=Picture-in-Picture start_client pip
wait_until "the pinned window to be there" grep -q '^configure ' "$run_dir/pip.log"
keep "HEADLESS-1 off" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused the right screen off"
listed "HEADLESS-1 HEADLESS-1 off" || fail "listed: $(monitors --list)"
sleep 0.5
keep "HEADLESS-1 on 1280x720@0 1.00 1280,0" "HEADLESS-2 on 1280x720@0 1.00 0,0"
monitors --apply || fail "tw refused the right screen back on"
sleep 0.5
press super+shift+h super+shift+l
sleep 0.3
if grep -q 'activated=1\|^keyboard enter' "$run_dir/pip.log"; then
	fail "a pinned window had the focus once its screen was back"
fi

stop_tw
for log in "$run_dir"/*.log; do
	! grep -q 'Sanitizer\|runtime error' "$log" || fail "sanitizer report in $(basename "$log")"
done
echo "ok: listed, put back as tw starts, off and on, refused, the box applying, keeping, going back, a screen going away and coming back"
