#!/bin/sh
# What a compositor that has run for weeks must not have done: windows, dialogs
# and layer surfaces come and go a hundred times, and tw has no more
# descriptors open afterwards than before, and (where the allocator is not a
# sanitizer's, which keeps what is freed for a long while) no more memory
# held. The first rounds are not counted: caches fill and then stop growing.
#   $3  "memory" to check the memory too, anything else to check descriptors only
set -eu
. "$(dirname "$0")/lib.sh"
check_memory=${3:-}

warm_up=20
rounds=100
# Of memory held by tw, what a round may leave behind, in kB, in all.
allowed_kb=256

open_descriptors() { ls "/proc/$tw_pid/fd" | wc -l; }
held_kb() { awk '/^RssAnon:/ { print $2 }' "/proc/$tw_pid/status"; }

# round: a window, a dialog and a notification-like layer surface come and go.
round() {
	spawn_client one
	pid_one=$last_client_pid
	spawn_client two --fixed
	pid_two=$last_client_pid
	spawn_client three --notification
	pid_three=$last_client_pid
	wait_until "the windows to be shown" sh -c \
		"grep -qx mapped '$run_dir/one.log' && grep -qx mapped '$run_dir/two.log'"
	kill "$pid_one" "$pid_two" "$pid_three" 2>/dev/null || true
	wait "$pid_one" "$pid_two" "$pid_three" 2>/dev/null || true
}

start_tw
i=0
while [ "$i" -lt "$warm_up" ]; do
	round
	i=$((i + 1))
done
# What tw does for the last of them is done before it is looked at: a client
# that is mapped has had everything before it handled.
start_client settle
kill "$last_client_pid" 2>/dev/null || true
wait "$last_client_pid" 2>/dev/null || true
sleep 0.5
fds_before=$(open_descriptors)
kb_before=$(held_kb)

i=0
while [ "$i" -lt "$rounds" ]; do
	round
	i=$((i + 1))
done
start_client settle
kill "$last_client_pid" 2>/dev/null || true
wait "$last_client_pid" 2>/dev/null || true
sleep 0.5
fds_after=$(open_descriptors)
kb_after=$(held_kb)

echo "descriptors: $fds_before before, $fds_after after $rounds rounds"
echo "held by tw: $kb_before kB before, $kb_after kB after (at most $allowed_kb kB more allowed${check_memory:+, checked})"
[ "$fds_after" -le "$fds_before" ] || fail "tw has $((fds_after - fds_before)) more descriptors open after $rounds rounds"
if [ "$check_memory" = memory ]; then
	[ "$((kb_after - kb_before))" -le "$allowed_kb" ] ||
		fail "tw holds $((kb_after - kb_before)) kB more after $rounds rounds of windows coming and going"
fi
stop_tw
echo "ok: $rounds rounds of windows coming and going leave no descriptor and no memory behind"
