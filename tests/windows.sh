#!/bin/sh
# tw_windows_v1, the protocol tw-control's list of windows and workspaces
# speaks: the snapshot (monitors, then windows by workspace, with the flags),
# and the requests to go to a window or a workspace, refused from a client
# without the keyboard and while the session is locked. The request honoured
# for the client that has the keyboard is tw-control's own (`control`).
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'
hidden='activated=0 suspended=1'

# open <name> <app_id> <title> [client mode]
open() {
	name=$1
	TW_TEST_APP_ID=$2 TW_TEST_TITLE=$3
	export TW_TEST_APP_ID TW_TEST_TITLE
	shift 3
	start_client "$name" "$@"
	unset TW_TEST_APP_ID TW_TEST_TITLE
}
# peek <name>: a client that only asks for the snapshot, in a window of its own.
peek() {
	TW_TEST_WINDOWS=${2:-list}
	export TW_TEST_WINDOWS
	open "$1" tw.test.unfocused "$1"
	unset TW_TEST_WINDOWS
}

start_tw

# --- The snapshot --------------------------------------------------------------
# alpha is on workspace 1, beta and a dialog (pavucontrol floats) on workspace
# 2, which is shown after Mod+1 only on its own: workspace 1 is shown.
open alpha org.example.alpha Alpha
press super+2
open beta org.example.beta Beta
open dialog org.pulseaudio.pavucontrol Volume
press super+1
expect_state alpha "$on" "the window on workspace 1 to be focused"
peek seen
expect_line seen "windows done" "the snapshot to come"
wait_until "a monitor, the workspace it shows" grep -q '^windows monitor HEADLESS-1 1$' "$run_dir/seen.log"
# Where each is, for those on screen, and the monitor with the focus. The one
# asking is not on screen yet; the screen is 1280x720.
alpha_id=$(grep '^windows window .* org.example.alpha ' "$run_dir/seen.log" | cut -d' ' -f3)
grep -q "^windows place $alpha_id 0,0 640x720\$" "$run_dir/seen.log" ||
	fail "alpha is not said to be in the left half: $(grep '^windows' "$run_dir/seen.log")"
[ "$(grep -c '^windows place' "$run_dir/seen.log")" = 1 ] || fail "a window out of sight has a place"
grep -qx "windows active HEADLESS-1" "$run_dir/seen.log" || fail "no monitor is said to have the focus"
# Ids differ and are never reused; the order is workspace by workspace, the
# strip before the dialogs, and what has the focus says so.
window() { grep "^windows window [0-9]* HEADLESS-1 $1 " "$run_dir/seen.log"; }
window 1 | grep -q ' 1 org.example.alpha | Alpha$' ||
	fail "alpha is not listed on workspace 1, focused: $(grep '^windows' "$run_dir/seen.log")"
window 2 | sed -n 1p | grep -q ' 0 org.example.beta | Beta$' ||
	fail "beta is not the first window on workspace 2, not focused"
window 2 | sed -n 2p | grep -q ' 2 org.pulseaudio.pavucontrol | Volume$' ||
	fail "the dialog is not the second on workspace 2, a dialog"
ids=$(grep '^windows window' "$run_dir/seen.log" | cut -d' ' -f3 | sort -u | wc -l)
[ "$ids" = "$(grep -c '^windows window' "$run_dir/seen.log")" ] || fail "two windows share an id"
# Workspace 2 is listed after workspace 1.
[ "$(grep '^windows window' "$run_dir/seen.log" | sed -n 1p | cut -d' ' -f5)" = 1 ] ||
	fail "the first window listed is not on workspace 1"

# --- Going somewhere is for the client with the keyboard -------------------------
# A window that was opened without taking the focus asks, at once, to go to
# every window and to workspace 2: nothing moves.
peek thief steal
expect_line thief "windows asked" "the requests to be sent"
sleep 0.3
last_line_matches alpha configure "$on" || fail "a client without the keyboard moved the focus"
last_line_matches beta configure "$hidden" || fail "a client without the keyboard showed workspace 2"

# While the session is locked even the client that has the keyboard (the lock
# screen's) is refused.
TW_TEST_WINDOWS=steal
export TW_TEST_WINDOWS
spawn_client locker --lock
unset TW_TEST_WINDOWS
expect_line locker locked "the session to lock"
wait_until "the lock screen to ask while it has the keyboard" \
	sh -c "grep -c '^windows asked' '$run_dir/locker.log' | grep -qx 2"
press Return
expect_line locker unlocked "the session to unlock"
sleep 0.3
last_line_matches alpha configure "$on" || fail "the lock screen moved the focus while locked"
last_line_matches beta configure "$hidden" || fail "the lock screen showed workspace 2 while locked"

# --- The list while locked -------------------------------------------------------
# Titles are not for whoever asks while the session is locked: the snapshot
# comes, and it is empty.
spawn_client locker2 --lock
expect_line locker2 locked "the session to lock"
peek sneak
expect_line sneak "windows done" "the snapshot to come while locked"
if grep -q '^windows window ' "$run_dir/sneak.log"; then
	fail "the list of windows was sent while the session was locked"
fi
press Return
expect_line locker2 unlocked "the session to unlock"

# --- A very long title ---------------------------------------------------------
# A web page chooses its own: the list still comes, with as much of it as
# tells the window apart, and no letter cut in half.
long=$(printf 'e\303\251%.0s' $(seq 1360)) # 4080 bytes
open long org.example.long "$long"
peek after
expect_line after "windows done" "the snapshot to come with a window of a very long title open"
sent=$(sed -n 's/^windows window .* org\.example\.long | //p' "$run_dir/after.log")
case $long in
"$sent"*) ;;
*) fail "what came of the long title is not its beginning" ;;
esac
[ "$(printf %s "$sent" | wc -c)" -ge 200 ] && [ "$(printf %s "$sent" | wc -c)" -le 255 ] ||
	fail "the long title came as $(printf %s "$sent" | wc -c) bytes"
printf %s "$sent" | iconv -f UTF-8 -t UTF-8 >/dev/null 2>&1 || fail "a letter was cut in half"

stop_tw
echo "ok: tw_windows_v1: the snapshot by workspace, with flags and ids; going somewhere refused without the keyboard and while locked"
