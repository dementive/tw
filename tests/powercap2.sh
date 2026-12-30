#!/bin/sh
# Running on battery, the frame cap for a video and a game: the rest of
# powercap.sh, run beside it. The power supplies are made up: tw reads
# $run_dir/sys in place of /sys (see lib.sh).
# $3 = tw-test-keys, $4 = tw-test-agent.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
agent_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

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
start_client video --video --animate
uncapped video "on battery, a window that says it shows a video"
stop_tw

start_tw
start_client game --fullscreen --animate
expect_state game "fullscreen=1" "the window to be fullscreen"
uncapped game "on battery, a fullscreen window"
stop_tw

start_tw
start_client tear --tearing --animate
expect_state tear "fullscreen=1" "the window to be fullscreen"
uncapped tear "on battery, a fullscreen game that asks for tearing"
stop_tw

# The agent's input is as good as the user's: what it did is drawn at once.
mkfifo "$run_dir/orders"
fake_program tw-agent "exec '$agent_bin' '$run_dir/orders' >>'$run_dir/agent.log' 2>&1"
mkfifo "$run_dir/app.end"
fake_program ai-desktop "read -r end <'$run_dir/app.end'"
start_tw -d
start_client worked --animate
expect_line worked mapped "the window"
press super+a
has_agent() { grep -q '^summoned [0-9]' "$run_dir/agent.log"; }
wait_until "the agent" has_agent
echo "hold $(sed -n 's/^summoned //p' "$run_dir/agent.log" | head -n 1)" >"$run_dir/orders"
sleep 6
n=$(shown worked)
[ "$n" -le 6 ] || fail "on battery, an animation got $n frames in 2 s with nobody at work"
echo "click $(sed -n 's/^summoned //p' "$run_dir/agent.log" | head -n 1) 20 20 272 1 0" >"$run_dir/orders"
n=$(shown worked)
[ "$n" -ge 15 ] || fail "on battery, an animation got only $n frames in 2 s after a click of the agent's"
stop_tw

supply ADP0 type=Mains online=1
start_tw
start_client mains --animate
uncapped mains "on mains"
stop_tw

echo "ok: no frame cap for a video, a fullscreen game, one that tears, after the agent, nor on mains"
