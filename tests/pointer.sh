#!/bin/sh
# The mouse, driven through the virtual-pointer protocol: pointer focus, focus
# following the mouse and the cursor following the focus, pointer lock with raw movement (what games and 3D editors use for
# mouse-look), confinement, and no pointer input to windows while locked.
# $3 = tw-test-keys.
#
# The screen is 1280x720 and there are no gaps, so the first column starts at
# 0,0 and the second column at 640,0.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'
# count <name> <pattern>: matching lines in a client's log.
count() { grep -c "$2" "$run_dir/$1.log" || true; }
has() { [ "$(count "$1" "$2")" = "$3" ]; }
# line_of <name> <exact line>: where the line first is in a client's log.
line_of() { grep -n -m 1 -x "$2" "$run_dir/$1.log" | cut -d: -f1; }

# -c 1: the pointer hides after a second without moving.
start_tw -d -c 1
start_client a
start_client game --lock-pointer
expect_state game "$on" "the second window to be focused"
wait_settled

# --- Pointer focus and click to focus ------------------------------------------
# The cursor starts at 100,100, so the first window opened under it. Moving
# within it does not take the focus from the newer window: only moving onto
# another window does. A click does.
pointer_to 100 100
expect_line a "pointer enter 100 100" "the pointer to enter the window under it"
pointer_by 5 3
expect_line a "pointer motion 105 103" "movement to be reported in window coordinates"
last_line_matches a configure "activated=0" ||
	fail "moving within the window the pointer rested on as it opened focused it"
click
expect_state a "$on" "a click to focus the window under the pointer"
expect_line a "button 272 pressed" "the click to reach the window too"
press x
wait_until "keys to follow the click" grep -q '^key ' "$run_dir/a.log"

# --- The cursor follows the focus ----------------------------------------------
# A key that moves the focus takes the cursor to the middle of the window it
# focuses. The game asks for the lock as soon as the pointer enters it, and
# gets it with the keyboard.
press super+l
expect_state game "$on" "Mod+L to focus the game"
expect_line a "pointer leave" "the pointer to leave the first window"
expect_line game "pointer enter 320 360" "the cursor to go to the middle of the window Mod+L focused"
expect_line game "pointer locked" "the focused window under the pointer to get its lock"

# Locked: the mouse arrives as raw movement and the cursor stays put, however
# far the mouse goes.
point=$(lines game)
pointer_by 40 -15
expect_line game "relative 40 -15" "raw movement to reach the game"
pointer_by -3000 0
expect_line game "relative -3000 0" "raw movement to be unbounded"
pointer_to 100 100

# A focus binding always gets the user out; the cursor is free again.
press super+j
expect_line game "pointer unlocked" "moving the focus away to release the lock"
while_locked() { since game "$point" | sed '/^pointer unlocked$/q'; }
if while_locked | grep -q '^pointer motion'; then
	fail "the cursor moved while the pointer was locked"
fi
if while_locked | grep -q '^pointer leave'; then
	fail "the cursor left the game while the pointer was locked"
fi
pointer_by 4 0
expect_line a "pointer motion 324 360" "the cursor to move again once unlocked"

# The cursor went to the middle of the first window, which Mod+J focused.
# Moved back onto the game, the focus goes with it, and the lock returns.
expect_state a "$on" "Mod+J to focus the first window"
expect_line a "pointer enter 320 360" "the cursor to go to the middle of the window Mod+J focused"
pointer_to 800 100
expect_state game "$on" "the pointer moved onto the game to focus it"
wait_until "the lock to return with the focus" has game '^pointer locked' 2

# A window that takes the focus from under a resting pointer leaves it there,
# and the window under it gets the focus back only once the pointer leaves
# it and returns: moving within it does not. Without the keyboard, the game
# has no lock.
start_client dialog --fixed
expect_state dialog "$on" "the dialog to take the focus"
expect_line game "pointer unlocked" "the game to lose its lock with the keyboard"
pointer_by 3 0
expect_line game "pointer motion 163 100" "the pointer to move within the game"
expect_state dialog "$on" "moving within the window under the pointer to leave the focus with the dialog"
has game '^pointer locked' 2 || fail "a window without the keyboard locked the pointer"
press super+q
expect_line dialog closed "the dialog to close"
wait_until "the lock to return as the focus does" has game '^pointer locked' 3

# When the game lets go of the lock itself, the cursor reappears where the
# game said.
press x
expect_line game "pointer released" "the game to let go of the pointer"
pointer_by 1 0
expect_line game "pointer motion 21 30" "the cursor to reappear where the game asked"

# --- Confinement ---------------------------------------------------------------
press super+q
wait_until "the game to close" grep -q '^closed' "$run_dir/game.log"
start_client box --confine-pointer
# It opens where the game was, under the pointer, which it gets at once
# without the pointer moving.
expect_line box "pointer enter 21 30" "a window opening under the pointer to get it"
expect_line box "pointer confined" "the focused window under the pointer to confine it"
wait_settled
pointer_by 500 0
pointer_by 0 500
expect_line box "pointer motion 99 99" "the pointer to stop at the corner of the region"
if grep '^pointer motion' "$run_dir/box.log" | awk '$3 > 99 || $4 > 99 { bad = 1 } END { exit !bad }'; then
	fail "the pointer escaped the region it is confined to"
fi
has box '^pointer leave' 0 || fail "the pointer left the window it is confined to"
press super+j
expect_line box "pointer unconfined" "moving the focus away to end the confinement"

# Focused with the pointer outside its region, the window is not confined:
# wlroots could not keep a pointer in a region it is not in. The confinement
# takes hold as the pointer moves into the region.
pointer_to 900 300
expect_line box "pointer enter 260 300" "the pointer to move outside the region"
expect_state box "$on" "the pointer moved onto the confining window to focus it"
pointer_by 10 0
expect_line box "pointer motion 270 300" "the pointer to move freely outside the region"
has box '^pointer confined' 1 || fail "the confinement took hold with the pointer outside its region"
pointer_to 700 50
wait_until "the confinement to take hold inside the region" has box '^pointer confined' 2
pointer_by 500 0
expect_line box "pointer motion 99 50" "the pointer to stop at the edge of the region"
press super+j
wait_until "moving the focus away to end the confinement again" has box '^pointer unconfined' 2

# --- Locked session: the pointer reaches only the lock screen -------------------
# The pointer rests on a window as the session locks, as it does when the
# session locks on idle. The lock screen appears under it and gets it
# without the pointer moving: a click goes to the lock screen, not to the
# window.
pointer_to 100 100
wait_until "the pointer to rest on the first window" \
	last_line_matches a pointer "pointer (enter|motion) 100 100"
start_client locker --lock
expect_line locker locked "the session to lock"
expect_line locker "pointer enter 100 100" "the lock screen to get the pointer resting under it"
wait_until "the window to lose the pointer to the lock screen" \
	last_line_matches a pointer "pointer leave"
point=$(lines a)
click
expect_line locker "button 272 pressed" "a click without moving the pointer to go to the lock screen"
pointer_by 5 0
expect_line locker "pointer motion 105 100" "movement to go to the lock screen"
press Return
expect_line locker unlocked "the lock client to unlock"
# The window gets the pointer back; nothing came to it in between.
wait_until "the window to get the pointer back as the session unlocks" \
	last_line_matches a pointer "pointer enter 105 100"
[ "$(since a "$point" | grep -c '^pointer\|^button')" = 1 ] ||
	fail "a window got pointer input while the session was locked: $(since a "$point")"

# A button held down as the session locks (mouse-look, a selection being
# made) does not keep the pointer on the window behind the curtain: not even
# the button's release reaches it.
pointer_to 100 100
pressed=$(count a '^button 272 pressed')
press down until:"$run_dir/locked" up &
held=$!
client_pids="$client_pids $held"
button_down() { [ "$(count a '^button 272 pressed')" -gt "$pressed" ]; }
wait_until "the button to go down in the window" button_down
released=$(count a '^button 272 released')
start_client locker3 --lock
expect_line locker3 locked "the session to lock with a button held"
wait_until "the window to lose the pointer as the session locks" last_line_matches a pointer "pointer leave"
: >"$run_dir/locked"
wait "$held" # tw has had the release when tw-test-keys exits
press Return
expect_line locker3 unlocked "the lock client to unlock"
wait_until "the window to get the pointer back as the session unlocks" \
	last_line_matches a pointer "pointer enter 100 100"
has a '^button 272 released' "$released" || fail "a button let go while locked reached the window behind the lock"

# --- An open menu does not keep the keyboard through a lock ---------------------
# A menu holds the keyboard and the pointer while it is open. When the session
# locks with one open, the lock screen still gets the keys: the menu closes.
start_client menu --menu
expect_line menu "menu shown" "the menu to open"
# Moved by its client to far off the screen, it is kept on it. The window
# is no wider than the screen, so a menu kept on it starts left of 1280.
menu_placed() { [ "$(grep -c '^menu at' "$run_dir/$1.log")" -ge 2 ]; }
wait_until "the moved menu to be placed again" menu_placed menu
grep '^menu at' "$run_dir/menu.log" | tail -n 1 | awk '{ exit !($3 + 100 <= 1280) }' ||
	fail "a menu its client moved went off the screen: $(grep '^menu at' "$run_dir/menu.log" | tail -n 1)"
start_client locker2 --lock
expect_line locker2 locked "the session to lock with a menu open"
expect_line menu "menu closed" "the lock to close the menu"
press Return
expect_line locker2 unlocked "the lock screen to get the keyboard although a menu was open"

# --- Menus handled carelessly ---------------------------------------------------
# A menu moved before it is shown or after it is hidden, and one whose window
# has gone given to a bar: each ended tw, with the session. (The fixes are in
# the pinned wlroots, subprojects/packagefiles/wlroots.)
start_client odd --odd-menus
expect_line odd "odd menus done" "tw to go on after a program's careless menus"
kill "$last_client_pid"
wait "$last_client_pid" 2>/dev/null || true

# --- The strip glides under a resting pointer -----------------------------------
# The pointer goes to whatever the glide brings under it, without moving.
# Mod+End sends the cursor to where the last column comes to rest, the middle
# of the right half; the column glides in under it, and the windows passing
# by on the way get the pointer but not the focus.
press super+End
start_client p1
start_client p2
expect_state p2 "$on" "the newest window to be focused"
wait_settled
# At rest before the mouse moves: moved onto a window passing by, it would
# focus that one.
glide super+Home
pointer_to 100 100
wait_until "the pointer to rest on the first window" \
	last_line_matches a pointer "pointer (enter|motion) 100 100"
point=$(lines p2)
press super+End
wait_until "the window the strip glides under the pointer to get it" \
	last_line_matches p2 pointer "pointer (enter|motion) 320 360"
since p2 "$point" | grep -q '^pointer enter [0-9]* 360$' ||
	fail "the last column did not get the pointer: $(since p2 "$point")"
last_line_matches a pointer leave || fail "the first window kept the pointer after the glide"
expect_state p2 "$on" "the windows the glide passed under the pointer to leave the focus alone"

# --- Screens off: the pointer is over nothing ----------------------------------
# A cursor a window chose does not stay on a dark screen (an animated "busy"
# one would wake tw at every image): the window loses the pointer as the
# screens go off, and gets it back where it was as they come on.
press super+shift+p
wait_until "the window under the pointer to lose it as the screens go off" \
	last_line_matches p2 pointer "pointer leave"
press x
wait_until "the window under the pointer to get it back as the screens come on" \
	last_line_matches p2 pointer "pointer enter 320 360"

# --- A held button stays with its window -----------------------------------------
# Dragged past the window's edge (a selection, a scrollbar), the pointer stays
# with the window the press went to, in its coordinates, so that the release
# reaches it, and the focus stays where it was. Let go, the pointer goes to
# what it is over.
pointer_to 100 100
expect_state p1 "$on" "the pointer moved onto the left column to focus it"
point=$(lines p1)
press down "move:900,100:$screen_size" up
wait_until "the window the button was let go over to get the pointer" \
	last_line_matches p2 pointer "pointer enter 260 100"
held=$(since p1 "$point" | grep -E '^(pointer|button)' | tr '\n' ';')
[ "$held" = 'button 272 pressed;pointer motion 900 100;button 272 released;pointer leave;' ] ||
	fail "a held button did not keep the pointer on its window: $held"
last_line_matches p1 configure "$on" || fail "a held button let the focus follow the pointer"

# --- Drag and drop ---------------------------------------------------------------
# Text dragged from one window to the one beside it arrives there. The two
# share the screen: the drop window on the left, the drag window, newest
# and focused, on the right.
start_client drop --drop
start_client drag --drag
expect_state drag "$on" "the drag window to open focused"
pointer_to 900 100
wait_until "the strip to come to rest with the drag window under the pointer" \
	grep -Eq '^pointer (enter|motion) 260 100$' "$run_dir/drag.log"
# The drag window asks for the drag in answer to the press, and the drop
# window says it takes text on entering, both while the button is still down:
# the button is held until tw has done with each, not for a time.
# said_since <name> <point> <line>
said_since() { since "$1" "$2" | grep -qx "$3"; }
# drag_press <name> <action>...: a press in a drag window, held from then on;
# returns once tw has taken the pointer for the drag.
drag_press() {
	name=$1
	shift
	rm -f "$run_dir"/go*
	point=$(lines "$name")
	press down until:"$run_dir/go1" "$@" &
	holder=$!
	client_pids="$client_pids $holder"
	wait_until "tw to take the pointer for the drag" said_since "$name" "$point" 'pointer leave'
}
drag_press drag "move:300,120:$screen_size" until:"$run_dir/go2" up
: >"$run_dir/go1"
wait_until "the drop window's answer to reach tw" grep -qx 'drag accepted' "$run_dir/drag.log"
: >"$run_dir/go2"
wait "$holder"
expect_line drag "drag started" "a press in the drag window to start a drag"
expect_line drop "drop enter" "the drag to reach the window beside it"
expect_line drop "drop" "the drop to arrive"
expect_line drag "drag dropped" "the drag window to hear that it was dropped"
expect_line drag "drag finished" "the drop window to finish the drag"

# A drag carried to an empty workspace lands on nothing there, not on the
# window it was last over, now out of sight.
pointer_to 900 100
accepted=$(lines drag)
drag_press drag "move:300,120:$screen_size" until:"$run_dir/go2" super+9 until:"$run_dir/go3" up
: >"$run_dir/go1"
wait_until "the drag to reach the window beside it again" said_since drag "$accepted" 'drag accepted'
# What that window logs from here on is this drag's: it has answered it.
dropping=$(lines drop)
: >"$run_dir/go2"
wait_until "the drag to leave the window now out of sight" said_since drop "$dropping" 'drop leave'
: >"$run_dir/go3"
wait "$holder"
expect_line drag "drag cancelled" "a drag let go over an empty workspace to come to nothing"
# While it lasted no window had the keyboard; afterwards it is where the focus
# went, which is nowhere on the empty workspace.
expect_keyboard drag leave "the keyboard to follow the focus once the drag is over"
[ "$(grep -c '^drop$' "$run_dir/drop.log")" = 1 ] || fail "a drag let go over an empty workspace landed on a hidden window"

# A lock ends a drag at once, locker or none yet, and the program dragging
# hears that it came to nothing.
press super+2
start_client drag2 --drag
expect_state drag2 "$on" "a window to drag from"
pointer_to 300 100
wait_until "the window under the pointer" \
	last_line_matches drag2 pointer "pointer (enter|motion) 300 100"
drag_press drag2 up
expect_line drag2 "drag started" "a press to start a drag"
start_client locker4 --lock
expect_line locker4 locked "the session to lock with a drag under way"
expect_line drag2 "drag cancelled" "the lock to end the drag"
: >"$run_dir/go1"
wait "$holder"
press Return
expect_line locker4 unlocked "the lock screen to unlock"
press super+q
expect_line drag2 closed "the window to close"
press super+9

# --- A bar's menu is above the windows -------------------------------------------
# A bar on the bottom layer, under the windows, opens a menu hanging into the
# room below it: the menu is drawn over the window there, and gets the pointer.
start_client cover
pointer_to 150 60
wait_until "the window to be under the pointer" \
	last_line_matches cover pointer "pointer (enter|motion) 150 60"
spawn_client barmenu --bar-menu
expect_line barmenu "menu shown" "the bar to open its menu"
pointer_to 150 61
# The bar makes the window shorter and it slides down, and a menu that opens
# under the pointer meanwhile takes it at once, so the first line may be an
# enter at 50 30: either way the menu has the pointer at 50 31.
wait_until "the bar's menu to be over the window, not under it" \
	last_line_matches barmenu pointer "pointer (enter menu|motion) 50 31"

# --- The pointer hides while typing and when still -----------------------------
# A key hides it, the mouse brings it back, and a second without moving it
# hides it again; hidden, it costs nothing until the mouse moves.
tw_log_count() { grep -c "$1" "$run_dir/tw.log" || true; }
hidden_count() { [ "$(tw_log_count 'pointer hidden')" -ge "$1" ]; }
shown_count() { [ "$(tw_log_count 'pointer shown')" -ge "$1" ]; }
hidden=$(tw_log_count 'pointer hidden')
shown=$(tw_log_count 'pointer shown')
pointer_to 600 300
press x
wait_until "a key to hide the pointer" hidden_count $((hidden + 1))
shown=$(tw_log_count 'pointer shown')
pointer_by 3 3
wait_until "moving the mouse to show the pointer again" shown_count $((shown + 1))
hidden=$(tw_log_count 'pointer hidden')
wait_until "a second without moving the pointer to hide it" hidden_count $((hidden + 1))
shown=$(tw_log_count 'pointer shown')
# A pointer held still with a button down stays; nothing of it is hidden under
# a drag. The click and the hold come from one program: the second that hides
# the pointer would pass while another one started.
press click down until:"$run_dir/unheld" up &
holder=$!
client_pids="$client_pids $holder"
wait_until "a click to show the pointer" shown_count $((shown + 1))
sleep 1.5
[ "$(tw_log_count 'pointer hidden')" = "$((hidden + 1))" ] ||
	fail "the pointer was hidden while a button was held"
: >"$run_dir/unheld"
wait "$holder"

# --- A program that holds the keyboard for itself -------------------------------
# While its window has the keyboard no binding runs but Mod+Shift+Escape,
# which lets go of the holding and, pressed again, takes it back.
press super+4
start_client vm --shortcuts
expect_line vm "shortcuts active" "the program to be told its holding of the shortcuts is in force"
point=$(lines vm)
press super+q
wait_until "Mod+Q to reach the program that holds the shortcuts" \
	sh -c "tail -n +$((point + 1)) '$run_dir/vm.log' | grep -q '^key '"
! grep -qx closed "$run_dir/vm.log" || fail "a binding ran while a program held the shortcuts"
press super+1
expect_state vm "$on" "Mod+1 not to leave a program that holds the shortcuts"
press super+shift+Escape
expect_line vm "shortcuts inactive" "Mod+Shift+Escape to let go of the shortcuts"
press super+q
expect_line vm closed "Mod+Q to close the program once the shortcuts are let go"
start_client vm2 --shortcuts
expect_line vm2 "shortcuts active" "a program asking for the shortcuts again to hold them"
press super+shift+Escape
expect_line vm2 "shortcuts inactive" "the way out to work on the new program"
press super+shift+Escape
wait_until "the way out, pressed again, to hold the shortcuts again" \
	sh -c "[ \"\$(grep -c 'shortcuts active' '$run_dir/vm2.log')\" = 2 ]"
point=$(lines vm2)
press super+1
wait_until "Mod+1 to reach the program that holds the shortcuts again" \
	sh -c "tail -n +$((point + 1)) '$run_dir/vm2.log' | grep -q '^key '"
last_line_matches vm2 configure "activated=1" || fail "Mod+1 left a program that holds the shortcuts"
# A program that gives them up and keeps the keyboard, as a virtual machine
# whose grab is released: the bindings are tw's again at once.
press g
expect_line vm2 "shortcuts given up" "the program to give the shortcuts up"
press super+q
expect_line vm2 closed "Mod+Q to work once the program has given the shortcuts up"

# --- The cursor stays with a column that is moved -------------------------------
# Moved right past the edge, a column ends where it was on the screen, the
# strip scrolling with it: the cursor is in it already and does not move. Its
# place while the columns still slide would send the cursor onto another.
press super+8
start_client s1
start_client s2
start_client s3
wait_settled
glide super+Home
# Onto the middle column, on the right of the screen. The bar of before leaves
# the windows the screen below 30.
pointer_to 960 360
wait_until "the cursor to be on the second window" \
	last_line_matches s2 pointer "pointer (enter|motion) 320 330"
glide super+ctrl+l
pointer_by 1 0
wait_until "the cursor to be on the column that moved" \
	last_line_matches s2 pointer "pointer (enter|motion) 321 330"

# --- Leaving fullscreen --------------------------------------------------------
# The window stays in view on its way back into the strip: it is not taken off
# the screen and uncovered again from the top, which would take the pointer
# from it.
press super+7
start_client full
wait_settled
pointer_to 320 330
wait_until "the pointer on the window" last_line_matches full pointer "pointer (enter|motion) 320 300"
glide super+shift+f
expect_state full "$on fullscreen=1" "Mod+Shift+F to make it fullscreen"
point=$(lines full)
glide super+shift+f
expect_state full "$on fullscreen=0" "Mod+Shift+F to leave fullscreen"
pointer_by 1 0
wait_until "the pointer still on the window" last_line_matches full pointer "pointer (enter|motion) 321 300"
since full "$point" | grep -q '^pointer leave' && fail "leaving fullscreen took the window from under the pointer"

# --- Pressed on the window, let go on its menu -----------------------------------
# A menu that holds the pointer is reached with the button held, and hears it
# let go: an item is picked by dragging to it.
press super+5
start_client picker --menu
wait_until "the menu to be placed again" menu_placed picker
set -- $(grep '^menu at' "$run_dir/picker.log" | tail -n 1)
pointer_to 100 300
wait_until "the pointer on the window" last_line_matches picker pointer "pointer (enter|motion) 100 270"
point=$(lines picker)
press down pause:100 "move:$(($3 + 50)),$(($4 + 30 + 25)):$screen_size" pause:100 up
let_go() { since picker "$point" | sed -n '/^pointer enter menu/,$p' | grep -q '^button 272 released'; }
wait_until "the menu to hear the button let go on it" let_go

# --- A virtual keyboard that goes with a modifier down -------------------------
# As a program typing for the user does that dies halfway: the window is told
# the modifier is up again, or every key and click after would carry it.
press super+6
start_client typed
press hold:ctrl
wait_until "the window to hear Ctrl held" grep -qx 'modifiers 4' "$run_dir/typed.log"
wait_until "the window to hear it is up again" last_line_matches typed modifiers 'modifiers 0'

# --- The keyboard used last goes, and another stays -----------------------------
# One of two is unplugged and then a program starts: it has a keymap before the
# keyboard enters (the check of every client here, in stop_tw), and hears what
# is held on the one that stayed.
press hold:shift "until:$run_dir/let-go" &
stays=$!
wait_until "the window to hear Shift held" last_line_matches typed modifiers 'modifiers 1'
press ctrl+x
wait_until "the window to hear Shift of the other again" last_line_matches typed modifiers 'modifiers 1'
start_client later
expect_keyboard later enter "a window opened then to get the keyboard"
wait_until "it to hear Shift held" last_line_matches later modifiers 'modifiers 1'
touch "$run_dir/let-go"
wait "$stays" || fail "the keyboard that stayed could not let go"
wait_until "it to hear Shift let go" last_line_matches later modifiers 'modifiers 0'
start_client alone
expect_keyboard alone enter "a window opened with no keyboard there to get it"

stop_tw
echo "ok: pointer focus, click to focus, focus following the mouse, the cursor following the focus, lock, raw movement, cursor hint, confinement, locked session, a glide under the pointer, screens off, a held button, a bar's menu"
