#!/bin/sh
# Running on battery, the frame cap: the second half of power.sh, run beside
# it. On battery tw caps the frames of an output nobody is interacting with
# (battery_idle_fps); that is shown with an animating window. The power
# supplies are made up: tw reads $run_dir/sys in place of /sys (see lib.sh).
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

supplies=$run_dir/sys/class/power_supply

# supply <name> <attribute>=<value>...: as the kernel would list it.
supply() {
	name=$1
	shift
	mkdir -p "$supplies/$name"
	for pair in "$@"; do
		printf '%s\n' "${pair#*=}" >"$supplies/$name/${pair%%=*}"
	done
}

profile_log=$run_dir/profile.log
ran() { [ "$(cat "$profile_log" 2>/dev/null)" = "$1" ]; }

# --- The frame cap on battery -----------------------------------------------------
# Once nobody has touched anything for battery_idle_after_seconds (5), an
# animating window is shown at most battery_idle_fps (2) frames a second, and
# input brings the full rate back at once. Not on mains, nor while a visible
# window keeps the screen on or says it shows a video, nor for a fullscreen
# window, also one that asks to be shown torn rather than late. The headless
# output runs at 60 Hz; the software renderer under the sanitizers manages
# fewer, so "full rate" is anything well above the cap.
frames() { grep -c '^frame$' "$run_dir/$1.log" || true; }
shown() { # <name>: the frames it was shown in the next two seconds
	before=$(frames "$1")
	sleep 2
	echo $(($(frames "$1") - before))
}
uncapped() { # <name> <what it is>
	sleep 6
	n=$(shown "$1")
	[ "$n" -ge 15 ] || fail "$2: an animation got only $n frames in 2 s without input"
}
supply BAT0 type=Battery status=Discharging
supply ADP0 type=Mains online=0

start_tw
start_client spin --animate
sleep 6
n=$(shown spin)
[ "$n" -le 6 ] || fail "on battery without input, an animation got $n frames in 2 s (cap: 2 a second)"
[ "$n" -ge 2 ] || fail "on battery without input, an animation got $n frames in 2 s: it stopped"
press x
n=$(shown spin)
[ "$n" -ge 15 ] || fail "after a key press the animation got only $n frames in 2 s"
stop_tw

start_tw
start_client film --inhibit --animate
uncapped film "on battery, a window keeping the screen on"
stop_tw

echo "ok: the frame cap on battery, back at a key press, and not under a window keeping the screen on"
