#!/bin/sh
# Windows that float: a dialog whose parent is another program's window, one
# too large for the screen, and a window pinned to a corner of every
# workspace. $3 = tw-test-keys.
#
# The screen is 1280x720 and there are no gaps. The test client is 640x480
# when it may pick its size, so in the bottom right corner it is at 640,240.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'
visible='activated=0 suspended=0'
floats='fullscreen=0 tiled=0'

start_tw -d

# --- A dialog of another program's window ----------------------------------------
# The portal's file dialog names the window it is for by a handle that window
# gave out (xdg-foreign). It floats over it like that program's own.
start_client owner --export
wait_until "the window to be given a name" grep -q '^exported ' "$run_dir/owner.log"
handle=$(sed -n 's/^exported //p' "$run_dir/owner.log")
size=$(current_size owner)
start_client picker --import "$handle"
expect_state picker "configure 0x0 $on $floats" "a dialog of another program's window to float"
expect_state owner "configure $size $visible" "the window it is for to stay where it is"
press super+q
expect_line picker closed "Mod+Q to close the dialog"

# GTK names the parent only after its first commit: it has been told a
# column's size by then, and is told to pick its own before it has drawn.
start_client late --import-late "$handle"
expect_state late "configure 0x0 $on $floats" "a dialog that names its parent late to float"
grep -q '^configure 640x720 .* tiled=1' "$run_dir/late.log" ||
	fail "the late dialog was not first told a column's size: this tests nothing"
press super+q
expect_line late closed "Mod+Q to close it"

# A name nobody gave out is no parent.
start_client lost --import nothing
expect_state lost "$on fullscreen=0 tiled=1" "a window with a made-up parent to be tiled"
press super+q
expect_line lost closed "Mod+Q to close it"

# A window that has given itself a name and is a window no more, while its
# surface stays, was used after it was freed (the patches to wlroots).
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$client_bin" --export-gone ||
	fail "tw did not outlive a parent that had gone"

# --- Larger than the screen --------------------------------------------------------
TW_TEST_OWN_SIZE=1000x900 start_client tall --import "$handle"
expect_state tall "configure 1000x720 $on" "a dialog higher than the screen to be asked to fit"
grep -q '^configure 0x0 ' "$run_dir/tall.log" || fail "the dialog was not first let to pick its size"
press super+q
expect_line tall closed "Mod+Q to close it"
# One that then takes a smaller size of its own keeps it as the focus moves.
TW_TEST_SHRINK=1 TW_TEST_OWN_SIZE=1000x900 start_client less --import "$handle"
expect_line less shrunk "a dialog asked to fit to take a size of its own"
expect_state less "configure 500x300 $on" "it to be left at that size"
press super+2 super+1
wait_until "the focus to have gone and come back" sh -c "[ \$(grep -c '^keyboard enter' '$run_dir/less.log') = 2 ]"
expect_state less "configure 500x300 $on" "it to still be"
press super+q
expect_line less closed "Mod+Q to close it"
# One of a fixed size cannot, and is not asked to.
start_client fixed --fixed 1000x900
expect_state fixed "configure 0x0 $on" "a dialog of a fixed size to float"
press super+q
expect_line fixed closed "Mod+Q to close it"
if grep -q '^configure 1000x720' "$run_dir/fixed.log"; then
	fail "a dialog of a fixed size was asked for another"
fi

# --- Pinned: Firefox's Picture-in-Picture --------------------------------------------
# Not under the pointer, which is to come onto it.
pointer_to 100 100
TW_TEST_APP_ID=firefox TW_TEST_TITLE=Picture-in-Picture start_client pip
expect_state pip "configure 0x0 $visible $floats" "the pinned window to open in view without the focus"
expect_state owner "$on" "the window it opened beside to keep the focus"
pointer_to 660 250
expect_line pip "pointer enter 20 10" "it to be in the bottom right corner"
expect_state pip "$on" "the pointer over it to give it the focus"

# It is on every workspace, and the focus is not: workspace 2 is empty.
press super+2
expect_state owner "suspended=1" "workspace 1 to be hidden"
expect_state pip "$visible" "the pinned window to come along without the focus"
start_client two
expect_state two "$on" "a window on workspace 2"
pointer_to 100 100
expect_line two "pointer enter 100 100" "the pointer to be over the window"
point=$(lines pip)
pointer_to 660 250
pip_entered() { since pip "$point" | grep -qx "pointer enter $1"; }
wait_until "it to be in the same corner here" pip_entered "20 10"
pointer_to 100 100
expect_state two "$on" "the window to have the focus again"
press super+1
expect_state owner "$on" "the focus to go to the window on workspace 1, not to it"
expect_state pip "suspended=0" "it to have come back too"

# Nothing gives it the focus but the pointer: closing the last window beside
# it leaves nothing focused, and Mod+Q then closes nothing.
press super+2 super+q
expect_line two closed "Mod+Q to close the window on workspace 2"
press super+q super+1
expect_state owner "$on" "the focus to be back on workspace 1"
if grep -q '^closed' "$run_dir/pip.log"; then
	fail "Mod+Q closed the pinned window, which did not have the focus"
fi

# A fullscreen window has the screen to itself.
press super+shift+f
expect_state owner "$on fullscreen=1" "the window to be fullscreen"
expect_state pip "suspended=1" "the pinned window to be out of its way"
press super+shift+f
expect_state owner "$on fullscreen=0" "the window to leave fullscreen"
expect_state pip "$visible" "the pinned window to be back"

# In the overview it has a card on the workspace it was on, and stays there
# until the overview closes.
opened() { grep -c "overview $1\$" "$run_dir/tw.log" || true; }
press super+o
wait_until "the overview to open" test "$(opened open)" = 1
expect_state pip "suspended=0" "it to be shown there"
press Escape
wait_until "the overview to close" test "$(opened closed)" = 1
expect_state pip "$visible" "it to be there after the overview"

# Dropped in another part of the screen, it goes to the corner there.
press super+1
pointer_to 700 300
press hold:super down "move:200,100:$screen_size" up hold:
pointer_to 1200 700
point=$(lines pip)
pointer_to 30 40
wait_until "it to be in the top left corner" pip_entered "30 40"
press super+3
point=$(lines pip)
pointer_to 1200 700
pointer_to 31 41
wait_until "it to keep that corner on another workspace" pip_entered "31 41"
press super+q
expect_line pip closed "Mod+Q to close it once it has the focus"

stop_tw
echo "ok: a dialog of another program, one too large for the screen, a window pinned to a corner"
