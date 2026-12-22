#!/bin/sh
# Screen blanking: the outputs power off after a while without input and every
# window is told to stop drawing; a visible idle inhibitor (a video player)
# holds that off, and a notification turns the screen back on. So does a
# fullscreen window on screen, and a window a rule says so for. Blanking locks nothing. With a locker installed
# the session locks after a longer time without input. Nothing ever suspends
# the machine.
# $3 = tw-test-keys.
#
# "Blanked" is observed through the window state: a visible window is
# suspended only when the screen is off.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'

start_tw -b 2 # blank after two seconds, so the test does not take minutes

start_client a
expect_state a "$on" "the window to start visible"
expect_state a "suspended=1" "the screen to turn off after two seconds without input"

# No locker is installed here, so the session did not lock: locking without
# one would leave no way back in.
press x
expect_state a "$on" "a key press to turn the screen back on"

# The overview goes when the screen does: waking shows the window, and the
# pointer reaches it again (an open overview would have kept it away).
press super+o
expect_keyboard a leave "Mod+O to open the overview"
expect_state a "suspended=1" "the screen to go off under the overview"
point=$(lines a)
press x
expect_state a "$on" "the key to turn the screen back on"
wait_until "waking to close the overview" \
	sh -c "tail -n +$((point + 1)) '$run_dir/a.log' | grep -q '^pointer enter'"

press super+alt+l
sleep 0.3
last_line_matches a configure "$on" || fail "Mod+Alt+L locked the session with no locker installed"

# A visible window that inhibits idling keeps the screen on.
start_client video --inhibit
video_pid=$last_client_pid
expect_state video "$on" "the inhibiting window to be focused"
sleep 3.5
last_line_matches video configure "suspended=0" ||
	fail "the screen turned off under a visible idle inhibitor"

# An inhibitor nobody can see does not: on workspace 2 the screen goes off.
press super+2
start_client b
expect_state b "$on" "a window on workspace 2 to be visible"
expect_state b "suspended=1" "an inhibitor on a hidden workspace not to keep the screen on"

# Back on workspace 1 the inhibitor counts again, until its window closes.
press super+1
expect_state video "$on" "a key press to wake the screen on workspace 1"
sleep 3.5
last_line_matches video configure "suspended=0" ||
	fail "the screen turned off although the inhibitor became visible again"
kill "$video_pid"
expect_state a "suspended=1" "the screen to turn off once the inhibitor is gone"

stop_tw

# As the screen goes off, tw runs tw-power away, and back as it comes on: the
# keyboards and mice plugged in sleep only meanwhile. One at a time and in
# order: a screen that comes back on while away still runs gets back after
# it, not beside it. Nothing runs as tw starts.
inputs_log=$run_dir/inputs.log
fake_program tw-power "echo \"start \$*\" >>'$inputs_log'
[ \"\$*\" = away ] && /bin/sleep 1
echo \"end \$*\" >>'$inputs_log'"
start_tw -b 2
start_client h
expect_state h "$on" "the window to start visible"
[ ! -e "$inputs_log" ] || fail "tw ran tw-power as it started: $(cat "$inputs_log")"
expect_state h "suspended=1" "the screen to turn off after two seconds without input"
wait_until "tw-power away to run as the screen goes off" grep -q '^start away$' "$inputs_log"
press x
expect_state h "$on" "a key press to turn the screen back on"
wait_until "tw-power back to run as the screen comes on" grep -q '^end back$' "$inputs_log"
# The first four lines: the screen goes off again two seconds after the key.
[ "$(head -n 4 "$inputs_log" | tr '\n' ,)" = "start away,end away,start back,end back," ] ||
	fail "away and back did not run one after the other: $(cat "$inputs_log" | tr '\n' ,)"
stop_tw
echo "ok: blanking, inhibitors, a notification waking the screen, keyboards and mice let sleep with the screen"
