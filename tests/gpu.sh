#!/bin/sh
# tw-gpu, its root helper and the GPU choice in tw-session, run against a
# made-up machine: directories standing in for /sys, /dev, /proc and /run,
# and stand-ins for systemctl and modprobe that load and unload a pretend
# driver and take a pretend GPU off its bus. Nothing here touches a real GPU
# or driver, or needs root. What it cannot show is that the real driver
# unloads, that the real GPU leaves the bus, powers down and comes back, or
# that a program draws with it afterwards.
# $1 = the data/ directory of the source tree.
set -eu
tmp=$(mktemp -d "$PWD/gpu-test.XXXXXX")
# The scripts are run from a copy of their own, so that what this test looks
# for and stops by its command line is this test's, and never that of the
# same test run from another build directory at the same time.
data=$tmp/data
mkdir "$data"
cp "$1/tw-gpu" "$1/tw-gpu-root" "$1/tw-session" "$1/tw-check" "$1/tw-a11y.conf" "$data"
kernel_pid=
cleanup() {
	pkill -f "$data/tw-gpu (settle|retry|try)" 2>/dev/null || true
	[ -z "$kernel_pid" ] || kill "$kernel_pid" 2>/dev/null || true
	rm -rf "$tmp"
}
trap cleanup EXIT
sys=$tmp/sys
dev=$tmp/dev
proc=$tmp/proc
run=$tmp/run         # stands in for /run: where the root helper leaves its note
bin=$tmp/bin         # stand-ins for tw-gpu: systemctl
rootbin=$tmp/rootbin # stand-ins for tw-gpu-root: systemctl, modprobe
log=$tmp/log
mkdir -p "$bin" "$rootbin" "$run" "$tmp/user" "$tmp/home"
# The driver is on the disk for the running kernel, unless a test says a
# kernel update has taken it away (and the kernel's own modules with it), or
# that it was never installed. $modules stands in for /usr/lib/modules.
modules=$tmp/modules
mkdir -p "$modules/$(uname -r)/kernel"
for dir in "$bin" "$rootbin"; do
	printf '#!/bin/sh\n[ ! -e "%s/no-modules" ]\n' "$tmp" >"$dir/modinfo"
	chmod +x "$dir/modinfo"
done
: >"$log"

fail() {
	echo "FAIL: $*" >&2
	sed 's/^/  log: /' "$log" >&2
	[ -e "$tmp/report" ] && sed 's/^/  report: /' "$tmp/report" >&2
	exit 1
}
wait_until() { # <description> <command...>: poll for up to 20 seconds
	description=$1
	shift
	tries=0
	while ! "$@" >/dev/null 2>&1; do
		tries=$((tries + 1))
		[ "$tries" -le 400 ] || fail "timed out waiting for $description"
		sleep 0.05
	done
}
calls() { grep -c "$1" "$log" || true; } # log lines matching
last_report() { tail -n 1 "$tmp/report"; }
expect_report() { # <description> <regex>
	last_report | grep -Eq "$2" || fail "$1: $(last_report)"
}

# --- The made-up machine ------------------------------------------------------
# A laptop: an Intel GPU with the built-in panel, and behind a port of its
# own an NVIDIA GPU with an HDMI output and a sound function.
devices=$sys/devices/pci0000:00
intel=$devices/0000:00:02.0
port=$devices/0000:00:01.0
nvidia=$port/0000:01:00.0
bus=$sys/bus/pci/devices
flag=$run/tw-gpu-off

on_bus() { [ -e "$bus/0000:01:00.0" ]; }
loaded() { [ -d "$sys/module/nvidia" ]; }
off() { ! on_bus && [ -e "$flag" ]; } # switched off, as the root helper leaves it
# Nothing of tw-gpu is waiting to switch off any more. Asked twice: a
# process in the middle of starting another program has no command line for
# a moment, and one of tw-gpu's can be the only one left at that moment.
settled() {
	! pgrep -f "$data/tw-gpu (settle|retry|try)" >/dev/null && sleep 0.1 &&
		! pgrep -f "$data/tw-gpu (settle|retry|try)" >/dev/null
}

machine() { # the laptop as it boots: everything on the bus, driver loaded
	rm -rf "$sys" "$dev" "$proc" "$flag" "$tmp/unplugged"
	mkdir -p "$sys/class/drm" "$sys/module" "$dev/dri" "$bus" "$proc" \
		"$sys/bus/pci/drivers/i915" "$sys/bus/pci/drivers/nvidia" \
		"$intel/drm/card1" "$intel/drm/renderD128" "$sys/class/drm/card1-eDP-1" \
		"$nvidia/power" "$port/0000:01:00.1/power"
	echo 0x8086 >"$intel/vendor"
	echo 0x030000 >"$intel/class"
	echo 1 >"$intel/boot_vga"
	ln -s ../../../bus/pci/drivers/i915 "$intel/driver"
	ln -s "$intel" "$intel/drm/card1/device"
	ln -s "$intel/drm/card1" "$sys/class/drm/card1"
	echo connected >"$sys/class/drm/card1-eDP-1/status"
	: >"$dev/dri/card1"
	: >"$dev/dri/renderD128"
	echo 0x8086 >"$port/vendor"
	echo 0x060400 >"$port/class"
	echo D0 >"$port/power_state"
	: >"$port/rescan"
	: >"$sys/bus/pci/rescan"
	echo 0x10de >"$nvidia/vendor"
	echo 0x030000 >"$nvidia/class"
	echo 0 >"$nvidia/boot_vga"
	echo D0 >"$nvidia/power_state"
	echo 0x10de >"$port/0000:01:00.1/vendor" # the sound function: not a GPU
	echo 0x040300 >"$port/0000:01:00.1/class"
	echo on >"$port/0000:01:00.1/power/control" # kept awake, as the kernel starts it
	ln -s "$intel" "$bus/0000:00:02.0"
	ln -s "$port" "$bus/0000:00:01.0"
	ln -s "$nvidia" "$bus/0000:01:00.0"
	ln -s "$port/0000:01:00.1" "$bus/0000:01:00.1"
	"$bin/driver" load
}

# driver load|unload: what the real driver does to /sys and /dev.
cat >"$bin/driver" <<EOF
#!/bin/sh
case \$1 in
load)
	[ -d "$nvidia" ] || exit 1 # no such GPU on the bus: the driver refuses
	mkdir -p "$sys/module/nvidia" "$sys/module/nvidia_modeset" "$sys/module/nvidia_drm" \\
		"$nvidia/drm/card0" "$nvidia/drm/renderD129" "$sys/class/drm/card0-HDMI-A-1"
	echo 2 >"$sys/module/nvidia/refcnt"
	echo 1 >"$sys/module/nvidia_modeset/refcnt"
	echo 0 >"$sys/module/nvidia_drm/refcnt"
	ln -sfn ../../../../bus/pci/drivers/nvidia "$nvidia/driver"
	ln -sfn "$nvidia" "$nvidia/drm/card0/device"
	ln -sfn "$nvidia/drm/card0" "$sys/class/drm/card0"
	[ -e "$tmp/hdmi" ] && status=connected || status=disconnected
	echo \$status >"$sys/class/drm/card0-HDMI-A-1/status"
	: >"$dev/dri/card0"
	: >"$dev/dri/renderD129"
	echo suspended >"$nvidia/power/runtime_status"
	;;
unload)
	rm -rf "$sys"/module/nvidia* "$nvidia/drm" "$nvidia/driver" "$sys/class/drm/card0" \\
		"$sys/class/drm/card0-HDMI-A-1" "$dev/dri/card0" "$dev/dri/renderD129"
	;;
esac
EOF
# pci remove|rescan: what the kernel does when the GPU is taken off the bus,
# and when the port above it is scanned again.
cat >"$bin/pci" <<EOF
#!/bin/sh
case \$1 in
remove)
	rm -f "$bus/0000:01:00.0"
	mv "$nvidia" "$tmp/unplugged"
	echo D3cold >"$port/power_state"
	;;
rescan)
	[ ! -d "$tmp/unplugged" ] || mv "$tmp/unplugged" "$nvidia"
	rm -f "$nvidia/remove"
	ln -sfn "$nvidia" "$bus/0000:01:00.0"
	echo D0 >"$port/power_state"
	;;
esac
EOF
# What tw-gpu reaches the root helper through; this does the helper's work,
# one unit at a time, as systemd does with two starts of the same unit.
cat >"$bin/systemctl" <<EOF
#!/bin/sh
echo "systemctl \$*" >>"$log"
exec 7>"$tmp/systemctl.lock"
flock 7
case "\$*" in
"start tw-gpu@on.service")
	if [ -e "$tmp/on-fails" ]; then
		echo "Failed to start tw-gpu@on.service: Access denied" >&2
		exit 1
	fi
	if [ -e "$flag" ]; then
		"$bin/pci" rescan
		rm "$flag"
	fi
	"$bin/driver" load
	;;
"start tw-gpu@off.service")
	if [ -e "$tmp/off-fails" ]; then
		echo "Failed to start tw-gpu@off.service: Access denied" >&2
		exit 1
	fi
	if [ ! -e "$tmp/held" ] && [ -e "$bus/0000:01:00.0" ]; then
		"$bin/driver" unload
		echo "$port" >"$flag"
		"$bin/pci" remove
	fi
	;;
esac
EOF
# A program that says what it was started with.
cat >"$bin/report" <<EOF
#!/bin/sh
echo "offload=\${__NV_PRIME_RENDER_OFFLOAD-} vulkan=\${__VK_LAYER_NV_optimus-}" \\
	"glx=\${__GLX_VENDOR_LIBRARY_NAME-} egl=\${__EGL_VENDOR_LIBRARY_FILENAMES-}" \\
	"icd=\${VK_LOADER_DRIVERS_DISABLE-} driver=\$([ -d "$sys/module/nvidia" ] && echo loaded || echo absent)" \\
	"args=\$*" >>"$tmp/report"
EOF
chmod +x "$bin/driver" "$bin/pci" "$bin/systemctl" "$bin/report"

# Something that was not started with tw-gpu has the GPU open, as btop does,
# or the login screen for a few seconds after login; and it lets go again.
hold() {
	: >"$tmp/held"
	echo 13 >"$sys/module/nvidia/refcnt"
}
release() {
	rm -f "$tmp/held"
	echo 2 >"$sys/module/nvidia/refcnt"
}

# tw-gpu as a program in the session would run it: the session's two
# variables that keep programs on the Intel GPU are set. The launcher's
# variables are not, even if this test was started from a launched program.
gpu() {
	env -u DESKTOP_ENTRY_ID -u FUZZEL_DESKTOP_FILE_ID -u DESKTOP_ENTRY_PATH -u XDG_CURRENT_DESKTOP \
		PATH="$bin:$PATH" TW_SYS="$sys" TW_DEV="$dev" TW_RUN="$run" TW_MODULES="$modules" HOME="$tmp/home" \
		XDG_RUNTIME_DIR="$tmp/user" XDG_DATA_DIRS="$tmp/share" \
		WLR_DRM_DEVICES=/dev/dri/card1 TW_GPU_PAUSE=0.2 \
		__EGL_VENDOR_LIBRARY_FILENAMES=/mesa.json VK_LOADER_DRIVERS_DISABLE='*nvidia*' \
		"$@"
}
on_nvidia='offload=1 vulkan=NVIDIA_only glx=nvidia egl= icd= driver=loaded'
on_intel='offload= vulkan= glx= egl=/mesa.json icd=[*]nvidia[*]' # a regular expression

# --- tw-gpu: status and off ---------------------------------------------------
machine
[ "$(gpu "$data/tw-gpu" status)" = "NVIDIA GPU 0000:01:00.0: on, asleep" ] ||
	fail "status with the driver loaded: $(gpu "$data/tw-gpu" status)"
[ "$(gpu "$data/tw-gpu")" = "NVIDIA GPU 0000:01:00.0: on, asleep" ] ||
	fail "tw-gpu with no argument does not say the status: $(gpu "$data/tw-gpu" 2>&1)"
gpu "$data/tw-gpu" off || fail "off failed on an idle GPU"
off || fail "off left the GPU on the bus"
loaded && fail "off left the driver loaded"
[ "$(calls 'start tw-gpu@off')" = 1 ] || fail "off did not start the unit once"
[ "$(gpu "$data/tw-gpu" status)" = "NVIDIA GPU: off, powered down" ] ||
	fail "status with the GPU off: $(gpu "$data/tw-gpu" status)"
echo D0 >"$port/power_state"
gpu "$data/tw-gpu" status | grep -q 'off, but its slot is still powered (D0)' ||
	fail "status does not say that the GPU failed to power down"
gpu "$data/tw-gpu" off || fail "off failed with the GPU already off"
[ "$(calls 'start tw-gpu@off')" = 1 ] || fail "off did something with the GPU already off"
# On the bus with no driver: neither on nor off.
"$bin/pci" rescan
rm "$flag"
gpu "$data/tw-gpu" status | grep -q 'on the bus without its driver (D0)' ||
	fail "status of a GPU without its driver: $(gpu "$data/tw-gpu" status)"
gpu "$data/tw-gpu" off || fail "off failed on a GPU without its driver"
off || fail "off left a GPU without its driver on the bus"

# --- run: on for the program, off after it ------------------------------------
before=$(calls 'start tw-gpu@on')
gpu "$data/tw-gpu" run report a 'b c' || fail "run failed"
expect_report "a program started with run" "^$on_nvidia args=a b c\$"
[ "$(calls 'start tw-gpu@on')" = $((before + 1)) ] || fail "run did not switch the GPU on once"
wait_until "the GPU to go off after the program" settled
off || fail "the GPU stayed on after its only program exited"
status=0
gpu "$data/tw-gpu" run sh -c 'exit 7' || status=$?
[ "$status" = 7 ] || fail "run returned $status for a program that exited with 7"
wait_until "the switch-off to finish" settled

# A program whose terminal is closed: everything in the terminal's process
# group is hung up on, and the GPU still goes off. (On the real machine it
# once did not, because the part that switches off was hung up on too.)
# The program is a script in this test's directory, so that it is this
# test's that is found.
printf '#!/bin/sh\nsleep 31.7\n' >"$bin/linger"
chmod +x "$bin/linger"
(gpu setsid "$data/tw-gpu" run "$bin/linger" 2>/dev/null &)
wait_until "the program to start" pgrep -f "^/bin/sh $bin/linger\$"
loaded || fail "the GPU is not on for a running program"
kill -HUP -- "-$(pgrep -f "^/bin/sh $bin/linger\$")"
wait_until "the GPU to go off after the terminal was closed" settled
off || fail "the GPU stayed on after its program's terminal was closed"

# A program that runs until the test says: until_file <name>, started with
# `gpu run`, is there once $tmp/<name>.started is, and goes once $tmp/<name>
# is. Times would be guesses on a loaded machine.
printf '#!/bin/sh\n: >"$1.started"\nuntil [ -e "$1" ]; do sleep 0.05; done\n' >"$bin/until_file"
chmod +x "$bin/until_file"
started() { wait_until "the program '$1' to start" test -e "$tmp/$1.started"; }
# Two programs: the GPU stays on until the second one is gone, and is
# switched off once.
before=$(calls 'start tw-gpu@off')
gpu "$data/tw-gpu" run "$bin/until_file" "$tmp/first" &
first=$!
gpu "$data/tw-gpu" run "$bin/until_file" "$tmp/second" &
started first
started second
: >"$tmp/first"
wait "$first"
sleep 0.6
loaded || fail "the GPU went off while a second program was using it"
[ "$(calls 'start tw-gpu@off')" = "$before" ] || fail "switch-off attempted with a program running"
# Nor can it be switched off by hand meanwhile.
if gpu "$data/tw-gpu" off 2>/dev/null; then fail "off succeeded with a program running"; fi
loaded || fail "off by hand took the GPU from a running program"
: >"$tmp/second"
wait
wait_until "the GPU to go off after both programs" settled
off || fail "the GPU stayed on after both programs exited"
[ "$(calls 'start tw-gpu@off')" = $((before + 1)) ] || fail "expected one switch-off for two programs"

# A program that leaves something running and returns: run returns with it,
# and the GPU stays on for what was left behind.
gpu "$data/tw-gpu" run sh -c '"$0" "$1" &' "$bin/until_file" "$tmp/left"
started left
loaded || fail "the GPU went off under a program left in the background"
sleep 0.5
loaded || fail "the GPU went off under a program left in the background"
: >"$tmp/left"
wait_until "the GPU to go off after the background program" settled
off || fail "the GPU stayed on after the background program exited"

# A program that stays (Steam) and others started beside it one after
# another (its games): one switch-off waits for them all, not one for each.
before=$(calls 'start tw-gpu@off')
gpu "$data/tw-gpu" run "$bin/until_file" "$tmp/stays" &
started stays
wait_until "the switch-off to be arranged" pgrep -f "$data/tw-gpu settle"
for game in 1 2 3; do gpu "$data/tw-gpu" run true; done
one_waits() { [ "$(pgrep -fc "$data/tw-gpu settle")" = 1 ]; }
wait_until "one switch-off to be left waiting" one_waits
sleep 0.3
one_waits || fail "$(pgrep -fc "$data/tw-gpu settle") switch-offs wait for the same programs"
: >"$tmp/stays"
wait
wait_until "the GPU to go off after the programs" settled
off || fail "the GPU stayed on after the programs exited"
[ "$(calls 'start tw-gpu@off')" = $((before + 1)) ] || fail "expected one switch-off for the programs"

# --- on: stays on until off -----------------------------------------------------
gpu "$data/tw-gpu" on || fail "on failed"
loaded || fail "on did not load the driver"
gpu "$data/tw-gpu" status | grep -q "kept on by 'tw-gpu on'" || fail "status does not say why it is on"
gpu "$data/tw-gpu" run report kept
wait_until "the switch-off check to finish" settled
loaded || fail "a program exiting switched off a GPU that was asked to stay on"
gpu "$data/tw-gpu" off || fail "off failed after on"
off || fail "off after on left the GPU on"

# --- Something else is using the GPU: it goes off when that has let go -----------
# The owner's case: the program started with tw-gpu exits while btop still
# has the GPU open. It must not stay on for good.
gpu "$data/tw-gpu" on
rm "$tmp/user/tw-gpu.keep"
hold
gpu "$data/tw-gpu" run report beside-btop
sleep 0.6
loaded || fail "the GPU was taken from the program still using it"
settled && fail "nothing is waiting for the GPU to become free"
before=$(calls 'start tw-gpu@off')
sleep 0.6
[ "$(calls 'start tw-gpu@off')" = "$before" ] || fail "kept trying to switch off although nothing had changed"
release
wait_until "the GPU to go off once the other program let go" off
wait_until "the waiting to end" settled
# The same when switching off by hand, which says what will happen.
gpu "$data/tw-gpu" on
hold
if gpu "$data/tw-gpu" off 2>"$tmp/err"; then fail "off claimed success on a GPU in use"; fi
grep -q 'goes off when' "$tmp/err" || fail "off did not say that the GPU goes off later"
loaded || fail "the driver went although the GPU was in use"
release
wait_until "the GPU to go off after a refused off" off
wait_until "the waiting to end" settled
# Asked to stay on while that wait is pending: the wait ends, the GPU stays.
gpu "$data/tw-gpu" on
hold
if gpu "$data/tw-gpu" off 2>/dev/null; then fail "off claimed success on a GPU in use"; fi
gpu "$data/tw-gpu" on
wait_until "the waiting to end after on" settled
release
sleep 0.5
loaded || fail "a pending switch-off overrode 'tw-gpu on'"
# One that tw drives a monitor with is not even tried.
before=$(calls 'start tw-gpu@off')
if gpu env WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card0 "$data/tw-gpu" off 2>"$tmp/err"; then
	fail "off succeeded on the GPU driving a monitor"
fi
grep -q 'stays on for this session' "$tmp/err" || fail "off did not say tw keeps the GPU on: $(cat "$tmp/err")"
wait_until "the waiting to end for a GPU driving a monitor" settled
[ "$(calls 'start tw-gpu@off')" = "$before" ] || fail "tried to switch off a GPU driving a monitor"
gpu env WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card0 "$data/tw-gpu" status |
	grep -q 'drives a monitor' || fail "status does not mention the monitor"
gpu "$data/tw-gpu" off || fail "off failed once the GPU was free"
# Something that keeps the GPU open and never lets go (nvtop left running):
# the wait gives up after a while instead of looking for good, and the next
# off tries again.
"$bin/pci" rescan
rm "$flag"
"$bin/driver" load
hold
gpu env TW_GPU_LOOKS=3 "$data/tw-gpu" run report beside-nvtop
wait_until "the wait for a GPU kept open to give up" settled
loaded || fail "the GPU was taken from the program keeping it open"
release
gpu "$data/tw-gpu" off 2>"$tmp/err" || fail "off failed after the wait gave up: $(cat "$tmp/err")"
off || fail "off after the wait gave up left the GPU on"
# The unit itself fails (polkit refusing, say): what systemctl says is shown,
# and where to look, and nothing waits to try again.
"$bin/pci" rescan
rm "$flag"
"$bin/driver" load
: >"$tmp/off-fails"
before=$(calls 'start tw-gpu@off')
if gpu "$data/tw-gpu" off 2>"$tmp/err"; then fail "off claimed success when its unit failed"; fi
grep -q 'Access denied' "$tmp/err" || fail "off hid what systemctl said: $(cat "$tmp/err")"
grep -q 'journalctl -b -u tw-gpu@off.service' "$tmp/err" || fail "off did not say where to look: $(cat "$tmp/err")"
grep -q 'goes off when' "$tmp/err" && fail "off took a failed unit for a GPU in use"
gpu "$data/tw-gpu" run report off-fails
wait_until "the switch-off check to finish" settled
sleep 0.5
[ "$(calls 'start tw-gpu@off')" = $((before + 2)) ] || fail "a failed unit was tried again"
rm "$tmp/off-fails"
gpu "$data/tw-gpu" off || fail "off failed once its unit worked again"

# --- login: what tw-session runs once tw is up ------------------------------------
# The login screen still has the GPU open. (On the real machine one try was
# not enough, and the GPU stayed on all session.)
"$bin/pci" rescan
rm "$flag"
"$bin/driver" load
hold
gpu "$data/tw-gpu" login || fail "login failed while the login screen had the GPU"
loaded || fail "login took the GPU from the login screen"
sleep 0.5
release
wait_until "login to switch the GPU off once the login screen let go" off
wait_until "the waiting to end" settled
# Nothing holds it: off at once.
"$bin/pci" rescan
rm "$flag"
"$bin/driver" load
gpu "$data/tw-gpu" login || fail "login failed on a free GPU"
off || fail "login left a free GPU on"
# Driving a monitor, or asked to stay on: login leaves it alone.
gpu "$data/tw-gpu" on
rm "$tmp/user/tw-gpu.keep"
before=$(calls 'start tw-gpu@off')
gpu env WLR_DRM_DEVICES=/dev/dri/card1:/dev/dri/card0 "$data/tw-gpu" login ||
	fail "login failed on a GPU driving a monitor"
gpu "$data/tw-gpu" on
gpu "$data/tw-gpu" login || fail "login failed on a GPU that was asked to stay on"
wait_until "the waiting to end" settled
loaded || fail "login switched off a GPU it should have left alone"
[ "$(calls 'start tw-gpu@off')" = "$before" ] || fail "login tried to switch off a GPU it should have left alone"
gpu "$data/tw-gpu" off || fail "off failed after login"

# With no GPUs named in a tw session, tw opened them all (one GPU, or
# TW_ALL_GPUS=1): the GPU stays on after the program, and nothing is left
# waiting for it.
gpu env -u WLR_DRM_DEVICES XDG_CURRENT_DESKTOP=tw "$data/tw-gpu" run report all-gpus
wait_until "the switch-off check to finish" settled
loaded || fail "a GPU that tw has open was switched off"
wait_until "off after a run with every GPU open" gpu "$data/tw-gpu" off
# Outside a tw session (Plasma, a text console) no GPUs named says nothing
# about tw: the program's GPU goes off after it, and so does one switched on.
gpu env -u WLR_DRM_DEVICES "$data/tw-gpu" run report outside-tw
wait_until "the switch-off after a run outside a tw session" eval '! on_bus'
gpu env -u WLR_DRM_DEVICES "$data/tw-gpu" on || fail "on failed outside a tw session"
gpu env -u WLR_DRM_DEVICES "$data/tw-gpu" off 2>"$tmp/err" ||
	fail "off outside a tw session refused: $(cat "$tmp/err")"
on_bus && fail "off outside a tw session left the GPU on the bus"

# --- The GPU cannot be switched on: the program still runs -----------------------
: >"$tmp/on-fails"
status=0
gpu "$data/tw-gpu" run sh -c 'report fallback; exit 3' 2>"$tmp/err" || status=$?
[ "$status" = 3 ] || fail "run returned $status when the GPU could not be switched on"
expect_report "a program whose GPU could not be switched on" "^$on_intel driver=absent args=fallback\$"
grep -q 'could not switch' "$tmp/err" || fail "run did not say the GPU could not be switched on"
grep -q 'Access denied' "$tmp/err" || fail "run hid what systemctl said: $(cat "$tmp/err")"
grep -q 'journalctl -b -u tw-gpu@on.service' "$tmp/err" || fail "run did not say where to look: $(cat "$tmp/err")"
if gpu "$data/tw-gpu" on 2>"$tmp/err"; then fail "on claimed success"; fi
grep -q 'journalctl -b -u tw-gpu@on.service' "$tmp/err" || fail "on did not say where to look: $(cat "$tmp/err")"
[ ! -e "$tmp/user/tw-gpu.keep" ] || fail "a failed on left the GPU marked as kept on"
# No driver to load: never installed, or taken away by a kernel update.
: >"$tmp/no-modules"
if gpu "$data/tw-gpu" on 2>"$tmp/err"; then fail "on claimed success with no driver"; fi
grep -q 'no NVIDIA driver is installed' "$tmp/err" || fail "on with no driver installed said: $(cat "$tmp/err")"
mv "$modules/$(uname -r)" "$tmp/kernel-gone"
gpu "$data/tw-gpu" run report no-driver 2>"$tmp/err"
grep -q 'reboot after a kernel update' "$tmp/err" || fail "run after a kernel update said: $(cat "$tmp/err")"
mv "$tmp/kernel-gone" "$modules/$(uname -r)"
rm "$tmp/no-modules" "$tmp/on-fails"
wait_until "the switch-off check to finish" settled

# --- launch: only desktop entries that ask for the discrete GPU ------------------
mkdir -p "$tmp/share/applications" "$tmp/home/.local/share/applications"
printf '[Desktop Entry]\nName=Game\nPrefersNonDefaultGPU=true\n' >"$tmp/share/applications/game.desktop"
printf '[Desktop Entry]\nName=Old game\nX-KDE-RunOnDiscreteGpu=true\n' >"$tmp/share/applications/kde.desktop"
printf '[Desktop Entry]\nName=Editor\n' >"$tmp/share/applications/editor.desktop"
printf '[Desktop Entry]\nName=Notes\nPrefersNonDefaultGPU=false\n' >"$tmp/share/applications/notes.desktop"
# An entry in a subdirectory, whose ID has a dash for the slash; one whose
# directory has a dash in its own name too.
mkdir -p "$tmp/share/applications/kde" "$tmp/share/applications/org-games/arcade"
printf '[Desktop Entry]\nName=KDE game\nPrefersNonDefaultGPU=true\n' >"$tmp/share/applications/kde/game.desktop"
printf '[Desktop Entry]\nName=Arcade\nPrefersNonDefaultGPU=true\n' >"$tmp/share/applications/org-games/arcade/pong.desktop"
launch() { # <desktop entry id>: start `report` the way the launcher does
	gpu env DESKTOP_ENTRY_ID="$1" "$data/tw-gpu" launch report "$1"
	wait_until "the switch-off after $1" settled
}
before=$(calls 'start tw-gpu@on')
launch game.desktop
expect_report "an entry that prefers the discrete GPU" "^$on_nvidia args=game.desktop\$"
launch kde.desktop
expect_report "an entry with KDE's key" "^$on_nvidia args=kde.desktop\$"
launch kde-game.desktop
expect_report "an entry in a subdirectory" "^$on_nvidia args=kde-game.desktop\$"
launch org-games-arcade-pong.desktop
expect_report "an entry two directories down" "^$on_nvidia args=org-games-arcade-pong.desktop\$"
[ "$(calls 'start tw-gpu@on')" = $((before + 4)) ] || fail "launch did not switch the GPU on for each"
off || fail "the GPU stayed on after the launched program exited"
before=$(calls systemctl)
for entry in editor.desktop notes.desktop missing.desktop kde-missing.desktop ''; do
	launch "$entry"
	expect_report "an entry that does not ask for the GPU ($entry)" "^$on_intel driver=absent args=$entry\$"
done
[ "$(calls systemctl)" = "$before" ] || fail "launch touched the GPU for an ordinary program"
# The user's own copy of an entry is the one that counts.
printf '[Desktop Entry]\nName=Editor\nPrefersNonDefaultGPU=true\n' >"$tmp/home/.local/share/applications/editor.desktop"
launch editor.desktop
expect_report "an entry the user changed" "^$on_nvidia args=editor.desktop\$"
# fuzzel's older name for the same variable.
gpu env FUZZEL_DESKTOP_FILE_ID=game.desktop "$data/tw-gpu" launch report old-name
expect_report "the entry named in FUZZEL_DESKTOP_FILE_ID" "^$on_nvidia args=old-name\$"
wait_until "the switch-off to finish" settled
# The file the launcher says it read is the one that counts, wherever it is.
printf '[Desktop Entry]\nName=Elsewhere\nPrefersNonDefaultGPU=true\n' >"$tmp/elsewhere.desktop"
gpu env DESKTOP_ENTRY_PATH="$tmp/elsewhere.desktop" DESKTOP_ENTRY_ID=elsewhere.desktop \
	"$data/tw-gpu" launch report by-path
expect_report "the entry named in DESKTOP_ENTRY_PATH" "^$on_nvidia args=by-path\$"
wait_until "the switch-off to finish" settled
gpu env DESKTOP_ENTRY_PATH="$tmp/share/applications/notes.desktop" DESKTOP_ENTRY_ID=game.desktop \
	"$data/tw-gpu" launch report path-first
expect_report "an ID that disagrees with DESKTOP_ENTRY_PATH" "^$on_intel driver=absent args=path-first\$"

# --- A machine with no NVIDIA GPU: everything just runs the program --------------
rm -rf "$tmp/unplugged" "$flag"
before=$(calls systemctl)
gpu "$data/tw-gpu" run report plain
expect_report "run without an NVIDIA GPU" "^$on_intel driver=absent args=plain\$"
gpu env DESKTOP_ENTRY_ID=game.desktop "$data/tw-gpu" launch report plain-launch
expect_report "launch without an NVIDIA GPU" "^$on_intel driver=absent args=plain-launch\$"
[ "$(gpu "$data/tw-gpu" status)" = "no NVIDIA GPU" ] || fail "status without an NVIDIA GPU"
if gpu "$data/tw-gpu" on 2>/dev/null; then fail "on succeeded without an NVIDIA GPU"; fi
gpu "$data/tw-gpu" off || fail "off failed without an NVIDIA GPU"
gpu "$data/tw-gpu" login || fail "login failed without an NVIDIA GPU"
[ "$(calls systemctl)" = "$before" ] || fail "something was started on a machine with no NVIDIA GPU"

# --- The root helper ---------------------------------------------------------------
# Like the real one where it matters: removing a module also removes what
# only that module needed, and a name that is no longer loaded is an error
# (the real one is not always that strict; the helper must not rely on it).
cat >"$rootbin/modprobe" <<EOF
#!/bin/sh
echo "modprobe \$*" >>"$log"
case \$1 in
nvidia_drm)
	# $tmp/colliding: udev's own load of the driver is in the way, for as
	# many tries as the number in it.
	if [ -s "$tmp/colliding" ]; then
		left=\$((\$(cat "$tmp/colliding") - 1))
		[ "\$left" -gt 0 ] && echo "\$left" >"$tmp/colliding" || rm "$tmp/colliding"
		exit 1
	fi
	"$bin/driver" load
	;;
-r)
	[ -d "$sys/module/\$2" ] || exit 1
	case \$2 in
	nvidia_drm)
		[ -e "$tmp/drawing" ] && exit 1
		rm -rf "$sys/module/nvidia_drm"
		;;
	nvidia_uvm)
		[ -e "$tmp/computing" ] && exit 1
		rm -rf "$sys/module/nvidia_uvm"
		;;
	nvidia_modeset)
		rm -rf "$sys/module/nvidia_modeset"
		[ -e "$tmp/computing" ] || [ -d "$sys/module/nvidia_uvm" ] ||
			[ -n "\$(ls "$sys/module/nvidia/holders" 2>/dev/null)" ] || "$bin/driver" unload
		;;
	nvidia)
		[ -e "$tmp/computing" ] && exit 1
		[ -n "\$(ls "$sys/module/nvidia/holders" 2>/dev/null)" ] && exit 1
		"$bin/driver" unload
		;;
	*) # a module built on the driver
		rm -rf "$sys/module/\$2"
		rm -f "$sys/module/nvidia/holders/\$2"
		;;
	esac
	;;
esac
EOF
cat >"$rootbin/systemctl" <<EOF
#!/bin/sh
echo "systemctl \$*" >>"$log"
case "\$*" in
"is-enabled --quiet nvidia-powerd.service") [ ! -e "$tmp/powerd-disabled" ] ;;
"is-enabled --quiet nvidia-persistenced.service") [ -e "$tmp/persistenced-enabled" ] ;;
esac
EOF
printf '#!/bin/sh\necho "udevadm $*" >>"%s"\n' "$log" >"$rootbin/udevadm"
chmod +x "$rootbin/modprobe" "$rootbin/systemctl" "$rootbin/udevadm"
# The kernel's part: act on what the helper writes into sysfs.
kernel() {
	while [ ! -e "$tmp/kernel-stop" ]; do
		if [ -s "$nvidia/remove" ]; then "$bin/pci" remove; fi
		if [ -s "$port/rescan" ] && [ ! -e "$tmp/dead-slot" ]; then
			: >"$port/rescan"
			"$bin/pci" rescan
		fi
		sleep 0.05
	done
}
root() { # tw-gpu-root <on|off>, then what it ran, on one line
	: >"$log"
	env PATH="$rootbin:$PATH" TW_SYS="$sys" TW_PROC="$proc" TW_RUN="$run" TW_MODULES="$modules" \
		"$data/tw-gpu-root" "$@" 2>"$tmp/err" || return
	ran=$(tr '\n' ';' <"$log")
}
powerd_start='systemctl is-enabled --quiet nvidia-powerd.service;systemctl reset-failed nvidia-powerd.service;systemctl start --no-block nvidia-powerd.service;systemctl is-enabled --quiet nvidia-persistenced.service;'
load='udevadm settle --timeout=5;modprobe nvidia_drm;'
stop_daemons='systemctl stop nvidia-powerd.service;systemctl stop nvidia-persistenced.service;'
unload="modprobe -r nvidia_drm;${stop_daemons}modprobe -r nvidia_modeset;"
process() { # <pid> <name> <open file>: a running program with a file open
	mkdir -p "$proc/$1/fd"
	echo "$2" >"$proc/$1/comm"
	ln -s "$3" "$proc/$1/fd/7"
}

machine
kernel &
kernel_pid=$!
process 775 nvidia-powerd /dev/nvidiactl # NVIDIA's daemons: never count as use
process 776 nvidia-persiste /dev/nvidia0 # the kernel's 15 characters of nvidia-persistenced
process 900 foot /dev/pts/3

# After a kernel update the driver is no longer on the disk: unloaded now,
# it could not be loaded again until a reboot, so it stays.
: >"$tmp/no-modules"
root off || fail "the helper failed when the driver was not on the disk"
[ -z "$ran" ] && loaded && on_bus || fail "the helper unloaded a driver that could not be loaded again: $ran"
if root on; then fail "the helper switched on with no driver on the disk"; fi
grep -q 'no NVIDIA driver is installed' "$tmp/err" || fail "helper on with no driver installed said: $(cat "$tmp/err")"
mv "$modules/$(uname -r)" "$tmp/kernel-gone"
if root on; then fail "the helper switched on after a kernel update"; fi
grep -q 'gone from the disk' "$tmp/err" || fail "helper on after a kernel update said: $(cat "$tmp/err")"
mv "$tmp/kernel-gone" "$modules/$(uname -r)"
rm "$tmp/no-modules"
# A GPU that another driver drives (nouveau) is not the helper's to take away.
ln -sfn ../../../../bus/pci/drivers/nouveau "$nvidia/driver"
root off || fail "the helper failed on a GPU driven by nouveau"
[ -z "$ran" ] && on_bus || fail "the helper took a GPU driven by nouveau off the bus: $ran"
ln -sfn ../../../../bus/pci/drivers/nvidia "$nvidia/driver"

# Off: driver unloaded, GPU off the bus, and a note of the port above it.
root off || fail "the helper failed to switch the GPU off"
[ "$ran" = "$unload" ] || fail "helper off ran: $ran"
wait_until "the GPU to leave the bus" off
[ "$(cat "$flag")" = "$port" ] || fail "the helper noted $(cat "$flag") as the port to scan"
loaded && fail "helper off left the driver loaded"
[ "$(cat "$port/0000:01:00.1/power/control")" = auto ] ||
	fail "the helper left the GPU's sound function awake, which keeps its slot powered"
root off || fail "the helper failed with the GPU already off"
[ -z "$ran" ] || fail "helper off with the GPU already off ran: $ran"

# On: the port is scanned, the GPU comes back, the driver is loaded.
root on || fail "the helper failed to switch the GPU on"
[ "$ran" = "$load$powerd_start" ] || fail "helper on ran: $ran"
on_bus || fail "helper on did not bring the GPU back on the bus"
loaded || fail "helper on did not load the driver"
[ ! -e "$flag" ] || fail "helper on left its note behind"
# On with the GPU on the bus all along: just the driver.
"$bin/driver" unload
root on || fail "the helper failed to load the driver"
[ "$ran" = "$load$powerd_start" ] || fail "helper on, GPU on the bus, ran: $ran"

# udev's own attempt to load the driver is still in the way for the first
# tries. (On the real machine two of five switch-ons failed on this.)
"$bin/driver" unload
echo 2 >"$tmp/colliding"
root on || fail "the helper gave up on a driver that loads at the third try"
[ "$ran" = "${load}modprobe nvidia_drm;modprobe nvidia_drm;$powerd_start" ] ||
	fail "helper on with a load in the way ran: $ran"
loaded || fail "the helper did not load the driver at the third try"
# One that never loads: an error, after a handful of tries.
"$bin/driver" unload
echo 99 >"$tmp/colliding"
status=0
root on || status=$?
[ "$status" = 1 ] || fail "helper on returned $status for a driver that never loads"
[ "$(grep -c 'modprobe nvidia_drm' "$log")" = 6 ] || fail "helper on tried $(grep -c 'modprobe nvidia_drm' "$log") times"
rm "$tmp/colliding"
root on

# With the computing module loaded as well (a program asked for it earlier).
mkdir "$sys/module/nvidia_uvm"
root off || fail "the helper failed to unload the driver and its computing module"
[ "$ran" = "modprobe -r nvidia_drm;${stop_daemons}modprobe -r nvidia_uvm;modprobe -r nvidia_modeset;" ] ||
	fail "helper off with the computing module ran: $ran"
wait_until "the GPU to leave the bus" off
# With a module the helper has no name for built on the driver (as
# nvidia_peermem is): found among the driver's holders, it goes first.
root on
mkdir -p "$sys/module/nvidia_peermem" "$sys/module/nvidia/holders"
: >"$sys/module/nvidia/holders/nvidia_peermem"
root off || fail "the helper failed to unload a driver with a module built on it"
[ "$ran" = "${unload}modprobe -r nvidia_peermem;modprobe -r nvidia;" ] ||
	fail "helper off with a module built on the driver ran: $ran"
wait_until "the GPU with a module built on its driver to leave the bus" off
# Off with no driver loaded: only the bus.
root on
"$bin/driver" unload
root off || fail "the helper failed on a GPU without its driver"
[ -z "$ran" ] || fail "helper off without a driver ran: $ran"
wait_until "a GPU without its driver to leave the bus" off

# A program has the GPU open: nothing at all is disturbed, and that is not
# an error.
root on
process 4242 btop /dev/nvidia0
root off || fail "the helper reported an error for a GPU in use"
[ -z "$ran" ] || fail "helper off on a GPU in use ran: $ran"
grep -q 'in use by btop' "$tmp/err" || fail "the helper did not name the program: $(cat "$tmp/err")"
on_bus && loaded && [ ! -e "$flag" ] || fail "the helper touched a GPU in use"
rm -r "$proc/4242"
# Likewise one that draws with it through the GPU's own device file.
process 4243 game /dev/dri/renderD129
root off
[ -z "$ran" ] && grep -q 'in use by game' "$tmp/err" || fail "helper off on a GPU drawing ran: $ran"
rm -r "$proc/4243"

# What a program drew is still held although the program is gone: wait a
# little, then leave everything as it is.
: >"$tmp/drawing"
root off || fail "the helper reported an error for a GPU still drawing"
[ "$ran" = "modprobe -r nvidia_drm;modprobe -r nvidia_drm;modprobe -r nvidia_drm;modprobe -r nvidia_drm;modprobe -r nvidia_drm;" ] ||
	fail "helper off on a GPU still drawing ran: $ran"
on_bus && [ -d "$sys/module/nvidia_drm" ] || fail "the helper took away a GPU still drawing"
grep -q 'in use' "$tmp/err" || fail "the helper did not say the GPU is in use"
rm "$tmp/drawing"

# Something opens it while it is being unloaded: what was unloaded is put back.
: >"$tmp/computing"
root off || fail "the helper reported an error for a GPU opened meanwhile"
[ "$ran" = "${unload}modprobe -r nvidia;modprobe nvidia_drm;$powerd_start" ] ||
	fail "helper off on a GPU opened meanwhile ran: $ran"
on_bus && [ -d "$sys/module/nvidia_drm" ] && [ ! -e "$flag" ] || fail "the helper did not put the driver back"
rm "$tmp/computing"

# A daemon is left alone if the owner switched it off, and started again
# if they switched it on.
: >"$tmp/powerd-disabled"
: >"$tmp/persistenced-enabled"
root off
wait_until "the GPU to leave the bus" off
root on
[ "$ran" = "${load}systemctl is-enabled --quiet nvidia-powerd.service;systemctl is-enabled --quiet nvidia-persistenced.service;systemctl reset-failed nvidia-persistenced.service;systemctl start --no-block nvidia-persistenced.service;" ] ||
	fail "helper on with the power daemon disabled ran: $ran"
rm "$tmp/powerd-disabled" "$tmp/persistenced-enabled"

# on and off one at a time: one waits until the other is done.
(flock "$run/tw-gpu.lock" sh -c ": >'$tmp/locked'; sleep 0.6; rm '$tmp/locked'" &)
wait_until "the lock to be taken" test -e "$tmp/locked"
root off
[ ! -e "$tmp/locked" ] || fail "the helper switched off while another switch was under way"
wait_until "the GPU to leave the bus" off
root on

# The GPU does not come back: the helper looks everywhere, then says so.
root off
wait_until "the GPU to leave the bus" off
: >"$tmp/dead-slot"
status=0
root on || status=$?
[ "$status" = 1 ] || fail "helper on returned $status for a GPU that did not come back"
[ -s "$sys/bus/pci/rescan" ] || fail "the helper did not scan the whole bus for a GPU that stayed away"
grep -q 'did not come back' "$tmp/err" || fail "the helper did not say that the GPU stayed away"
[ -e "$flag" ] || fail "the helper forgot the GPU it could not bring back"
rm "$tmp/dead-slot"
"$bin/pci" rescan
root on || fail "helper on failed once the GPU was back"
[ ! -e "$flag" ] || fail "the helper kept the note of a GPU that is back"

status=0
root sideways || status=$?
[ "$status" = 2 ] && [ ! -s "$log" ] || fail "the helper acted on a word it does not know"
: >"$tmp/kernel-stop" # and let it finish what it is doing
wait "$kernel_pid"
kernel_pid=

# --- tw-session: which GPUs tw uses -------------------------------------------------
mkdir -p "$tmp/usr/glvnd/egl_vendor.d" "$tmp/usr/vulkan/icd.d"
for file in glvnd/egl_vendor.d/10_nvidia.json glvnd/egl_vendor.d/50_mesa.json \
	vulkan/icd.d/intel_icd.json vulkan/icd.d/intel_hasvk_icd.json vulkan/icd.d/nvidia_icd.json; do
	echo '{}' >"$tmp/usr/$file"
done
mesa_egl=$tmp/usr/glvnd/egl_vendor.d/50_mesa.json
mesa_vulkan='*nvidia*' # by the driver manifests' names
session() { # [VAR=value...]: what tw-session decides, on one line
	env -i PATH="$PATH" HOME="$tmp/home" TW_SYS="$sys" TW_SHARE="$tmp/usr" TW_RUN="$run" \
		TW_SESSION_PRINT=1 "$@" sh "$data/tw-session" | tr '\n' ';'
}
# What tw-session runs once tw is up to switch the second GPU off.
step='command -v tw-gpu >/dev/null 2>&1 && { tw-gpu login 2>&1 | systemd-cat -t tw-gpu; } &'
# The accessibility bus is kept off: said to the programs tw starts, and
# passed on to the ones D-Bus and systemd start, as is the GPU they are
# kept on. What is not passed on is taken back from systemd.
a11y='NO_AT_BRIDGE=1 GTK_A11Y=none'
told_gpu='told to services=WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE;taken back='
told_none='told to services=WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y;taken back= __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE'
expect_session() { # <description> <devices> <first GPU> <egl> <vulkan> <step> [VAR=value...]
	description=$1
	told=$told_none
	[ -z "$4" ] || told=$told_gpu
	want="before tw starts=$before_tw;WLR_DRM_DEVICES=$2;first GPU=$3;__EGL_VENDOR_LIBRARY_FILENAMES=$4;VK_LOADER_DRIVERS_DISABLE=$5;once tw is up=$6;$a11y;$told;"
	shift 6
	got=$(session "$@")
	[ "$got" = "$want" ] || fail "tw-session, $description: $got"
}

panel='card1, the built-in panel' # which GPU tw-session takes first, and why
before_tw= # what it runs before tw starts

machine
expect_session "nothing on the NVIDIA GPU" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
# Many laptops call the second GPU a 3D controller, which has no boot_vga.
echo 0x030200 >"$nvidia/class"
rm "$nvidia/boot_vga"
expect_session "the NVIDIA GPU as a 3D controller" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
"$bin/driver" unload
expect_session "a 3D controller without its driver" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
"$bin/driver" load
echo 0x030000 >"$nvidia/class"
echo 0 >"$nvidia/boot_vga"
# Its driver unloaded: there is no second card, and tw must still be told to
# use the first one only, or it would open the second when the driver loads.
"$bin/driver" unload
expect_session "the NVIDIA driver unloaded" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
# Switched off by tw-gpu, as after logging out and in: not even on the bus.
echo "$port" >"$flag"
"$bin/pci" remove
expect_session "the NVIDIA GPU switched off" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
"$bin/pci" rescan
rm "$flag"
# Some laptops call their first GPU a display controller of the other kind
# (0x0380), which the kernel does not count among VGA devices: the NVIDIA
# GPU, if it is a VGA controller, is then the boot VGA device. The first GPU
# is still the one with the built-in panel, although NVIDIA's comes first.
"$bin/driver" load
echo 0x038000 >"$intel/class"
rm "$intel/boot_vga"
echo 1 >"$nvidia/boot_vga"
expect_session "the NVIDIA GPU as the boot VGA device" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
# No GPU is a VGA controller, so none has a boot_vga file.
echo 0x030200 >"$nvidia/class"
rm "$nvidia/boot_vga"
expect_session "no boot VGA device" /dev/dri/card1 "$panel" "$mesa_egl" "$mesa_vulkan" "$step"
# The panel not connected either: the GPU that is not NVIDIA's.
echo disconnected >"$sys/class/drm/card1-eDP-1/status"
expect_session "no boot VGA device or panel" /dev/dri/card1 "card1, not NVIDIA's" "$mesa_egl" "$mesa_vulkan" "$step"
echo connected >"$sys/class/drm/card1-eDP-1/status"
echo 0x030000 >"$intel/class"
echo 1 >"$intel/boot_vga"
echo 0x030000 >"$nvidia/class"
echo 0 >"$nvidia/boot_vga"
# A monitor on the NVIDIA GPU: tw uses both, and the GPU stays on.
: >"$tmp/hdmi"
"$bin/driver" load
expect_session "a monitor on the NVIDIA GPU" /dev/dri/card1:/dev/dri/card0 "$panel" '' '' ''
rm "$tmp/hdmi"
"$bin/driver" load
expect_session "all GPUs asked for" '' '' '' '' '' TW_ALL_GPUS=1
# ... after tw-gpu switched the NVIDIA GPU off: it is brought back first.
"$bin/driver" unload
echo "$port" >"$flag"
"$bin/pci" remove
before_tw='command -v tw-gpu >/dev/null 2>&1 && tw-gpu run true'
expect_session "all GPUs asked for, one switched off" '' '' '' '' '' TW_ALL_GPUS=1
before_tw=
expect_session "the NVIDIA GPU switched off, GPUs named by the user" /dev/dri/card1 '' '' '' '' \
	TW_ALL_GPUS=1 WLR_DRM_DEVICES=/dev/dri/card1
"$bin/pci" rescan
rm "$flag"
"$bin/driver" load
expect_session "GPUs named by the user" /dev/dri/card0 '' '' '' '' WLR_DRM_DEVICES=/dev/dri/card0
# The NVIDIA GPU has the panel (a desktop): nothing of NVIDIA's is kept out.
echo 0 >"$intel/boot_vga"
echo 1 >"$nvidia/boot_vga"
echo disconnected >"$sys/class/drm/card1-eDP-1/status"
expect_session "the NVIDIA GPU as the first one" /dev/dri/card0 "card0, the boot VGA device" '' '' ''
# One GPU: nothing to decide.
machine
"$bin/driver" unload
rm -rf "$nvidia" "$bus/0000:01:00.0"
expect_session "a single GPU" '' "$panel" '' '' ''
a11y='NO_AT_BRIDGE= GTK_A11Y='
told_none='told to services=WAYLAND_DISPLAY XDG_CURRENT_DESKTOP;taken back= NO_AT_BRIDGE GTK_A11Y __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE'
expect_session "the accessibility bus asked for" '' "$panel" '' '' '' TW_A11Y=1

# --- tw-session: what the services are told once tw is up ---------------------------
# A stand-in tw runs the startup command it is handed, the way tw does, with
# a stand-in for the program that passes the environment on to D-Bus and
# systemd and nothing else to find: no tw-gpu, no autostart script.
mkdir -p "$tmp/session" "$tmp/session-bin"
cp "$data/tw-session" "$data/tw-check" "$tmp/session/"
cat >"$tmp/session/tw" <<EOF
#!/bin/sh
[ ! -e '$tmp/no-library' ] || exit 127 # what the loader leaves when a library is missing
[ "\$1" = -h ] && exit 0
[ "\$1" != -s ] || echo "\$3 \$4 \$#" >'$tmp/options'
[ -z "\${TW_X11:-}" ] || export DISPLAY="\$TW_X11" # tw opened an X11 display
[ "\$1" = -s ] && WAYLAND_DISPLAY=wayland-9 PATH='$tmp/session-bin' exec /bin/sh -c "\$2"
EOF
cat >"$tmp/session-bin/dbus-update-activation-environment" <<EOF
#!/bin/sh
echo "\$* NO_AT_BRIDGE=\${NO_AT_BRIDGE-} GTK_A11Y=\${GTK_A11Y-}" >'$tmp/told'
EOF
cat >"$tmp/session-bin/systemctl" <<EOF
#!/bin/sh
echo "\$*" >>'$tmp/took-back'
EOF
# What tw-session itself runs once tw has exited: never the real systemctl,
# which would take the variables from the systemd of whoever runs the tests.
mkdir -p "$tmp/exit-bin"
# The loader, as tw-check asks it: all is found, unless a library is gone.
cat >"$tmp/exit-bin/ldd" <<EOF
#!/bin/sh
[ ! -e '$tmp/no-library' ] || echo '	libsomething.so.7 => not found'
EOF
chmod +x "$tmp/exit-bin/ldd"
cat >"$tmp/exit-bin/systemctl" <<EOF
#!/bin/sh
echo "\$*" >>'$tmp/took-back-at-exit'
EOF
chmod +x "$tmp/session/tw" "$tmp/session-bin/dbus-update-activation-environment" \
	"$tmp/session-bin/systemctl" "$tmp/exit-bin/systemctl"
told() { # [VAR=value...]: what a session started like this passes on
	rm -f "$tmp/told" "$tmp/took-back" "$tmp/took-back-at-exit"
	env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/nothing" "$@" \
		sh "$tmp/session/tw-session" >/dev/null 2>&1
	cat "$tmp/told" 2>/dev/null
}
got=$(told)
[ "$got" = "--systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y DISPLAY= NO_AT_BRIDGE=1 GTK_A11Y=none" ] ||
	fail "tw-session did not tell the services to leave the accessibility bus alone: $got"
[ "$(cat "$tmp/took-back" 2>/dev/null)" = "--user unset-environment __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE DISPLAY" ] ||
	fail "tw-session on one GPU did not take back the GPU an earlier session named: $(cat "$tmp/took-back" 2>/dev/null)"
got=$(told TW_A11Y=1)
[ "$got" = "--systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP DISPLAY= NO_AT_BRIDGE= GTK_A11Y=" ] ||
	fail "tw-session with TW_A11Y=1 still spoke of the accessibility bus: $got"
# ... and takes back what an earlier session told systemd, which the bus's
# own unit goes by.
[ "$(cat "$tmp/took-back" 2>/dev/null)" = "--user unset-environment NO_AT_BRIDGE GTK_A11Y __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE DISPLAY" ] ||
	fail "tw-session with TW_A11Y=1 left systemd told to keep the bus off: $(cat "$tmp/took-back" 2>/dev/null)"
# A DISPLAY tw did not open is not passed on, and one an earlier session
# left behind is taken back; the one tw opened is passed on.
got=$(told DISPLAY=:7)
[ "$got" = "--systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y DISPLAY= NO_AT_BRIDGE=1 GTK_A11Y=none" ] ||
	fail "tw-session passed on a DISPLAY that is not tw's: $got"
got=$(told TW_X11=:3)
[ "$got" = "--systemd WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y DISPLAY NO_AT_BRIDGE=1 GTK_A11Y=none" ] ||
	fail "tw-session did not pass on the X11 display tw opened: $got"
[ "$(cat "$tmp/took-back" 2>/dev/null)" = "--user unset-environment __EGL_VENDOR_LIBRARY_FILENAMES VK_LOADER_DRIVERS_DISABLE" ] ||
	fail "tw-session took back the X11 display tw opened: $(cat "$tmp/took-back" 2>/dev/null)"
# Once tw has exited, everything handed on is taken back, X11 display
# included: a desktop started next would otherwise inherit it from systemd.
[ "$(cat "$tmp/took-back-at-exit" 2>/dev/null)" = "--user unset-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y DISPLAY" ] ||
	fail "tw-session left systemd told about the session after tw exited: $(cat "$tmp/took-back-at-exit" 2>/dev/null)"
# ... the session's exit status is tw's, and a signal that ends the session
# while tw runs still has it all taken back once tw is gone.
mkdir -p "$tmp/signal"
cp "$data/tw-session" "$tmp/signal/tw-session"
cat >"$tmp/signal/tw" <<EOF
#!/bin/sh
[ "\$1" = -h ] && exit 0
kill -TERM \$PPID
sleep 0.2
exit 5
EOF
chmod +x "$tmp/signal/tw"
rm -f "$tmp/took-back-at-exit"
status=0
env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/nothing" \
	sh "$tmp/signal/tw-session" >/dev/null 2>&1 || status=$?
[ "$status" = 5 ] || fail "tw-session exited with $status, not with tw's status"
[ "$(cat "$tmp/took-back-at-exit" 2>/dev/null)" = "--user unset-environment WAYLAND_DISPLAY XDG_CURRENT_DESKTOP NO_AT_BRIDGE GTK_A11Y DISPLAY" ] ||
	fail "tw-session ended by a signal did not take back the session: $(cat "$tmp/took-back-at-exit" 2>/dev/null)"
# A tw that ended so with the screen off left the keyboards and mice let
# sleep (tw-power away lists them): tw-session wakes them. With no list it
# runs nothing, as in every session above.
mkdir -p "$tmp/away-run"
: >"$tmp/away-run/tw-power-away"
cat >"$tmp/exit-bin/tw-power" <<EOF
#!/bin/sh
echo "\$*" >>'$tmp/woke'
EOF
chmod +x "$tmp/exit-bin/tw-power"
env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/away-run" \
	sh "$tmp/signal/tw-session" >/dev/null 2>&1 || true
[ "$(cat "$tmp/woke" 2>/dev/null)" = back ] ||
	fail "tw-session did not wake the keyboards and mice a tw ended by a signal let sleep: $(cat "$tmp/woke" 2>/dev/null)"
rm -f "$tmp/woke" "$tmp/away-run/tw-power-away"
env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/away-run" \
	sh "$tmp/signal/tw-session" >/dev/null 2>&1 || true
[ ! -e "$tmp/woke" ] || fail "tw-session ran tw-power back with nothing asleep"
rm "$tmp/exit-bin/tw-power"

# The NVIDIA GPU switched off and every GPU asked for, as the session runs:
# tw-gpu brings it back before tw starts, and leaves it on since tw opens it.
machine
"$bin/driver" unload
echo "$port" >"$flag"
"$bin/pci" remove
env -i PATH="$data:$bin:$PATH" HOME="$tmp/home" TW_SYS="$sys" TW_DEV="$dev" TW_RUN="$run" \
	TW_MODULES="$modules" XDG_RUNTIME_DIR="$tmp/user" TW_ALL_GPUS=1 \
	sh "$tmp/session/tw-session" >/dev/null 2>&1
on_bus && loaded && [ ! -e "$flag" ] || fail "TW_ALL_GPUS=1 did not bring back the switched-off GPU"
wait_until "the switch-off check after the session start" settled
on_bus && loaded || fail "the GPU brought back for TW_ALL_GPUS=1 was switched off again"

# What tw-session is given goes to tw, after the session's own option.
[ "$(cat "$tmp/options")" = "  2" ] || fail "tw got options nobody gave: $(cat "$tmp/options")"
env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/nothing" \
	sh "$tmp/session/tw-session" -z 60 >/dev/null 2>&1
[ "$(cat "$tmp/options")" = "-z 60 4" ] || fail "tw did not get tw-session's options: $(cat "$tmp/options")"

# A tw that cannot start for want of a library, as after a system update:
# the session says how to build it again, and only then.
session_says() { # what tw-session prints to the console
	env -i PATH="$tmp/exit-bin:$PATH" HOME="$tmp/home" TW_SYS="$tmp/nothing" TW_RUN="$tmp/nothing" \
		sh "$tmp/session/tw-session" 2>&1 >/dev/null
}
[ -z "$(session_says)" ] || fail "tw-session had something to say although tw started: $(session_says)"
: >"$tmp/no-library"
said=$(session_says) || true # tw-session ends as tw did
echo "$said" | grep -q 'libsomething.so.7' && echo "$said" | grep -q 'meson setup --wipe build-release' ||
	fail "tw-session did not name the missing library and say how to build tw again: $said"
rm "$tmp/no-library"

# The accessibility bus's unit starts only where systemd has not been told
# the variable that tw-session tells it: the two have to name the same one,
# and the condition has to read the way it is meant.
grep -q '^ConditionEnvironment=!NO_AT_BRIDGE$' "$data/tw-a11y.conf" ||
	fail "the line added to the accessibility bus's unit does not go by NO_AT_BRIDGE"
# systemd's own reading of it, where the tool can read any condition at all: in a
# container with no /run/systemd it fails before it looks, which must not pass
# for either answer.
if probe=$(systemd-analyze condition 'ConditionPathExists=/' 2>&1); then
	condition=$(grep '^Condition' "$data/tw-a11y.conf")
	if said=$(env NO_AT_BRIDGE=1 systemd-analyze condition "$condition" 2>&1); then
		fail "the accessibility bus would start in a session that keeps it off: $said"
	fi
	said=$(env -u NO_AT_BRIDGE systemd-analyze condition "$condition" 2>&1) ||
		fail "the accessibility bus would not start in a session that asked for it: $said"
else
	echo "note: systemd-analyze cannot read conditions here, so the unit's is not checked: $probe"
fi

echo "ok: tw-gpu run, launch, on, off, login and status, giving up on a GPU kept open, failures told apart; the root helper, one at a time; the GPU choice by panel and boot_vga, every GPU after a switch-off, the accessibility bus and a tw that cannot start in tw-session"
