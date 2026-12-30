#!/bin/sh
# tw-lock as the session's lock client: every screen covered, a box taking the
# password, no cursor, keys to the lock screen and to nothing else. A wrong
# password is refused and leaves the session locked; the right one unlocks,
# and the window behind comes back. A second locker is refused while one
# holds the lock.
#
# The password is not checked against the machine's PAM stack — a test cannot
# type a real one — but against a stack of its own, which hands the password
# to a script. So PAM's own failure delay, pam_unix, pam_faillock and the
# keyring module are not covered here; the wording of a real "Wrong password"
# is not either (this stack refuses with a system error, which says "Cannot
# authenticate"). The rest of PAM's half, and a real screen, are hand checks.
#
# $3 = tw-test-keys, $4 = tw-lock.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
lock_bin=$4

export WLR_HEADLESS_OUTPUTS=2

# The private stack: "secret" is the password.
pam_dir=$run_dir/pam.d
check=$run_dir/check
mkdir "$pam_dir"
cat >"$check" <<'EOF'
#!/bin/sh
pw=
read -r pw || true
# "die": the process asking PAM goes without an answer, as a crash would.
[ "$pw" != "die" ] || kill -9 "$PPID"
# "slow": refused, after a while; "hang": no answer in any time a test waits.
# pam_exec gives it a session of its own and no environment, so the test ends it
# as it does the stand-ins tw starts (tests/lib.sh).
[ "$pw" != "slow" ] || sleep 1
[ "$pw" != "hang" ] || {
	echo $$ >>"${0%/*}/stand-ins"
	XDG_RUNTIME_DIR=${0%/*} exec sleep 60
}
[ "$pw" = "secret" ]
EOF
chmod +x "$check"
printf 'auth required pam_exec.so expose_authtok quiet %s\n' "$check" >"$pam_dir/login"

start_locker() { # <log name>: the lock screen, saying what it does to
	# $run_dir/<name>.log; sets locker_pid.
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_STATE_HOME="$run_dir/state" \
		TW_LOCK_PAM_CONFDIR="$pam_dir" "$lock_bin" -d >"$run_dir/$1.log" 2>&1 &
	locker_pid=$!
	client_pids="$client_pids $locker_pid"
}
locker_gone() { ! kill -0 "$1" 2>/dev/null; }

start_tw -d
start_client a
expect_state a "activated=1" "the window to start visible"

# --- Locking -------------------------------------------------------------------
start_locker lock
wait_until "tw-lock to lock" grep -qx locked "$run_dir/lock.log"
wait_until "both screens to have a lock surface" \
	test "$(grep -c '^surface ' "$run_dir/lock.log")" = 2
expect_state a "suspended=1" "the window to be hidden behind the lock screen"
expect_keyboard a leave "the window to lose the keyboard"
expect_line lock keyboard "the lock screen to take the keyboard"

# What is typed lives in its memory: no core file, and what is in /proc/<pid> is root's,
# which keeps ptrace and /proc/<pid>/mem from the user's other programs.
[ "$(stat -c %u "/proc/$locker_pid/status")" = 0 ] || fail "tw-lock can be read through /proc by other programs"
grep -q '^Max core file size *0 *0' "/proc/$locker_pid/limits" || fail "tw-lock may write a core file"

# Return with nothing typed checks nothing: no PAM, no attempt.
press Return
sleep 0.2
if grep -q '^checking' "$run_dir/lock.log"; then
	fail "an empty password was checked"
fi

# The animal fills in as characters are typed and empties as they are erased;
# the log says how many of its marks the last picture showed.
marks() { grep '^draw ' "$run_dir/${1:-lock}.log" | tail -n 1 | sed 's/.* marks \([0-9]*\)\/.*/\1/'; }
marks_total() { grep '^draw ' "$run_dir/${1:-lock}.log" | tail -n 1 | sed 's/.*marks [0-9]*\///'; }
marks_are() { [ "$(marks)" = "$1" ]; }
marks_over() { [ "$(marks)" -gt "$1" ]; }
marks_are 0 || fail "an animal was drawn before anything was typed"
press n o
wait_until "two characters to draw part of an animal" marks_over 0
two=$(marks)
press p e
wait_until "four characters to draw more of the animal" marks_over "$two"
press BackSpace BackSpace BackSpace BackSpace
wait_until "erasing everything to empty the box" marks_are 0
press 1 2 3 4 5 6 7 8 9 0 a b c d e f g h
wait_until "a long password to draw the whole animal" marks_are "$(marks_total)"
press ctrl+u
wait_until "ctrl+u to empty the box" marks_are 0

# A wrong password is refused, and the session stays locked.
press n o p e Return
wait_until "the wrong password to be refused" \
	grep -q '^authentication failed: ' "$run_dir/lock.log"
last_line_matches a configure "suspended=1" || fail "a wrong password unlocked the session"
grep -q '^unlocked' "$run_dir/lock.log" && fail "a wrong password unlocked"

# A check that dies without an answer is a check that failed, and the next one
# is made as usual.
press d i e Return
wait_until "the dead check to count as refused" \
	grep -q '^authentication failed: -1$' "$run_dir/lock.log"
last_line_matches a configure "suspended=1" || fail "a dead check unlocked the session"

# The right one unlocks, and the window behind comes back.
press s e c r e t Return
expect_line lock unlocked "the right password to unlock"
wait_until "tw to unlock the session" grep -q 'session unlocked' "$run_dir/tw.log"
expect_state a "activated=1 suspended=0" "the window to come back"
expect_keyboard a enter "the keyboard to come back to the window"
wait_until "tw-lock to go" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly after unlocking"

# The password that unlocked it was six characters, and tw-lock kept that,
# for its user only; the next lock draws the whole animal at six, so three
# characters draw half of it. Before that it did not know, and used its
# default (the long password above is past it).
[ "$(cat "$run_dir/state/tw-lock")" = 6 ] || fail "tw-lock did not keep the length of the password"
[ "$(stat -c %a "$run_dir/state/tw-lock")" = 600 ] || fail "the kept length is readable by others"
start_locker again
wait_until "tw-lock to lock again" grep -qx locked "$run_dir/again.log"
press x y z
half_drawn() { [ "$(marks again)" = "$(($(marks_total again) * 3 / 6))" ] && [ "$(marks again)" -gt 0 ]; }
wait_until "three characters to draw half of the animal" half_drawn
# Every wrong password gives a new animal, and none of them one shown before
# (by the first lock either: the ones shown are kept between locks).
[ "$(stat -c %a "$run_dir/state/tw-lock-seen")" = 600 ] || fail "the animals seen are readable by others"
refused_times() { [ "$(grep -c '^authentication failed' "$run_dir/again.log")" = "$1" ]; }
for attempt in 1 2 3 4 5 6; do
	press ctrl+u n o p e Return
	wait_until "wrong password $attempt to be refused" refused_times "$attempt"
done
shown=$(grep '^draw ' "$run_dir/again.log" "$run_dir/lock.log" | sed 's/.* animal \([0-9]*\) .*/\1/' | uniq)
[ "$(echo "$shown" | wc -l)" -ge 7 ] || fail "the wrong passwords did not change the animal"
[ -z "$(echo "$shown" | sort | uniq -d)" ] || fail "an animal was shown twice: $(echo $shown)"
press ctrl+u s e c r e t Return
expect_line again unlocked "the right password to unlock again"
wait_until "tw-lock to go" locker_gone "$locker_pid"
expect_state a "activated=1 suspended=0" "the window to come back again"

# --- A password quicker than the screens ----------------------------------------
# On screens that draw once in ten seconds, the password is typed and checked
# before tw has said the session is locked. It unlocks once tw has said so:
# asking sooner is a protocol error, which ends the locker with the session
# locked.
screens() { # <refresh in mHz>
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --refresh "$1" ||
		fail "tw refused screens that draw at $1 mHz"
}
screens 100
# A new window draws a frame, and the next is then ten seconds away.
start_client b
last_client_pid_b=$last_client_pid
expect_state b "activated=1" "a new window on the slow screens"
sleep 0.3
unlocked_before=$(grep -c 'session unlocked' "$run_dir/tw.log")
start_locker early
wait_until "tw-lock to have the keyboard" grep -qx keyboard "$run_dir/early.log"
press s e c r e t Return
unlocked_again() { [ "$(grep -c 'session unlocked' "$run_dir/tw.log")" -gt "$unlocked_before" ]; }
tries=0
until unlocked_again; do
	tries=$((tries + 1))
	[ "$tries" -le 300 ] || fail "timed out waiting for tw to unlock for a password typed early"
	sleep 0.1
done
[ "$(grep -nx 'checking' "$run_dir/early.log" | head -1 | cut -d: -f1)" -lt \
	"$(grep -nx 'locked' "$run_dir/early.log" | head -1 | cut -d: -f1)" ] ||
	fail "the screens were not slow enough to try this: $(cat "$run_dir/early.log")"
wait_until "tw-lock to go after unlocking early" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly after unlocking early"
screens 60000
kill "$last_client_pid_b"
expect_state a "activated=1 suspended=0" "the window to come back after an early password"

# --- Keys while a check is under way --------------------------------------------
# They are the next attempt, Return and all, not lost: here the password typed
# over a slow refusal unlocks as soon as that is in. Esc forgets what was typed
# meanwhile.
start_locker meanwhile
wait_until "tw-lock to lock" grep -qx locked "$run_dir/meanwhile.log"
expect_line meanwhile keyboard "tw-lock to have the keyboard"
press s l o w Return
expect_line meanwhile checking "the slow password to be checked"
press x x Escape s e c r e t Return
expect_line meanwhile unlocked "what was typed during the check to unlock"
[ "$(grep -c '^authentication failed' "$run_dir/meanwhile.log")" = 1 ] ||
	fail "not one refusal before it unlocked: $(cat "$run_dir/meanwhile.log")"
wait_until "tw-lock to go" locker_gone "$locker_pid"
expect_state a "activated=1 suspended=0" "the window to come back"

# --- A check that never answers --------------------------------------------------
# It is given up after a while (30 s; two in this test), and the next password
# is checked as usual.
export TW_LOCK_CHECK_SECONDS=2
start_locker hung
unset TW_LOCK_CHECK_SECONDS
wait_until "tw-lock to lock" grep -qx locked "$run_dir/hung.log"
expect_line hung keyboard "tw-lock to have the keyboard"
press h a n g Return
expect_line hung "check timed out" "a check with no answer to be given up"
expect_line hung "authentication failed: -1" "it to count as refused"
press s e c r e t Return
expect_line hung unlocked "the password to unlock after a check that hung"
wait_until "tw-lock to go" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly after a check that hung"
expect_state a "activated=1 suspended=0" "the window to come back"

# --- A second locker -----------------------------------------------------------
# The test client holds the lock, so tw-lock is refused; it leaves without
# unlocking what the other holds.
start_client holder --lock
expect_line holder locked "the test client to lock"
start_locker refused
expect_line refused refused "the second locker to be refused"
wait_until "the refused locker to go" locker_gone "$locker_pid"
if wait "$locker_pid"; then
	fail "a refused tw-lock reported success"
fi
last_line_matches a configure "suspended=1" || fail "a refused locker unlocked the session"
press Return
expect_line holder unlocked "the lock client to unlock"
expect_state a "activated=1 suspended=0" "the window to come back after the second unlock"
expect_keyboard a enter "the keyboard to come back to the window"

# --- A screen that goes while locked --------------------------------------------
# The one with the keyboard and the pointer. The lock goes on on the other, and
# nothing of the surface that went stays behind: under the sanitizers a leak
# fails tw-lock's exit.
start_locker unplugged
wait_until "tw-lock to lock again" grep -qx locked "$run_dir/unplugged.log"
expect_line unplugged keyboard "tw-lock to have the keyboard"
press move:100,100:2560,720
sleep 0.3
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --screen-off 1 ||
	fail "tw refused turning a screen off while locked"
keyboard_again() { [ "$(grep -c '^keyboard$' "$run_dir/unplugged.log")" -ge 2 ]; }
wait_until "the keyboard to move to the screen left" keyboard_again
press ctrl+u s e c r e t Return
expect_line unplugged unlocked "the password to unlock with one screen"
wait_until "tw-lock to go" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly after a screen went: $(cat "$run_dir/unplugged.log")"

# --- A screen that goes and is back before tw-lock has looked --------------------
# Held up while both happen (drawing a large picture, say), it hears of them
# together. The surface for the screen that came is asked for after the one of
# the screen that went is destroyed: to tw both are one output, and a second
# surface for it is an error that would end the locker.
screens 60000
start_locker returned
wait_until "tw-lock to lock" grep -qx locked "$run_dir/returned.log"
expect_line returned keyboard "tw-lock to have the keyboard"
surfaces() { [ "$(grep -c '^surface ' "$run_dir/returned.log")" -ge "$1" ]; }
wait_until "both screens to have a lock surface" surfaces 2
# Nothing that can fail the test while it is stopped: a stopped process would
# outlast the cleanup.
kill -STOP "$locker_pid"
done_both=1
for how in "--screen-off 1" "--refresh 60000"; do
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" $how || done_both=
done
kill -CONT "$locker_pid"
[ -n "$done_both" ] || fail "tw refused turning a screen off and on while locked"
wait_until "the screen that came back to have a lock surface" surfaces 3
press ctrl+u s e c r e t Return
expect_line returned unlocked "the password to unlock after a screen went and came back"
wait_until "tw-lock to go" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly: $(cat "$run_dir/returned.log")"
! grep -q 'went away without unlocking' "$run_dir/tw.log" || fail "a lock client was lost"

stop_tw
