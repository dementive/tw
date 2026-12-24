#!/bin/sh
# tw drawing with the graphics card, as on a real screen: the GLES renderer on
# a render node, with what an update of Mesa, libglvnd or the NVIDIA driver
# replaces. The other tests use the software renderer and load none of it.
# Skipped where there is no card to draw with. What it cannot show: anything
# of the kernel's or of a screen.
#
# $3 = tw-test-capture; $4 = tw-clip and $5 = record-test, where tw-clip is
# built.
set -eu
. "$(dirname "$0")/lib.sh"
capture_bin=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")
clip_bin=${4:-}
look_bin=${5:-}

gpu_find

# The drivers keep what they like until the end: not tw's leaks to find.
# NVIDIA's Vulkan does not start with the hole a sanitizer keeps in the memory.
export ASAN_OPTIONS="${ASAN_OPTIONS:-}:detect_leaks=0:protect_shadow_gap=0"
tw_renderer=gles2
start_tw -d

start_client one
size=$(current_size one)
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 \
	"$capture_bin" record >"$run_dir/rec.log" 2>&1 &
capture_pid=$!
client_pids="$client_pids $capture_pid"
expect_line rec "frame $size 336699" "a frame of the window, drawn by $node"
kill -0 "$tw_pid" 2>/dev/null || fail "tw ended"
kill "$capture_pid"

# A video of the screen, whose pictures stay on the card where it can encode
# them. Where it cannot, or has no memory left for it, the processor does it:
# that it falls back is no failure, and the last line says which it was.
by=
if [ -n "$look_bin" ]; then
	mkdir "$run_dir/home"
	env -u XDG_CONFIG_HOME HOME="$run_dir/home" XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 \
		PATH="$bin_dir" TW_SYS="$run_dir/sys" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/no-bus" \
		"$clip_bin" -d screen >"$run_dir/video.txt" 2>"$run_dir/clip.log" &
	clip_pid=$!
	client_pids="$client_pids $clip_pid"
	ready() { grep -q '^first picture$\|has no H.264' "$run_dir/clip.log"; }
	wait_until "the recording to begin" ready
	if grep -q '^first picture$' "$run_dir/clip.log"; then
		sleep 1
		TW_TEST_COLOR=20c020 start_client two
		sleep 1.5
		kill "$clip_pid"
		wait "$clip_pid" || fail "tw-clip exited with status $?"
		"$look_bin" look "$(cat "$run_dir/video.txt")" 500:100,100=336699 20000:100,100=336699 \
			20000:900,100=20c020 >"$run_dir/look.log" || fail "the video is not of the screen"
		by=", and a video of it$(sed -n 's/^[0-9x]* by/ made by/p' "$run_dir/clip.log")"
	fi
fi

echo "ok: tw draws a window with $node$by"
