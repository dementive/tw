#!/bin/sh
# tw-files: what it shows and what keys and the mouse do in it, against a
# folder tree made for the purpose. It says what it did on stderr with -d,
# and the test reads that.
#
# $3 = tw-test-keys, $4 = tw-files, $5 = tw-view, $6 = tw-test-clip.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
files_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
clip_bin=$(cd "$(dirname "$6")" && pwd)/$(basename "$6")
# Quick Look runs tw-view, which tw-files finds in its PATH.
ln -s "$(cd "$(dirname "$5")" && pwd)/$(basename "$5")" "$bin_dir/tw-view"

home=$run_dir/home
# No mounted drives: the trash it empties is the test's own, never one of this machine's.
: >"$run_dir/mountinfo"
tree=$home/tree
mkdir -p "$tree/sub/deeper" "$tree/2" "$tree/10" "$tree/alpha" "$home/.config"
: >"$tree/z.txt"
: >"$tree/.hidden"
printf 'hello\n' >"$tree/sub/inner.txt"
ln -s "$tree/sub" "$tree/link"

# files <name> [arguments]: tw-files -d, its log in $run_dir/<name>.log.
files() {
	name=$1
	shift
	: >"$run_dir/$name.log" # as in spawn_client()
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
		HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
		TW_MOUNTINFO="$run_dir/mountinfo" TW_FILES_JOB_GATE="${job_gate:-}" \
		"$files_bin" -d "$@" >"$run_dir/$name.out" 2>"$run_dir/$name.log" &
	files_pid=$!
	client_pids="$client_pids $files_pid"
	wait_until "$name to have the keyboard" grep -qx keyboard "$run_dir/$name.log"
}
said() { grep -qx "$2" "$run_dir/$1.log"; }      # <name> <line>
expect_said() { wait_until "$3" said "$1" "$2"; } # <name> <line> <description>
# Waits for a line after the point `mark` reached in the log.
mark() { lines "$1"; }
expect_after() { # <name> <point> <line> <description>
	wait_until "$4" sh -c "tail -n +$(($2 + 1)) '$run_dir/$1.log' | grep -qx '$3'"
}

gone() { ! kill -0 "$1" 2>/dev/null; }
picker_result() {
	output=$run_dir/$1.out
	wait_until "$1 to close" gone "$files_pid"
	wait "$files_pid" || fail "$1 exited with an error"
	shift
	# Compare all bytes, including the NUL after each path.
	expected=$(for path do printf '%s\0' "$path"; done | od -An -v -tx1)
	[ "$(od -An -v -tx1 "$output")" = "$expected" ] || fail "unexpected paths in $output"
}

start_tw -d
files choose --pick-folder "$tree"
expect_said choose "draw 640x720" "the folder picker to be drawn"
wait_settled
pointer_to 550 706
click
picker_result choose "$tree"
files selected --pick-folder "$tree"
press s u b ctrl+Return
picker_result selected "$tree/sub"
files attach --pick-files "$tree/sub"
press i n n Return
picker_result attach "$tree/sub/inner.txt"
mkdir "$home/picks"
: >"$home/picks/a file"
: >"$home/picks/b"
files many --pick-files "$home/picks"
press ctrl+a ctrl+Return
picker_result many "$home/picks/a file" "$home/picks/b"
files cancel --pick-folder "$tree"
press Escape
picker_result cancel
files fm "$tree"
fm_pid=$files_pid
expect_said fm "go $tree" "the folder to be shown"
expect_said fm "draw 640x720" "the window to be drawn"

# Everything, with the dot file: the owner's Thunar shows hidden files.
press ctrl+a
expect_said fm "selected 7" "Ctrl+A to select the 6 entries and the dot file"
press Escape
expect_said fm "selected 0" "Escape to select nothing"
press ctrl+shift+i
expect_said fm "selected 7" "Ctrl+Shift+I to invert"
press Escape

# A click on one of many selected entries selects that one alone, as in Thunar:
# kept all selected, Delete would then trash every one of them.
press ctrl+2
at=$(mark fm)
press ctrl+a "move:300,150:1280,720" click
wait_until "a click among all selected to leave one" \
	sh -c "tail -n +$((at + 1)) '$run_dir/fm.log' | grep -Eq '^clicked .* selected 1\$'"
press Escape ctrl+1

# Hidden files: off, and back.
press ctrl+h
expect_said fm "hidden 1" "Ctrl+H to hide"
press ctrl+a
expect_after fm 0 "selected 6" "the dot file left out"
press Escape
press ctrl+h
expect_said fm "hidden 0" "Ctrl+H to show them again"

# Typing looks for a name; Return opens it.
at=$(mark fm)
press s u b
expect_after fm "$at" "select sub" "typing sub to find it"
at=$(mark fm)
press Return
expect_after fm "$at" "go $tree/sub" "Return to enter the folder"
# Once entered, a folder in which nothing changes is not read again.
sleep 0.8
! since fm "$at" | grep -qx reload || fail "a folder just entered was read twice"

# History, and up. Backspace and Alt+Left go back, Alt+Right forward.
at=$(mark fm)
press alt+Left
expect_after fm "$at" "go $tree" "Alt+Left to go back"
at=$(mark fm)
press alt+Right
expect_after fm "$at" "go $tree/sub" "Alt+Right to go forward"
at=$(mark fm)
press BackSpace
expect_after fm "$at" "go $tree" "Backspace to go back"
at=$(mark fm)
press alt+Up
expect_after fm "$at" "go $home" "Alt+Up to go to the parent"
at=$(mark fm)
press alt+Home
expect_after fm "$at" "go $home" "Alt+Home to go home"

# The views and the zoom.
press ctrl+2
expect_said fm "view 1" "Ctrl+2 for the detailed list"
press ctrl+3
expect_said fm "view 2" "Ctrl+3 for the compact list"
press ctrl+1
expect_said fm "view 0" "Ctrl+1 for the icons"
press ctrl+0
expect_said fm "zoom 250" "Ctrl+0 for the default zoom of icons"
press ctrl+minus
expect_said fm "zoom 200" "Ctrl+minus to zoom out a step"
press ctrl+equal
press ctrl+equal
expect_said fm "zoom 300" "Ctrl+= to zoom in"

# The location bar takes a path, and ~.
at=$(mark fm)
press ctrl+l
press t r e e
press Return
expect_after fm "$at" "go $tree" "a name to be looked for in the folder shown"
press ctrl+l
press shift+grave slash t r e e slash s u b
at=$(mark fm)
press Return
expect_after fm "$at" "go $tree/sub" "~/tree/sub to be entered"

# Typed fuzzily: a few letters of a folder's name find it below the home folder, and a
# path is completed a part at a time.
at=$(mark fm)
press ctrl+l
press d p r
press Return
expect_after fm "$at" "go $tree/sub/deeper" "dpr to find the folder deeper, below the home folder"
at=$(mark fm)
press ctrl+l
press shift+grave slash t r e e slash s b
press Return
expect_after fm "$at" "go $tree/sub" "~/tree/sb to find sub in the folder typed"

# Ctrl+D pins the folder shown to the side pane, in the file Thunar shares, and
# again lets it go.
at=$(mark fm)
press ctrl+d
expect_after fm "$at" "pin $tree/sub" "Ctrl+D to pin the folder"
grep -qx "file://$tree/sub" "$home/.config/gtk-3.0/bookmarks" || fail "the pinned folder is not in the bookmarks file"
at=$(mark fm)
press ctrl+d
expect_after fm "$at" "unpin $tree/sub" "Ctrl+D again to let it go"
if grep -q "tree" "$home/.config/gtk-3.0/bookmarks"; then fail "the folder is still in the bookmarks file"; fi

# Open With: the programs for the file's type in the menu, and "Other Application"
# asking by name. The stand-in program writes what it was given.
mkdir -p "$home/.local/share/applications"
fake_program openwith-stub "for a in \"\$@\"; do echo \"\$a\" >>'$run_dir/openwith.out'; done"
cat >"$home/.local/share/applications/stub.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=0 Stub
Exec=$bin_dir/openwith-stub %f
MimeType=text/plain;
DESKTOP
# The user's list is read before the machine's, which may name another program.
# (No ';' at its end, so that the one tw writes below is told from it.)
printf '[Default Applications]\ntext/plain=stub.desktop\n' >"$home/.config/mimeapps.list"
press i n n
at=$(mark fm)
press F10 Down Down Return Down Return
expect_after fm "$at" "open-with stub.desktop $tree/sub/inner.txt" "Open With to run the program for text"
wait_until "the program to have its file" grep -qx "$tree/sub/inner.txt" "$run_dir/openwith.out"
at=$(mark fm)
press F10 Down Down Return Up Return
press s t u b
press Return
expect_after fm "$at" "open-with stub.desktop $tree/sub/inner.txt" "Other Application to find the program by name"
# The box in that panel makes the program the default for the type: Tab ticks it.
at=$(mark fm)
press F10 Down Down Return Up Return
press s t u b Tab Return
expect_after fm "$at" "default text/plain stub.desktop" "the box ticked to make the program the default"
wait_until "mimeapps.list to name it" grep -qx "text/plain=stub.desktop;" "$home/.config/mimeapps.list"

# Alt+I J K L are the arrow keys, as Mod+I J K L are tw's directions; with Shift, J and L
# are Back and Forward and I the parent folder.
press Escape
at=$(mark fm)
press alt+l
expect_after fm "$at" "selected 1" "Alt+L to move the cursor as Right does"
at=$(mark fm)
press alt+shift+i
expect_after fm "$at" "go $tree" "Alt+Shift+I to go to the parent folder"

# Ctrl+S searches for files below the folder shown: a few letters of a name, and Return
# shows the folder it is in.
at=$(mark fm)
press ctrl+s
expect_after fm "$at" "search $tree" "Ctrl+S to start a search"
at=$(mark fm)
press i n n
press Return
expect_after fm "$at" "go $tree/sub" "a search for inn to go to the folder of inner.txt"
at=$(mark fm)
press alt+shift+j
expect_after fm "$at" "go $tree" "Alt+Shift+J to go back"
# A click on what was found is Return on it.
at=$(mark fm)
press ctrl+s i n n
pointer_to 300 58
click
expect_after fm "$at" "go $tree/sub" "a click on inner.txt to go to its folder"
at=$(mark fm)
press alt+shift+j
expect_after fm "$at" "go $tree" "Alt+Shift+J to go back again"
at=$(mark fm)
press alt+shift+l
expect_after fm "$at" "go $tree/sub" "Alt+Shift+L to go forward"

# A click anywhere on the location bar starts it (there is no pencil), and typing finds folders.
at=$(mark fm)
pointer_to 300 22
click
press d p r
press Return
expect_after fm "$at" "go $tree/sub/deeper" "a click on the bar, then dpr, to find deeper"
at=$(mark fm)
press alt+shift+j
expect_after fm "$at" "go $tree/sub" "back from it"

# Dragging the edge of the side pane to nothing collapses it to the icons; dragging it out opens it.
# (One run of the key tool, as its pointer lets go of the button when it ends.)
press "move:146,300:$screen_size" down "move:20,300:$screen_size" up
expect_said fm "side rail" "the side pane collapsed when dragged down"
press "move:45,300:$screen_size" down "move:145,300:$screen_size" up
expect_said fm "side full" "the side pane opened when dragged out"

# Clicking: the side pane's first place is the home folder.
at=$(mark fm)
pointer_to 60 85
click
expect_after fm "$at" "go $home" "a click on the home folder in the side pane"
at=$(mark fm)
press alt+Left
expect_after fm "$at" "go $tree/sub" "back from it"

# A change in the folder is noticed.
at=$(mark fm)
: >"$tree/sub/new.txt"
expect_after fm "$at" "reload" "the new file to be noticed"

# A folder that is not there: it opens the home folder. Ctrl+W then ends that
# one, cleanly.
files missing "$tree/nowhere"
missing_pid=$files_pid
expect_said missing "go $home" "a folder that does not exist to fall back to home"
press ctrl+w
status=0
wait "$missing_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-files exited with status $status on Ctrl+W"
if grep -q 'Sanitizer\|runtime error' "$run_dir/fm.log" "$run_dir/missing.log"; then
	fail "sanitizer report in tw-files"
fi

# --- Files: the clipboard, the trash, renaming, new folders and undo ----------
work=$home/work
mkdir -p "$work/in"
printf 'alpha\n' >"$work/a.txt"
printf 'beta\n' >"$work/b.txt"
# The first window is closed: the clicks below are at places in the one window there is.
kill "$fm_pid"
wait "$fm_pid" 2>/dev/null || true
files ops "$work"
expect_said ops "go $work" "the work folder to be shown"
exists() { [ -e "$1" ] || [ -L "$1" ]; }
# finished <log> <mark>: a job started after the mark has been heard from to
# its end: only then is there something to undo, and its files are all there.
finished() { expect_after "$1" "$2" "job done" "the job to end"; }
absent() { ! exists "$1"; }
# select <typed name...> <name>: types the first letters, which selects it.
select_file() {
	press Escape Escape
	name=$1
	shift
	press "$@"
	expect_said ops "select $name" "$name to be selected"
}

# Copy and paste in the same folder makes "(copy 1)".
select_file a.txt a period
press ctrl+c
expect_said ops "copy 1" "Ctrl+C to copy one item"
# A program that asks for what was copied and leaves at once does not take
# tw-files with it.
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" paste-none text/uri-list >/dev/null
sleep 0.2
kill -0 "$files_pid" 2>/dev/null || fail "tw-files was killed by a program that did not read the clipboard"
at=$(mark ops)
press ctrl+v
expect_after ops "$at" "paste 1" "Ctrl+V to paste it"
wait_until "the copy to exist" exists "$work/a (copy 1).txt"
finished ops "$at"
[ "$(cat "$work/a (copy 1).txt")" = alpha ] || fail "the copy differs"

# Undo trashes the copy, redo copies it again.
at=$(mark ops)
press ctrl+z
expect_after ops "$at" "undo 1" "Undo to run"
wait_until "the copy to be trashed by Undo" absent "$work/a (copy 1).txt"
finished ops "$at"
at=$(mark ops)
press ctrl+shift+z
expect_after ops "$at" "redo 1" "Redo to run"
wait_until "the copy to be back" exists "$work/a (copy 1).txt"
finished ops "$at"

# Some programs name a folder with a "/" at the end: it keeps its name.
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" copy \
	"text/uri-list=file://$tree/sub/deeper/" >"$run_dir/slash.log" &
client_pids="$client_pids $!"
wait_until "a folder to be copied by another program" grep -q '^ready' "$run_dir/slash.log"
at=$(mark ops)
press ctrl+v
expect_after ops "$at" "paste 1" "Ctrl+V to paste a folder"
wait_until "the folder under its own name" exists "$work/deeper"
finished ops "$at"
rm -r "$work/deeper"

# Cut, go into another folder and paste: it is moved, and Undo moves it back.
select_file b.txt b period
press ctrl+x
expect_said ops "cut 1" "Ctrl+X to cut"
press Escape Escape
press i n
at=$(mark ops)
press Return
expect_after ops "$at" "go $work/in" "Return to enter the folder"
at=$(mark ops)
press ctrl+v
expect_after ops "$at" "move 1" "Ctrl+V to move what was cut"
wait_until "the file to be moved" exists "$work/in/b.txt"
finished ops "$at"
absent "$work/b.txt" || fail "the moved file is still where it was"
at=$(mark ops)
press ctrl+z
expect_after ops "$at" "undo 1" "Undo to run on the move"
wait_until "the move to be undone" exists "$work/b.txt"
finished ops "$at"
absent "$work/in/b.txt" || fail "the file was not moved back"
at=$(mark ops)
press alt+Up
expect_after ops "$at" "go $work" "Alt+Up to go to the work folder"

# The trash: Delete moves to it, the info file says where from.
select_file a.txt a period
at=$(mark ops)
press Delete
expect_after ops "$at" "trash 1" "Delete to trash the selected file"
trash=$home/.local/share/Trash
wait_until "the file to be in the trash" exists "$trash/files/a.txt"
finished ops "$at"
absent "$work/a.txt" || fail "the file is still in the folder"
grep -q "^Path=$work/a.txt$" "$trash/info/a.txt.trashinfo" || fail "the info file does not say where it was"
grep -q '^DeletionDate=' "$trash/info/a.txt.trashinfo" || fail "the info file has no date"

# Undo puts it back, where it was.
at=$(mark ops)
press ctrl+z
expect_after ops "$at" "undo 1" "Undo to run on the trashing"
wait_until "Undo to restore it" exists "$work/a.txt"
absent "$trash/files/a.txt" || fail "it is still in the trash"
absent "$trash/info/a.txt.trashinfo" || fail "its info file is still there"

# Rename in place: F2, type, Return.
select_file a.txt a period
press F2
expect_said ops "rename a.txt" "F2 to begin renaming"
press ctrl+a
press r e n a m e d period t x t
at=$(mark ops)
press Return
expect_after ops "$at" "renamed renamed.txt" "Return to rename"
wait_until "the renamed file" exists "$work/renamed.txt"
absent "$work/a.txt" || fail "the old name is still there"

# A new folder, named in a dialog.
at=$(mark ops)
press ctrl+shift+n
press ctrl+a
press m a d e
press Return
expect_after ops "$at" "mkdir made" "a new folder to be made"
wait_until "the new folder" exists "$work/made"

# A folder read again, as when anything in it changes, keeps what was being
# done in it, though what comes or goes moves the entries about.
mkdir "$work/merge"
for f in b c d; do : >"$work/merge/$f.txt"; done
at=$(mark ops)
press ctrl+r
expect_after ops "$at" "reload" "Ctrl+R to find the new folder"
select_file merge m e r
at=$(mark ops)
press Return
expect_after ops "$at" "go $work/merge" "the folder to be entered"
# Renaming goes on.
select_file c.txt c period
press F2
expect_said ops "rename c.txt" "F2 to begin renaming c.txt"
at=$(mark ops)
: >"$work/merge/a.txt"
expect_after ops "$at" "reload editing c.txt" "renaming to go on through a reload"
press ctrl+a e e period t x t
at=$(mark ops)
press Return
expect_after ops "$at" "renamed ee.txt" "Return to rename it"
wait_until "it to be renamed" exists "$work/merge/ee.txt"
# Unless what was being renamed is gone.
sleep 0.5
select_file b.txt b period
press F2
expect_said ops "rename b.txt" "F2 to begin renaming b.txt"
at=$(mark ops)
rm "$work/merge/b.txt"
expect_after ops "$at" "rename gone" "renaming to end when the file goes"
# The cursor goes to what took the place of one that is gone.
sleep 0.5
select_file d.txt d period
at=$(mark ops)
rm "$work/merge/d.txt"
expect_after ops "$at" "reload cursor ee.txt" "the cursor to move to the next"
# A rubber band held with Ctrl keeps what was selected before it, which a
# reload in the middle of the drag has moved.
sleep 0.5
select_file ee.txt e e
at=$(mark ops)
press hold:ctrl "move:400,600:$screen_size" down pause:1500 "move:420,620:$screen_size" up hold: &
drag=$!
sleep 0.5
: >"$work/merge/0.txt"
expect_after ops "$at" "reload" "the folder to be read during the drag"
wait "$drag"
at=$(mark ops)
press F2
expect_after ops "$at" "rename ee.txt" "ee.txt, and it alone, to be selected still"
press Escape
at=$(mark ops)
press alt+Left
expect_after ops "$at" "go $work" "back to the work folder"

# The trash as a place: its files listed as they were named, Restore from its
# menu, and Empty Trash asking first.
printf 'gone\n' >"$work/t.txt"
at=$(mark ops)
press ctrl+r
expect_after ops "$at" "reload" "Ctrl+R to read the folder again"
select_file t.txt t period
press Delete
wait_until "t.txt to be in the trash" exists "$trash/files/t.txt"
at=$(mark ops)
pointer_to 60 113
click
expect_after ops "$at" "go trash://" "a click on Trash in the side pane"
select_file t.txt t period
press F10 Down Return
wait_until "Restore to put t.txt back" exists "$work/t.txt"
absent "$trash/files/t.txt" || fail "it is still in the trash after Restore"
# Two things of one name in the trash: a reload keeps the one selected, and not
# both, which Shift+Delete would then both destroy.
for stored in dup dup.2; do
	echo "$stored" >"$trash/files/$stored"
	printf '[Trash Info]\nPath=%s/dup\nDeletionDate=2026-01-01T00:00:00\n' "$work" >"$trash/info/$stored.trashinfo"
done
at=$(mark ops)
press ctrl+r
expect_after ops "$at" "reload" "the trash to be read again"
select_file dup d u p
at=$(mark ops)
press ctrl+r
expect_after ops "$at" "kept 1" "one of two of a name to stay the only one selected"
rm "$trash/files/dup" "$trash/files/dup.2" "$trash/info/dup.trashinfo" "$trash/info/dup.2.trashinfo"
at=$(mark ops)
press ctrl+r
expect_after ops "$at" "reload" "the trash to be read without them"
press Escape Escape

# Empty Trash is the first entry of the menu with nothing selected. It asks,
# Cancel first, so a Return keeps everything, and Tab then Return does it.
press ctrl+r
press Escape Escape
printf 'kept\n' >"$work/k.txt"
mkdir "$work/kdir"
: >"$work/kdir/inside"
press alt+Left
select_file k.txt k period
press Delete
wait_until "k.txt to be in the trash" exists "$trash/files/k.txt"
at=$(mark ops)
click
expect_after ops "$at" "go trash://" "Trash to be shown again"
press Escape Escape
press F10 Down Return
sleep 0.3
press Return
sleep 0.3
exists "$trash/files/k.txt" || fail "Empty Trash went ahead without being confirmed"
at=$(mark ops)
press F10 Down Return
press Tab Return
empty() { [ -z "$(ls "$trash/files")" ] && [ -z "$(ls "$trash/info")" ]; }
wait_until "the trash to be emptied" empty
expect_after ops "$at" "trash empty" "the side pane to hear of it"
at=$(mark ops)
press alt+Left
expect_after ops "$at" "go $work" "Alt+Left to go back to the work folder"

# Tabs: a new one on the same folder, each with a place of its own, switched
# with the keyboard and the mouse, closed again; the window ends with the last.
at=$(mark ops)
press ctrl+t
expect_after ops "$at" "tab 2 of 2" "Ctrl+T to open a tab"
press Escape Escape
press i n
at=$(mark ops)
press Return
expect_after ops "$at" "go $work/in" "Return to enter a folder in the second tab"
at=$(mark ops)
press ctrl+Page_Up
expect_after ops "$at" "tab 1 of 2" "Ctrl+PageUp to go to the first tab"
expect_after ops "$at" "go $work" "the first tab to be where it was"
at=$(mark ops)
press ctrl+Page_Down
expect_after ops "$at" "go $work/in" "Ctrl+PageDown to be where the second tab was"
# The tab bar is under the toolbar, beside the side pane; the first tab is at its left.
at=$(mark ops)
pointer_to 200 60
click
expect_after ops "$at" "tab 1 of 2" "a click on the first tab"
at=$(mark ops)
press ctrl+Page_Down
expect_after ops "$at" "tab 2 of 2" "Ctrl+PageDown to go to the second tab"
at=$(mark ops)
press ctrl+w
expect_after ops "$at" "tabs 1" "Ctrl+W to close a tab"
expect_after ops "$at" "go $work" "the tab that is left to be shown"
select_file in i n
at=$(mark ops)
press ctrl+shift+p
expect_after ops "$at" "tabs 2" "Ctrl+Shift+P to open the folder in a tab"
press ctrl+Page_Down
at=$(mark ops)
press ctrl+w
expect_after ops "$at" "tabs 1" "Ctrl+W to close it again"
expect_after ops "$at" "go $work" "the work folder to be shown again"

# Properties of the selected file, closed with Escape; and a custom action
# ("Open Terminal Here", from config.h) in the menu of the empty space, which
# runs its command through /bin/sh with the folder shown.
fake_program footclient 'echo "$@" >"'"$run_dir"'/term-ran"'
select_file renamed.txt r e n
at=$(mark ops)
press alt+Return
expect_after ops "$at" "properties" "Alt+Return to show the properties"
press Escape
press Escape Escape ctrl+2
pointer_to 400 500
press click:273
pointer_to 450 657
click
wait_until "the custom action to run its command" exists "$run_dir/term-ran"
grep -q -- "--working-directory $work" "$run_dir/term-ran" || fail "the terminal was not asked for the folder shown: $(cat "$run_dir/term-ran")"
press ctrl+1
# Alt+T is the same action from the keyboard, for the folder shown even with
# something selected.
rm -f "$run_dir/term-ran"
select_file renamed.txt r e n
press alt+t
wait_until "Alt+T to run the terminal command" exists "$run_dir/term-ran"
grep -q -- "--working-directory $work" "$run_dir/term-ran" || fail "Alt+T did not ask for the folder shown: $(cat "$run_dir/term-ran")"

# Quick Look: Space shows the selected file in a tw-view of its own inside the
# window, arrows go through the folder's files and the selection follows,
# Escape ends it, and no viewer is left running.
viewers() {
	# This test's own: the tests of the viewer run beside this one.
	for entry in /proc/[0-9]*; do
		[ "$(cat "$entry/comm" 2>/dev/null)" = tw-view ] &&
			tr '\0' '\n' 2>/dev/null <"$entry/environ" | grep -qx "XDG_RUNTIME_DIR=$run_dir" &&
			echo "$entry"
	done
}
printf 'line one\nline two\n' >"$work/zz-first.txt"
printf '#!/bin/sh\necho hi\n' >"$work/zz-second.sh"
press ctrl+r
select_file zz-first.txt z z minus f
at=$(mark ops)
press space
expect_after ops "$at" "quick frame" "Space to open Quick Look and draw a frame"
wait_until "the viewer to show the file" grep -q "^show $work/zz-first.txt text" "$run_dir/ops.log"
[ -n "$(viewers)" ] || fail "no tw-view is running for Quick Look"
# A drag in the viewer that goes out of it, over the side pane: it goes on
# hearing of the pointer, and of the release there.
at=$(mark ops)
press "move:400,300:$screen_size" down "move:60,300:$screen_size" pause:300 up
wait_until "the viewer to hear of a release made outside it" \
	sh -c "tail -n +$((at + 1)) '$run_dir/ops.log' | grep -q '^release -'"
tail -n +"$((at + 1))" "$run_dir/ops.log" | grep -q '^pointer -' ||
	fail "the viewer did not follow a drag that left it"
# Another workspace takes the pointer with the button still down, and the
# release never comes: the viewer is told of one.
sleep 0.5 # or this press on the text is a double click, which edits it
at=$(mark ops)
press "move:400,300:$screen_size" down super+2 pause:300 "move:410,310:$screen_size" pause:300 up
expect_after ops "$at" "release -1 -1" "the viewer's drag to end with the pointer"
press super+1
sleep 0.3
at=$(mark ops)
press Right
wait_until "the next file to be shown" grep -q "^show $work/zz-second.sh text" "$run_dir/ops.log"
! tail -n +"$(($at + 1))" "$run_dir/ops.log" | grep -qx "quick closed" || fail "Quick Look closed when going to the next file"
press Left
wait_until "the first file again" sh -c "[ \"\$(grep -c '^show $work/zz-first.txt text' '$run_dir/ops.log')\" -ge 2 ]"
# Files that come while it is open move the entries about: what is flipped to is
# still what gets selected. One of these sorts before, whichever way the dates run.
at=$(mark ops)
: >"$work/zz-new"
: >"$work/zz-old"
touch -d 2001-01-01 "$work/zz-old"
expect_after ops "$at" "reload" "the new files to be noticed"
at=$(mark ops)
press Right
expect_after ops "$at" "quick select zz-second.sh" "the file flipped to to be the one selected"
at=$(mark ops)
press Left
expect_after ops "$at" "quick select zz-first.txt" "Left to go back to the first file"
rm "$work/zz-new" "$work/zz-old"
at=$(mark ops)
press Escape
expect_after ops "$at" "quick closed" "Escape to close Quick Look"
no_viewers() { [ -z "$(viewers)" ]; }
wait_until "the viewer to be gone" no_viewers
# A picture deleted from inside Quick Look: the one it goes on to is selected,
# although the viewer's list is now shorter than the one it was given.
small_png='\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\002\000\000\000\002\010\006\000\000\000\162\266\015\044\000\000\000\021\111\104\101\124\170\234\143\370\317\300\360\037\204\031\140\014\000\107\312\007\371\147\131\156\267\000\000\000\000\111\105\116\104\256\102\140\202'
mkdir "$work/zz-pictures"
for n in 1 2 3; do
	printf "$small_png" >"$work/zz-pictures/p$n.png"
done
at=$(mark ops)
press ctrl+l
press z z minus p i c
press Return
expect_after ops "$at" "go $work/zz-pictures" "the folder of pictures to be entered"
select_file p1.png p 1
at=$(mark ops)
press space
expect_after ops "$at" "quick frame" "Space on a picture"
at=$(mark ops)
press Delete
wait_until "the picture to be deleted" absent "$work/zz-pictures/p1.png"
wait_until "the next picture to be selected" sh -c "tail -n +$((at + 1)) '$run_dir/ops.log' | grep -q '^quick select p[23].png\$'"
shown=$(tail -n +"$((at + 1))" "$run_dir/ops.log" | grep -c '^quick select p1.png$' || true)
[ "$shown" -eq 0 ] || fail "the deleted picture was selected again"
at=$(mark ops)
press Escape
expect_after ops "$at" "quick closed" "Escape after deleting in Quick Look"
wait_until "the viewer to be gone after deleting" no_viewers
at=$(mark ops)
press alt+Up
expect_after ops "$at" "go $work" "Alt+Up back from the pictures"
select_file zz-first.txt z z minus f

# Editing inside Quick Look: `e` makes the text editable, the keys and the clipboard go
# through the window, Ctrl+S saves, and while there are changes not saved a click away
# does not close the viewer.
at=$(mark ops)
press space
expect_after ops "$at" "quick frame" "Space to open Quick Look again"
at=$(mark ops)
press e x y
expect_after ops "$at" "edit on" "e to edit inside Quick Look"
at=$(mark ops)
press ctrl+s
expect_after ops "$at" "saved $work/zz-first.txt" "Ctrl+S to save inside Quick Look"
wait_until "the edit to be in the file" sh -c "[ \"\$(head -1 '$work/zz-first.txt')\" = xyline\\ one ]"
# Copy and paste go through the file manager's window.
press ctrl+a ctrl+c ctrl+End ctrl+v
sleep 0.4 # the text comes back from this window to the viewer
press ctrl+s
wait_until "the pasted text to be in the file" sh -c "[ \"\$(grep -c 'line two' '$work/zz-first.txt')\" = 2 ]"
# Unsaved changes: a click on the side pane does not close the viewer.
press z
at=$(mark ops)
pointer_to 60 85
click
sleep 0.4
! tail -n +"$(($at + 1))" "$run_dir/ops.log" | grep -qx "quick closed" || fail "a click closed the viewer that has changes not saved"
# Nor does closing the window: the viewer asks, and Escape goes on editing.
at=$(mark ops)
press super+q
expect_after ops "$at" "closing asks" "closing the window to be asked about by the viewer"
press Escape
sleep 0.3
kill -0 "$files_pid" 2>/dev/null || fail "tw-files closed with changes not saved in Quick Look"
press ctrl+s Escape
at=$(mark ops)
press Escape
expect_after ops "$at" "quick closed" "Escape twice to leave the editor and Quick Look"
wait_until "the viewer to be gone" no_viewers

# A Markdown file in Quick Look is a page, and `e` edits it on the page, the block the caret is in as its text.
printf '# Note\n\nsome words here\n' >"$work/zz-note.md"
press ctrl+r
select_file zz-note.md z z minus n
at=$(mark ops)
press space
expect_after ops "$at" "quick frame" "Space to open a Markdown file in Quick Look"
at=$(mark ops)
press e
expect_after ops "$at" "edit on" "e to edit the page"
press x ctrl+s
wait_until "the edit of the page to be in the file" sh -c "head -1 '$work/zz-note.md' | grep -q '^x# Note'"
press Escape Escape
wait_until "Quick Look to be gone" no_viewers

# A video inside the window: libmpv draws into the viewer's picture, frames come
# over, and ending Quick Look ends the player too.
if command -v ffmpeg >/dev/null 2>&1 && case " $TW_VIEW_FORMATS " in *" -DHAVE_MPV "*) true ;; *) false ;; esac; then
	ffmpeg -v error -y -f lavfi -i testsrc=size=160x90:rate=10 -t 2 -c:v mpeg4 "$work/zz-video.mp4" ||
		fail "ffmpeg could not make a clip"
	press ctrl+r
	select_file zz-video.mp4 z z minus v
	at=$(mark ops)
	press space
	expect_after ops "$at" "quick frame" "Space to show a video inside the window"
	wait_until "the player to load the clip" grep -q "^video loaded zz-video.mp4" "$run_dir/ops.log"
	# The window out of sight, the viewer inside it is told: it draws no more
	# frames, and the player goes on to the clip's end.
	at=$(mark ops)
	press super+2
	expect_after ops "$at" "viewer suspended on" "the viewer to hear that it cannot be seen"
	# (Wherever its end is in the log: a loaded machine may get there first.)
	expect_said ops "video ended" "the clip to play on while unseen"
	! tail -n +"$(($at + 1))" "$run_dir/ops.log" | sed -n '/^viewer suspended on$/,$p' | grep -qx "viewer frame" ||
		fail "the viewer drew a video nobody could see"
	at=$(mark ops)
	press super+1
	expect_after ops "$at" "viewer frame" "the video to be drawn again once seen"
	expect_after ops "$at" "keyboard" "the keyboard to be back"
	at=$(mark ops)
	press Escape
	expect_after ops "$at" "quick closed" "Escape to close Quick Look on a video"
	wait_until "the viewer to be gone after a video" no_viewers
fi
# Space again with nothing selected has nothing to show.
press Escape Escape
at=$(mark ops)
press space
sleep 0.3
tail -n +"$(($at + 1))" "$run_dir/ops.log" | grep -q "^quick open" && fail "Quick Look opened with nothing selected"

# Shift+Delete asks first, and Escape leaves it alone.
select_file renamed.txt r e n
press shift+Delete
press Escape
sleep 0.2
exists "$work/renamed.txt" || fail "a deletion that was not confirmed went ahead"

# Thumbnails and the types they need, with a thumbnailer, a MIME database and
# a cache of the test's own: a picture is asked for when it is drawn, made by
# the program the .thumbnailer file names, and put where the standard says.
data=$run_dir/data
mkdir -p "$data/mime" "$data/thumbnailers" "$home/pics"
printf '50:image/png:*.png\n' >"$data/mime/globs2"
png='\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\002\000\000\000\002\010\006\000\000\000\162\266\015\044\000\000\000\021\111\104\101\124\170\234\143\370\317\300\360\037\204\031\140\014\000\107\312\007\371\147\131\156\267\000\000\000\000\111\105\116\104\256\102\140\202'
printf "$png" >"$run_dir/pixel.png"
[ "$(wc -c <"$run_dir/pixel.png")" -eq 74 ] || fail "the test's picture was not written"
# The thumbnailer, with no PATH to find programs by: it says what it was asked
# to make and writes the picture with the shell's own printf.
{
	printf '%s\n' '#!/bin/sh'
	printf '%s\n' "echo \"\$1\" >>\"$run_dir/thumb-ran\""
	printf '%s\n' "printf '$png' >\"\$2\""
} >"$run_dir/make-thumb"
chmod +x "$run_dir/make-thumb"
printf '[Thumbnailer Entry]\nExec=%s %%i %%o %%s\nMimeType=image/png;\n' "$run_dir/make-thumb" >"$data/thumbnailers/test.thumbnailer"
printf 'not really a picture' >"$home/pics/one.png"
printf 'plain' >"$home/pics/two.txt"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
	HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
	XDG_DATA_DIRS="$data" XDG_CACHE_HOME="$run_dir/cache" TW_MOUNTINFO="$run_dir/mountinfo" \
	"$files_bin" -d "$home/pics" >"$run_dir/thumbs.log" 2>&1 &
thumbs_pid=$!
client_pids="$client_pids $thumbs_pid"
expect_said thumbs "thumbnails ready" "a thumbnail to be made for the picture"
made() { ls "$run_dir"/cache/thumbnails/large/*.png "$run_dir"/cache/thumbnails/normal/*.png 2>/dev/null | grep -q .; }
wait_until "the thumbnail to be in the cache" made
[ "$(wc -l <"$run_dir/thumb-ran")" -eq 1 ] || fail "the thumbnailer ran for something other than the one picture"
grep -q "pics/one.png" "$run_dir/thumb-ran" || fail "the thumbnailer was not given the picture"
kill "$thumbs_pid" 2>/dev/null || true
wait "$thumbs_pid" 2>/dev/null || true

# A folder longer than the window: the thumbnails just off the screen are made
# too, so that they are there when scrolled to; not those of the whole folder.
mkdir -p "$home/pics2"
n=0
while [ "$n" -lt 60 ]; do
	printf 'not really a picture %s' "$n" >"$home/pics2/p$(printf %02d "$n").png"
	n=$((n + 1))
done
: >"$run_dir/thumb-ran"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
	HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
	XDG_DATA_DIRS="$data" XDG_CACHE_HOME="$run_dir/cache2" TW_MOUNTINFO="$run_dir/mountinfo" \
	"$files_bin" -d "$home/pics2" >"$run_dir/ahead.log" 2>&1 &
ahead_pid=$!
client_pids="$client_pids $ahead_pid"
made_count() { [ "$(wc -l <"$run_dir/thumb-ran")" -ge 12 ]; }
wait_until "thumbnails to be made for more than the visible ones" made_count
sleep 1
[ "$(wc -l <"$run_dir/thumb-ran")" -lt 60 ] || fail "the thumbnails of the whole folder were made ahead, not a screenful"
kill "$ahead_pid" 2>/dev/null || true
wait "$ahead_pid" 2>/dev/null || true

# Thumbnails not yet made for a folder that is left do not hold up those of the
# one gone to.
slow=$run_dir/slowdata
mkdir -p "$slow/mime" "$slow/thumbnailers" "$home/slow/many" "$home/slow/quick"
cp "$data/mime/globs2" "$slow/mime/"
{
	printf '%s\n' '#!/bin/sh'
	printf '%s\n' "echo \"\$1\" >>\"$run_dir/slow-ran\""
	printf '%s\n' 'case $1 in */many/*) /bin/sleep 2 ;; esac'
	printf '%s\n' "printf '$png' >\"\$2\""
} >"$run_dir/slow-thumb"
chmod +x "$run_dir/slow-thumb"
printf '[Thumbnailer Entry]\nExec=%s %%i %%o %%s\nMimeType=image/png;\n' "$run_dir/slow-thumb" >"$slow/thumbnailers/test.thumbnailer"
n=0
while [ "$n" -lt 40 ]; do
	printf 'not really a picture %s' "$n" >"$home/slow/many/p$(printf %02d "$n").png"
	n=$((n + 1))
done
printf 'another' >"$home/slow/quick/q.png"
: >"$run_dir/slow-ran"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
	HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
	XDG_DATA_DIRS="$slow" XDG_CACHE_HOME="$run_dir/cache3" TW_MOUNTINFO="$run_dir/mountinfo" \
	"$files_bin" -d "$home/slow/many" >"$run_dir/leave.log" 2>&1 &
leave_pid=$!
client_pids="$client_pids $leave_pid"
expect_said leave keyboard "the window on the slow folder"
wait_until "thumbnails of the slow folder to be started" grep -q many "$run_dir/slow-ran"
press alt+Up
expect_said leave "go $home/slow" "the folder above"
at=$(mark leave)
press q u i Return
expect_after leave "$at" "go $home/slow/quick" "the other folder"
wait_until "its thumbnail to be made at once" grep -q "q.png" "$run_dir/slow-ran"
kill "$leave_pid" 2>/dev/null || true
wait "$leave_pid" 2>/dev/null || true

# --- Folders that go, and links to folders ---------------------------------------
# The window of the sections above is closed: those below are alone.
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
nav=$home/nav
mkdir -p "$nav/top/a/b/c" "$nav/top/x" "$nav/far/real"
ln -s ../far/real "$nav/top/lnk"
# enter <typed...> <name> <folder>: selects what is typed and enters it.
enter() {
	folder=$1
	shift
	press Escape Escape
	at=$(mark nav)
	press "$@" Return
	expect_after nav "$at" "go $folder" "$folder to be entered"
}
files nav "$nav"
enter "$nav/top" t o p
enter "$nav/top/a" a
enter "$nav/top/a/b" b
enter "$nav/top/a/b/c" c
# The folder shown goes, with those above it: the nearest one left is shown.
at=$(mark nav)
rm -r "$nav/top/a"
expect_after nav "$at" "go $nav/top" "the nearest folder left to be shown"
# Back passes over what is no longer there.
enter "$nav/top/x" x
at=$(mark nav)
press alt+Up
expect_after nav "$at" "go $nav/top" "Alt+Up"
rm -r "$nav/top/x"
sleep 0.4
at=$(mark nav)
press alt+Left
expect_after nav "$at" "go $nav" "Back to pass over the folders that are gone"
# A link to a folder is entered as what it is called, and Up leads back out.
enter "$nav/top" t o p
enter "$nav/top/lnk" l n k
at=$(mark nav)
press alt+Up
expect_after nav "$at" "go $nav/top" "Up from a link to the folder the link is in"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
# A file that no program is set to open does not just sit there: the programs
# there are, are offered.
mkdir -p "$run_dir/nodata" "$nav/odd"
printf '\000\001\002' >"$nav/odd/zzmystery"
XDG_DATA_DIRS=$run_dir/nodata
export XDG_DATA_DIRS
files odd "$nav/odd"
unset XDG_DATA_DIRS
press z z
expect_said odd "select zzmystery" "the odd file to be selected"
press Return
expect_said odd "no program for application/octet-stream" "tw-files to say that nothing opens it"
at=$(mark odd)
press s t u b Return
expect_after odd "$at" "open-with stub.desktop $nav/odd/zzmystery" "the program picked to be given the file"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# --- The wheel -------------------------------------------------------------------
# In the compact view a notch is a column, whichever way the wheel moves it; in
# Open With the list follows the wheel.
wide=$home/wide
mkdir -p "$wide" "$run_dir/many/applications"
n=100
while [ "$n" -lt 500 ]; do
	: >"$wide/a-file-with-a-longer-name-$n"
	n=$((n + 1))
done
files wheel "$wide"
press ctrl+3
# pointer_on <name> <x> <y>: puts the pointer there and waits until the window
# says it has it. A new window is still being uncovered for a moment, in which
# a wheel can miss it.
pointer_on() {
	wait_settled
	pointer_to "$2" "$3"
	expect_said "$1" "pointer in" "the pointer to be over $1"
}
pointer_on wheel 400 400
at=$(mark wheel)
press wheel:1
wait_until "a notch to scroll the compact view" sh -c "tail -n +$((at + 1)) '$run_dir/wheel.log' | grep -q '^scroll '"
set -- $(tail -n +$((at + 1)) "$run_dir/wheel.log" | grep -m1 '^scroll ')
[ "$2" -eq "$3" ] || fail "a notch moved the compact view $2, not a column of $3"
column=$3
at=$(mark wheel)
press tilt:1
expect_after wheel "$at" "scroll $((2 * column)) $column" "the wheel tilted to move on a column"
at=$(mark wheel)
press tilt:-2
expect_after wheel "$at" "scroll 0 $column" "the wheel tilted back"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
for n in 01 02 03 04 05 06 07 08 09 10 11 12 13 14; do
	printf '[Desktop Entry]\nType=Application\nName=App %s\nExec=%s %%f\n' "$n" "$bin_dir/openwith-stub" \
		>"$run_dir/many/applications/app$n.desktop"
done
XDG_DATA_DIRS=$run_dir/many
export XDG_DATA_DIRS
files list "$nav/odd"
unset XDG_DATA_DIRS
press z z Return
expect_said list "no program for application/octet-stream" "the list of programs"
at=$(mark list)
pointer_on list 320 360
press wheel:1 Return
expect_after list "$at" "open-with app03.desktop $nav/odd/zzmystery" "the list to have moved with the wheel"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# --- A filesystem that does not answer --------------------------------------------
# A drive whose server has gone keeps whoever asks it waiting, and every folder
# shown asks after every drive's trash. The window goes on. (A list of mounts
# that is a pipe nobody writes to stands for one.)
mkfifo "$run_dir/nomounts"
mkdir -p "$home/stuck/in" "$home/.config/gtk-3.0"
cp "$home/.config/gtk-3.0/bookmarks" "$run_dir/bookmarks.was" 2>/dev/null || : >"$run_dir/bookmarks.was"
printf 'file://%s\nfile://%s\n' "$home/stuck/in" "$home/stuck/vanished" >"$home/.config/gtk-3.0/bookmarks"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" HOME="$home" \
	XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
	TW_MOUNTINFO="$run_dir/nomounts" "$files_bin" -d "$home/stuck" >"$run_dir/stuck.log" 2>&1 &
files_pid=$!
client_pids="$client_pids $files_pid"
wait_until "a window although a drive does not answer" grep -qx keyboard "$run_dir/stuck.log"
expect_said stuck "space known" "the free space of the folder"
expect_said stuck "gone $home/stuck/vanished" "a bookmark of a folder that is not there to be left out"
select_file in i n
press Return
expect_said stuck "go $home/stuck/in" "another folder shown meanwhile"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
: <>"$run_dir/nomounts" # lets go of whoever still waits for it
cp "$run_dir/bookmarks.was" "$home/.config/gtk-3.0/bookmarks"

# The names of very many files go to the clipboard at once.
mkdir "$home/crowd"
(cd "$home/crowd" && seq -f 'a-file-with-a-name-of-some-length-%05g' 30000 | xargs touch)
files crowd "$home/crowd"
at=$(mark crowd)
press ctrl+a ctrl+c
expect_after crowd "$at" "copy 30000" "30000 names to be copied"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
rm -r "$home/crowd"

# --- The rubber band ---------------------------------------------------------------
# A band keeps what scrolls away under it, and held past the edge of the view it
# scrolls by itself.
files band "$wide"
pointer_on band 400 400
# banded <actions>: draws a band from the view's first corner and says how many
# it selected.
banded() {
	at=$(mark band)
	press "move:151,46:$screen_size" down "$@" up
	wait_until "the band to end" sh -c "tail -n +$((at + 1)) '$run_dir/band.log' | grep -q '^band '"
	selected=$(tail -n +"$((at + 1))" "$run_dir/band.log" | sed -n 's/^band //p' | tail -n 1)
}
banded "move:600,350:$screen_size"
shown=$selected
[ "$shown" -gt 0 ] || fail "the band selected nothing"
banded "move:600,350:$screen_size" wheel:3
[ "$selected" -gt $((2 * shown)) ] || fail "the band over $shown, scrolled on three rows, has $selected"
press Home
sleep 0.3
banded "move:600,719:$screen_size" pause:1500
[ "$selected" -gt $((3 * shown)) ] || fail "held past the edge the band selected $selected, from $shown at first"
# Another workspace shown with the button still down takes the pointer: the
# release never comes, and the band is over.
press Home
sleep 0.3
at=$(mark band)
press "move:151,46:$screen_size" down "move:600,350:$screen_size" super+2 pause:300 "move:610,360:$screen_size" pause:300 up
expect_after band "$at" "pointer gone" "the drag to end with the pointer"
press super+1
sleep 0.3
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# --- Fields of text --------------------------------------------------------------
# A name or a path being typed is moved through a word at a time, copied from,
# pasted into and clicked in, as any field is.
fields=$home/fields
mkdir -p "$fields/in"
: >"$fields/alpha beta.txt"
files field "$fields"
# renaming <typed to select> <name> <keys...>: F2 on it, the keys, Return.
renaming() {
	typed=$1
	name=$2
	shift 2
	press Escape Escape "$typed"
	expect_said field "select $name" "$name to be selected"
	at=$(mark field)
	press F2
	expect_after field "$at" "rename $name" "F2 on $name"
	press "$@" Return
}
renaming a "alpha beta.txt" End ctrl+Left ctrl+Left x
wait_until "a word back and a letter" exists "$fields/alpha xbeta.txt"
sleep 0.3
renaming a "alpha xbeta.txt" End ctrl+BackSpace m d
wait_until "the last word taken away" exists "$fields/alpha xbeta.md"
sleep 0.3
renaming a "alpha xbeta.md" Home ctrl+Right ctrl+Delete z
wait_until "the next word taken away" exists "$fields/alphaz.md"
sleep 0.3
renaming a "alphaz.md" ctrl+a ctrl+c ctrl+a ctrl+x ctrl+v ctrl+v
wait_until "a name cut and pasted twice" exists "$fields/alphaz.mdalphaz.md"
got=$(env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" paste 'text/plain;charset=utf-8' | tail -n 1)
[ "$got" = 'paste text/plain;charset=utf-8: alphaz.md' ] || fail "the clipboard has: $got"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" copy 'text/plain;charset=utf-8=pasted
and no more' >"$run_dir/fieldclip.log" 2>&1 &
client_pids="$client_pids $!"
wait_until "another program to copy" grep -qx ready "$run_dir/fieldclip.log"
sleep 0.3
renaming a "alphaz.mdalphaz.md" ctrl+a ctrl+v
wait_until "the first line of what was copied to be the name" exists "$fields/pasted"
# A click in the bar puts the caret there: at its far end, past the text.
press Escape Escape ctrl+l
pointer_on field 626 22 # past a path too long for the bar, too
click
at=$(mark field)
press slash i n Return
expect_after field "$at" "go $fields/in" "a click to put the caret at the end of the path"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# --- Jobs, one behind another ----------------------------------------------------
# Their work waits for the gate (TW_FILES_JOB_GATE) to be there, so that what
# happens while a copy runs can be seen.
jobs=$home/jobs
gate=$run_dir/gate
mkdir -p "$jobs/into"
printf 'a\n' >"$jobs/a.txt"
printf 'theirs\n' >"$jobs/into/a.txt"
: >"$gate"
job_gate=$gate
# jobs_window <name>: a window on $jobs with a.txt copied.
jobs_window() {
	files "$1" "$jobs"
	expect_said "$1" "go $jobs" "the folder for the jobs"
	press a period
	expect_said "$1" "select a.txt" "a.txt to be selected"
	press ctrl+c
	expect_said "$1" "copy 1" "a.txt to be copied"
}

# Each job knows what it is: with a paste waiting behind an Undo, the Undo is
# still an undo when it ends, and Ctrl+Z after both undoes the paste and then
# what was done before.
jobs_window j1
at=$(mark j1)
press ctrl+v
wait_until "the first copy" exists "$jobs/a (copy 1).txt"
finished j1 "$at"
at=$(mark j1)
press ctrl+v
wait_until "the second copy" exists "$jobs/a (copy 2).txt"
finished j1 "$at"
rm "$gate"
at=$(mark j1)
press ctrl+z ctrl+v
expect_after j1 "$at" "card Undoing, 1 waiting" "the card to name the job running and say that one waits"
: >"$gate"
wait_until "the second copy to be undone" absent "$jobs/a (copy 2).txt"
wait_until "the third copy" exists "$jobs/a (copy 3).txt"
both_done() { [ "$(tail -n +"$((at + 1))" "$run_dir/j1.log" | grep -cx 'job done')" -ge 2 ]; }
wait_until "the Undo and the paste behind it to end" both_done
at=$(mark j1)
press ctrl+z
wait_until "Ctrl+Z to undo the paste" absent "$jobs/a (copy 3).txt"
finished j1 "$at"
press ctrl+z
wait_until "Ctrl+Z again to undo the copy before" absent "$jobs/a (copy 1).txt"
absent "$jobs/a (copy 2).txt" || fail "Ctrl+Z redid what had been undone instead"

# Closing the window while a job runs asks first. Kept open, it stays; asked
# again, it closes by itself when the work is done.
sleep 0.3
rm "$gate"
press ctrl+v super+q
expect_said j1 "close asked" "closing during a copy to ask"
press Return
sleep 0.3
! gone "$files_pid" || fail "the window closed although it was to stay open"
at=$(mark j1)
press super+q
expect_after j1 "$at" "close asked" "closing to ask again"
: >"$gate"
wait_until "the window to close once the copy is done" gone "$files_pid"
exists "$jobs/a (copy 1).txt" || fail "the copy was not finished"
# Or the work is stopped and the window closed at once. (Super+Q is the
# compositor asking the window to close, Ctrl+Q the window's own key.)
jobs_window j2
rm "$gate"
press ctrl+v ctrl+q
expect_said j2 "close asked" "closing during a copy to ask"
press Tab Return
wait_until "the window to close with the work stopped" gone "$files_pid"
: >"$gate"
sleep 0.5
absent "$jobs/a (copy 2).txt" || fail "a copy that was stopped went on"

# A question that comes while another is asked does not take its place.
jobs_window j3
press Escape Escape i n
expect_said j3 "select into" "the folder to be selected"
at=$(mark j3)
press Return
expect_after j3 "$at" "go $jobs/into" "the folder to be entered"
rm "$gate"
press ctrl+v ctrl+shift+n
: >"$gate"
expect_said j3 "conflict a.txt" "the job to ask about the name taken"
at=$(mark j3)
# Shift+Tab is ISO_Left_Tab: back to the last button, and Tab on to the first.
press shift+Tab Tab Return
expect_after j3 "$at" "conflict answered 0" "Shift+Tab to go back and Tab forward again, Return to skip it"
press ctrl+a m m m Return
expect_after j3 "$at" "mkdir mmm" "the New Folder question to be there still"
wait_until "the folder" exists "$jobs/into/mmm"
# Nor does closing the window take the place of the job's question.
sleep 0.4
at=$(mark j3)
press ctrl+v
expect_after j3 "$at" "conflict a.txt" "pasting to ask again"
press super+q
expect_after j3 "$at" "close asked" "closing to ask over it"
press Return Return
expect_after j3 "$at" "conflict answered 0" "the job's question to come back"
# A question asked while Quick Look is open is answered by the keys.
sleep 0.4
rm "$gate"
press ctrl+v
press Escape Escape a period space
expect_said j3 "quick frame" "Quick Look to show the file"
at=$(mark j3)
: >"$gate"
expect_after j3 "$at" "conflict a.txt" "the job to ask over Quick Look"
press Return
expect_after j3 "$at" "conflict answered 0" "Return to answer it"
press Escape
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# --- What a menu was opened on ---------------------------------------------------
# A menu acts on what was selected when it opened, or not at all, whatever happens
# under it.
menus=$home/menus
mkdir -p "$menus/victim" "$menus/zother"
printf 'f\n' >"$menus/f.txt"
printf 'keep\n' >"$menus/keep.txt"
: >"$gate"
files menu "$menus"
# pick <typed...>: selects what is typed, with nothing selected before.
pick() {
	press Escape Escape
	at=$(mark menu)
	press "$@"
}
# Open, the first entry, enters the folder.
pick v i
expect_after menu "$at" "select victim" "victim to be selected"
at=$(mark menu)
press F10 Down Return
expect_after menu "$at" "go $menus/victim" "Open in the menu to enter the folder"
at=$(mark menu)
press alt+Left
expect_after menu "$at" "go $menus" "back from it"

# A job that ends under a menu leaves the selection, which is what the menu is about.
pick f period
expect_after menu "$at" "select f.txt" "f.txt to be selected"
press ctrl+c
rm "$gate"
at=$(mark menu)
press ctrl+v
expect_after menu "$at" "paste 1" "a paste held back"
pick k e
expect_after menu "$at" "select keep.txt" "keep.txt to be selected"
at=$(mark menu)
press F10
: >"$gate"
expect_after menu "$at" "job done" "the paste to end under the menu"
press Down Down Down Down Down Down Down Down Return
expect_after menu "$at" "trash 1" "Move to Trash in the menu"
wait_until "the file the menu was opened on to be trashed" absent "$menus/keep.txt"
exists "$menus/f (copy 1).txt" || fail "the menu trashed what had just been pasted"
finished menu "$at"

# Escape is for the location bar or the name being typed, while one is there, and not
# for the job on the card.
rm "$gate"
press Escape Escape
at=$(mark menu)
press ctrl+v
expect_after menu "$at" "card Copying" "the card of a paste held back"
press ctrl+l Escape
press z o
expect_after menu "$at" "select zother" "a name to be typed"
press Escape
: >"$gate"
expect_after menu "$at" "job done" "the paste to end"
wait_until "the copy, which neither Escape stopped" exists "$menus/f (copy 2).txt"

# "Paste Into Folder" for a folder that goes while the menu is open pastes nothing:
# not into the one that took its place.
pick f period
expect_after menu "$at" "select f.txt" "f.txt to be selected again"
press ctrl+x
pick v i
expect_after menu "$at" "select victim" "victim to be selected again"
at=$(mark menu)
press F10
rmdir "$menus/victim"
expect_after menu "$at" "reload cursor zother" "the folder to be gone under the menu"
press Down Down Down Down Down Down Down Down Return
at=$(mark menu)
press ctrl+a
expect_after menu "$at" "selected 4" "the menu to be closed"
! since menu 0 | grep -qx "move 1" || fail "what was cut was pasted into another folder"
exists "$menus/f.txt" || fail "what was cut is gone"
press Escape

# A release that a menu would take still ends the rubber band it began.
pointer_on menu 400 600
at=$(mark menu)
press "move:300,600:$screen_size" down "move:350,620:$screen_size" F10 up
expect_after menu "$at" "band 0" "the band to end under a menu"
press Escape

# A new tab while a band is held: it has not been laid out, and the band is not its.
# The window is stopped so that the tab and the pointer's next move reach it at once.
press "move:300,600:$screen_size" down "move:350,620:$screen_size" pause:800 ctrl+t "move:360,630:$screen_size" pause:1500 up &
drag=$!
sleep 0.4
kill -STOP "$files_pid"
sleep 1
kill -CONT "$files_pid"
wait "$drag"
at=$(mark menu)
press ctrl+a
expect_after menu "$at" "selected 4" "tw-files to live through a new tab under a band"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
unset job_gate

# A folder that is removed and made again while it is shown goes on being watched.
# (One rename over it, so that it is never seen missing.)
watched=$home/watched
mkdir -p "$watched/d" "$watched/new"
files watch "$watched/d"
at=$(mark watch)
mv -T "$watched/new" "$watched/d"
expect_after watch "$at" "reload" "the folder to be read again"
sleep 0.5
at=$(mark watch)
: >"$watched/d/later"
expect_after watch "$at" "reload" "a file made in the new folder to be noticed"
kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true

# A folder named with bytes that are not UTF-8 is a window titled with them:
# sent as they are, the compositor ends the connection and the window is gone.
odd=$home/odd8/$(printf 'bad\377name')
mkdir -p "$odd"
: >"$odd/inside.txt"
: >"$run_dir/utf8.log"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
	HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
	TW_MOUNTINFO="$run_dir/mountinfo" "$files_bin" -d "$home/odd8" >"$run_dir/utf8.log" 2>&1 &
utf8_pid=$!
client_pids="$client_pids $utf8_pid"
expect_said utf8 "keyboard" "the window to have the keyboard"
at=$(mark utf8)
press Down Return
expect_after utf8 "$at" "go $odd" "Return to enter the folder with the name that is not UTF-8"
at=$(mark utf8)
press ctrl+a
expect_after utf8 "$at" "selected 1" "the window to still be there after entering it"
kill -0 "$utf8_pid" || fail "entering a folder named with bytes that are not UTF-8 ended the window"
kill "$utf8_pid" 2>/dev/null || true
wait "$utf8_pid" 2>/dev/null || true

kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
if grep -q 'Sanitizer\|runtime error' "$run_dir/fm.log" "$run_dir/ops.log" "$run_dir/thumbs.log" "$run_dir"/j[0-9].log "$run_dir/nav.log" "$run_dir/odd.log" "$run_dir/wheel.log" "$run_dir/list.log" "$run_dir/leave.log" "$run_dir/field.log" "$run_dir/band.log" "$run_dir/stuck.log" "$run_dir/crowd.log" "$run_dir/utf8.log" \
		"$run_dir/menu.log" "$run_dir/watch.log"; then
	fail "sanitizer report in tw-files"
fi
stop_tw
