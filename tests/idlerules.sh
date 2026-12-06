#!/bin/sh
# Screen blanking, the rest of idle.sh, run beside it: a window a rule says
# keeps the screen on, a launcher not, a manual power-off, and a lock that was
# abandoned with no locker to take it over.
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'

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

echo "ok: a window a rule keeps the screen on, a launcher not, manual power-off, an abandoned lock without a locker"
