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

# A window a rule says keeps the screen on does so while it is on screen,
# with no inhibitor to ask for it (config.h: app_id tw.test.idle), and no
# longer once it has gone.
start_tw -b 2
start_client other
TW_TEST_APP_ID=tw.test.idle
export TW_TEST_APP_ID
start_client held
unset TW_TEST_APP_ID
held_pid=$last_client_pid
expect_state held "$on" "the window a rule holds the screen for to be focused"
sleep 3.5
last_line_matches other configure "suspended=0" ||
	fail "the screen turned off under a window a rule keeps it on for"
kill "$held_pid"
expect_state other "suspended=1" "the screen to turn off once that window is gone"
stop_tw

# A notification turns the screen back on, for another blank timeout; a
# launcher, which takes the keyboard and comes from input anyway, does not.
start_tw -b 2
start_client n
expect_state n "$on" "the window to start visible"
expect_state n "suspended=1" "the screen to turn off after two seconds without input"
start_client launcher --layer
launcher_pid=$last_client_pid
sleep 0.5
last_line_matches n configure "suspended=1" || fail "a launcher turned the screen on"
kill "$launcher_pid"
start_client note --notification
expect_state n "suspended=0" "a notification to turn the screen back on"
expect_state n "suspended=1" "the screen to turn off again two seconds after the notification"
stop_tw

# So does another one while the first is still up, which makes their list
# taller; one leaving the list does not.
start_tw -b 2
start_client n2
expect_state n2 "suspended=1" "the screen to turn off before the notifications"
start_client list --notification-changes
expect_state n2 "suspended=0" "the first notification to turn the screen on"
expect_state n2 "suspended=1" "the screen to turn off under it"
expect_line list grown "the list of notifications to grow"
expect_state n2 "suspended=0" "another notification to turn the screen on again"
expect_state n2 "suspended=1" "the screen to turn off again"
expect_line list shrunk "a notification to leave the list"
sleep 0.5
last_line_matches n2 configure "suspended=1" || fail "a notification leaving turned the screen on"
stop_tw

# Mod+Shift+P turns the screen off at once, with the timeout disabled. Letting
# go of those keys must not wake it; the next key press does.
start_tw -b 0
start_client c
expect_state c "$on" "the window to start visible"
sleep 2.5
last_line_matches c configure "suspended=0" || fail "the screen turned off with blanking disabled"
press super+shift+p
expect_state c "suspended=1" "Mod+Shift+P to turn the screen off"
sleep 0.5
last_line_matches c configure "suspended=1" || fail "releasing the keys woke the screen"
press x
expect_state c "$on" "the next key press to turn the screen back on"

# A lock client tw did not start dies: the session stays locked. A key press
# then starts the locker only if it is installed; tw does not run a missing
# program to find out (the shell would say "not found"). Another lock client
# takes over and unlocks.
start_client outside --lock
outside_pid=$last_client_pid
expect_line outside locked "the outside lock client to lock"
kill "$outside_pid"
press x
sleep 0.3
last_line_matches c configure "suspended=1" || fail "the session unlocked when the lock client died"
if grep -q 'not found' "$run_dir/tw.log"; then
	fail "a key press ran the locker, which is not installed"
fi
start_client rescue --lock
expect_line rescue locked "a new lock client to take over the abandoned lock"
press Return
expect_state c "$on" "the new lock client to unlock"

stop_tw

# --- Locking -------------------------------------------------------------------
# With a locker installed, tw locks by itself after the lock timeout, the
# screen long off by then, and starts the locker, which takes the lock over.
# Blanking alone locks nothing. The stand-in is the test client.
fake_program tw-lock "
echo \$\$ >'$run_dir/locker.pid'
exec '$client_bin' --lock >>'$run_dir/locker.log' 2>&1"
locks() { [ "$(grep -c '^locked' "$run_dir/locker.log" 2>/dev/null)" = "$1" ]; }

# Input between blanking and locking brings the screen back unlocked, and
# starts the lock clock over.
start_tw -b 1 -l 4
start_client f
expect_state f "$on" "the window to start visible"
expect_state f "suspended=1" "the screen to turn off after a second without input"
press x
expect_state f "$on" "a key press to bring the screen back"
[ ! -e "$run_dir/locker.log" ] || fail "the session locked as the screen blanked"
sleep 3
[ ! -e "$run_dir/locker.log" ] || fail "the lock clock did not start over at the key press"
stop_tw

start_tw -b 2 -l 4
start_client d
expect_state d "$on" "the window to start visible"
expect_state d "suspended=1" "the screen to turn off after two seconds without input"
[ ! -e "$run_dir/locker.log" ] || fail "the session locked as the screen blanked"
expect_line locker locked "the locker to be started after four seconds without input"

# Waking the screen shows the lock screen, not the window.
press x
wait_until "the key to go to the lock screen" grep -q '^key ' "$run_dir/locker.log"
if grep -q '^key ' "$run_dir/d.log" || ! last_line_matches d configure "suspended=1"; then
	fail "the window was reachable after waking a locked session"
fi

# The locker dies: the session stays locked, and a key press gets a new one.
# tw starts at most one a second, hence the wait.
kill "$(cat "$run_dir/locker.pid")"
sleep 1.2
last_line_matches d configure "suspended=1" || fail "the session unlocked when the locker died"
press x
wait_until "a key press to start a new locker" locks 2
press Return
expect_state d "$on" "the new locker to unlock the session"

# Mod+Alt+L locks at once.
press super+alt+l
wait_until "Mod+Alt+L to lock" locks 3
expect_state d "suspended=1" "windows to be hidden while locked"
press Return
expect_state d "$on" "the locker to unlock again"

stop_tw

# With blanking off the lock is all the clock waits for, and it waits again
# after each unlock.
locked_before=$(grep -c '^locked' "$run_dir/locker.log")
start_tw -b 0 -l 2
start_client h
wait_until "tw to lock after two seconds without input" locks $((locked_before + 1))
press Return
expect_state h "$on" "the locker to unlock"
wait_until "tw to lock again, two seconds later" locks $((locked_before + 2))
press Return
expect_state h "$on" "the locker to unlock again"
stop_tw

# A notification turns the screen on but is not input: it does not put the
# lock off. Without input since tw started, the lock is due at four seconds;
# counted from the notification it would come one and a half later.
locked_before=$(grep -c '^locked' "$run_dir/locker.log")
start_tw -b 1 -l 4
start_client g
expect_state g "suspended=1" "the screen to turn off after a second without input"
sleep 0.5
start_client news --notification
expect_state g "suspended=0" "a notification to turn the screen back on"
sleep 3.1
locks $((locked_before + 1)) || fail "a notification put the lock off: it counted as input"
stop_tw

# --- Fullscreen ----------------------------------------------------------------
# A fullscreen window on screen holds blanking and locking off, as an
# inhibitor does: a video in a browser or a game asks for neither. Scrolled
# away it does not, and leaving fullscreen starts the clock over. tw never
# suspends the machine: the stand-in for systemctl must never run.
fake_program systemctl "echo \"\$*\" >>'$run_dir/suspend.log'"
locked_before=$(grep -c '^locked' "$run_dir/locker.log")
start_tw -b 2 -l 5
start_client movie --fullscreen
expect_state movie "$on fullscreen=1" "the window to start fullscreen"
sleep 5.5
last_line_matches movie configure "suspended=0" ||
	fail "the screen turned off under a fullscreen window"
locks "$locked_before" || fail "the session locked under a fullscreen window"

# On workspace 2 the fullscreen window is out of sight: the screen goes off.
press super+2
start_client other
expect_state other "$on" "a window on workspace 2 to be visible"
expect_state other "suspended=1" "a fullscreen window out of sight not to keep the screen on"
press super+1
expect_state movie "$on fullscreen=1" "a key press to wake the screen on workspace 1"

# Out of fullscreen it is an ordinary window again.
press super+shift+f
expect_state movie "$on fullscreen=0" "Mod+Shift+F to leave fullscreen"
expect_state movie "suspended=1" "the screen to turn off once the window left fullscreen"
stop_tw
# With two fullscreen windows beside each other, the one on screen counts,
# whichever it is.
start_tw -b 2
start_client first --fullscreen
start_client second --fullscreen
expect_state second "$on fullscreen=1" "a second window to start fullscreen"
sleep 3.5
last_line_matches second configure "suspended=0" ||
	fail "the screen turned off under the second of two fullscreen windows"
stop_tw
[ ! -e "$run_dir/suspend.log" ] || fail "tw ran systemctl: $(cat "$run_dir/suspend.log")"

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
[ "$(cat "$inputs_log" | tr '\n' ,)" = "start away,end away,start back,end back," ] ||
	fail "away and back did not run one after the other: $(cat "$inputs_log" | tr '\n' ,)"
stop_tw
echo "ok: blanking, inhibitors, a notification waking the screen, manual power-off, abandoned lock without a locker, lock on idle after blanking and despite a notification, locker restart, a fullscreen window holding the screen on, no suspend, keyboards and mice let sleep with the screen"
