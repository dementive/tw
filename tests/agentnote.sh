#!/bin/sh
# What the user shows the agent (docs/agent.md): that tw tells of it while a
# frame is around the screen, and at no other time; and waiting for a window to
# come to rest. tests/agent.c stands in for tw-agent, as in agent.sh.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$4
agent_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")
program_bin=$(cd "$(dirname "$6")" && pwd)/$(basename "$6")

orders=$run_dir/orders
mkfifo "$orders"
: >"$run_dir/agent.log"
fake_program tw-agent "exec '$agent_bin' '$orders' >>'$run_dir/agent.log' 2>&1"
fake_program ai-desktop "read -r end <'$run_dir/app.end'"
mkfifo "$run_dir/app.end"

asked=0
ask() {
	asked=$(lines agent)
	echo "$*" >"$orders"
}
answered() { # <line> <what>
	wait_until "$2 ($1)" answer_is "$1"
}
answer_is() { since agent "$asked" | grep -Eqx "$1"; }
told() { answered "$1" "$2"; }
# nothing <what>: of all that was done since the last order nothing was told.
nothing() {
	point=$asked
	ask sync
	answered synced "tw to have read all"
	! since agent "$point" | grep -q '^noted' || fail "$1: $(since agent "$point" | grep '^noted' | head -n 1)"
}
look() {
	: >"$run_dir/two.log"
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" "$program_bin" >"$run_dir/two.log" 2>&1 &
	last_client_pid=$!
	client_pids="$client_pids $last_client_pid"
	wait_until "the two windows" grep -qx 'b mapped' "$run_dir/two.log"
	wait_settled
}
frame=ff4c4c

start_tw -d -a 0
look
two_pid=$last_client_pid
press super+a
wait_until "the agent" answer_is 'summoned [0-9]+'

# --- Not without the window they speak to it in ------------------------------------------

ask note 60
told 'note over closed' "that nothing is noted without the app's window"
press x ctrl+s
nothing "a key was told with nothing noted"

export TW_TEST_APP_ID=ai-desktop
start_client app
unset TW_TEST_APP_ID
own=3
wait_settled
ask hold "$own"
told "closed $own" "the app's window to be 3"

# --- What is told, and what is not ----------------------------------------------------------

ask note 60
ask sync
answered synced "tw to have begun"
[ "$capture_bin" = none ] || pixel 640 1 "$frame" "the frame at the top"
# In the app's own window: nothing.
press s e c r e t ctrl+a Return
pointer_to 1000 300
click
nothing "what was done in the app's own window was told"
press super+j
pointer_to 300 360
click
told 'noted click [12] [0-9]+,[0-9]+ 272 0' "a click"
press super+j
ask sync
press s w o r d f i s h
told 'noted text [12] 0,0 0 0' "that something was written"
press Return
told 'noted key [12] 0,0 Return 0' "Return"
[ "$(since agent "$asked" | grep -c '^noted text')" = 1 ] || fail "it was told more than once that something is written"
! since agent "$asked" | grep -E '^noted' | grep -Eqv '^noted (text [12] 0,0 0 0|key [12] 0,0 Return 0)$' ||
	fail "more than that: $(since agent "$asked" | grep '^noted')"
press ctrl+s
told 'noted key [12] 0,0 s 2' "a key with ctrl"
ask sync
press BackSpace Left shift+a Tab
told 'noted text [12] 0,0 0 0' "a letter after a key"
press Escape
told 'noted key [12] 0,0 Escape 0' "Escape"
! since agent "$asked" | grep -Eq 'BackSpace|Left|Tab|Shift' || fail "keys that write were told"

# --- Every end of it -----------------------------------------------------------------------------

ends() { # <what tw says> <what>
	told "note over $1" "$2"
	point=$asked
	press x ctrl+s Return
	click
	nothing "something was told after $2"
	if [ "$capture_bin" != none ]; then
		grab 640 1
		! near "$got" "$frame" || fail "the frame is there after $2"
	fi
}
ask note 0
ends asked "it was ended"
ask note 1
ends time "its time"
ask note 60
ask sync
answered synced "tw to have begun"
asked=$(lines agent)
press super+shift+a
ends stopped "the stop key"
# The stop key ends it also where the agent was stopped before.
ask note 60
ask sync
answered synced "tw to have begun again"
asked=$(lines agent)
press super+shift+a
ends stopped "the stop key again"
ask resume

fake_program tw-lock "exec '$client_bin' --lock >'$run_dir/lock.log' 2>&1"
ask note 60
ask sync
answered synced "tw to have begun before the lock"
asked=$(lines agent)
press super+alt+l
expect_line lock locked "the session to be locked"
told 'note over locked' "the end with the lock"
ask note 60
told 'note over locked' "that it does not begin behind the lock"
press s e c r e t Return
nothing "a key was told behind the lock"
press Return
expect_line lock unlocked "the session to be unlocked"
ask sync
press s ctrl+s
nothing "it went on by itself behind the lock"

# The app's window goes, and with it what is noted.
ask note 60
ask sync
answered synced "tw to have begun once more"
asked=$(lines agent)
kill "$last_client_pid"
told 'note over closed' "the end with the app's window"

# --- Waiting for a window to come to rest ------------------------------------------------------

ask hold 1
told 'program 1 [0-9]+' "whose window it is"
answer_is "program 1 $two_pid" || fail "not the program: $(since agent "$asked" | grep '^program')"
ask wait 1 300
told 'rested 1' "a window that stands still"
# It draws for 400 ms, and is at rest after that; a caret is no work.
press ctrl+b
since_ms=$(date +%s%3N)
press ctrl+r
ask wait 1 300
told 'rested 1' "the window after it worked"
took=$(($(date +%s%3N) - since_ms))
[ "$took" -ge 600 ] || fail "it was at rest after $took ms"
# Other requests do not wait for that, and 0 waits no more.
ask wait 1 1000
ask capture 1 0 0 10 10 10 10 5,5
told 'done capture ok' "a picture meanwhile"
ask wait 1 0
sleep 1.2
! answer_is 'rested 1' || fail "it was told that a window rests for which nobody waits"
# Where nobody sees it too.
press super+5
ask wait 1 300
told 'rested 1' "a window out of sight"
kill "$two_pid"
told 'closed 1' "a window that goes while it is waited for"
stop_tw

echo "ok: what the user shows is told with the frame around the screen, and at no other time; and a window is waited for"
