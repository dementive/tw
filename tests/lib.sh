# Sourced by the headless tests; expects $1 = tw binary, $2 = test client.
# Tests that press keys set keys_bin to the tw-test-keys binary.
#
# Starts tw on wlroots' headless backend with the software renderer, inside a
# private XDG_RUNTIME_DIR. The tests therefore need no GPU and no seat, and
# can never touch the session they are launched from. With no host session in
# the environment, tw uses Super as its modifier.
#
# tw's PATH is $bin_dir and nothing else, so it finds none of the programs
# installed on this machine: no locker, no xwayland-satellite, no terminal.
# A test that needs one puts a stand-in there with fake_program.
#
# Nor does it see this machine's battery or power cable: it reads the power
# supplies from $run_dir/sys, which is empty unless a test fills it.

tw_bin=$1
# Absolute, because the stand-ins run it from wherever tw starts them.
client_bin=$(cd "$(dirname "$2")" && pwd)/$(basename "$2")
keys_bin=
# The socket that clients and keys go to: the test's tw, or one run inside it.
wayland_display=wayland-0
# XDG_RUNTIME_DIR must be absolute; Meson passes the binaries as ./tw.
run_dir=$(mktemp -d "$(cd "$(dirname "$tw_bin")" && pwd)/test.XXXXXX")
bin_dir=$run_dir/bin
mkdir "$bin_dir"
tw_pid=
client_pids=

# fake_program <name> <shell script>: what tw runs when it starts <name>.
# The script has no PATH to speak of: builtins and absolute paths only. What
# goes on running at its end is for exec: that has its process id.
fake_program() {
	printf '#!/bin/sh\necho $$ >>"%s"\n%s\n' "$run_dir/stand-ins" "$2" >"$bin_dir/$1"
	chmod +x "$bin_dir/$1"
}

# tw starts its programs in sessions of their own, so nothing else ends them
# with the test. A number may be another program's by now, whose
# XDG_RUNTIME_DIR is not this test's.
end_stand_ins() {
	[ -e "$run_dir/stand-ins" ] || return 0
	while read -r pid; do
		! grep -qzFx "XDG_RUNTIME_DIR=$run_dir" "/proc/$pid/environ" 2>/dev/null ||
			kill -KILL "$pid" 2>/dev/null || true
	done <"$run_dir/stand-ins"
}
cleanup() {
	for pid in $client_pids $tw_pid; do
		kill "$pid" 2>/dev/null || true
	done
	end_stand_ins # before waiting: Meson gives a test it ends one second
	wait 2>/dev/null || true
	end_stand_ins
	rm -rf "$run_dir"
}
trap cleanup EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM

fail() {
	echo "FAIL: $*" >&2
	for log in "$run_dir"/*.log; do
		[ -s "$log" ] && sed "s/^/  $(basename "$log" .log): /" "$log" >&2
	done
	exit 1
}

# wait_until <description> <command...>: poll for up to 20 seconds. Far more
# than anything takes by itself: a save that syncs to a busy disk, or a
# program starting beside 40 others, has taken over 5.
wait_until() {
	description=$1
	shift
	tries=0
	while ! "$@" >/dev/null 2>&1; do
		tries=$((tries + 1))
		[ "$tries" -le 400 ] || fail "timed out waiting for $description"
		sleep 0.05
	done
}

# start_tw [tw arguments]
start_tw() {
	env -u WAYLAND_DISPLAY -u WAYLAND_SOCKET -u DISPLAY \
		PATH="$bin_dir" \
		XDG_RUNTIME_DIR="$run_dir" \
		TW_SYS="$run_dir/sys" \
		WLR_BACKENDS=headless \
		WLR_RENDERER="${tw_renderer:-pixman}" \
		"$tw_bin" "$@" >"$run_dir/tw.log" 2>&1 &
	tw_pid=$!
	wait_until "the Wayland socket" test -S "$run_dir/wayland-0"
}

# spawn_client <name> [client mode]: output goes to $run_dir/<name>.log.
# Sets last_client_pid. See tests/client.c for the modes.
spawn_client() {
	name=$1
	shift
	# Emptied here, not by the child in its own time: what a client of the
	# same name said before must not be read as this one's.
	: >"$run_dir/$name.log"
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" \
		"$client_bin" "$@" >"$run_dir/$name.log" 2>&1 &
	last_client_pid=$!
	client_pids="$client_pids $last_client_pid"
}

# start_client <name> [client mode]: spawn_client, then wait until what it
# drew has reached tw: only then is there a window, and the next one started is
# sure to come after it.
start_client() {
	spawn_client "$@"
	wait_until "client $1 to show its surface" grep -qx 'mapped' "$run_dir/$1.log"
}

# Columns glide, and one that opens is uncovered from its left edge: what the
# mouse is over is not settled until that is done, which tw -d says.
rests() { grep -c 'at rest$' "$run_dir/tw.log" || true; }
settled_since_map() {
	awk '/ map .* workspace=/ { opened = NR } /at rest$/ { rested = NR } END { exit !(rested > opened) }' \
		"$run_dir/tw.log"
}
wait_settled() { wait_until "the columns to come to rest" settled_since_map; }
# glide <key>: presses a key that scrolls the strip, and waits for the end of it.
glide() {
	rested=$(rests)
	press "$1"
	wait_until "the strip to come to rest after $1" rests_above "$rested"
}
rests_above() { [ "$(rests)" -gt "$1" ]; }

# expect_line <name> <exact line> <description>: the client printed this line.
expect_line() {
	wait_until "$3" grep -qx "$2" "$run_dir/$1.log"
}

# press <combo...>: e.g. `press super+ctrl+l super+2`. See tests/keys.c.
press() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" "$keys_bin" "$@" ||
		fail "could not press: $*"
}

# The mouse, through the same tool. Positions are in pixels of the screen
# area: one 1280x720 headless output, unless a test starts tw with more and
# sets screen_size.
screen_size=1280,720
pointer_to() { press "move:$1,$2:$screen_size"; }  # <x> <y>
pointer_by() { press "rel:$1,$2"; }                 # <dx> <dy>
click() { press click; }

# The checks below look at a client's most recent line of one kind, because
# what matters is the state it is in now, not one it passed through.
last_line_matches() { # <name> <line prefix> <regex>
	grep "^$2" "$run_dir/$1.log" | tail -n 1 | grep -Eq "$3"
}

# A client reads its events in the order tw sent them: once a later event has
# arrived, everything tw sent that client before it has too, so what a window
# was told between two points is checked without sleeping.
lines() { wc -l <"$run_dir/$1.log"; }                 # <name>: the point its log has reached
since() { tail -n +"$(($2 + 1))" "$run_dir/$1.log"; } # <name> <point>: what followed it

# expect_state <name> <regex> <description>: the latest window state.
expect_state() {
	wait_until "$3" last_line_matches "$1" configure "$2"
}

# expect_keyboard <name> <enter|leave> <description>: the latest focus event.
expect_keyboard() {
	wait_until "$3" last_line_matches "$1" keyboard "keyboard $2"
}

# Size from a client's latest window state, as <width>x<height>.
current_size() {
	grep '^configure' "$run_dir/$1.log" | tail -n 1 | sed 's/^configure \([0-9x]*\) .*/\1/'
}

# What is on the screen, for tests that set capture_bin to tw-test-capture.
screen=HEADLESS-1 # the one that is looked at
# pixel <x> <y> <rrggbb> <what>: what the screen shows there, looked at again
# until it does: a picture may be of the frame before. A blended colour may be
# rounded either way.
grab() { # <x> <y>: sets got
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$capture_bin" screen "$screen" \
		"$1" "$2" >"$run_dir/pixel.log" 2>&1 &
	pixel_pid=$!
	wait_until "a picture of the screen" grep -q '^frame ' "$run_dir/pixel.log"
	got=$(sed -n 's/^frame [0-9x]* //p' "$run_dir/pixel.log" | head -n 1)
	kill "$pixel_pid" 2>/dev/null || true
	wait "$pixel_pid" 2>/dev/null || true
}
near() { # <rrggbb> <rrggbb>
	# A frame that failed says no colour, which would count as black.
	[ -n "$1" ] || return 1
	for bits in 16 8 0; do
		off=$(((0x$1 >> bits & 255) - (0x$2 >> bits & 255)))
		[ "${off#-}" -le 2 ] || return 1
	done
}
pixel() {
	looks=0
	grab "$1" "$2"
	while ! near "$got" "$3"; do
		looks=$((looks + 1))
		[ "$looks" -le 200 ] || fail "$4: $got at $1,$2, not $3"
		sleep 0.05
		grab "$1" "$2"
	done
}
coloured() { # <name> <rrggbb> [client mode]
	TW_TEST_COLOR=$2
	export TW_TEST_COLOR
	name=$1
	shift 2
	start_client "$name" "$@"
	unset TW_TEST_COLOR
}

# Disconnect every client, then ask tw to exit and require a clean exit.
stop_tw() {
	for pid in $client_pids; do
		kill "$pid" 2>/dev/null || true
	done
	client_pids=
	kill -TERM "$tw_pid"
	wait "$tw_pid" || fail "tw exited with status $?"
	tw_pid=
	if grep -q 'Sanitizer\|runtime error' "$run_dir/tw.log"; then
		fail "sanitizer report"
	fi
	if grep -q 'without a keymap$' "$run_dir"/*.log; then
		fail "a window got the keyboard before it had a keymap"
	fi
}

skip() {
	echo "skipped: $*"
	exit 77
}

# gpu_find: $node becomes a graphics card tw can draw with; without one the
# test is skipped.
gpu_find() {
	node=
	for candidate in /dev/dri/renderD*; do
		[ -r "$candidate" ] && [ -w "$candidate" ] || continue
		driver=$(basename "$(readlink -f "/sys/class/drm/${candidate##*/}/device/driver" 2>/dev/null)")
		if [ "$driver" = nvidia ]; then
			# Its libraries and its kernel module must be of one version, which
			# they are not between an update and the reboot after it.
			module=$(sed -n '1s/.*  *\([0-9][0-9]*\.[0-9][0-9.]*\) .*/\1/p' /proc/driver/nvidia/version 2>/dev/null)
			set -- /usr/lib/libEGL_nvidia.so.*.*
			[ -n "$module" ] && [ -e "/usr/lib/libEGL_nvidia.so.$module" ] || {
				echo "the NVIDIA libraries (${1##*.so.}) are not of the module's version ($module)"
				continue
			}
		fi
		node=$candidate
		break
	done
	[ -n "$node" ] || skip "no graphics card to draw with"
	export WLR_RENDER_DRM_DEVICE="$node"
}
