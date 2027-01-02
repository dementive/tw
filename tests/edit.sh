#!/bin/sh
# tw-view as an editor: `e` makes the text editable in place, and what is typed,
# deleted, cut, pasted, undone and saved ends up in the file as it should, with
# the file as it was in every other way (line endings, no final break, its mode).
#
# $3 = tw-test-keys, $4 = tw-view, $5 = tw-test-clip.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
view_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
clip_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")
clip() { env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" "$@"; }
# clip_beside <name> <arguments>: tw-test-clip left running.
clip_beside() {
	name=$1
	shift
	: >"$run_dir/$name.log" # as in spawn_client()
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" "$@" >"$run_dir/$name.log" 2>&1 &
	client_pids="$client_pids $!"
	beside_pid=$!
}

dir=$run_dir/files
home=$run_dir/home
mkdir -p "$dir" "$home"

view() {
	name=$1
	shift
	: >"$run_dir/$name.log"
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" HOME="$home" \
		XDG_DATA_HOME="$home/.local/share" XDG_STATE_HOME="$home/state" LC_CTYPE=en_US.UTF-8 \
		"$view_bin" -d "$@" >"$run_dir/$name.log" 2>&1 &
	view_pid=$!
	client_pids="$client_pids $view_pid"
	wait_until "$name to have the keyboard" grep -qx keyboard "$run_dir/$name.log"
}
said() { grep -qx "$2" "$run_dir/$1.log"; }
expect_said() { wait_until "$3" said "$1" "$2"; }
mark() { lines "$1"; }
expect_after() {
	wait_until "$4" sh -c "tail -n +$(($2 + 1)) '$run_dir/$1.log' | grep -qx '$3'"
}
# point <name> <x> <y>: puts the pointer there and waits until the viewer says it is at that place
# in its window, which starts at the screen's corner. A window just opened may still be sliding there,
# and a click made before it arrives goes elsewhere.
point() {
	press "move:$2,$3:1280,720"
	wait_until "the pointer at $2,$3 over $1" sh -c "grep '^pointer ' '$run_dir/$1.log' | tail -n 1 | grep -qx 'pointer $2 $3'"
}
# holds <file> <printf text>: waits until the file is exactly that.
holds() {
	want=$(printf -- "$2"; printf x)
	tries=0
	while [ "$(cat "$1"; printf x)" != "$want" ]; do
		tries=$((tries + 1))
		if [ "$tries" -gt 400 ]; then # as long as wait_until
			echo "wanted: $2" >&2
			echo "has:    $(cat "$1" | od -c | head -3)" >&2
			fail "$1 to hold what was typed"
		fi
		sleep 0.05
	done
}
# edit: `e`, and waits for the editor to say it is on.
edit() {
	at=$(mark v)
	press e
	expect_after v "$at" "edit on" "e to start editing"
}

f=$dir/edit.txt
printf 'alpha\nbeta\n' >"$f"
start_tw
view v "$f"
v_pid=$view_pid
expect_said v "show $f text" "the file to be shown"

# `E` runs the editor on the file, as a program is started from anywhere: with
# SIGPIPE as it expects it, which tw-view itself ignores.
fake_program tw-term "/bin/grep SigIgn /proc/self/status >'$run_dir/term.sig'"
press shift+e
wait_until "the editor to be started" test -s "$run_dir/term.sig"
ignored=$(awk '{ print substr($2, 9) }' "$run_dir/term.sig")
[ $((0x$ignored & 0x1000)) -eq 0 ] || fail "the editor was started with SIGPIPE ignored"

# `e` makes it editable. The caret is at the start of the first line shown.
edit
press x y
at=$(mark v)
press ctrl+s
expect_after v "$at" "saved $f" "Ctrl+S to save"
holds "$f" 'xyalpha\nbeta\n'

# Undo takes typing back a word at a time; redo puts it again.
press ctrl+z ctrl+s
holds "$f" 'alpha\nbeta\n'
press ctrl+shift+z ctrl+s
holds "$f" 'xyalpha\nbeta\n'

# A dead key makes one character with the next, and one that makes none with
# it types nothing.
press ctrl+z ctrl+s
(
	export XKB_DEFAULT_LAYOUT=us XKB_DEFAULT_VARIANT=intl
	press dead_acute e dead_acute q z
)
press ctrl+s
holds "$f" '\303\251zalpha\nbeta\n'
press ctrl+z ctrl+s
holds "$f" 'alpha\nbeta\n'

# A modifier touched while a key is held does not stop it repeating.
press during:x:Shift_L:200:1400 ctrl+s
typed() { [ "$(head -n 1 "$f" | tr -cd x | wc -c)" -ge 4 ]; }
wait_until "x to go on repeating after Shift was touched" typed
press ctrl+z ctrl+s
holds "$f" 'alpha\nbeta\n'
press ctrl+shift+z ctrl+z ctrl+s
holds "$f" 'alpha\nbeta\n'
press x y ctrl+s
holds "$f" 'xyalpha\nbeta\n'

# A selection typed over: Shift+End selects to the end of the line.
press Home shift+End shift+z ctrl+s
holds "$f" 'Z\nbeta\n'

# Return keeps the indentation; Backspace and Delete take a character; Tab puts a level in.
press End Return space space a b c Return d
press ctrl+s
holds "$f" 'Z\n  abc\n  d\nbeta\n'
press BackSpace Home Delete ctrl+s
holds "$f" 'Z\n  abc\n \nbeta\n'
press Tab x ctrl+s
holds "$f" 'Z\n  abc\n    x \nbeta\n'

# Copy and paste through the clipboard: the whole text twice, and once back.
printf 'one\ntwo\n' >"$f"
press Escape
edit
press ctrl+a ctrl+c ctrl+End ctrl+v ctrl+s
holds "$f" 'one\ntwo\none\ntwo\n'
press ctrl+z ctrl+s
holds "$f" 'one\ntwo\n'
# Cut a line and put it at the end.
press ctrl+Home shift+Down ctrl+x ctrl+End ctrl+v ctrl+s
holds "$f" 'two\none\n'

# A program that asks for what was copied and then leaves, or never reads it,
# does not take the editor with it: more than a pipe holds is copied.
awk 'BEGIN { for (i = 0; i < 5000; i++) print "a line of forty characters, or about so" }' >"$f"
press Escape
edit
press ctrl+a ctrl+c
clip_beside stall paste-stall 'text/plain;charset=utf-8'
stall_pid=$beside_pid
expect_said stall stalled "a program to ask for the copy and not read it"
at=$(mark v)
press ctrl+End z ctrl+s
expect_after v "$at" "saved $f" "the editor to go on beside a program that does not read"
clip paste-none 'text/plain;charset=utf-8' >/dev/null
clip paste-part 'text/plain;charset=utf-8' >/dev/null
got=$(clip paste 'text/plain;charset=utf-8' | tail -n 1)
case $got in
*"200000 bytes"*) ;;
*) fail "another program got: $got" ;;
esac
kill "$stall_pid" 2>/dev/null || true
# A clipboard too long to take is refused whole, not cut short.
clip_beside long copy 'text/plain;charset=utf-8=@17000000'
long_pid=$beside_pid
expect_said long ready "another program to copy a lot"
at=$(mark v)
press ctrl+v
expect_after v "$at" "paste failed" "a paste too long to be refused"
kill "$long_pid" 2>/dev/null || true
# Nor is a program waited for that hands it over a byte at a time.
clip_beside trickle copy 'text/plain;charset=utf-8=%trickle'
trickle_pid=$beside_pid
expect_said trickle ready "another program to copy slowly"
at=$(mark v)
press ctrl+v
expect_after v "$at" "paste failed" "a paste that trickles to be given up"
kill "$trickle_pid" 2>/dev/null || true
printf 'two\none\n' >"$f"
press Escape
edit

# Leaving with changes asks; D throws them away and the file is untouched.
press x
press Escape
sleep 0.3
holds "$f" 'two\none\n'
press d
sleep 0.3
holds "$f" 'two\none\n'
# ... and the viewer shows the file again: `e` edits it once more.
edit

# What was copied goes into the bar that finds and replaces too.
printf 'cat dog cat\n' >"$f"
press Escape
edit
clip_beside word copy 'text/plain;charset=utf-8=cat'
word_pid=$beside_pid
expect_said word ready "another program to copy a word"
sleep 0.3
press ctrl+h ctrl+v Return e e l Return ctrl+s
holds "$f" 'eel dog eel\n'
kill "$word_pid" 2>/dev/null || true
press Escape

# Find and replace: Ctrl+H replaces every match, as one step.
printf 'cat dog cat\ncat\n' >"$f"
press Escape
edit
press ctrl+h c a t Return b i r d Return
press ctrl+s
holds "$f" 'bird dog bird\nbird\n'
press ctrl+z ctrl+s
holds "$f" 'cat dog cat\ncat\n'

# A change on disk since the file was read is not overwritten unasked. (The first
# Escape puts the marks of the search away, the second leaves.)
press Escape Escape
edit
sleep 0.1
printf 'changed elsewhere\n' >"$f"
press z
press ctrl+s
sleep 0.3
holds "$f" 'changed elsewhere\n'
press n
sleep 0.3
holds "$f" 'changed elsewhere\n'
press ctrl+s y
holds "$f" 'zcat dog cat\ncat\n'
press Escape

# Replaced as one change: matches side by side, at the start and at the end of the text,
# replaced by nothing and by more; the caret is left after the first.
printf 'aaaa\nxx aaa\naa' >"$f"
edit
press ctrl+h a a Return BackSpace Return ctrl+s
holds "$f" '\nxx a\n'
press ctrl+z ctrl+s
holds "$f" 'aaaa\nxx aaa\naa'
press ctrl+shift+z ctrl+s
holds "$f" '\nxx a\n'
press ctrl+z ctrl+h a a Return l o n g Return q ctrl+s
holds "$f" 'longqlong\nxx longa\nlong'
press ctrl+z ctrl+z ctrl+s
holds "$f" 'aaaa\nxx aaa\naa'

# Lines selected are moved in and out together, an empty one left alone, each as one step.
press Escape Escape # forgets what was looked for, then leaves
printf 'one\n\n\ttwo\n    three\n' >"$f"
edit
press ctrl+a Tab ctrl+s
holds "$f" '    one\n\n    \ttwo\n        three\n'
press ctrl+z ctrl+s
holds "$f" 'one\n\n\ttwo\n    three\n'
press ctrl+shift+z ctrl+s
holds "$f" '    one\n\n    \ttwo\n        three\n'
press ctrl+a shift+Tab ctrl+s
holds "$f" 'one\n\n\ttwo\n    three\n'
press shift+Tab ctrl+s
holds "$f" 'one\n\ntwo\nthree\n'
# (With nothing left to take out, nothing is changed: undo undoes the step before.)
press shift+Tab ctrl+z ctrl+s
holds "$f" 'one\n\n\ttwo\n    three\n'
press Escape

# A file taken away while it is edited (another program moved it) is asked about,
# and written again with the mode it had.
printf 'kept\n' >"$f"
chmod 750 "$f"
edit
rm "$f"
press x ctrl+s
sleep 0.3
[ ! -e "$f" ] || fail "a file that had gone was made again unasked"
press y
holds "$f" 'xkept\n'
[ "$(stat -c %a "$f")" = 750 ] || fail "a file made again did not get the mode it had"
chmod 644 "$f"
press Escape

# What the file had besides its text stays: CR LF line endings, no break at the end, its mode.
printf 'a\r\nb' >"$f"
chmod 640 "$f"
edit
press x ctrl+s
holds "$f" 'xa\r\nb'
[ "$(stat -c %a "$f")" = 640 ] || fail "the file's mode changed when it was saved"
press Escape

# In a file that mixes them, what is typed at the end of a CR LF line goes before the CR.
printf 'one\r\ntwo\r\nthree\n' >"$f"
edit
press End shift+x Down End shift+y ctrl+s
holds "$f" 'oneX\r\ntwoY\r\nthree\n'
# Tab and Shift+Tab over several lines leave each line its own break.
press ctrl+a Tab ctrl+s
holds "$f" '    oneX\r\n    twoY\r\n    three\n'
press ctrl+a shift+Tab ctrl+s
holds "$f" 'oneX\r\ntwoY\r\nthree\n'
press ctrl+a shift+Tab ctrl+s
holds "$f" 'oneX\r\ntwoY\r\nthree\n'
press Escape

# A file whose name is as long as a name may be is saved the same way: written
# anew and put in the old one's place, not over it, where it could be left half
# written.
long=$dir/$(printf '%0251d' 0).txt
printf 'long\n' >"$long"
kill "$v_pid"
wait "$v_pid" || fail "tw-view ended with status $? when told to" # (it writes to v.log until then)
view v "$long"
v_pid=$view_pid
inode=$(stat -c %i "$long")
edit
press x ctrl+s
holds "$long" 'xlong\n'
[ "$(stat -c %i "$long")" != "$inode" ] || fail "a file with a long name was written over"
press Escape

# What cannot be edited is not: a binary file, a file that is not UTF-8.
printf '\000\001binary\n' >"$dir/bin.dat"
printf 'caf\351\n' >"$dir/latin1.txt"
kill "$v_pid"
view b "$dir/bin.dat"
b_pid=$view_pid
at=$(mark b)
press e
expect_after b "$at" "edit refused" "a binary file not to be edited"
kill "$b_pid"
view l "$dir/latin1.txt"
l_pid=$view_pid
at=$(mark l)
press e
expect_after l "$at" "edit refused" "text that is not UTF-8 not to be edited"
kill "$l_pid"

# A file that could not be read when it was looked at (another program was putting a
# new one in its place) and is there again: a double click reads it before editing.
s=$dir/again.sh
printf '# one\n' >"$s"
view r "$s"
rm "$s"
at=$(mark r)
press j
expect_after r "$at" "reloaded" "the file to be found gone"
printf '# two\n' >"$s"
point r 100 40
at=$(mark r)
press click click
expect_after r "$at" "edit on" "a double click to edit a file that is there again"
press ctrl+Home x ctrl+s
holds "$s" 'x# two\n'
press Escape
press q
wait "$view_pid" || fail "tw-view ended with status $? after editing a file made again"

# A double click on the text starts editing there.
printf 'double click\n' >"$f"
view d "$f"
at=$(mark d)
point d 100 40
press click click
expect_after d "$at" "edit on" "a double click to start editing"

# Closing the window with changes not saved asks, as leaving the editor does;
# D throws them away and the window goes.
d_pid=$view_pid
press x y z
at=$(mark d)
press super+q
expect_after d "$at" "closing asks" "closing with changes to be asked about"
press Escape
sleep 0.3
kill -0 "$d_pid" 2>/dev/null || fail "the viewer closed with changes not saved"
at=$(mark d)
press super+q
expect_after d "$at" "closing asks" "closing to be asked about again"
press d
status=0
wait "$d_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-view ended with status $status after the changes were thrown away"
holds "$f" 'double click\n'

# Markdown: a list goes on when Return is pressed in it (a number one more, a box not ticked, a quote's mark),
# and ends on Return in an empty item; Tab moves a list line in and Shift+Tab out; Ctrl+B and Ctrl+I put marks
# round the selection and take them away; Ctrl+K makes a link with the address ready to be typed over; an address
# pasted over words makes them a link.
m=$dir/aids.md
view_md() {
	name=$1
	view "$name" "$m"
	expect_said "$name" "show $m text" "a Markdown file to edit"
	at=$(mark "$name")
	press e
	expect_after "$name" "$at" "edit on" "e to edit the Markdown"
}
printf -- '- one\n' >"$m"
view_md aid1
press End Return t w o ctrl+s
holds "$m" '- one\n- two\n'
press Return Return ctrl+s
holds "$m" '- one\n- two\n\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf -- '1. a\n' >"$m"
view_md aid2
press End Return b ctrl+s
holds "$m" '1. a\n2. b\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf -- '- [x] a\n> quote\n' >"$m"
view_md aid3
press End Return b ctrl+s
holds "$m" '- [x] a\n- [ ] b\n> quote\n'
press Down End Return c ctrl+s
holds "$m" '- [x] a\n- [ ] b\n> quote\n> c\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf -- '- a\n- b\n' >"$m"
view_md aid4
press Down Tab ctrl+s
holds "$m" '- a\n    - b\n'
press shift+Tab ctrl+s
holds "$m" '- a\n- b\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf 'hello world\n' >"$m"
view_md aid5
press shift+Right shift+Right shift+Right shift+Right shift+Right ctrl+b ctrl+s
holds "$m" '**hello** world\n'
press ctrl+b ctrl+s
holds "$m" 'hello world\n'
press ctrl+i ctrl+s
holds "$m" '*hello* world\n'
press ctrl+k x ctrl+s
holds "$m" '*[hello](x)* world\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# An address cut and pasted over words makes them a link.
printf 'https://e.com/x\nword\n' >"$m"
view_md aid6
press Home shift+End ctrl+x
sleep 0.2
press Down Home shift+Right shift+Right shift+Right shift+Right ctrl+v ctrl+s
holds "$m" '\n[word](https://e.com/x)\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# Going to a line shows it and puts the caret there, on the page as in the source; and the page of a file only
# looked at goes there too, where `e` then starts.
number() { grep -n "$1" "$m" | cut -d : -f 1; }
n=0
while [ $n -lt 300 ]; do printf 'para%s\n\n' $n; n=$((n + 1)); done >"$m"
view_md goto
press ctrl+g 5 0 1 Return pause:300
point goto 300 300
press click pause:100 z ctrl+s
wait_until "what was typed to be saved" grep -q z "$m"
[ "$(number z)" -gt 450 ] || fail "a click after going to line 501 was on line $(number z)"
press ctrl+g 3 0 1 Return y ctrl+s
wait_until "what was typed next to be saved" grep -q y "$m"
[ "$(number y)" = 301 ] || fail "what was typed after going to line 301 went to line $(number y)"
press Escape q
wait "$view_pid" 2>/dev/null || true
view look "$m"
expect_said look "show $m text" "the file to be looked at"
press ctrl+g 4 0 1 Return pause:300 e
expect_said look "edit on" "e to edit it from there"
press x ctrl+s
wait_until "what was typed there to be saved" grep -q x "$m"
[ "$(number x)" -gt 350 ] || fail "e after going to line 401 of the page began on line $(number x)"
press Escape q
wait "$view_pid" 2>/dev/null || true

# A picture whose name is typed letter by letter is shown however many letters it took: each name so far is one
# that is not there.
python3 -I -c '
import struct, sys, zlib
def part(name, data):
    return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))
open(sys.argv[1], "wb").write(b"\x89PNG\r\n\x1a\n" + part(b"IHDR", struct.pack(">IIBBBBB", 4, 4, 8, 2, 0, 0, 0)) +
    part(b"IDAT", zlib.compress((b"\0" + b"\xff\0\0" * 4) * 4)) + part(b"IEND", b""))' "$dir/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.png"
printf 'words\n\n![]()\n\nend\n' >"$m"
view_md names
press super+f pause:500 ctrl+p Down Down End Left # with the page beside the text
n=0
set --
while [ $n -lt 32 ]; do set -- "$@" a pause:80; n=$((n + 1)); done
press "$@" period p n g
expect_said names "md image ready" "the picture named to be shown"
press ctrl+s Escape q
wait "$view_pid" 2>/dev/null || true

# A page that the text has outgrown is not left as it was, saying nothing of what is typed: the source is shown.
printf 'small\n' >"$m"
view_md grown
clip_beside bulk copy 'text/plain;charset=utf-8=@5000000'
bulk_pid=$beside_pid
expect_said bulk ready "another program to copy more than a page takes"
at=$(mark grown)
press ctrl+v
expect_after grown "$at" "edit source" "the source to be shown when there can be no page"
kill "$bulk_pid" "$view_pid" 2>/dev/null || true
wait "$view_pid" 2>/dev/null || true

# Markdown is edited on its page: every block as the page but the one the caret is in, which is its text. Up and
# Down go by rows of the page, into the next block; a click puts the caret where it was clicked; Ctrl+P goes to the
# source and back.
printf 'one\n\ntwo\n' >"$m"
view_md live1
press Down x ctrl+s
holds "$m" 'one\n\nxtwo\n' # the keys have reached tw-view
# Nothing is drawn again while nothing happens, the page being edited included.
sleep 0.3
drawn=$(lines live1)
sleep 1
[ "$(lines live1)" -eq "$drawn" ] || fail "tw-view drew again with nothing to do while editing a page"
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf 'hello world\n' >"$m"
view_md live2
point live2 600 20
press click
press shift+z ctrl+s
holds "$m" 'hello worldZ\n'
point live2 24 20
press click
press shift+y ctrl+s
holds "$m" 'Yhello worldZ\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

printf 'text\n' >"$m"
view_md live3
at=$(mark live3)
press ctrl+p
expect_after live3 "$at" "edit source" "Ctrl+P to show the source"
press x ctrl+s
holds "$m" 'xtext\n'
at=$(mark live3)
press ctrl+p
expect_after live3 "$at" "edit page" "Ctrl+P to show the page again"
press y ctrl+s
holds "$m" 'xytext\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# On the page too: End in a file with a mix of line breaks is before the CR.
printf 'one\r\ntwo\r\n\r\nthree\n' >"$m"
view_md live5
press End shift+x Down End shift+y ctrl+s
holds "$m" 'oneX\r\ntwoY\r\n\r\nthree\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# A blank line between two blocks is a place to write: it is the block being edited when the caret is on it.
printf 'one\n\ntwo\n' >"$m"
view_md live4
press End Right x ctrl+s
holds "$m" 'one\nx\ntwo\n'
press Return Return y ctrl+s
holds "$m" 'one\nx\n\ny\ntwo\n'
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# Told to end (the machine powers off, its terminal is closed) with changes not saved, the viewer keeps them.
for signal in TERM HUP; do
	printf 'text\n' >"$dir/$signal.txt"
	view "$signal" "$dir/$signal.txt"
	at=$(mark "$signal")
	press e
	expect_after "$signal" "$at" "edit on" "e to edit before SIG$signal"
	at=$(mark "$signal")
	press x y z
	expect_after "$signal" "$at" "draw 640x720" "the typing before SIG$signal to be shown"
	sleep 0.3
	kill -"$signal" "$view_pid"
	wait "$view_pid" || fail "tw-view ended with status $? on SIG$signal"
	grep -q xyz "$home/state/tw-view/recovered/$signal".txt.* || fail "what was typed is not kept on SIG$signal"
	holds "$dir/$signal.txt" 'text\n'
done

# What is kept has a name of its own: numbered if two of one name end in one second, and
# cut if the file's is as long as a name may be.
now=$(date +%s)
i=0
while [ "$i" -lt 60 ]; do
	: >"$home/state/tw-view/recovered/same.txt.$((now + i))"
	i=$((i + 1))
done
for name in "$dir/same.txt" "$long"; do
	printf 'text\n' >"$name"
	view named "$name"
	at=$(mark named)
	press e
	expect_after named "$at" "edit on" "e to edit before the viewer is ended"
	at=$(mark named)
	press u v w
	expect_after named "$at" "draw 640x720" "the typing to be shown"
	sleep 0.3
	kill -TERM "$view_pid"
	wait "$view_pid" || fail "tw-view ended with status $? on SIGTERM"
done
grep -q uvw "$home"/state/tw-view/recovered/same.txt.*-2 || fail "a second file of one name was not kept"
grep -q uvw "$home/state/tw-view/recovered/$(printf '%0200d' 0)".* || fail "a file with a long name was not kept"

# Should tw itself go with changes not saved, they are kept.
printf 'text\n' >"$f"
view last "$f"
at=$(mark last)
press e
expect_after last "$at" "edit on" "e to edit once more"
at=$(mark last)
press x y z
expect_after last "$at" "draw 640x720" "the typing to be shown"
sleep 0.3
kill -TERM "$tw_pid"
wait "$tw_pid" || fail "tw did not end cleanly"
tw_pid=
wait_until "the unsaved text to be kept" sh -c "ls '$home/state/tw-view/recovered'/edit.txt.* >/dev/null 2>&1"
grep -q xyz "$home"/state/tw-view/recovered/edit.txt.* || fail "the kept text is not what was typed"
