#!/bin/sh
# Screens that are really unplugged: a tw run as a window inside the test's
# own, whose screens are that one's windows, so that closing one takes the
# screen away as pulling its cable does. TW_PANEL makes one of them a
# laptop's own.
#
# $3 = tw-test-keys, $4 = tw-monitors.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
monitors_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
tw_abs=$(cd "$(dirname "$tw_bin")" && pwd)/$(basename "$tw_bin")

start_tw

# libwayland (1.26.0) leaks a proxy when it hands over an event that names an
# object destroyed since the event arrived: for the inner tw, a screen's
# window as it is unplugged under the pointer. Nothing of tw's makes surfaces
# of that kind. Telling that leak apart takes the whole stack.
echo 'leak:wl_compositor_create_surface' >"$run_dir/lsan.supp"

# start_inner [VARIABLE=value...]: a tw with two screens, WL-1 and WL-2, left
# and right in the outer one. Its Mod is Alt, as for any tw run in a session.
start_inner() {
	: >"$run_dir/inner.log"
	env -u DISPLAY XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
		TW_SYS="$run_dir/sys" WLR_BACKENDS=wayland WLR_WL_OUTPUTS=2 WLR_RENDERER=pixman \
		ASAN_OPTIONS="${ASAN_OPTIONS:+$ASAN_OPTIONS:}fast_unwind_on_malloc=0" \
		LSAN_OPTIONS="suppressions=$run_dir/lsan.supp:print_suppressions=0" \
		"$@" "$tw_abs" -d >"$run_dir/inner.log" 2>&1 &
	inner_pid=$!
	client_pids="$client_pids $inner_pid"
	wait_until "the inner tw and its screens" grep -q "output WL-2: desk" "$run_dir/inner.log"
	wait_until "the inner tw's socket" grep -q "running on WAYLAND_DISPLAY=" "$run_dir/inner.log"
	wayland_display=$(sed -n 's/.*running on WAYLAND_DISPLAY=//p' "$run_dir/inner.log")
}
stop_inner() {
	kill "$inner_pid"
	code=0
	wait "$inner_pid" || code=$?
	[ "$code" = 0 ] || fail "the inner tw exited with status $code"
	cp "$run_dir/inner.log" "$run_dir/inner-$1.log"
	wayland_display=wayland-0
}
inner_said() { grep -q "$1" "$run_dir/inner.log"; }
# unplug: closes the outer window that has the focus, the screen on the right
# while both are there.
unplug() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$keys_bin" super+q ||
		fail "could not press Mod+Q"
}
# screen_off <n>: the inner tw's screen in place n, as a monitors program does.
screen_off() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" "$client_bin" --screen-off "$1" ||
		fail "tw refused turning screen $1 off"
}

# --- The laptop's own screen, turned off, and the other unplugged ---------------
# It comes back: there is never no screen at all.
start_inner TW_PANEL=WL-1
start_client w
expect_line w "output enter WL-1" "a window on the panel"
screen_off 1 # announced after the other
wait_until "the panel to be turned off" inner_said "output WL-1: desk WL-1 out of sight"
unplug
wait_until "the panel to be turned on again" inner_said "output WL-1: back on, the last one left"
shown() { [ "$(grep -c 'output WL-1: desk WL-1, workspace' "$run_dir/inner.log")" -ge 2 ]; }
wait_until "the panel to show its workspaces again" shown
wait_until "the window to be in view again" last_line_matches w configure "activated=1 suspended=0"
stop_inner panel

# --- Every screen unplugged -----------------------------------------------------
# tw goes on with none, takes keys, and leaves cleanly.
start_inner
start_client x
unplug
wait_until "the right screen to go" inner_said "output WL-2: desk WL-2 out of sight"
unplug
wait_until "the left screen to go" inner_said "output WL-1: desk WL-1 out of sight"
press alt+o alt+o alt+j alt+l alt+f alt+shift+f alt+2 alt+1 alt+s alt+s alt+shift+l
kill -0 "$last_client_pid" || fail "the program went with the screens"
press alt+q
expect_line x closed "Mod+Q to reach the window there is no screen for"
stop_inner none

# --- A screen unplugged while tw-monitors asks to keep a change ------------------
# The change still waits for its answer, and Escape takes it back. Then the
# last screen goes with the box on it.
start_inner
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" XDG_CONFIG_HOME="$run_dir/config" \
	WAYLAND_DEBUG=1 "$monitors_bin" -d >"$run_dir/box.log" 2>&1 &
box_pid=$!
client_pids="$client_pids $box_pid"
box_said() { grep -qx "$1" "$run_dir/box.log"; }
wait_until "the box to have the keyboard" box_said keyboard
# The scale of the screen on the left, which stays.
press Tab Down Down Down Right Return
wait_until "a change of scale to be applied" box_said applied
grep -q '^screen WL-1 .* scale 1\.25 ' "$run_dir/box.log" || fail "the left screen's scale was not changed"
unplug
wait_until "the right screen to go" inner_said "output WL-2: desk WL-2 out of sight"
screen_gone() { [ "$(grep -c '^screen WL-' "$run_dir/box.log")" -ge 5 ]; }
wait_until "the box to hear of it" screen_gone
press Escape
wait_until "Escape to take the change back" box_said back
at_one() { grep '^screen WL-1 ' "$run_dir/box.log" | tail -n 1 | grep -q ' scale 1\.00 '; }
wait_until "the screen at its old scale" at_one
unplug
wait_until "the last screen to go" inner_said "output WL-1: desk WL-1 out of sight"
# The box, closed with no screen to open on, waits for one: it does not ask again
# and be closed again, without end.
wait_until "the box to wait for a screen" box_said "waiting for a screen"
sleep 0.5
[ "$(grep -cx 'waiting for a screen' "$run_dir/box.log")" = 1 ] || fail "the box went on asking for a screen"
kill -0 "$inner_pid" || fail "tw went with the last screen under the box"
# With no screen tw closes a box as soon as it is opened: the program waits for
# one instead of opening box after box.
opened=$(grep -c 'get_layer_surface(' "$run_dir/box.log")
[ "$opened" -le 8 ] || fail "tw-monitors opened its box $opened times as the screens went"
stop_inner monitors
wait "$box_pid" || true

stop_tw
for log in "$run_dir"/*.log; do
	! grep -q 'Sanitizer\|runtime error' "$log" || fail "sanitizer report in $(basename "$log")"
done
echo "ok: the laptop's own screen back when the last other goes, every screen gone, and tw-monitors through it"
