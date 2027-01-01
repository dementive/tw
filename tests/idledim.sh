#!/bin/sh
# An OLED screen is darkened after a while without input, before it goes off
# (`oled` in machines.h: HEADLESS-1 is one, HEADLESS-2 is not). Input and a
# notification bring it back at once; a fullscreen window and a visible idle
# inhibitor keep it bright; what is under the shade can still be pointed at.
# $3 = tw-test-keys, $4 = tw-test-capture.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

bright=336699
dark=1f3d5c # dim_color's 0.4 of black over it

dims() { grep -c 'screen dimmed$' "$run_dir/tw.log" || true; }
dimmed_times() { [ "$(dims)" -ge "$1" ]; }
undims() { grep -c 'screen no longer dimmed$' "$run_dir/tw.log" || true; }
undimmed_times() { [ "$(undims)" -ge "$1" ]; }
# A key makes it bright. Pressed again for each look: on a busy machine the
# screen may be dark again before the picture of it is there.
key_brightens() { # <what>
	tries=0
	press x
	grab 100 100
	while ! near "$got" "$bright"; do
		tries=$((tries + 1))
		[ "$tries" -le 100 ] || fail "$1: $got, not $bright"
		press x
		grab 100 100
	done
}

start_tw -d -a 0 -i 1 -b 0
coloured a "$bright"
pixel 100 100 "$dark" "the screen after a second without input"
last_line_matches a configure "suspended=0" || fail "a dimmed screen told its window to stop drawing"

# Input: bright at once, and dark again the same time after it.
key_brightens "the screen after a key"
pixel 100 100 "$dark" "the screen a second after the key"

# A window that opens under a still pointer, on a dimmed screen, hears of it.
before=$(dims)
pointer_to 900 300
wait_until "the screen to be dimmed again" dimmed_times $((before + 1))
start_client under
wait_until "the pointer to enter a window opened under the shade" \
	grep -q '^pointer enter' "$run_dir/under.log"
pixel 100 100 "$dark" "the screen as a window opens without input"

# A notification is to be seen.
before=$(undims)
spawn_client note --notification
wait_until "a notification to brighten the screen" undimmed_times $((before + 1))
stop_tw

# Fullscreen, and a video: never. Not even one that began on a dimmed screen.
start_tw -d -a 0 -i 1 -b 0
coloured f "$bright"
press super+shift+f
expect_state f "fullscreen=1" "the window to go fullscreen"
before=$(dims)
sleep 2.5
[ "$(dims)" = "$before" ] || fail "the screen was dimmed under a fullscreen window"
press super+shift+f
pixel 100 100 "$dark" "the screen once the window has left fullscreen"
start_client video --inhibit
pixel 100 100 "$bright" "the screen as a video begins by itself"
before=$(dims)
sleep 2.5
[ "$(dims)" = "$before" ] || fail "the screen was dimmed under a visible idle inhibitor"
stop_tw

# The screen goes off after it was dimmed, and comes back bright.
start_tw -d -i 1 -b 3
coloured g "$bright"
wait_until "the screen to be dimmed" dimmed_times 1
expect_state g "suspended=1" "the screen to turn off after it was dimmed"
press x
expect_state g "suspended=0" "a key to turn the screen on"
key_brightens "the screen as it comes back on"
stop_tw

# Another kind of screen stays as it is, and alone it is not even timed.
WLR_HEADLESS_OUTPUTS=2
export WLR_HEADLESS_OUTPUTS
start_tw -d -a 0 -i 1 -b 0
coloured h "$bright"
wait_until "the OLED screen to be dimmed" dimmed_times 1
screen=HEADLESS-2
pixel 100 100 "$bright" "the screen that is no OLED, where the window is"
stop_tw
echo "ok: an OLED screen dimmed before it goes off, back at input, never under fullscreen or a video"
