#!/bin/sh
# HDR on a monitor that can show it (src/hdr.c): asked for with the software
# renderer, which cannot, and refused; then, where there is a graphics card
# with Vulkan, turned on and off under the windows, with the colours that reach
# the screen, a second monitor that stays as it was, the screen off and on, and
# a program that asks for everything, wrongly too. wlroots' headless monitors
# say they take HDR (a patch of tw's). What it cannot show: a real monitor
# taking the signal.
#
# $4 = tw-test-capture, $5 = tw-test-hdr; $6 = tw-clip and $7 = record-test,
# where tw-clip is built.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$4
hdr_bin=$5
clip_bin=${6:-}
look_bin=${7:-}

hdr() { XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" "$hdr_bin" "$@"; }
hdr_window() { # <name> <pq|sdr> <level>
	name=$1
	shift
	: >"$run_dir/$name.log"
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" \
		"$hdr_bin" window "$@" >"$run_dir/$name.log" 2>&1 &
	client_pids="$client_pids $!"
	last_client_pid=$!
	wait_until "the window $name" grep -qx mapped "$run_dir/$name.log"
}
# shows <screen> <x> <y> <pixel>: until that is what a new recording gets.
shows() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" \
		"$capture_bin" screen "$1" "$2" "$3" >"$run_dir/screen.log" 2>&1 &
	shows_pid=$!
	wait_until "$4 at $2,$3 on $1" grep -q "$4\$" "$run_dir/screen.log"
	kill "$shows_pid"
	wait "$shows_pid" 2>/dev/null || true
}
said() { grep -c "$1" "$run_dir/tw.log" || true; }
said_more() { [ "$(said "$1")" -gt "$2" ]; }
# toggle <what tw says>: presses the keys and waits for that line.
toggle() {
	before=$(said "$1")
	press super+shift+h
	wait_until "tw to say \"$1\"" said_more "$1" "$before"
}

# --- No graphics card -----------------------------------------------------------

start_tw -d -b 0
start_client one
[ "$(hdr info)" = "no color management" ] || fail "colours are offered without HDR"
toggle "could not start the Vulkan renderer"
[ "$(hdr info)" = "no color management" ] || fail "colours are offered after HDR was refused"
shows HEADLESS-1 100 100 336699
stop_tw

# --- With one --------------------------------------------------------------------

only_refused() {
	echo "ok: HDR is refused without a graphics card (not tried with one: $*)"
	exit 0
}
skip() { only_refused "$*"; }
gpu_find
# The drivers keep what they like until the end: not tw's leaks to find.
export ASAN_OPTIONS="${ASAN_OPTIONS:-}:detect_leaks=0"
# HEADLESS-2 is on the left and has the focus (see outputs.sh).
export WLR_HEADLESS_OUTPUTS=2
screen_size=2560,720
tw_renderer=gles2
# What the left one says of itself: 400 cd/m2 at most, 254 all over.
mkdir -p "$run_dir/sys/class/drm/card0-HEADLESS-2"
{
	base64 -d <<-END
		AP///////wBSdAEAAAAAAAEiAQS1PCJ4BgAAAAAAAAAAAAAAAAABAQEBAQEBAQEBAQEBAQEBAR0A
		clHQHiBuKFUAAAAAAAAeAAAA/ABUVyBURVNUCiAgICAgAAAAEAAAAAAAAAAAAAAAAAAAAAAAEAAA
		AAAAAAAAAAAAAAAAAawCAw8A4wXAAOYGBQFgSwAA
	END
	head -c 111 /dev/zero
	printf '\247'
} >"$run_dir/sys/class/drm/card0-HEADLESS-2/edid"
export TW_SYS="$run_dir/sys"
start_tw -d -b 0
start_client one
shows HEADLESS-2 100 100 336699

press super+shift+h
wait_until "HDR on, or refused" grep -q "HDR on\|could not start the Vulkan" "$run_dir/tw.log"
grep -q "HDR on" "$run_dir/tw.log" || only_refused "no Vulkan on $node"

# The window did not draw again: its picture went over to the new renderer.
# 336699 in PQ and BT.2020, with white at 203 cd/m2: 343,389,471 of 1023.
blue="deep 34[234],3[89][8901],47[012]"
shows HEADLESS-2 100 100 "$blue"
# The other monitor is drawn as before.
shows HEADLESS-1 100 100 " 000000"

info=$(hdr info HEADLESS-2)
echo "$info" | grep -q "screen tf=11 primaries=6 white=203 target=400 cll=400 fall=253" || fail "the screen is described as: $info"
hdr info HEADLESS-1 | grep -q "screen tf=2 " || fail "the other screen is described as HDR"
hdr abuse >"$run_dir/abuse.log" 2>&1 || fail "a program ended the session"
grep -qx "abuse done" "$run_dir/abuse.log" || fail "not everything was asked for"
grep -qx "odd-but-right: fine" "$run_dir/abuse.log" || fail "what is allowed was refused"
[ "$(grep -c ': fine$' "$run_dir/abuse.log")" = 1 ] || fail "what is not allowed was taken"

# A video of the screen is an ordinary one with the windows' own colours, and
# ends as the screen leaves HDR and as it enters it. Only the card can do that,
# if it has the memory to spare; else it is refused, or ends early.
video=
record() { # <description>
	began=$(grep -c '^first picture$' "$run_dir/clip.log" || true)
	env -u XDG_CONFIG_HOME HOME="$run_dir/home" XDG_RUNTIME_DIR="$run_dir" \
		WAYLAND_DISPLAY="$wayland_display" PATH="$bin_dir" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/no-bus" \
		ASAN_OPTIONS="${ASAN_OPTIONS:-}:protect_shadow_gap=0" \
		"$clip_bin" -d screen >"$run_dir/video.txt" 2>>"$run_dir/clip.log" &
	clip_pid=$!
	client_pids="$client_pids $clip_pid"
	wait_until "$1 to begin, or be refused" recording_or_not
}
recording_or_not() {
	! kill -0 "$clip_pid" || [ "$(grep -c '^first picture$' "$run_dir/clip.log")" -gt "$began" ]
}
# recorded <HDR on|HDR off>: it ends by itself as tw says that.
recorded() {
	if ! kill -0 "$clip_pid" 2>/dev/null; then
		grep -q 'HDR takes an NVIDIA card\|no H.264' "$run_dir/clip.log" || fail "nothing was recorded"
		toggle "$1"
		video=", a video of it refused"
		return
	fi
	sleep 1
	toggle "$1"
	wait "$clip_pid" || fail "tw-clip exited with status $?"
	grep -q "^ended: The screen's colours changed" "$run_dir/clip.log" || fail "the recording went on"
	"$look_bin" look "$(cat "$run_dir/video.txt")" 500:100,100=336699 20000:100,100=336699 \
		>"$run_dir/look.log" || fail "the video has other colours than the window"
	video=${video:-, and in a video of it}
}
if [ -n "$look_bin" ]; then
	mkdir "$run_dir/home"
	: >"$run_dir/clip.log"
	record "a recording in HDR"
	recorded "HDR off"
	record "a recording that HDR ends"
	recorded "HDR on"
fi

# A picture in HDR reaches the screen as it is; white that is not HDR is at
# 203 cd/m2.
hdr_window game pq 700
wait_until "the game to hear of HDR" grep -q "prefers tf=11 " "$run_dir/game.log"
shows HEADLESS-2 640 360 "deep 700,700,700"
kill "$last_client_pid"
hdr_window white sdr 1023
shows HEADLESS-2 640 360 "deep 594,594,594"

# Off and on again under it.
toggle "HDR off"
wait_until "the window to hear that HDR is off" last_line_matches white prefers "tf=2 "
shows HEADLESS-2 640 360 ffffff
[ "$(hdr info)" = "no color management" ] || fail "colours are offered after HDR"
toggle "HDR on"
shows HEADLESS-2 640 360 "deep 594,594,594"

# Something over it all, on top as HDR goes and comes.
kill "$last_client_pid"
start_client note --notification
shows HEADLESS-2 1100 40 "$blue"
toggle "HDR off"
shows HEADLESS-2 1100 40 336699
shows HEADLESS-2 100 100 336699
toggle "HDR on"
shows HEADLESS-2 1100 40 "$blue"

# The screen off and on: still in HDR.
press super+shift+p
expect_state one "suspended=1" "the screen to go off"
press a
expect_state one "suspended=0" "the screen to come on"
shows HEADLESS-2 100 100 "$blue"

# Locked: the lock screen in the same colours, and the keys do nothing.
spawn_client locker --lock
expect_line locker locked "the session to lock"
shows HEADLESS-2 100 100 "$blue"
before=$(said "HDR off")
press super+shift+h
press Return
expect_line locker unlocked "the lock client to unlock"
[ "$(said "HDR off")" = "$before" ] || fail "HDR was turned off while locked"

# The monitor taken out of use, the last in HDR: the usual renderer is back.
usual=$(said "the usual renderer again")
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" "$client_bin" --screen-off 1 ||
	fail "tw refused to turn the monitor off"
wait_until "the usual renderer" said_more "the usual renderer again" "$usual"
shows HEADLESS-1 100 100 336699
stop_tw
echo "ok: HDR on and off with $node$video"
