#!/bin/sh
# tw-shot and the keys that run it: the screen with the focus, the window with
# the focus, and a part of the screen drawn with the mouse, or a window
# clicked; each saved whole in the pictures folder, left on the clipboard, and
# said so in a notification; and nothing of that when none was taken.
#
# Two headless screens, as in outputs.sh: HEADLESS-2 on the left with the
# focus, HEADLESS-1 on the right.
#
# $3 = tw-test-keys, $4 = tw-shot, $5 = shot-test, which says what is in a PNG,
# $6 = tw-test-clip, $7 = tw-monitors.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
shot_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
look_bin=$5
clip_bin=$6
monitors_bin=$7
export WLR_HEADLESS_OUTPUTS=2
screen_size=2560,720

on='activated=1 suspended=0'
red=ff2020 green=20c020 blue=2020ff

# tw's keys run the real one, in a home of the test's own.
home=$run_dir/home
mkdir "$home"
fake_program tw-shot "HOME='$home' XDG_CONFIG_HOME= exec '$shot_bin' -d \"\$@\" >>'$run_dir/shot.log' 2>&1"
fake_program notify-send "for last; do :; done; echo \"\$last\" >>'$run_dir/notify.log'"
: >"$run_dir/notify.log"
: >"$run_dir/shot.log"

# open <name> <colour> [client mode]
open() {
	name=$1
	TW_TEST_COLOR=$2
	export TW_TEST_COLOR
	shift 2
	start_client "$name" "$@"
	unset TW_TEST_COLOR
}
said() { [ "$(wc -l <"$run_dir/notify.log")" = "$1" ]; }
# taken <n> <description>: the n-th picture is there; $shot is its path.
taken() {
	wait_until "$2" said "$1"
	[ "$(tail -n 1 "$run_dir/notify.log")" = "Screenshot saved and copied" ] ||
		fail "the notification says something else"
	shot=$(grep '^/' "$run_dir/shot.log" | tail -n 1)
	[ -s "$shot" ] || fail "no file $shot"
	[ "$(grep -c '^/' "$run_dir/shot.log")" = "$1" ] || fail "not $1 pictures"
}
# holds <what it is to be> [x,y]...: size, and colours at places in it.
holds() {
	expected=$1
	shift
	found=$("$look_bin" "$shot" "$@" | head -n 1)
	[ "$found" = "$expected" ] || fail "$shot is '$found', not '$expected'"
}
# The bytes on the clipboard are the file's.
copied() {
	pasted=$(XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" paste image/png)
	[ "$pasted" = "formats: image/png
paste image/png: $("$look_bin" "$shot" | tail -n 1)" ] ||
		fail "the clipboard has '$pasted', not the picture"
}
shown() { grep -c '^showing ' "$run_dir/shot.log" || true; }
gone() { [ "$(grep -c '^cancelled$' "$run_dir/shot.log")" = "$1" ]; }
# region: the key, and both screens' pictures up.
region() {
	before=$(shown)
	press shift+Print
	wait_until "the pictures of both screens to show" up "$before"
}
up() { [ "$(shown)" = $(($1 + 2)) ]; }

start_tw -d

# --- No window ------------------------------------------------------------------
press ctrl+Print
wait_until "a window's picture to be refused with none there" \
	grep -q 'no window has the focus' "$run_dir/shot.log"

# --- The screen and the window with the focus --------------------------------------
# HEADLESS-2: red | green, half of 1280 each.
open left "$red"
open right "$green"
expect_state right "$on" "the second window to have the focus"
wait_settled
pointer_to 900 100
press ctrl+shift+Print
taken 1 "the picture of the screen"
# The one with the focus, as large as it is, without the pointer in it.
holds "1280x720 $red $green $green" 100,100 900,100 1279,719
copied
case $shot in
"$home"/Pictures/20[0-9][0-9]-[01][0-9]-[0-3][0-9]_[0-2][0-9]-[0-5][0-9]-[0-6][0-9]*.png) ;;
*) fail "the picture is called $shot" ;;
esac
[ "$(ls -A "$home/Pictures" | wc -l)" = 1 ] || fail "something was left beside the picture"

press ctrl+Print
taken 2 "the picture of the window"
holds "640x720 $green $green" 0,0 639,719
copied

# Two in the same second keep both.
press ctrl+shift+Print
taken 3 "a third picture"
press ctrl+shift+Print
taken 4 "a fourth, right after"
[ "$(ls -A "$home/Pictures" | wc -l)" = 4 ] || fail "a picture took another's name"

# --- A part of the screen --------------------------------------------------------------
region
press "move:540,100:$screen_size" down "move:700,150:$screen_size" "move:740,200:$screen_size" up
taken 5 "the part that was drawn"
holds "200x100 $red $red $green $green" 0,0 99,99 100,0 199,99
copied
# The screen is the windows' again.
point=$(lines left)
pointer_to 101 101
entered() { since left "$point" | grep -q '^pointer enter 101 101'; }
wait_until "the mouse to reach the windows again" entered

# Frozen: what is taken was there when the key was pressed.
region
press super+q
expect_line left closed "a window to close behind the picture"
press "move:400,300:$screen_size" down "move:300,200:$screen_size" up
taken 6 "a part drawn from the lower right"
holds "100x100 $red $red" 0,0 99,99

# A click takes the window there, a dialog before what is behind it.
open left "$red"
wait_settled # before the dialog, which moves no column
open dialog "$blue" --fixed
expect_state dialog "$on" "the dialog to float in the middle"
region
press "move:640,360:$screen_size" click
taken 7 "the dialog that was clicked"
holds "300x200 $blue $blue" 0,0 299,199
region
press "move:640,100:$screen_size" "move:641,101:$screen_size" down "move:642,101:$screen_size" up
taken 8 "the window that was clicked, the mouse not quite still"
case $("$look_bin" "$shot" 0,0) in
"640x720 "*) ;;
*) fail "the window clicked is $("$look_bin" "$shot" 0,0)" ;;
esac
press super+q
expect_line dialog closed "Mod+Q to close the dialog"

# On the other screen, and no further than its edge.
region
press "move:1380,100:$screen_size" down "move:1200,50:$screen_size" up
taken 9 "a part of the other screen"
[ "$("$look_bin" "$shot" | head -n 1)" = 100x50 ] || fail "the part is $("$look_bin" "$shot")"
region
pointer_to 1400 100
press Return
taken 10 "Return to take the whole screen under the mouse"
[ "$("$look_bin" "$shot" | head -n 1)" = 1280x720 ] || fail "the whole screen is not"
pointer_to 100 100

# --- None after all ----------------------------------------------------------------------
region
press Escape
wait_until "Escape to take none" gone 1
region
press click:273
wait_until "a right click to take none" gone 2
# An empty screen has nothing to click.
region
press "move:1400,100:$screen_size" click
press shift+Print
closed_again() { ! kill -0 "$(cat "$run_dir/tw-shot.pid")" 2>/dev/null; }
wait_until "the key again to close it" closed_again
pointer_to 900 100
expect_keyboard left enter "the keyboard to be the windows' again"
said 10 || fail "a picture that was not taken was announced"
[ "$(ls -A "$home/Pictures" | wc -l)" = 10 ] || fail "a picture was saved after all"
# What was copied before is still there.
copied

# --- Only said, for another program (tw-shot choose) -----------------------------------------
# choose <what is pressed>...: what it says and how it ends, in $chose.
choose() {
	before=$(shown)
	(
		status=0
		XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$shot_bin" -d choose \
			2>>"$run_dir/shot.log" || status=$?
		echo "ended $status"
	) >"$run_dir/choice" &
	chooser=$!
	wait_until "the pictures of both screens to show" up "$before"
	press "$@"
	wait "$chooser"
	chose=$(cat "$run_dir/choice")
}
choose "move:1380,100:$screen_size" down "move:1480,150:$screen_size" up
[ "$chose" = "region HEADLESS-1 100 100 100 50
ended 0" ] || fail "a part drawn is said to be '$chose'"
choose "move:100,100:$screen_size" click
case $chose in
"window "[1-9]*" HEADLESS-2 0 0 "[0-9]*" 720
ended 0") ;;
*) fail "a window clicked is said to be '$chose'" ;;
esac
choose Escape
[ "$chose" = "ended 1" ] || fail "nothing chosen is said to be '$chose'"
[ "$(ls -A "$home/Pictures" | wc -l)" = 10 ] || fail "choosing alone saved a picture"

# --- Where they go --------------------------------------------------------------------------
mkdir "$home/.config"
echo 'XDG_PICTURES_DIR="$HOME/My pictures"' >"$home/.config/user-dirs.dirs"
press ctrl+shift+Print
taken 11 "a picture in the folder the user chose"
[ "${shot%/*}" = "$home/My pictures" ] || fail "it went to $shot"
# Nowhere to put it: nothing is said to be saved, and it is copied all the same.
echo "XDG_PICTURES_DIR=\"$run_dir/shot.log/x\"" >"$home/.config/user-dirs.dirs"
press ctrl+shift+Print
wait_until "it to say that it cannot be saved" grep -q 'cannot save it' "$run_dir/shot.log"
rm "$home/.config/user-dirs.dirs"

# --- A screen at scale 1.25 -------------------------------------------------------------------
# 1024x576 logical pixels: what is taken are the screen's own. The kept
# settings of tw-monitors are how it gets there.
config=$run_dir/config
mkdir "$config"
printf 'HEADLESS-2\ton\t1280x720@0\t1.25\t0,0\nHEADLESS-1\ton\t1280x720@0\t1.00\t1024,0\n' \
	>"$config/tw-monitors"
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 XDG_CONFIG_HOME="$config" \
	"$monitors_bin" --apply || fail "the scale could not be set"
expect_state left "^configure 512x576 " "the windows to be laid out at that scale"
wait_settled
screen_size=2304,720
region
press "move:100,100:$screen_size" down "move:180,180:$screen_size" up
taken 12 "a part of the scaled screen"
[ "$("$look_bin" "$shot" | head -n 1)" = 100x100 ] || fail "80 logical pixels are $("$look_bin" "$shot")"
press ctrl+Print
taken 13 "the window on the scaled screen"
holds "640x720 $red $red" 0,0 639,719

stop_tw
echo "ok: the screen, a window, a part, a click; saved, copied, said; none taken; the user's folder; a scaled screen"
