#!/bin/sh
# Columns that hold several windows, floating dialogs, and a window that maps
# again. $3 = tw-test-keys.
# Windows are named a..d; the comments track the strip, with [x] focused and
# "b,c" meaning b above c in one column.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'
width() { size=$(current_size "$1"); echo "${size%x*}"; }
height() { size=$(current_size "$1"); echo "${size#*x}"; }

start_tw
start_client a
start_client b
start_client c
expect_state c "$on" "the third window to be focused"
expect_state a "suspended=1" "the first of three columns to be off-screen"
column_width=$(width c)
full_height=$(height c)
# Half a column, minus the gap and borders between the two windows.
halved() {
	[ "$(height "$1")" -le $((full_height / 2)) ] &&
		[ "$(height "$1")" -ge $((full_height / 2 - 12)) ]
}
full() { [ "$(height "$1")" = "$full_height" ]; }
# strip: a | b | [c]

# --- Joining a column ----------------------------------------------------------
press super+bracketleft
wait_until "a window that joined a column to get half the height" halved c
wait_until "the window it joined to shrink to half as well" halved b
[ "$(width c)" = "$column_width" ] || fail "joining a column changed the window's width"
expect_state c "$on" "the window to keep focus when it joins a column"
expect_state a "activated=0 suspended=0" "two columns to fit on screen"
# strip: a | b,[c]

# --- Focus and order within a column -------------------------------------------
press super+i
expect_state b "$on" "Mod+I to focus the window above"
press super+k
expect_state c "$on" "Mod+K to focus the window below"
press super+Up
expect_state b "$on" "Mod+Up to focus the window above"
press super+Down
expect_state c "$on" "Mod+Down to focus the window below"
press super+ctrl+i super+k # c moves above b, so the window below it is now b
expect_state b "$on" "Mod+Ctrl+I to move the window up within its column"
# strip: a | c,[b]

# --- Leaving a column ----------------------------------------------------------
press super+bracketright
wait_until "a window that left a column to get its full height back" full b
wait_until "the window left behind to get its full height back" full c
expect_state b "$on" "the window to keep focus when it leaves a column"
expect_state a "suspended=1" "three columns not to fit again"
# strip: a | c | [b]

# Mod+Comma pulls the window on the right in; Mod+Period pushes the focused
# window out. Neither moves the focus.
press super+j super+comma
wait_until "Mod+Comma to pull the neighbour into the focused column" halved b
expect_state c "$on" "focus to stay put when pulling a window in"
# strip: a | [c],b
press super+period
wait_until "Mod+Period to give the focused window its own column" full c
wait_until "the window left behind to get its full height back" full b
expect_state c "$on" "focus to stay on the window pushed out"
# strip: a | b | [c]

# --- Closing a window that shares a column -------------------------------------
press super+bracketleft
wait_until "the window to join the column again" halved c
press super+q
expect_line c closed "Mod+Q to close the focused window"
wait_until "the remaining window to get the whole column" full b
expect_state b "$on" "focus to stay within the column"
# strip: a | [b]

# --- Fullscreen takes a window out of a shared column --------------------------
start_client d
press super+bracketleft
wait_until "the new window to join a column" halved d
press super+shift+f
expect_state d "$on fullscreen=1" "a window in a shared column to go fullscreen"
wait_until "the window it shared with to get the whole column" full b
press super+shift+f
expect_state d "$on fullscreen=0" "the window to leave fullscreen"
wait_until "the window to come back at full column height" full d
# strip: a | b | [d]

# --- Floating dialogs ----------------------------------------------------------
size_d=$(current_size d)
start_client dialog --fixed
expect_state dialog "configure 0x0 $on" "a fixed-size window to float at its own size"
expect_keyboard dialog enter "the dialog to take the keyboard"
expect_state d "activated=0 suspended=0" "the window behind a dialog to stay visible"
[ "$(current_size d)" = "$size_d" ] || fail "a dialog resized a tiled window"

# Focus keys act on the strip and leave the dialog, which stays open.
press super+j
expect_state b "$on" "Mod+J to move along the strip from behind a dialog"
expect_state dialog "activated=0 suspended=0" "the dialog to stay on screen without focus"

# Closing a dialog passes focus to another dialog, then back to the strip.
start_client dialog2 --fixed
expect_state dialog2 "$on" "a second dialog to be focused"
press super+q
expect_line dialog2 closed "Mod+Q to close the focused dialog"
expect_state dialog "$on" "focus to pass to the remaining dialog"
press super+q
expect_line dialog closed "Mod+Q to close the last dialog"
expect_keyboard b enter "the keyboard to return to the strip"
expect_state b "$on" "the strip's window to be active again"

# A dialog can be sent to another workspace like a column.
start_client dialog3 --fixed
expect_state dialog3 "$on" "a third dialog to be focused"
point=$(lines dialog3)
press super+ctrl+2
expect_state b "suspended=1" "workspace 1 to be hidden"
press x
dialog3_key() { since dialog3 "$point" | grep -q '^key '; }
wait_until "the dialog to keep the keyboard on workspace 2" dialog3_key
if since dialog3 "$point" | sed '/^key /q' | grep '^configure' | grep -qv "$on"; then
	fail "the dialog did not stay focused on workspace 2: $(since dialog3 "$point")"
fi

# --- A game of a fixed size goes fullscreen ------------------------------------
# It floats like a dialog, but its own fullscreen key takes it into the strip
# for as long as it is fullscreen.
press super+3
start_client game --game
expect_state game "configure 0x0 $on fullscreen=0" "a game of a fixed size to float"
press f
expect_line game "ask fullscreen" "the game to ask for fullscreen"
expect_state game "configure 1280x720 $on fullscreen=1" "a game of a fixed size to go fullscreen"
press f
expect_line game "leave fullscreen" "the game to ask to leave fullscreen"
expect_state game "configure 0x0 $on fullscreen=0" "the game to float again after fullscreen"

# One that asks to start fullscreen is sized for it before it draws; if it
# changes its mind before its first frame, it floats and is told so.
start_client fickle --fickle
expect_line fickle "leave fullscreen" "the game to change its mind about fullscreen"
expect_state fickle "configure 0x0 $on fullscreen=0" "the game that changed its mind to float"

# --- Menus are drawn above dialogs ---------------------------------------------
# A dialog almost as large as the screen, then a window whose menu opens over
# the dialog's corner: the menu is in front, so the pointer reaches it.
press super+4
start_client cover --fixed 1200x700
expect_state cover "configure 0x0 $on" "the large dialog to float"
start_client menu --menu
expect_line menu "menu shown" "the menu to open"
menu_placed() { [ "$(grep -c '^menu at' "$run_dir/menu.log")" -ge 2 ]; }
wait_until "the menu to be moved to the edge" menu_placed
# The menu window is the first column, at 0,0; its menu is 100x50.
set -- $(grep '^menu at' "$run_dir/menu.log" | tail -n 1)
x=$(($3 + 20)) y=$(($4 + 20))
[ "$x" -ge 40 ] && [ "$x" -lt 1240 ] && [ "$y" -ge 10 ] && [ "$y" -lt 710 ] ||
	fail "the menu's point $x,$y is not over the dialog (40,10 to 1240,710)"
pointer_to "$x" "$y"
expect_line menu "pointer enter menu 20 20" "the pointer to reach the menu over the dialog"

# --- A window that maps again starts afresh ------------------------------------
# Hidden, it is told it is suspended; it takes its window down and puts it up
# again as a dialog. Nothing it was told before may carry over: still told it
# is suspended, a program that draws nothing while suspended would never show
# up, and still told it is tiled, a dialog draws no shadow.
press super+5
start_client remap --remap
expect_state remap "$on fullscreen=0 tiled=1" "a window in the strip to be told it is tiled"
press super+6
expect_line remap unmapped "the hidden window to take itself down"
first_after_unmap() { sed -n '/^unmapped$/,$p' "$run_dir/remap.log" | grep -m 1 '^configure'; }
wait_until "the window to be configured again" first_after_unmap
first_after_unmap | grep -q 'configure 0x0 activated=0 suspended=0 fullscreen=0 tiled=0' ||
	fail "the window was told what it was before it unmapped: $(first_after_unmap)"
expect_state remap "configure 0x0 $on fullscreen=0 tiled=0" "the window to come back as a dialog"

# --- A dialog that maps again is drawn in front ---------------------------------
# A large dialog, then a small one inside it. Moving the pointer from the
# small one onto the large one focuses that and brings it to the front; the
# small one, losing the keyboard, takes its window down and puts it up
# again, and is then in front, where the pointer reaches it.
press super+7
start_client back --fixed 800x600
expect_state back "configure 0x0 $on" "the large dialog to float"
start_client inner --remap-on-leave
expect_state inner "configure 0x0 $on" "the small dialog to float"
pointer_to 640 360
pointer_to 300 100
expect_line back "keyboard enter" "the pointer moved onto the large dialog to focus it"
expect_line inner unmapped "the small dialog to take itself down"
# Mapped again, it takes the focus as any new window does.
inner_back() { sed -n '/^unmapped$/,$p' "$run_dir/inner.log" | grep -q '^keyboard enter'; }
wait_until "the small dialog to be mapped again" inner_back
point=$(lines inner)
pointer_to 640 360
inner_entered() { since inner "$point" | grep -q '^pointer enter'; }
wait_until "the pointer over the dialog that mapped again to reach it" inner_entered

# --- A game that goes fullscreen unfocused keeps the focus where it is ------
# On a workspace with nothing in the strip, a game behind a focused dialog
# goes fullscreen: it joins the strip without the focus, and once the dialog
# is closed, the keyboard goes to it.
press super+8
start_client front --fixed 800x600
expect_state front "configure 0x0 $on" "the dialog to float"
start_client late --game-late
expect_state late "configure 0x0 $on" "the game to float"
pointer_to 640 360
pointer_to 300 100
expect_state front "$on" "the pointer moved onto the dialog to focus it"
expect_line late "ask fullscreen" "the game to ask for fullscreen without the focus"
expect_state late "fullscreen=1" "the unfocused game to go fullscreen"
press super+q
expect_line front closed "Mod+Q to close the dialog"
expect_keyboard late enter "the keyboard to go to the fullscreen game"

# --- A dialog keeps its shadow ----------------------------------------------
# Told it is not tiled, a dialog draws a shadow outside its geometry, and it
# is not cropped away: the 300x200 dialog is centred at 490,260 in the
# 1280x720 screen, its surface starts 20 pixels further up and left, and the
# pointer reaches it in the shadow.
press super+9
start_client shadow --shadow
expect_state shadow "configure 0x0 $on fullscreen=0 tiled=0" "the dialog with a shadow to float"
pointer_to 480 300
expect_line shadow "pointer enter 10 60" "the pointer to reach the dialog's shadow"

# --- Resizing a column ---------------------------------------------------------
# Mod+= and Mod+- change a column's width by a tenth of the output (128 pixels
# of 1280), from wherever it is; Mod+R goes on cycling the presets. A window
# opens at half the output.
wide() { [ "$(width "$1")" = "$2" ]; }
press super+5
start_client w
wait_until "a new window to open at half the output" wide w 640
press super+equal
wait_until "Mod+= to make the column a tenth wider" wide w 768
press super+equal
wait_until "Mod+= again to widen it by another tenth" wide w 896
press super+minus
press super+minus
wait_until "Mod+- twice to bring it back" wide w 640
press super+minus
wait_until "Mod+- to make it a tenth narrower than half" wide w 512
# From a width of its own, Mod+R goes to the first preset that is wider.
press super+r
wait_until "Mod+R to go to the next preset wider than a width of its own" wide w 640
press super+r
wait_until "Mod+R to go on to two thirds" wide w 853
press super+r
wait_until "Mod+R to go round to a third" wide w 426
# The whole output is the widest, and Mod+- leaves it by a step.
press super+f
wait_until "Mod+F to maximize" wide w 1280
press super+equal
wait_until "Mod+= not to widen a maximized column" wide w 1280
press super+minus
wait_until "Mod+- to leave the maximized state by a step" wide w 1152
for _ in 1 2 3 4 5 6 7 8 9 10; do press super+minus; done
wait_until "the column not to get narrower than one step" wide w 128

# --- Filling the room the other columns leave ---------------------------------
# Mod+Ctrl+F gives the focused column what the columns fully in view leave
# free: beside a third (426 pixels), two thirds less a pixel, as the width is
# in thousandths of the output and rounded down so that nothing is pushed out
# of view. A column the strip has scrolled out of view is not counted.
press super+7
start_client x
start_client y
wait_until "the second of two windows to open at half the output" wide y 640
press super+j
press super+r
press super+r
wait_until "the first column to go round to a third" wide x 426
press super+l
press super+ctrl+f
wait_until "Mod+Ctrl+F to fill what the third leaves" wide y 853
expect_state x "activated=0 suspended=0" "the column beside it to stay in view"
start_client z
wait_until "a window opened beside to be half the output" wide z 640
press super+ctrl+f
wait_until "Mod+Ctrl+F to take the whole output when the others are out of view" wide z 1280

# --- Centring a column -----------------------------------------------------------
# A lone column goes to the middle of the output, and the pointer's position
# in it shows where it is. Mod+C again puts the strip back.
press super+6
start_client mid
wait_until "a new window to open at half the output" wide mid 640
pointer_to 330 100
wait_until "the pointer to be in the window, at the left edge of the screen" \
	last_line_matches mid pointer "pointer (enter|motion) 330 100"
press super+c
wait_until "Mod+C to put the column in the middle: its left edge at 320" \
	last_line_matches mid pointer "pointer (enter|motion) 10 100"
press super+c
wait_until "Mod+C again to put the strip back" \
	last_line_matches mid pointer "pointer (enter|motion) 330 100"
# A window that opens beside a centred one is shown whole, as it always is,
# and the strip is no longer held off its edge.
press super+c
start_client side
expect_state side "$on" "a window opened beside a centred column to be in view"
expect_state mid "activated=0 suspended=0" "both columns to be in view"

# --- Fullscreen asked for out of sight -------------------------------------------
# The answer says what was granted, though nothing places the window until it
# is looked at again.
press super+4
start_client unseen --fullscreen-hidden
press super+3
expect_line unseen "ask fullscreen" "the hidden window to ask for fullscreen"
expect_state unseen "suspended=1 fullscreen=1" "it to be told that it is fullscreen"

# --- A window leaving a column takes its width ---------------------------------
press super+2
start_client e1
start_client e2
press super+bracketleft
wait_until "the second window to join the first" halved e2
press super+equal
wait_until "Mod+= to make the column of both a tenth wider" wide e1 768
press super+period
wait_until "the window leaving the column to get its height back" full e2
wait_until "it to keep the column's width" wide e2 768
wide e1 768 || fail "the column it left changed width"

stop_tw
echo "ok: stacked columns, floating dialogs, mapping again, a remapped dialog in front, a game fullscreen without the focus, a dialog's shadow, resizing, filling and centring a column"
