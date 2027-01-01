#!/bin/sh
# The agent (docs/agent.md): it works in one window of a program while the
# user is in another, or somewhere else. tests/agent.c stands in for tw-agent
# and tests/program.c is the program.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
capture_bin=$4
clip_bin=$5
agent_bin=$(cd "$(dirname "$6")" && pwd)/$(basename "$6")
program_bin=$(cd "$(dirname "$7")" && pwd)/$(basename "$7")

orders=$run_dir/orders
mkfifo "$orders"
: >"$run_dir/agent.log"
fake_program tw-agent "echo \$\$ >'$run_dir/agent.pid'; exec '$agent_bin' '$orders' >>'$run_dir/agent.log' 2>&1"
# The program the agent is for: it goes when it is told to.
fake_program ai-desktop "echo \"app \$TW_AGENT\" >'$run_dir/app.log'; read -r end <'$run_dir/app.end'"
mkfifo "$run_dir/app.end"

# program <name> [mode]: as start_client, for the program of two windows.
program() {
	name=$1
	shift
	: >"$run_dir/$name.log"
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" \
		"$program_bin" "$@" >"$run_dir/$name.log" 2>&1 &
	last_client_pid=$!
	client_pids="$client_pids $last_client_pid"
}

# ask <order>: tells the agent; answered <line>: what it said since then.
asked=0
ask() {
	asked=$(lines agent)
	echo "$*" >"$orders"
}
answered() { # <line> <what>
	wait_until "$2 ($1)" answer_is "$1"
}
answer_is() { since agent "$asked" | grep -Eqx "$1"; }
# do_it <order>: asks, and it is done.
do_it() {
	ask "$@"
	answered "done $1 ok" "$*"
}
# said <name> <line> <what>: the program said so since `mark` was set.
mark() { point=$(lines "$1"); }
said() { wait_until "$3 ($2)" said_is "$1" "$2"; }
said_is() { since "$1" "$point" | grep -Eqx "$2"; }
# not_said <name> <pattern> <what>: it did not, by the time it answers.
not_said() {
	ask sync
	answered synced "tw to have read all"
	sleep 0.1
	! said_is "$1" "$2" || fail "$3"
}
summon() {
	press super+a
	wait_until "the agent" answer_is 'summoned [0-9]+'
}

mkfifo "$run_dir/calls"

start_tw -d -a 0

# --- Who may use it --------------------------------------------------------------

look() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$agent_bin" look
}
[ "$(look)" = "not shown" ] || fail "the global is there with no agent"
program two --calls "$run_dir/calls"
two_pid=$last_client_pid
said_mapped() { grep -qx 'b mapped' "$run_dir/two.log"; }
wait_until "the two windows" said_mapped
wait_settled
expect_line two 'b keyboard enter 0' "the second window to have the focus"
summon
answered 'summoned 2' "the key to say which window had the focus"
[ "$(look)" = "not shown" ] || fail "another program sees the global of the agent"
grep -qx 'app [0-9]*' "$run_dir/app.log" || fail "the program was given no number"
ask sync
press super+a
answered 'summoned 2' "the key pressed again"

# --- Beside the user -------------------------------------------------------------------

ask identify 2
answered 'identified 1 1 .*' "the focused window without holding it"
ask identify 999
answered 'identified 0 0 - -' "no identity for an absent window"
ask hold 1
answered 'size 1 640x720 120' "the size of the window"
answered 'menus 1 0 0,0 640x720' "that no menu is open"
ask observe 1
answered 'surface 1 [1-9][0-9]* 1 1 0 0 [0-9]+ [0-9]+ 640x720 120 0 0,0 640x720' "the initial surface observation"
initial=$(since agent "$asked" | awk '/^surface / {print $3, $4, $5}')
ask notify 1 "$initial"
before_paint=$asked
ask if_observed 1 "$initial"
do_it key 1 F2 0
asked=$before_paint
answered 'changed 1 [1-9][0-9]* [1-9][0-9]* [1-9][0-9]*' "the first change wakes the agent"
painted() {
	since agent "$asked" | grep -Eq '^surface 1 [1-9][0-9]* [1-9][0-9]* [2-9][0-9]* [1-9][0-9]* [1-9][0-9]* '
}
ask observe 1
until painted; do
	sleep .05
	observe_waits=$((${observe_waits:-0} + 1))
	[ "$observe_waits" -lt 60 ] || fail "the window never reported the paint"
	ask observe 1
done
ask notify 1 "$initial"
answered 'changed 1 [1-9][0-9]* [1-9][0-9]* [1-9][0-9]*' "a change before the wait is not lost"
ask if_observed 1 "$initial"
ask click 1 300 200 272 1 0
answered 'done click came' "a click based on a stale observation"

surface_now() {
	ask observe 1
	answered 'surface 1 .*' "the current surface"
	snapshot=$(since agent "$asked" | awk '/^surface / {print $3, $4, $5}')
	damage=$(since agent "$asked" | awk '/^surface / {print $7}')
}
surface_now
ask notify 1 "$snapshot"
before_subsurface=$asked
do_it key 1 F9 2
asked=$before_subsurface
answered 'changed 1 [1-9][0-9]* [1-9][0-9]* [1-9][0-9]*' "mapping a subsurface to wake an observer"
for change in F10 F11; do
	surface_now
	previous_damage=$damage
	ask notify 1 "$snapshot"
	before_subsurface=$asked
	do_it key 1 "$change" 2
	asked=$before_subsurface
	answered 'changed 1 [1-9][0-9]* [1-9][0-9]* [1-9][0-9]*' "a subsurface move or restack to wake an observer"
	ask if_observed 1 "$snapshot"
	ask click 1 300 200 272 1 0
	answered 'done click came' "a subsurface placement change to invalidate guarded input"
	surface_now
	[ "$damage" = "$previous_damage" ] || fail "the subsurface changed position with buffer damage"
done
do_it key 1 F12 2

# Held, outlined and marked it costs nothing while nobody asks for anything.
ask mark 1 1 10 10 40 40
switches() {
	cat /proc/"$tw_pid"/task/*/status | awk '/^voluntary_ctxt_switches/ { n += $2 } END { print n }'
}
ask sync
answered synced "tw to have read all"
sleep 1
before=$(switches)
sleep 2
[ "$(switches)" = "$before" ] || fail "tw woke up $(($(switches) - before)) times with nothing to do"

# A click in the one window, with the keyboard and the pointer in the other.
pointer_to 900 300
said_pointer() { last_line_matches two 'b pointer' enter; }
wait_until "the pointer in the user's window" said_pointer
mark two
do_it click 1 300 200 272 1 0
said two 'a press 272 300,200' "the agent's click"
said two 'a release 272' "its end"
said two 'b pointer enter' "the user's pointer to be back"
not_said two '. keyboard .*' "a click moved the keyboard"
[ "$(since two "$point" | grep -c pointer)" = 4 ] || fail "the pointer: $(since two "$point")"

# Text: the keyboard is lent and comes back.
mark two
do_it text 1 'Hello, World {x}'
said two 'a text Hello, World \{x\}' "what the agent typed"
said two 'b keyboard enter 0' "the user's keyboard to be back"
[ "$(since two "$point" | grep keyboard | tr '\n' ';')" = \
	"b keyboard leave;a keyboard enter 0;a keyboard leave;b keyboard enter 0;" ] ||
	fail "the keyboard: $(since two "$point")"
press y
said two 'b text y' "the user's own key in their window"

# Letters no keyboard here has, a new line and a tab between them.
mark two
do_it text 1 'žluťoučký\n漢字 → 😀\tend'
said two 'a text žluťoučký' "letters the keyboard lacks"
said two 'a key Return' "a new line"
said two 'a text 漢字 → 😀' "letters of other alphabets"
said two 'a key Tab' "a tab"
said two 'a text end' "what follows"
mark two
long=$(printf 'abcdefghij%.0s' $(seq 60))
do_it text 1 "$long"
said_long() { [ "$(since two "$point" | sed -n 's/^a text //p' | tr -d '\n')" = "$long" ]; }
wait_until "a long text, whole" said_long
ask text 1 'ab\0cd'
answered 'done text failed' "a text with a zero in two bytes"

# Keys, and modifiers.
mark two
do_it key 1 Page_Down 0
said two 'a key Next' "a key"
do_it key 1 z 3
said two 'a key ctrl\+shift\+Z' "a key with modifiers"
said two 'a mods 0' "the modifiers let go"
do_it key 1 eacute 0
said two 'a text é' "a key the keyboard lacks"
ask key 1 Hyper_L 0
answered 'done key (ok|failed)' "a key that may be nowhere"
mark two
do_it click 1 20 30 272 2 2
said two 'a press 272 20,30 ctrl\+' "a click with Ctrl"
[ "$(since two "$point" | grep -c 'a press')" = 2 ] || fail "a double click was not two"
said two 'b mods 0' "the user's modifiers back"

# The wheel, and a drag.
mark two
do_it scroll 1 50 60 0 3 0
said two 'a wheel 0 45' "the wheel"
do_it scroll 1 50 60 -1 0 0
said two 'a wheel 1 -15' "the wheel to the left"
do_it drag 1 10 20 200 20 272 0
said two 'a press 272 10,20' "a drag's begin"
said two 'a release 272' "a drag's end"

# A point beside the window.
ask click 1 700 100 272 1 0
answered 'done click nothing_there' "a click beside the window"

# What the user holds is told as it comes back, and their key goes first.
mark two
press during:g:h:50:300 &
holding=$!
said two 'b text g.*' "the user's key held down"
do_it text 1 'w'
wait "$holding"
[ "$(since two "$point" | sed -n 's/^. text //p' | tr -d '\n')" = ghw ] ||
	fail "the agent did not wait for the user's key: $(since two "$point")"

# --- Menus -----------------------------------------------------------------------------------

mark two
do_it click 1 500 700 273 1 0
said two 'menu open' "the agent's menu"
answered 'menus 1 1 0,0 640x720' "how many menus are open, and that it is inside the window"
said two 'menu at 440,620' "the menu kept inside the window"
# The user's seat is not taken: they go on typing, and it closes.
do_it click 1 450 640 272 1 0
said two 'm press 272 10,20' "a click in the menu"
mark two
press k
said two 'menu done' "the menu to close as the user types"
said two 'b text k' "the user's key where they typed it"
answered 'menus 1 0 0,0 640x720' "that the menu has gone"
# By a click beside it, which arrives, and by Escape, which does not.
do_it click 1 100 300 273 1 0
answered 'menus 1 1 .*' "the menu again"
mark two
do_it click 1 400 200 272 1 0
said two 'menu done' "the menu to close"
said two 'a press 272 400,200' "the click that closed it"
answered 'menus 1 0 .*' "that it has gone"
do_it click 1 100 300 273 1 0
answered 'menus 1 1 .*' "the menu a third time"
mark two
do_it key 1 Escape 0
said two 'menu done' "Escape to close the menu"
not_said two 'a key Escape' "Escape went on to the window"
# While they type elsewhere in the program a click that opens a menu for sure
# waits until they have been still for half a second, any other until the
# moment behind a key of theirs.
(for i in 1 2 3 4 5 6 7 8; do echo t; echo pause:120; done) >"$run_dir/typed"
mark two
press $(cat "$run_dir/typed") &
typing=$!
said two 'b text t.*' "the user to type"
ask click 1 100 300 272 1 0
answered 'done click ok' "a click while the user types"
kill -0 "$typing" || fail "a click waited until the user had finished"
ask click 1 100 300 273 1 0
answered 'done click ok' "a menu after the user has typed"
! kill -0 "$typing" 2>/dev/null || fail "a menu was opened while the user typed"
wait "$typing"
said two 'menu open' "that menu"
do_it key 1 Escape 0
# What they do with a shortcut or a button has half a second for itself, from
# when the button is up again. One shortcut after the other is no reason to wait
# for ever.
began=$(date +%s%3N)
mark two
press down pause:300 up &
pressing=$!
said two 'b press 272 .*' "the user's button"
ask click 1 300 200 272 1 0
answered 'done click ok' "the agent's click after the user's"
wait "$pressing"
took=$(($(date +%s%3N) - began))
[ "$took" -ge 800 ] || fail "the agent clicked $((took - 300)) ms after the user's button"
(for i in $(seq 40); do echo ctrl+x; echo pause:150; done) >"$run_dir/typed"
press $(cat "$run_dir/typed") &
typing=$!
said two 'b key ctrl\+x' "the user's shortcuts"
ask click 1 300 200 272 1 0
answered 'done click busy' "the agent to give up"
wait "$typing"
# What is only for a user who has stayed still is not sent once they did
# something in the window, also when it would have waited for them: a shortcut
# may have turned it to another page. Their keys in another window have not.
do_it still 1
press ctrl+x
mark two
ask if_still 1
do_it key 1 x 0
said two 'a text x' "a key while they are at work in the other window"
do_it still 1
press click
mark two
do_it wait_user 1
ask if_still 1
ask key 1 z 0
answered 'done key came' "a key that is for nobody any more"
ask if_still 1
ask click 1 300 200 272 1 0
answered 'done click came' "a click that is not either"
ask if_still 1
ask text 1 zz
answered 'done text came' "nor a text"
do_it key 1 y 0
said two 'a text y' "a key that does not mind"
not_said two 'a (text z.*|press .*)' "what was only for a user who stayed still came all the same"
do_it still 1
ask if_still 1
do_it key 1 z 0
# One of the user's own holds the seat as ever.
mark two
press click:273
said two 'menu open' "the user's own menu"
ask click 1 100 100 272 1 0
sleep 0.3
! answer_is 'done click.*' || fail "the agent clicked while the user's menu was open"
press move:100,600:1280,720 click
said two 'menu done' "the user's menu to close at a click elsewhere"
answered 'done click ok' "the agent's click after it"
pointer_to 900 300

# --- The clipboard ------------------------------------------------------------------------------

paste_user() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" paste \
		'text/plain;charset=utf-8' | sed -n 's/^paste [^ ]*: //p'
}
# The user copies in a program that takes its time, while a click waits for a
# moment between their keys: the copy is theirs.
mark two
press t pause:300 ctrl+shift+c &
typing=$!
said two 'b text t' "the user to type"
ask click 1 300 200 272 1 0
answered 'done click ok' "the agent's click"
wait "$typing"
said_copy() { [ "$(paste_user 2>/dev/null)" = "$1" ]; }
wait_until "the user's copy" said_copy 'copied in b'
mark two
do_it click 1 550 20 272 1 0
said two 'a pasted nothing' "a button that pastes not to see the user's clipboard"
mark two
do_it key 1 Insert 0
said two 'a pasted nothing' "nor a key without Ctrl"
mark two
do_it key 1 v 2
said two 'a pasted nothing' "the agent not to see the user's clipboard"
do_it key 1 c 2
answered 'copied text/plain;charset=utf-8 copied in a' "what the agent copied"
[ "$(paste_user)" = 'copied in b' ] || fail "the agent's copy is in the user's clipboard"
do_it key 1 v 2
said two 'a pasted copied in a' "the agent to paste what it copied"
ask scope 1 7
mark two
do_it click 1 550 20 272 1 0
said two 'a pasted nothing' "a click in another conversation to be offered an empty clipboard"
ask hold 2
answered 'size 2 .*' "the second window of the same process"
ask scope 2 8
do_it key 2 F2 0
do_it key 1 c 2
answered 'copy_scope 7' "the input serial to identify the conversation that made the copy"
answered 'copied text/plain;charset=utf-8 copied in a' "the new copy"
do_it key 1 j 2
before_copy=$asked
do_it key 1 i 2
asked=$before_copy
answered 'copy_scope 8' "a delayed copy to keep the scope of the serial that caused it"
answered 'copy_window 2' "a delayed copy to keep the originating window"
answered 'copied text/plain;charset=utf-8 delayed copy in b' "the delayed copy to use its own source"
[ "$(since agent "$asked" | grep -c '^copy_scope 8$')" -eq 1 ] || fail "a reused source crossed into another conversation"
ask release 2
ask scope 1 0
mark two
do_it key 1 v 2
said two 'a pasted nothing' "the first conversation cannot paste the second one's copy"
do_it paste 1 'text/plain;charset=utf-8' 'from the agent'
do_it key 1 v 2
said two 'a pasted from the agent' "the agent to paste what it was given"
# Copied elsewhere while the program has the agent's clipboard.
XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" copy \
	'text/plain;charset=utf-8=copied elsewhere' >"$run_dir/clip.log" 2>&1 &
client_pids="$client_pids $!"
wait_until "a copy in another program" said_copy 'copied elsewhere'
mark two
do_it key 1 v 2
said two 'a pasted from the agent' "the agent not to see what the user copied meanwhile"
mark two
press ctrl+v
said two 'b pasted copied elsewhere' "the user to paste their own"
do_it key 1 c 2
mark two
press ctrl+v
said two 'b pasted copied elsewhere' "the user to paste their own after the agent copied there"
press ctrl+s
mark two
# A program that has the selection would paste its own.
ask click 1 100 300 274 1 0
answered 'done click failed' "a click that pastes the user's selection to be refused"
do_it key 1 s 2
said two 'a key ctrl\+s' "the agent to select"
sleep 0.2 # what it says it selected comes back to it by way of tw
do_it click 1 100 300 274 1 0
said two 'a selection selected in a' "the agent to paste its selection"
mark two
press click:274
said two 'b selection selected in b' "the user to paste theirs"

# --- What opens --------------------------------------------------------------------------------------

mark two
do_it key 1 o 2
said two 'c mapped' "the window the agent opened"
answered 'opened 3' "the agent to be told"
not_said two 'c (keyboard.*|configure.* active)' "a window the agent opened has the focus"
press n
said two 'b text n' "the user to be where they were"
mark two
do_it key 1 d 2
said two 'd mapped' "the dialog the agent opened"
answered 'opened 4' "the agent to be told of the dialog"
not_said two 'd (keyboard.*|configure.* active)' "a dialog the agent opened has the focus"
press n
said two 'b text n' "the user to be where they were, beside a dialog"
# A program that is still reading what the agent gave it gets all of it, also
# if there is something else by then.
do_it much 1 'text/plain;charset=utf-8' 300000
mark two
do_it key 1 h 2
said two 'a key ctrl\+h' "the agent to paste it"
sleep 0.2 # it has asked for the text by then, and reads it later
do_it paste 1 'text/plain;charset=utf-8' 'something else'
said two 'a pasted 300000 letters' "a long text to be whole"
# One source given twice, for the user and for the agent, and destroyed.
mark two
press ctrl+c
said two 'b key ctrl\+c' "the user to copy"
do_it key 1 e 2
do_it key 1 v 2
do_it key 1 k 2
mark two
do_it key 1 c 2
answered 'copied text/plain;charset=utf-8 copied in a' "the agent to copy again"
do_it key 1 j 2
wait_until "the user to have what the agent had" said_copy 'copied in a'
mark two
do_it paste 1 'text/plain;charset=utf-8' 'the next'
do_it key 1 v 2
[ "$(paste_user)" = 'copied in a' ] || fail "the user's copy ended as the agent copied something else"
do_it key 1 k 2
do_it key 1 v 2

# A program that pastes what it copied itself, whatever it is offered.
press super+7
program kit --toolkit
said_mapped() { grep -qx 'b mapped' "$run_dir/kit.log"; }
wait_until "the two windows of a toolkit's program" said_mapped
expect_line kit 'b keyboard enter 0' "its second window to have the focus"
ask sync
press super+a
answered 'summoned [0-9]+' "its window's number"
kit=$(since agent "$asked" | sed -n 's/^summoned //p')
kit=$((kit - 1))
ask hold "$kit"
press ctrl+c
wait_until "the user's copy" said_copy 'copied in b'
mark kit
do_it key "$kit" v 2
said kit 'a pasted the next' "the agent not to have pasted what the user copied in the program"
[ "$(paste_user)" = 'copied in b' ] || fail "the user's copy is gone"
do_it paste "$kit" 'text/plain;charset=utf-8' 'from the agent'
do_it key "$kit" v 2
said kit 'a pasted from the agent' "the agent to paste its own there"
mark kit
press ctrl+v
said kit 'b pasted copied in b' "the user to paste theirs"
do_it key "$kit" c 2
mark kit
do_it key "$kit" v 2
said kit 'a pasted copied in a' "the agent to paste what it copied there"
ask scope "$kit" 9
mark kit
do_it key "$kit" v 2
said kit 'a pasted nothing' "a toolkit to stop using the copy it owned in the other conversation"
ask scope "$kit" 0
# The agent goes on to another program: this one has the user's all the same.
press super+1
do_it key 1 v 2
do_it key "$kit" v 2
mark two
press ctrl+v
said two 'b pasted copied in b' "the user to paste theirs when the agent is in another program by then"
do_it key 1 v 2
do_it paste "$kit" 'text/plain;charset=utf-8' 'for the other'
mark two
press ctrl+v
said two 'b pasted copied in b' "the user to paste theirs when the agent has something new"
ask release "$kit"

# A window the user has a key of tw's open, in a program the agent works in.
printf '#!/bin/sh\nPATH=%s\nsleep 1.5\necho none >"%s/calls"\n' "$PATH" "$run_dir" >"$bin_dir/footclient"
chmod +x "$bin_dir/footclient"
do_it click 1 300 200 272 1 0
mark two
press super+t
do_it click 1 300 200 272 1 0 # it takes its time, and the agent goes on
said two 'c keyboard enter 0' "the window of the user's key to have the focus"
press ctrl+q
said two 'b keyboard enter 0' "the user's window again"

# What the user did just before a window is held counts as well.
ask release 1
mark two
press ctrl+shift+c
ask "hold 1
click 1 300 200 272 1 0"
answered 'done click ok' "the agent's first click in it"
! answer_is 'copied .*' || fail "the user's copy went to the agent"
wait_until "the user's copy" said_copy 'copied in b'
ask release 1
mark two
press ctrl+shift+o
ask "hold 1
text 1 x"
said two 'c keyboard enter 0' "the user's new window to have the focus"
answered 'done text ok' "the agent's first text"
press ctrl+q
said two 'b keyboard enter 0' "the user's window again"

# One the user opens has the focus, as always, also if the program takes its
# time and the agent has something to type meanwhile.
mark two
press ctrl+shift+o
ask text 1 x
said two 'c keyboard enter 0' "the user's own new window to have the focus"
answered 'done text ok' "what the agent types meanwhile"
press ctrl+q
said two 'b keyboard enter 0' "the user's window again"
# And one that they ask for in another program, as with a link.
start_client giver --token "$run_dir/token"
giver=$last_client_pid
wait_until "a token of the user's" test -s "$run_dir/token"
do_it click 1 300 200 272 1 0
mark two
cat "$run_dir/token" >"$run_dir/calls"
said two 'c keyboard enter 0' "the window the user called to have the focus"
kill "$giver"
press ctrl+q
said two 'b keyboard enter 0' "the user's window again"

# --- Coming to rest -----------------------------------------------------------------------------------

settled_in() { # <quiet|unchanged|restless> <least> <most>
	answered "settled $1 [0-9]+" "the window to be $1"
	took=$(since agent "$asked" | sed -n "s/^settled $1 //p")
	[ "$took" -ge "$2" ] && [ "$took" -le "$3" ] || fail "$1 after $took ms, not $2 to $3"
}
ask settle 1 60 200 5000
answered 'settled [a-z]+ [0-9]+' "the window to be at rest"
# Asked for before the program has had time to draw, and after.
ask "key 1 x 0
settle 1 60 1000 5000"
settled_in quiet 60 500
do_it key 1 x 0
sleep 0.1
ask settle 1 60 1000 5000
settled_in quiet 60 500
do_it key 1 r 2
ask settle 1 60 1000 5000
settled_in quiet 400 1200
do_it click 1 300 300 272 1 0
ask settle 1 60 150 5000
settled_in unchanged 150 600
# A caret blinks: that is at rest.
do_it key 1 b 2
sleep 0.4
do_it click 1 300 300 272 1 0
ask settle 1 100 300 5000
answered 'settled (quiet|unchanged) [0-9]+' "a window with a caret to be at rest"
do_it key 1 r 2
ask settle 1 300 1000 100
settled_in restless 90 1000

# --- Out of sight -------------------------------------------------------------------------------------------

# On another workspace, where nobody sees it: it draws, takes input and is
# pictured all the same.
press super+3
start_client other
mark two
do_it key 1 f 2
said two 'a drew' "a window nobody sees to be told to draw"
do_it text 1 hidden
said two 'a text hidden' "text in a window nobody sees"
# With the user's mouse elsewhere a drag takes its time, and the stop key ends
# it in the middle.
do_it drag 1 10 20 200 20 272 0
said two 'a press 272 10,20' "a drag's begin"
said two 'a release 272' "a drag's end"
mark two
ask drag 1 10 20 600 700 272 0
said two 'a press 272 10,20' "a drag begun"
press super+shift+a
answered stopped "the stop key"
answered 'done drag stopped' "the drag cut off"
said two 'a release 272' "the button let go"
said two 'a pointer leave' "the pointer taken away"
ask resume
do_it capture 1 0 0 640 720 640 720 50,50 300,300 50,400
answered 'pixel 50,50 ff0000' "the picture of a window nobody sees"
answered 'pixel 300,300 204060' "its colour"
# With a token made of the agent's input it cannot call the user elsewhere.
do_it key 1 w 2
said two 'a asked for the focus elsewhere' "the program to ask for the focus"
ask sync
answered synced "tw to have read all"
expect_keyboard other enter "the user's window to have kept the keyboard"
[ "$(grep -c keyboard "$run_dir/other.log")" = 1 ] || fail "the user's window lost the keyboard"

# --- Pictures ----------------------------------------------------------------------------------------------------

# Lines a pixel wide come out as their mean, not as one or the other.
do_it capture 1 0 0 640 720 320 360 25,25 75,25 74,25 150,150
answered 'pixel 25,25 ff0000' "a picture of half the size"
answered 'pixel 75,25 (7|8)[0-9a-f](7|8)[0-9a-f](7|8)[0-9a-f]' "lines halved"
answered 'pixel 150,150 204060' "the colour, halved"
do_it capture 1 90 90 40 40 40 40 0,0 20,20 9,9
answered 'pixel 0,0 ff0000' "a part of the window"
answered 'pixel 20,20 204060' "the other end of the part"
do_it capture 1 -20 -20 40 40 40 40 5,5 25,25
answered 'pixel 5,5 000000' "nothing beside the window"
answered 'pixel 25,25 ff0000' "the window's corner"
do_it capture 1 0 0 640 720 213 240 10,10 100,100
answered 'pixel 10,10 ff0000' "a third of the size"
# With a menu in it, and without the marks and the pointer.
do_it click 1 300 300 273 1 0
answered 'menus 1 1 .*' "a menu in a window nobody sees"
ask mark 1 1 200 200 40 40
do_it capture 1 0 0 640 720 640 720 310,310 200,220 0,300 300,300
answered 'pixel 310,310 00a000' "the menu in the picture"
answered 'pixel 200,220 204060' "no mark in it"
answered 'pixel 0,300 204060' "no outline in it"
do_it key 1 Escape 0
ask capture 1 0 0 640 720 0 0
answered 'done capture failed' "a picture of no size"

# --- What the user sees --------------------------------------------------------------------------------------------

press super+1
pointer_to 900 300
# A picture of the screen is without them, and they are back after it.
screen_pixel() { grab "$1" "$2"; near "$got" "$3"; }
wait_until "a picture of the screen without the outline" screen_pixel 1 300 204060
wait_until "and without the mark" screen_pixel 201 220 204060
# So are the frames of a recording, of the window and of the screen.
ask mark 1 2 320 340 40 40
for recording in record 'screen HEADLESS-1 201 220'; do
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY="$wayland_display" \
		"$capture_bin" $recording >"$run_dir/rec.log" 2>&1 &
	recorder=$!
	client_pids="$client_pids $recorder"
	expect_line rec 'frame [0-9]*x[0-9]* 204060' "a recording ($recording)"
	do_it click 1 300 300 272 1 0
	do_it key 1 x 0
	ask settle 1 60 200 2000
	answered 'settled [a-z]+ [0-9]+' "the window to be at rest"
	! grep 'frame' "$run_dir/rec.log" | grep -qv 204060 || fail "a mark is in the recording: $recording"
	kill "$recorder"
	wait "$recorder" 2>/dev/null || true
done
ask clear_marks 1

# --- The desktop ------------------------------------------------------------------------------------------------------

mark two
ask pick
sleep 0.2
pointer_to 330 240
click
answered 'picked 1 330,240' "the place the user pointed at"
ask pick
sleep 0.2
press down move:130,160:1280,720 up
answered 'area 1 130,160 200x80' "a rectangle drawn backwards"
not_said two 'a press.*' "the window was clicked too"
ask pick
press Escape
answered 'picked 0 0,0' "Escape to point at nothing"
pointer_to 900 300

export TW_TEST_COLOR=123456
ask start 5 "XDG_RUNTIME_DIR='$run_dir' WAYLAND_DISPLAY=wayland-0 '$client_bin' >'$run_dir/begun.log' 2>&1"
unset TW_TEST_COLOR
answered 'started [0-9]+' "a program started for the agent"
begun=$(since agent "$asked" | sed -n 's/^started //p')
expect_line begun mapped "the window of the program started"
! grep -q 'keyboard enter' "$run_dir/begun.log" || [ "$(tail -n 1 "$run_dir/begun.log")" != 'keyboard enter' ] ||
	fail "the program started took the keyboard"
mark two
press m
said two 'b text m' "the user's window to have kept the focus"
expect_state begun 'suspended=1' "the window started to be on a workspace nobody sees"
ask arrange "$begun" 0 0
expect_keyboard begun enter "the agent to take the user to a window"
ask arrange "$begun" 2 250
expect_state begun '320x720' "the width the agent gave it"
ask arrange "$begun" 3 1
expect_state begun 'fullscreen=1' "the window made fullscreen"
ask arrange "$begun" 3 0
expect_state begun 'fullscreen=0' "and back"
press super+1
ask arrange "$begun" 4 0
expect_line begun closed "the window asked to close"
ask show HEADLESS-1 3
expect_keyboard other enter "the agent to show a workspace"
ask focus 2
wait_until "the agent to go to a window" last_line_matches two 'b keyboard' enter
ask show HEADLESS-1 1

# --- Stop, and the lock ------------------------------------------------------------------------------------------------------

# Also from within a program that has all the other keys.
start_client vm --shortcuts
vm=$last_client_pid
expect_line vm "shortcuts active" "a program that holds the shortcuts"
mark two
ask drag 1 10 20 600 700 272 0
press super+shift+a
answered stopped "the stop key"
ask text 1 no
answered 'done text stopped' "text after the stop key"
ask click 1 10 10 272 1 0
answered 'done click stopped' "a click after the stop key"
ask pick # the user's own act
ask sync
answered synced "the pick to have begun"
pointer_to 330 240
click
answered 'picked [1-9][0-9]* .*' "the user to point at something after the stop key"
ask resume
kill "$vm"
wait_until "the user's window again" last_line_matches two 'b keyboard' enter
do_it text 1 again
said two 'a text again' "text after resume"

fake_program tw-lock "exec '$client_bin' --lock >'$run_dir/lock.log' 2>&1"
press super+alt+l
expect_line lock locked "the session to be locked"
expect_line agent "lock 1" "the agent to hear of the lock"
ask identify 1
answered 'identified 0 0 - -' "no window details while locked"
ask wait_user 1
answered "done wait_user locked" "a wait refuses input while locked"
ask wait 1 200
wait_start=$asked
mark two
ask text 1 no
answered 'done text locked' "text while locked"
ask capture 1 0 0 10 10 10 10 5,5
answered 'done capture locked' "a picture while locked"
answered 'pixel 5,5 000000' "nothing in it"
ask observe 1
answered 'done observe locked' "surface observations are unavailable while locked"
ask settle 1 10 100 500
answered 'settled restless [0-9]+' "a window behind the lock"
ask pick
answered 'picked 0 0,0' "nothing to point at while locked"
not_said two 'a .*' "a window heard of the agent while locked"
asked=$wait_start
! answer_is 'rested 1' || fail "rest was reported behind the lock"
asked=$(lines agent)
press Return
expect_line lock unlocked "the session to be unlocked"
answered "lock 0" "the agent to hear of the unlock"
answered "rested 1" "the wait to resume after unlock"
do_it text 1 back
said two 'a text back' "text after the lock"

# A drag and drop takes the mouse, which is the user's: there is none.
press super+4
program dragged --drag --one
expect_line dragged 'a keyboard enter 0' "a program that drags"
ask sync
press super+a
answered 'summoned [0-9]+' "its window's number"
dragged=$(since agent "$asked" | sed -n 's/^summoned //p')
press super+1
ask hold "$dragged"
ask drag "$dragged" 10 20 300 300 272 0
answered 'done drag failed' "a drag and drop to be refused"
expect_line dragged 'drag cancelled' "the program to be told"
! grep -q 'drag begun' "$run_dir/dragged.log" || fail "a drag and drop began"

# A program that gives up its pointer in the middle of one.
press super+6
program shy --shy --one
expect_line shy 'a keyboard enter 0' "a program that wants no mouse"
ask sync
press super+a
answered 'summoned [0-9]+' "its window's number"
shy=$(since agent "$asked" | sed -n 's/^summoned //p')
press super+1
ask hold "$shy"
ask drag "$shy" 10 20 600 700 272 0
answered 'done drag failed' "the drag to end with the pointer"
do_it click 1 300 200 272 1 0

# The window the user speaks to the agent in: what is written there is their
# word. The agent has no hands in it, and brings it forward even when stopped.
press super+7
program app --app --one
app_pid=$last_client_pid
expect_line app 'a keyboard enter 0' "the window the user speaks in"
ask sync
press super+a
answered 'summoned [0-9]+' "its window's number"
app=$(since agent "$asked" | sed -n 's/^summoned //p')
ask hold "$app"
answered "closed $app" "no hold on the window the user speaks in"
ask arrange "$app" 4 0
press super+1
press super+shift+a
answered stopped "the stop key"
mark app
ask arrange "$app" 0 0
said app 'a keyboard enter 0' "it to come forward after the stop key"
ask arrange 1 0 0
ask sync
answered synced "tw to have read all"
last_line_matches app 'a keyboard' enter || fail "another window came forward after the stop key"
ask resume
kill "$app_pid" # or the agent's key would only bring it forward later on

# Two drags at once: there is one pointer, and the second has it. No button
# stays down.
press super+5
program solo --one
expect_line solo 'a keyboard enter 0' "another program"
ask sync
press super+a
answered 'summoned [0-9]+' "its window's number"
solo=$(since agent "$asked" | sed -n 's/^summoned //p')
press super+3
expect_keyboard other enter "the user to be elsewhere"
ask hold "$solo"
mark two
ask "drag 1 10 20 600 700 272 0
drag $solo 10 20 600 700 272 0"
answered 'done drag busy' "the first drag to give way"
answered 'done drag ok' "the second"
said two 'a release 272' "the first one's button let go"
expect_line solo 'a release 272' "the second one's"
press super+1

# A program the agent started: what it opens once the user is in it is theirs.
press super+8
: >"$run_dir/mine.log"
ask start 8 "XDG_RUNTIME_DIR='$run_dir' WAYLAND_DISPLAY=wayland-0 '$program_bin' --one >'$run_dir/mine.log' 2>&1"
answered 'started [0-9]+' "a program started for the agent"
mine=$(since agent "$asked" | sed -n 's/^started //p')
ask arrange "$mine" 0 0
expect_line mine 'a keyboard enter 0' "the user to go to it"
mark mine
press ctrl+o
said mine 'c keyboard enter 0' "the user's new window there to have the focus"
press ctrl+q
press ctrl+q
press super+1

# --- The end -------------------------------------------------------------------------------------------------------------------------

# A window that goes, and one released.
do_it key 1 q 2
answered 'closed 1' "the window to have gone"
ask text 1 no
answered 'done text gone' "text for a window that has gone"
began=$(date +%s%3N)
ask settle 1 4000 4000 5000
answered 'settled gone .*' "a window that has gone to be at rest"
[ "$(($(date +%s%3N) - began))" -lt 3000 ] || fail "a window that has gone was waited for"
ask release 1
ask hold 2
answered 'size 2 .*' "another window"
# A program that dies with input on its way.
ask text 2 "$long"
kill -9 "$two_pid"
wait "$two_pid" 2>/dev/null || true
answered 'closed 2' "the program to have died"
# The program goes, and with it the agent and its global.
echo end >"$run_dir/app.end"
expect_line agent 'the program has gone' "the agent to hear of its program's end"
wait_until "the agent to be gone" grep -q 'the agent has gone' "$run_dir/tw.log"
[ "$(look)" = "not shown" ] || fail "the global outlived the agent"
# And it can be called again. This time tw-agent dies with the button down: it
# is let go, and nobody has the global.
program again --one
expect_line again 'a keyboard enter 0' "a window"
asked=$(lines agent)
press super+a
answered 'summoned [0-9]+' "the agent called again"
again=$(since agent "$asked" | sed -n 's/^summoned //p')
ask hold "$again"
answered "size $again .*" "the window's size"
mark again
ask drag "$again" 10 20 600 700 272 0
said again 'a press 272 10,20' "a drag begun"
first=$(cat "$run_dir/agent.pid")
kill -9 "$first"
said again 'a release 272' "the button let go for an agent that died"
gone_twice() { [ "$(grep -c 'the agent has gone' "$run_dir/tw.log")" = 2 ]; }
wait_until "the agent to be gone again" gone_twice
[ "$(look)" = "not shown" ] || fail "the global outlived the agent that died"
press z
said again 'a text z' "the user to go on"
# One with a window that somebody else started has no hands: it is gone to.
export TW_TEST_APP_ID=ai-desktop
start_client app
unset TW_TEST_APP_ID
press super+j
wait_until "the user elsewhere" last_line_matches app keyboard leave
press super+a
expect_keyboard app enter "the key to go to the program's window"
[ "$(cat "$run_dir/agent.pid")" = "$first" ] || fail "an agent for a program somebody else started"
echo end >"$run_dir/app.end"

stop_tw

# --- X11 programs ---------------------------------------------------------------------------------

# All of them are one client, the helper, which does not keep to the order in
# which it is told of its windows: nothing of the user's is lent there. The
# helper is played by the program of two windows. Where no X11 display can be
# had (a container), tw has none to give.
fake_program xwayland-satellite "exec '$program_bin' >'$run_dir/x11.log' 2>&1"
rm -f "$run_dir/display"
start_tw -d -a 0 -s 'echo "${DISPLAY-none}" >"$XDG_RUNTIME_DIR/display"'
wait_until "the startup command to run" test -s "$run_dir/display"
display=$(cat "$run_dir/display")
[ "$display" != none ] || echo "no X11 display here: not tried"
if [ "$display" != none ]; then
	: >"$run_dir/x11.log"
	spawn_client dials --x11 path "$display"
	said_mapped() { grep -qx 'b mapped' "$run_dir/x11.log"; }
	wait_until "the two windows of X11 programs" said_mapped
	wait_settled
	expect_line x11 'b keyboard enter 0' "the second to have the focus"
	: >"$run_dir/agent.log"
	asked=0
	summon
	x11=$(since agent 0 | sed -n 's/^summoned //p' | tail -n 1)
	x11=$((x11 - 1))
	ask hold "$x11"
	pointer_to 300 300
	mark x11
	ask text "$x11" x
	answered 'done text busy' "no text beside the user's X11 window"
	pointer_to 900 300
	mark x11
	ask click "$x11" 300 200 272 1 0
	answered 'done click busy' "no click while the user's mouse is in another"
	not_said x11 '. (text|press) .*' "input reached an X11 window beside the user's"
	press super+9
	mark x11
	do_it text "$x11" y
	said x11 'a text y' "the agent to write there with the user elsewhere"
	ask text "$x11" 'ñ漢'
	answered 'done text failed' "letters the keymap lacks to be refused"
	not_said x11 'a text .*漢.*' "half of such a text was written"
fi
stop_tw

echo "ok: the agent works beside the user: input, menus, the clipboard, what opens, rest, pictures, stop and lock"
