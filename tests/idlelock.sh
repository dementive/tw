#!/bin/sh
# Locking on idle (tw/idle.c), the other half of idle.sh, so that the two run
# side by side: the lock after the lock timeout, the lock clock started over
# by input and not by a notification, the locker restarted, the lock lost.
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'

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
# lock off. Without input since tw started, the lock is due at six seconds;
# counted from the notification it would come three and a half later.
locked_before=$(grep -c '^locked' "$run_dir/locker.log")
start_tw -b 1 -l 6
start_client g
expect_state g "suspended=1" "the screen to turn off after a second without input"
sleep 2.5
start_client news --notification
expect_state g "suspended=0" "a notification to turn the screen back on"
sleep 4.5
locks $((locked_before + 1)) || fail "a notification put the lock off: it counted as input"
stop_tw

echo "ok: lock on idle after blanking and despite a notification, locker restart"
