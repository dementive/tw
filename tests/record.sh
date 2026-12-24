#!/bin/sh
# tw-clip and the keys that run it: the screen with the focus, the window with
# the focus, and what `tw-shot choose` says was chosen, each as a video that is
# then decoded: its size, its length, its colours before and after something
# changed, and its sound. Then every way a recording ends: the key, SIGTERM,
# the lock, the window or the screen going, tw going, a file that cannot grow,
# and the program being killed, after which what there is still plays.
#
# The processor makes these videos, as no card draws them (render.sh has the
# card's). `pw-record` is a stand-in that plays a tone in time: PipeWire itself
# is sound.sh's. tw-shot's choosing is one too, but for once. Skipped where ffmpeg has no
# H.264 encoder.
#
# $3 = tw-test-keys, $4 = tw-clip, $5 = record-test, which judges a video,
# $6 = tw-test-clip, $7 = tw-test-radios, logind for the keyboard's light,
# $8 = tw-shot.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
clip_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
look_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")
paste_bin=$6
radios_bin=$(cd "$(dirname "$7")" && pwd)/$(basename "$7")
shot_bin=$(cd "$(dirname "$8")" && pwd)/$(basename "$8")
export WLR_HEADLESS_OUTPUTS=2

on='activated=1 suspended=0'
red=ff2020 green=20c020 blue=2020ff

home=$run_dir/home
videos="$home/My Videos"
lights=$run_dir/lights
light=$lights/class/leds/input7::scrolllock
mkdir -p "$home/.config" "$light"
echo 'XDG_VIDEOS_DIR="$HOME/My Videos"' >"$home/.config/user-dirs.dirs"
echo 0 >"$light/brightness"
: >"$run_dir/clip.log"
: >"$run_dir/notify.log"

# A bus of the test's own with a logind on it, for the light.
bus=
if command -v dbus-daemon >/dev/null 2>&1; then
	cat >"$run_dir/bus.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>system</type>
  <listen>unix:path=$run_dir/bus</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
	dbus-daemon --config-file="$run_dir/bus.conf" --nofork >"$run_dir/bus.log" 2>&1 &
	client_pids="$client_pids $!"
	wait_until "the bus" test -S "$run_dir/bus"
	DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/bus" \
		"$radios_bin" logind "$lights" >"$run_dir/logind.log" 2>&1 &
	client_pids="$client_pids $!"
	wait_until "the stand-in for logind" grep -qx ready "$run_dir/logind.log"
	bus=1
fi

# tw's keys run the real one, in a home of the test's own.
fake_program tw-clip "export HOME='$home' XDG_CONFIG_HOME= TW_SYS='$lights' DBUS_SYSTEM_BUS_ADDRESS='unix:path=$run_dir/bus'
exec '$clip_bin' -d \"\$@\" >>'$run_dir/clip.log' 2>&1"
fake_program notify-send "title=; for last; do before=\$title title=\$last; done
echo \"\$before: \$title\" >>'$run_dir/notify.log'"
fake_program pw-record "exec '$look_bin' tone 440"
chooser() {
	fake_program tw-shot "[ \"\$1\" = choose ] || exit 2
[ -e '$run_dir/choice' ] || exit 1
while read line; do echo \"\$line\"; done <'$run_dir/choice'"
}
chooser

open() { # <name> <colour> [client mode]
	name=$1
	TW_TEST_COLOR=$2
	export TW_TEST_COLOR
	shift 2
	start_client "$name" "$@"
	unset TW_TEST_COLOR
}
count() { grep -c "$1" "$run_dir/clip.log" || true; }
more() { [ "$(count "$1")" -gt "$2" ]; }
# record <key>: and the recording has begun. $began is when, in nanoseconds.
record() {
	first=$(count '^first picture$')
	press "$1"
	tries=0
	until more '^first picture$' "$first"; do
		if grep -q 'has no H.264 encoder' "$run_dir/clip.log"; then
			echo "skipped: ffmpeg has no H.264 encoder"
			exit 77
		fi
		tries=$((tries + 1))
		[ "$tries" -le 400 ] || fail "timed out waiting for a recording to begin after $1"
		sleep 0.05
	done
	began=$(date +%s%N)
}
passed() { echo $((($(date +%s%N) - began) / 1000000)); } # ms since then
said() { [ "$(wc -l <"$run_dir/notify.log")" -ge "$1" ]; }
videos_said=0
# saved <what the notification says, a pattern> <description>: the recording
# is over; $video is its file.
saved() {
	videos_said=$((videos_said + 1))
	wait_until "$2" said "$videos_said"
	line=$(tail -n 1 "$run_dir/notify.log")
	case $line in
	$1) ;;
	*) fail "the notification says '$line', not '$1'" ;;
	esac
	video=$(grep '^/' "$run_dir/clip.log" | tail -n 1)
	[ -s "$video" ] || fail "no file $video"
}
# plays <size> <at least ms> <at most ms> [ms:x,y=colour]...
plays() {
	size=$1 least=$2 most=$3
	shift 3
	found=$("$look_bin" look "$video" "$@" 2>&1) || fail "$video: $found"
	case $found in
	"$size "*", sound "*) ;;
	*) fail "$video is '$found', not $size with sound" ;;
	esac
	set -- $found
	{ [ "$2" -ge "$least" ] && [ "$2" -le "$most" ]; } ||
		fail "$video is $2 ms long, not $least to $most"
	# The sound is as long as the picture.
	off=$(($7 - $2))
	{ [ "$off" -ge -400 ] && [ "$off" -le 400 ]; } || fail "$video: $found"
	hertz=$9 pictures=$4
}
lit() { [ "$(cat "$light/brightness")" = "$1" ]; }

start_tw -d

# --- Nothing to record ---------------------------------------------------------
press super+ctrl+Print
videos_said=1
wait_until "a recording to be refused with no window there" said 1
grep -qx 'Not recorded: No window has the focus' "$run_dir/notify.log" ||
	fail "it is not said why nothing is recorded"
press super+shift+Print
wait_until "nothing to be recorded when nothing is chosen" grep -qx cancelled "$run_dir/clip.log"
[ ! -e "$videos" ] || fail "a folder was made for nothing"

# --- The screen with the focus ---------------------------------------------------
# HEADLESS-2: red | nothing, then red | green.
open left "$red"
wait_settled
record super+Print
[ -z "$bus" ] || wait_until "the keyboard's light to be on" lit 1
sleep 0.6
changed=$(passed)
open right "$green"
wait_settled
settled=$(passed)
sleep 1
press super+Print
length=$(passed)
saved "Recording saved and copied: 20[0-9][0-9]-*.mp4, 0:0[0-9]" "the recording to be saved"
plays 1280x720 $((length - 700)) $((length + 700)) \
	"$((changed / 2)):100,100=$red" "$((settled + 500)):100,100=$red" "$((settled + 500)):900,100=$green"
{ [ "$hertz" -gt 430 ] && [ "$hertz" -lt 450 ]; } || fail "the sound is $hertz Hz, not 440"
[ -z "$bus" ] || wait_until "the keyboard's light to be off" lit 0
case $video in
"$videos"/20[0-9][0-9]-[01][0-9]-[0-3][0-9]_[0-2][0-9]-[0-5][0-9]-[0-6][0-9]*.mp4) ;;
*) fail "the video is called $video" ;;
esac
# A file for a file manager and a browser, a name for a terminal.
escaped=$(echo "$video" | sed 's/ /%20/')
clipboard() { XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$paste_bin" "$@"; }
uri=$(clipboard paste text/uri-list) name=$(clipboard paste "text/plain;charset=utf-8")
# What it should be, in the same words: a long one is said as a sum.
clipboard copy "text/uri-list=file://$escaped$(printf '\r')
" "text/plain;charset=utf-8=$video" >"$run_dir/copied.log" &
client_pids="$client_pids $!"
expect_line copied ready "the test's own copy"
same_as() { # <what was pasted> <type>
	grep -qxF "content ${1#*paste }" "$run_dir/copied.log" ||
		fail "the clipboard has '$1' of $2, not $(cat "$run_dir/copied.log")"
}
same_as "$uri" text/uri-list
same_as "$name" text/plain
# The dot was gone before the first picture, and was not on this screen after.
[ "$(count '^dot: in the middle$')" -ge 1 ] || fail "no dot said that it began"

# --- A screen that stands still ----------------------------------------------------
# A picture now and then, and as long a video as any; and what happens after it
# has stood still is where it belongs, not at the end of what was written then.
record super+Print
sleep 4.6
[ "$(count '^ended')" = 1 ] || fail "a screen that stood still ended the recording"
moved=$(passed)
press super+shift+f
expect_state right "fullscreen=1" "the window to cover the screen"
covered=$(passed)
sleep 1
press super+Print
length=$(passed)
saved "Recording saved and copied: *" "the second recording to be saved"
plays 1280x720 $((length - 700)) $((length + 700)) \
	"$((moved - 100)):100,100=$red" "$((covered + 300)):100,100=$green"
[ "$pictures" -le 60 ] || fail "$pictures pictures of a screen that stood still"
press super+shift+f

# --- The window with the focus -------------------------------------------------------
# On its own, though another covers the screen; and at its first size, however
# it changes.
record super+ctrl+Print
sleep 0.6
press super+f
wait_until "the window to be another size" grep -q '^take: 1280x720$' "$run_dir/clip.log"
sleep 1
[ "$(count '^ended')" = 2 ] || fail "a window that changed its size ended the recording"
press super+Print
saved "Recording saved and copied: *" "the window's recording to be saved"
plays 640x720 1000 20000 "100:320,360=$green" "100:0,0=$green" "20000:320,360=$green" "20000:320,20=000000"
press super+f

# It goes, and the recording with it.
record super+ctrl+Print
sleep 0.5
kill "$last_client_pid"
saved "Recording saved and copied: The window has gone. *" "the recording of a window that went"
plays 640x720 100 20000 "100:320,360=$green"

# --- What was chosen ---------------------------------------------------------------------
wait_settled
echo "region HEADLESS-2 540 101 201 99" >"$run_dir/choice"
open right "$blue"
wait_settled
record super+shift+Print
sleep 0.6
[ "$(count '^200x98 ')" = 1 ] || fail "the video is not as large as the part"
press super+shift+Print
saved "Recording saved and copied: *" "the part's recording to be saved"
plays 200x98 100 20000 "200:90,50=$red" "200:110,50=$blue"

# Chosen with the mouse, with tw-shot itself.
fake_program tw-shot "exec '$shot_bin' -d \"\$@\" 2>>'$run_dir/shot.log'"
: >"$run_dir/shot.log"
shown() { [ "$(grep -c '^showing ' "$run_dir/shot.log")" = "$1" ]; }
first=$(count '^first picture$')
press super+shift+Print
wait_until "the screens to stand still for the choice" shown 2
press move:540,100:2560,720 down move:600,150:2560,720 move:740,200:2560,720 up
wait_until "the chosen part's recording to begin" more '^first picture$' "$first"
sleep 0.6
press super+shift+Print
saved "Recording saved and copied: *" "the chosen part's recording to be saved"
plays 200x100 100 20000 "200:90,50=$red" "200:110,50=$blue"
chooser

# The screen changes under it: what was chosen is not there any more.
record super+shift+Print
sleep 0.4
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --screen-size 1000 600 ||
	fail "the screens did not take the size"
saved "Recording saved and copied: The screen changed its size. *" "the part's recording to end"
plays 200x98 100 20000 "200:90,50=$red"

# --- A screen that changes and goes -------------------------------------------------------------
record super+Print
sleep 0.5
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --screen-size 1280 720 ||
	fail "the screens did not take the size"
wait_settled
sleep 1
press super+Print
saved "Recording saved and copied: *" "the recording of a screen that changed its size"
# 1280x720 in 1000x600: black above and below.
plays 1000x600 1000 20000 "100:100,100=$red" "100:900,2=$blue" "20000:100,300=$red" "20000:500,4=000000"

# --- SIGTERM, and a second start while it is finished ------------------------------------------------
record super+Print
sleep 0.5
read pid <"$run_dir/tw-clip.pid"
kill -TERM "$pid"
saved "Recording saved and copied: *" "SIGTERM to end it"
plays 1280x720 100 20000
record super+Print
sleep 0.3
first=$(count '^first picture$')
ended=$(count '^ended')
press super+Print
wait_until "the recording to end" more '^ended' "$ended"
press super+Print
wait_until "another to begin while the first may be finishing" more '^first picture$' "$first"
wait_until "the first to be saved" said $((videos_said + 1))
[ -z "$bus" ] || lit 1 || fail "the first put out the light of the second"
press super+Print
wait_until "both to be saved" said $((videos_said + 2))
videos_said=$((videos_said + 1))
saved "Recording saved and copied: *" "the second of the two"
plays 1280x720 0 20000

# --- The program killed ---------------------------------------------------------------------------------
record super+Print
sleep 5
recorder() { sed -n 's/^recorder: //p' "$run_dir/clip.log" | tail -n 1; }
kill -KILL "$(recorder)"
saved "Recording cut short: The recorder crashed. *" "the process that waits to say so"
found=$("$look_bin" look "$video" "1000:100,100=$red" "1000:900,100=$blue" 2>&1) || fail "$video: $found"
set -- $found
# The screen stood still, so it is the sound that says how much is left.
[ "$7" -ge 1500 ] || fail "$video is '$found' after five seconds"

# After the end, as a driver may on its way out: what is finished stays as it is.
# With tw held still the recorder is there until it is killed.
record super+Print
sleep 0.5
closed=$(count '^the file is closed$')
read pid <"$run_dir/tw-clip.pid"
kill -STOP "$tw_pid"
kill -TERM "$pid"
wait_until "the file to be finished" more '^the file is closed$' "$closed"
kill -KILL "$(recorder)"
kill -CONT "$tw_pid"
saved "Recording saved: 20*" "what was finished to be said to be saved"
plays 1280x720 100 20000 "100:100,100=$red"

# Right after the beginning there is nothing yet that plays, and nothing is left.
record super+Print
before=$(ls "$videos" | wc -l)
kill -KILL "$(recorder)"
videos_said=$((videos_said + 1))
wait_until "that to be said too" said "$videos_said"
case $(tail -n 1 "$run_dir/notify.log") in
"Not recorded: The recorder crashed as it began")
	[ "$(ls "$videos" | wc -l)" = $((before - 1)) ] || fail "a file that does not play was left" ;;
"Recording cut short: "*) ;; # a machine so slow that two seconds had gone by
*) fail "it is said: $(tail -n 1 "$run_dir/notify.log")" ;;
esac

# Before the first picture, as a graphics driver may do to it: once more, by
# the processor.
died=$(count '^the recorder died')
first=$(count '^first picture$')
started=$(count '^recorder: ')
press super+Print
wait_until "another recorder" more '^recorder: ' "$started"
if kill -KILL "$(recorder)" && ! more '^first picture$' "$first"; then
	wait_until "it to be missed" more '^the recorder died' "$died"
	wait_until "the second try to record" more '^first picture$' "$first"
	sleep 0.5
	press super+Print
	saved "Recording saved and copied: *" "the second try to be saved"
	plays 1280x720 100 20000 "100:100,100=$red"
else
	saved "Recording cut short: *" "a recorder that was quicker than this test"
fi

# --- A file that cannot grow ------------------------------------------------------------------------------
# A drive that is full says it in another word, on the same way out. Not from
# the start: the memory pictures go through is held to the limit too.
if command -v prlimit >/dev/null 2>&1; then
	# Both of the pictures it goes by turns through are there by then.
	placed=$(count '^take: place')
	record super+Print
	wait_until "the memory for its pictures" more '^take: place' "$((placed + 1))"
	prlimit --pid "$(recorder)" --fsize=50000 || fail "could not limit the file"
	saved "Recording cut short: File too large. *" "a file that cannot grow to end it"
	"$look_bin" look "$video" "1000:100,100=$red" >"$run_dir/look.log" ||
		fail "what was written before it does not play"

	# Before the second is there, no more pictures come: that is not gone on with
	# as if all were well: it ends after five seconds, and what it then writes is
	# too large. It takes the limit in a sixtieth of a second to see that.
	record super+Print
	prlimit --pid "$(recorder)" --fsize=50000 || fail "could not limit the file"
	saved "Recording cut short: File too large. *" "that to end it too"
fi

# --- The lock ---------------------------------------------------------------------------------------------------
record super+Print
sleep 0.5
start_client locker --lock
saved "Recording saved and copied: The session was locked. *" "the lock to end the recording"
plays 1280x720 100 20000 "20000:100,100=$red" "20000:900,100=$blue"
# Nor is anything recorded that is begun behind it, which no key does.
before=$(ls "$videos" | wc -l)
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 HOME="$home" XDG_CONFIG_HOME= TW_SYS="$lights" \
	PATH="$bin_dir:$PATH" "$clip_bin" -d screen >"$run_dir/behind.log" 2>&1 &&
	fail "the lock screen was recorded"
grep -q 'The session was locked' "$run_dir/behind.log" || fail "refused for another reason"
[ "$(ls "$videos" | wc -l)" = "$before" ] || fail "a file was made behind the lock"
videos_said=$((videos_said + 1))
press Return
expect_line locker unlocked "the session to be unlocked"

# --- tw going -----------------------------------------------------------------------------------------------------
record super+Print
sleep 0.5
stop_tw
saved "Recording saved: *" "the recording to be saved as tw goes"
plays 1280x720 100 20000 "100:100,100=$red"

# --- Nobody there ------------------------------------------------------------------------------------------------
# The screen stays on for as long as it is recorded, and goes off after that.
start_tw -d -b 2
TW_TEST_COLOR=$red start_client left
expect_state left "$on" "the window to be on the screen"
record super+Print
sleep 4
last_line_matches left configure 'suspended=0' || fail "the screen went off while it was recorded"
kill -TERM "$(cat "$run_dir/tw-clip.pid")"
saved "Recording saved and copied: *" "the recording that nobody watched"
expect_state left "suspended=1" "the screen to go off after it"
stop_tw

if grep -q 'Sanitizer\|runtime error' "$run_dir/clip.log"; then
	fail "sanitizer report"
fi
echo "ok: recordings of the screen, a window and a part, and every way they end"
