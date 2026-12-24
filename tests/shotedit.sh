#!/bin/sh
# tw-shot-edit: what Print opens. A part that is drawn and then changed, saved at
# once or taken to the editor; there marked, cropped, undone, saved and copied,
# and left with a question only if something would be lost; and nothing at all
# while the session is locked. Scrolling through a window is shotscroll.sh.
#
# $3 = tw-test-keys, $4 = tw-shot, $5 = shot-test, which says what is in a PNG,
# $6 = tw-test-clip, $7 = tw-shot-edit, which tw-shot starts from beside itself.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
shot_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
look_bin=$5
clip_bin=$6

on='activated=1 suspended=0'
red=ff2020

. "$(dirname "$0")/shotlib.sh"

# The part drawn below, 200x100 from 100,100.
draw_part() {
	does '^worded' "the chooser" Print
	does '^held 200x100' "a part to be held" \
		"move:100,100:$screen_size" down "move:150,150:$screen_size" "move:300,200:$screen_size" up
}
# The editor has the keyboard. Its picture of 200x100 is at 540,319 there.
editor() {
	draw_part
	editors
	press Return
	opened
}
# left <description>: the editor is gone, and the window has the keyboard.
left() { closes under "$1"; }

start_tw -d
TW_TEST_COLOR=$red start_client under
expect_state under "$on" "the window to have the focus"
wait_settled

# --- Changed, and saved at once ------------------------------------------------------
draw_part
does '^held 200x100' "an arrow to move it" Right
does '^held 201x100' "Shift and an arrow to make it wider" shift+Right
does '^held 201x110' "Ctrl and Shift to make it ten higher" ctrl+shift+Down
# By its upper left corner, at 101,100.
does '^held 151x80' "a corner to be pulled" \
	"move:101,100:$screen_size" down "move:120,110:$screen_size" "move:151,130:$screen_size" up
press space
wait_until "Space to save it" announced 1
[ "$(tail -n 1 "$run_dir/notify.log")" = "Screenshot saved and copied" ] || fail "not said to be saved"
[ "$(size)" = 151x80 ] || fail "it is $(size)"
[ "$(colour 0,0)" = "$red" ] || fail "it is $(colour 0,0)"
copied
# Space while a part is being drawn waits for it, and takes no whole screen.
does '^worded' "the chooser" Print
does '^held 200x100' "a part to be held" "move:100,100:$screen_size" down \
	"move:150,150:$screen_size" "move:200,180:$screen_size" space "move:300,200:$screen_size" up
press Escape
does '^cancelled' "Escape to end it" Escape
# Escape lets go of what is held, then ends it.
draw_part
press Escape
does '^cancelled' "Escape to end it" Escape
[ "$(files)" = 1 ] || fail "a picture was saved of nothing"
# A window that is clicked is held, and a second key takes it.
does '^worded' "the chooser" Print
does '^held 640x720' "the window to be held" "move:200,200:$screen_size" click
press space
wait_until "the window to be saved" announced 2
[ "$(size)" = 640x720 ] || fail "the window is $(size)"

# --- The editor -------------------------------------------------------------------------
editor
# A box from 20,20 to 180,80 of the picture, in the first colour.
press r 4 "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:720,399:$screen_size" up
does '^Saved as' "Ctrl+S to save" ctrl+s
[ "$(size)" = 200x100 ] || fail "the edited picture is $(size)"
[ "$(colour 100,50)" = "$red" ] || fail "inside the box it is $(colour 100,50)"
mark=$(colour 20,50)
[ "$mark" != "$red" ] || fail "there is no box"
does '^Copied' "Ctrl+C to copy" ctrl+c
copied
# Nothing would be lost: it closes, and is not announced as taken once more.
press Escape
left "Escape to close it"

# Undone and done again.
editor
press r 4 "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:720,399:$screen_size" up ctrl+z
does '^Saved as' "it to be saved without the box" ctrl+s
[ "$(colour 20,50)" = "$red" ] || fail "undone, it is still there"
press ctrl+shift+z
does '^Saved as' "it to be saved with the box" ctrl+s
[ "$(colour 20,50)" = "$mark" ] || fail "done again, it is not there"
# Cropped to 50x40 from 100,50. The box's lower line is at its foot.
press c "move:640,369:$screen_size" down "move:660,380:$screen_size" "move:690,409:$screen_size" up Return
does '^Saved as' "it to be saved cropped" ctrl+s
[ "$(size)" = 50x40 ] || fail "cropped, it is $(size)"
[ "$(colour 25,10) $(colour 25,30)" = "$red $mark" ] || fail "cropped, the box is not where it was"
press Escape
left "Escape to close it"

# Hidden: nothing of what was there, in the colours that were.
editor
press b "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:720,399:$screen_size" up
does '^Saved as' "it to be saved with a part hidden" ctrl+s
[ "$(colour 5,5)" = "$red" ] || fail "beside what is hidden it is $(colour 5,5)"
[ "$(colour 100,50)" != "$red" ] || fail "nothing is hidden"
press Escape
left "Escape to close it"

# What is saved is one state of it, not the number of its steps: a line drawn in
# place of a box that was saved and undone would be lost.
editor
press r 4 "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:720,399:$screen_size" up
does '^Saved as' "it to be saved with a box" ctrl+s
before=$(files)
press ctrl+z l "move:560,379:$screen_size" down "move:600,380:$screen_size" "move:720,349:$screen_size" up
press Escape s
left "S to save the line that was asked about"
[ "$(files)" = $((before + 1)) ] || fail "it did not ask about the line"

# A crop that is pulled again, and Escape in the middle of that: it is as it was
# before the pull, and still a crop.
editor
press c "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:660,399:$screen_size" up
press "move:610,370:$screen_size" down "move:620,375:$screen_size" Escape up Return
does '^Saved as' "it to be saved cropped" ctrl+s
[ "$(size)" = 100x60 ] || fail "cropped, pulled and let go of, it is $(size)"
press Escape
left "Escape to close it"

# Ctrl+S held down saves once. An arrow held down is one step to undo.
editor
before=$(files)
does '^Saved as' "it to be saved once" long:ctrl+s:1200
[ "$(files)" = $((before + 1)) ] || fail "a held key saved $(($(files) - before)) files"
press r 4 "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:640,379:$screen_size" up
press v "move:560,360:$screen_size" click long:Right:1200
does '^Saved as' "it to be saved with the box moved" ctrl+s
[ "$(colour 20,30)" = "$red" ] || fail "the arrow did not move the box"
press ctrl+z
does '^Saved as' "it to be saved with the box back" ctrl+s
[ "$(colour 20,30)" = "$mark" ] || fail "one undo did not take the box back"
press Escape
left "Escape to close it"

# With something to lose it asks: stay, then discard.
editor
before=$(files)
press l "move:560,339:$screen_size" down "move:600,380:$screen_size" "move:720,399:$screen_size" up
point=$(lines under)
press Escape Escape
does '^Saved as' "it to be there still" ctrl+s
[ "$(files)" = $((before + 1)) ] || fail "it did not stay"
press l "move:560,379:$screen_size" down "move:600,380:$screen_size" "move:720,349:$screen_size" up
press Escape d
left "D to discard it"
[ "$(files)" = $((before + 1)) ] || fail "what was discarded was saved"
since under "$point" | grep -q 'button' && fail "a click in the editor went to the window"

# Return is all at once.
announced 2 || fail "something was announced that Return did not end"
editor
press Return
wait_until "Return to save, copy and close" announced 3
[ "$(size)" = 200x100 ] || fail "with nothing changed it is $(size)"
copied
left "it to close"

# Another kind of file: JPEG where that was built, or PDF.
editor
press f
does '^Saved as' "another kind to be saved" ctrl+s
case $(newest):$(head -c 4 "$(newest)" | od -An -tx1 | tr -d ' \n') in
*.jpg:ffd8ff*) press f ctrl+s ;;
*.pdf:25504446) ;;
*) fail "$(newest) is not what it is called" ;;
esac
ends_in_pdf() { case $(newest) in *.pdf) ;; *) return 1 ;; esac; }
wait_until "a PDF" ends_in_pdf
press Escape
left "Escape to close it"

# A picture that is already there.
picture=$(ls "$home/Pictures"/*.png | head -n 1)
editors
run edit "$picture" &
opened
press Escape
left "Escape to close it, unchanged"
run edit /dev/null && fail "nothing was opened as a picture"

# --- Without the editor ---------------------------------------------------------------------
# Where it was not built, Print takes a picture all the same, as Shift+Print does.
cp "$shot_bin" "$run_dir/tw-shot-alone"
before=$(files)
showing=$(count '^showing')
PATH=/nowhere XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 HOME="$home" XDG_CONFIG_HOME= \
	"$run_dir/tw-shot-alone" -d pick >>"$log" 2>&1 &
alone=$!
wait_until "the screen to stand still without the editor" more '^showing' "$showing"
press "move:100,100:$screen_size" down "move:150,150:$screen_size" "move:300,200:$screen_size" up
wait "$alone" || fail "without the editor no picture was taken"
[ "$(files)" = $((before + 1)) ] || fail "without the editor no picture was saved"
[ "$(size)" = 200x100 ] || fail "without the editor it is $(size)"

# --- Locked ---------------------------------------------------------------------------------
before=$(files)
start_client locker --lock
expect_line locker locked "the session to be locked"
for what in screen region choose pick scroll; do
	run "$what" && fail "tw-shot $what took something of a locked session"
done
[ "$(files)" = "$before" ] || fail "a picture was saved of a locked session"
[ "$(count 'the session is locked\|no window has the focus')" -ge 5 ] || fail "it ended for another reason"

stop_tw
echo "ok: chosen and changed; marked, cropped, hidden, undone, saved, copied, asked; nothing while locked"
