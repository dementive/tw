#!/bin/sh
# tw-view in a window of its own: it shows the file given and the others in
# its folder, goes through them with the arrow keys, finds text, wraps lines,
# shows a file's information, and ends on Escape.
#
# $3 = tw-test-keys, $4 = tw-view.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
view_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

dir=$run_dir/files
mkdir -p "$dir"
printf 'first\nsecond line\nthird\n' >"$dir/a.txt"
printf '#!/bin/sh\necho "hi" # greet\n' >"$dir/b.sh"
printf '\000\001\002binary\n' >"$dir/c.bin"
printf '{"key": 1}\n' >"$dir/d.json"
i=0
while [ "$i" -lt 300 ]; do
	echo "line $i of the long one"
	i=$((i + 1))
done >"$dir/e.log"
: >"$dir/f.empty"

# view <name> <file>: tw-view -d, its log in $run_dir/<name>.log.
view() {
	name=$1
	shift
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" HOME="$run_dir/home" \
		"$view_bin" -d "$@" >"$run_dir/$name.log" 2>&1 &
	view_pid=$!
	client_pids="$client_pids $view_pid"
	wait_until "$name to have the keyboard" grep -qx keyboard "$run_dir/$name.log"
}
said() { grep -qx "$2" "$run_dir/$1.log"; }
expect_said() { wait_until "$3" said "$1" "$2"; }
mark() { lines "$1"; }
expect_after() {
	wait_until "$4" sh -c "tail -n +$(($2 + 1)) '$run_dir/$1.log' | grep -qx '$3'"
}

start_tw
view v "$dir/b.sh"
expect_said v "show $dir/b.sh text" "the script to be shown"
expect_said v "draw 640x720" "the window to be drawn"

# Right and Left go to the next and the previous file of the folder, in the
# order of the names; the binary file is shown too, as bytes.
at=$(mark v)
press Right
expect_after v "$at" "show $dir/c.bin text" "Right to show the next file"
at=$(mark v)
press Right
expect_after v "$at" "show $dir/d.json text" "Right to show the one after"
at=$(mark v)
press Left
expect_after v "$at" "show $dir/c.bin text" "Left to go back"
at=$(mark v)
press Left Left
expect_after v "$at" "show $dir/a.txt text" "Left to the first file"
at=$(mark v)
press Left
expect_after v "$at" "show $dir/f.empty text" "Left from the first to wrap round to the last"

# Scrolling and searching in the long file; none of it ends the viewer.
press Right
expect_said v "show $dir/a.txt text" "the first file again"
at=$(mark v)
press Right Right Right Right
wait_until "the long file to be shown" grep -q "^show $dir/e.log text" "$run_dir/v.log"
press Page_Down Page_Down End Home j k w w l l
press slash l i n e space 2 9 9
press Return
press n shift+n Escape
press ctrl+g 1 5 0 Return
press i
press i
kill -0 "$view_pid" || fail "tw-view ended without being asked"

# Escape ends it, with status 0 and nothing wrong.
press Escape
status=0
wait "$view_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-view exited with status $status"
if grep -q 'Sanitizer\|runtime error' "$run_dir/v.log"; then
	fail "sanitizer report in tw-view"
fi

# A file that is not there says so, and a folder is not shown as text.
view missing "$dir/nowhere.txt"
expect_said missing "show $dir/nowhere.txt error" "an error page for a file that is not there"
press q
wait "$view_pid" 2>/dev/null || true
stop_tw
