#!/bin/sh
# tw drawing with the graphics card, as on a real screen: the GLES renderer on
# a render node, with what an update of Mesa, libglvnd or the NVIDIA driver
# replaces. The other tests use the software renderer and load none of it.
# Skipped where there is no card to draw with. What it cannot show: anything
# of the kernel's or of a screen.
#
# $3 = tw-test-capture.
set -eu
. "$(dirname "$0")/lib.sh"
capture_bin=$(cd "$(dirname "$3")" && pwd)/$(basename "$3")

skip() {
	echo "skipped: $*"
	exit 77
}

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

# The drivers keep what they like until the end: not tw's leaks to find.
export ASAN_OPTIONS="${ASAN_OPTIONS:-}:detect_leaks=0"
export WLR_RENDER_DRM_DEVICE="$node"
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

echo "ok: tw draws a window with $node"
