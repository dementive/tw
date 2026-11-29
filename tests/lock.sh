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
[ "$pw" = "secret" ]
EOF
chmod +x "$check"
printf 'auth required pam_exec.so expose_authtok quiet %s\n' "$check" >"$pam_dir/login"

start_locker() { # <log name>: the lock screen, saying what it does to
	# $run_dir/<name>.log; sets locker_pid.
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 \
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

# Return with nothing typed checks nothing: no PAM, no attempt.
press Return
sleep 0.2
if grep -q '^checking' "$run_dir/lock.log"; then
	fail "an empty password was checked"
fi

# A wrong password is refused, and the session stays locked.
press n o p e Return
wait_until "the wrong password to be refused" \
	grep -q '^authentication failed: ' "$run_dir/lock.log"
last_line_matches a configure "suspended=1" || fail "a wrong password unlocked the session"
grep -q '^unlocked' "$run_dir/lock.log" && fail "a wrong password unlocked"

# The right one unlocks, and the window behind comes back.
press s e c r e t Return
expect_line lock unlocked "the right password to unlock"
wait_until "tw to unlock the session" grep -q 'session unlocked' "$run_dir/tw.log"
expect_state a "activated=1 suspended=0" "the window to come back"
expect_keyboard a enter "the keyboard to come back to the window"
wait_until "tw-lock to go" locker_gone "$locker_pid"
wait "$locker_pid" || fail "tw-lock did not exit cleanly after unlocking"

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

stop_tw
