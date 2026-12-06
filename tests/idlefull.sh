#!/bin/sh
# A fullscreen window on screen holds blanking and locking off (tw/idle.c), and
# tw never suspends the machine: the third part of idle.sh, run beside it.
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'

# With a locker installed, tw would lock by itself after the lock timeout;
# the stand-in is the test client.
fake_program tw-lock "
echo \$\$ >'$run_dir/locker.pid'
exec '$client_bin' --lock >>'$run_dir/locker.log' 2>&1"
: >"$run_dir/locker.log"
locks() { [ "$(grep -c '^locked' "$run_dir/locker.log" 2>/dev/null)" = "$1" ]; }
# --- Fullscreen ----------------------------------------------------------------
# A fullscreen window on screen holds blanking and locking off, as an
# inhibitor does: a video in a browser or a game asks for neither. Scrolled
# away it does not, and leaving fullscreen starts the clock over. tw never
# suspends the machine: the stand-in for systemctl must never run.
fake_program systemctl "echo \"\$*\" >>'$run_dir/suspend.log'"
locked_before=$(grep -c '^locked' "$run_dir/locker.log" || true)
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

echo "ok: a fullscreen window holding the screen on, no suspend"
