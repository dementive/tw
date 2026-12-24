#!/bin/sh
# tw's volume keys and tw-control's sound rows against the PipeWire and
# WirePlumber that are installed, so that a release of theirs that takes other
# words or prints something else is found before it is the desktop's. A pair of
# the test's own, with made-up devices: WirePlumber runs its "policy" profile,
# which looks for no sound card, so neither the machine's cards nor the session
# the test is run from is touched. Skipped where they are not installed.
#
# $3 = tw-test-keys, $4 = tw-control; $5 = tw-clip and $6 = record-test, where
# tw-clip is built.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
control_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

for program in pipewire wireplumber wpctl awk dbus-daemon; do
	command -v "$program" >/dev/null 2>&1 || { echo "skipped: no $program"; exit 77; }
done

# Everything here, and all that is started from here, has a runtime directory,
# settings and saved volumes of its own, and no way to the session's.
export XDG_RUNTIME_DIR="$run_dir" XDG_CONFIG_HOME="$run_dir/config" \
	XDG_STATE_HOME="$run_dir/state" HOME="$run_dir/state" \
	DBUS_SESSION_BUS_ADDRESS="unix:path=$run_dir/session-bus" \
	DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/no-bus"
unset PIPEWIRE_REMOTE PIPEWIRE_RUNTIME_DIR PIPEWIRE_CONFIG_DIR WIREPLUMBER_CONFIG_DIR
mkdir -p "$run_dir/config/pipewire/pipewire.conf.d" "$run_dir/state"

# device <name> <description> <class> <priority>
device() {
	echo "  { factory = adapter args = { factory.name = support.null-audio-sink"
	echo "    node.name = $1 node.description = \"$2\" media.class = $3"
	echo "    priority.session = $4 object.linger = true audio.position = [ FL FR ] } }"
}
{
	echo 'context.objects = ['
	device test-speakers "Test Speakers" Audio/Sink 1000
	device test-headphones "Test Headphones" Audio/Sink 500
	device test-microphone "Test Microphone" Audio/Source/Virtual 1000
	echo ']'
} >"$run_dir/config/pipewire/pipewire.conf.d/50-test.conf"

cat >"$run_dir/bus.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path=$run_dir/session-bus</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
dbus-daemon --config-file="$run_dir/bus.conf" --nofork >"$run_dir/session-bus.log" 2>&1 &
client_pids="$client_pids $!"
wait_until "the bus" test -S "$run_dir/session-bus"
pipewire >"$run_dir/pipewire.log" 2>&1 &
client_pids="$client_pids $!"
wait_until "PipeWire's socket" test -S "$run_dir/pipewire-0"
wireplumber -p policy >"$run_dir/wireplumber.log" 2>&1 &
client_pids="$client_pids $!"

# volume_is <SINK|SOURCE> <what wpctl says of it>. wpctl exits 0 when it has
# no such thing, so it is the words that count.
volume_is() { [ "$(wpctl get-volume "@DEFAULT_AUDIO_${1}@" 2>/dev/null)" = "Volume: $2" ]; }
wait_until "the made-up speakers to be the default" volume_is SINK 1.00
wait_until "the made-up microphone to be the default" volume_is SOURCE 1.00
wpctl status >"$run_dir/status.txt"
# Nothing but the made-up devices: a real card here would be changed below.
[ "$(grep -c 'vol: ' "$run_dir/status.txt")" -eq 3 ] &&
	[ "$(grep -c ' Test [A-Za-z]* *\[vol: ' "$run_dir/status.txt")" -eq 3 ] ||
	{ cat "$run_dir/status.txt" >&2; fail "devices that are not the test's"; }
wpctl set-volume @DEFAULT_AUDIO_SINK@ 40%
wait_until "the speakers at 40%" volume_is SINK 0.40

# --- tw's keys -------------------------------------------------------------------
# The commands of src/config.h, run by tw with the real wpctl: what they set,
# and what they say of it.
for program in wpctl awk; do
	ln -s "$(command -v "$program")" "$bin_dir/$program"
done
fake_program notify-send "for last; do :; done; echo \"\$last\" >>'$run_dir/notified.log'"
: >"$run_dir/notified.log"
start_tw

# key <key> <what the notification then says>
key() {
	press "$1"
	wait_until "'$2' to be said after $1" grep -qxF "$2" "$run_dir/notified.log"
}
key XF86AudioRaiseVolume "Volume 45%"
volume_is SINK 0.45 || fail "the speakers are not at 45%"
key XF86AudioLowerVolume "Volume 40%"
key XF86AudioMute "Volume 40%, muted"
volume_is SINK "0.40 [MUTED]" || fail "the speakers are not muted"
key XF86AudioMicMute "Microphone 100%, muted"
volume_is SOURCE "1.00 [MUTED]" || fail "the microphone is not muted"
# Up to the whole and no further.
wpctl set-volume @DEFAULT_AUDIO_SINK@ 98%
key XF86AudioRaiseVolume "Volume 100%, muted"

# --- tw-control ------------------------------------------------------------------
env WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" TW_SYS="$run_dir/sys" \
	"$control_bin" -d 2>"$run_dir/control.log" &
box=$!
client_pids="$client_pids $box"
wait_until "the box to have the keyboard" grep -qx keyboard "$run_dir/control.log"
# row <line>: the box shows that row now, as its last change said.
row() { grep "^row ${1%%:*}:" "$run_dir/control.log" | tail -n 1 | grep -qxF "row $1"; }
expect_row() { wait_until "the row '$1'" row "$1"; }
expect_row "Volume: 100%, muted"
expect_row "Output: Test Speakers"
expect_row "Microphone: muted"
press Down Down Return # past Windows and Wi-Fi; there is no Bluetooth row
expect_row "Volume: 100%"
wait_until "the speakers to be heard again" volume_is SINK 1.00
press Left
expect_row "Volume: 95%"
wait_until "the speakers at 95%" volume_is SINK 0.95
press Down Right
expect_row "Output: Test Headphones"
wait_until "the headphones to be the default" volume_is SINK 1.00
expect_row "Volume: 100%"
press Left
expect_row "Output: Test Speakers"
expect_row "Volume: 95%"
press Down Return
expect_row "Microphone: on"
wait_until "the microphone to be heard again" volume_is SOURCE 1.00
press Escape

# --- tw-clip ----------------------------------------------------------------------
# What the speakers play is in a recording: a tone, played to them here.
heard=
if [ $# -ge 6 ] && command -v pw-record >/dev/null 2>&1 && command -v pw-play >/dev/null 2>&1; then
	"$6" tone 440 2>/dev/null | pw-play --raw --format=s16 --rate=48000 --channels=2 - \
		>"$run_dir/play.log" 2>&1 &
	client_pids="$client_pids $!"
	mkdir "$run_dir/no-sys"
	env WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir:$(dirname "$(command -v pw-record)")" \
		TW_SYS="$run_dir/no-sys" "$5" -d screen >"$run_dir/video.txt" 2>"$run_dir/clip.log" &
	clip=$!
	client_pids="$client_pids $clip"
	ready() { grep -q '^first picture$\|has no H.264' "$run_dir/clip.log"; }
	wait_until "the recording to begin" ready
	if grep -q '^first picture$' "$run_dir/clip.log"; then
		sleep 3
		kill "$clip"
		wait "$clip" || fail "tw-clip exited with status $?"
		"$6" look "$(cat "$run_dir/video.txt")" >"$run_dir/look.log" || fail "the video does not play"
		hertz=$(sed -n 's/.* \([0-9]*\) hz$/\1/p' "$run_dir/look.log")
		{ [ "${hertz:-0}" -gt 430 ] && [ "$hertz" -lt 450 ]; } ||
			fail "the recording has ${hertz:-no} Hz, not the 440 that were played"
		heard=", and what tw-clip hears,"
	fi
fi

# linked <program>: the version of the library it says it is linked with.
linked() { "$1" --version | sed -n 's/^Linked with lib[a-z]* //p'; }
echo "ok: the volume keys and tw-control's sound rows$heard with PipeWire $(linked pipewire) and WirePlumber $(linked wireplumber)"
