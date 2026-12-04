#!/bin/sh
# tw-files: what it shows and what keys and the mouse do in it, against a
# folder tree made for the purpose. It says what it did on stderr with -d,
# and the test reads that.
#
# $3 = tw-test-keys, $4 = tw-files.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
files_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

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
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" \
		HOME="$home" XDG_CONFIG_HOME="$home/.config" XDG_DATA_HOME="$home/.local/share" \
		TW_MOUNTINFO="$run_dir/mountinfo" \
		"$files_bin" -d "$@" >"$run_dir/$name.log" 2>&1 &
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

start_tw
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
at=$(mark ops)
press ctrl+v
expect_after ops "$at" "paste 1" "Ctrl+V to paste it"
wait_until "the copy to exist" exists "$work/a (copy 1).txt"
[ "$(cat "$work/a (copy 1).txt")" = alpha ] || fail "the copy differs"

# Undo trashes the copy, redo copies it again.
at=$(mark ops)
press ctrl+z
expect_after ops "$at" "undo 1" "Undo to run"
wait_until "the copy to be trashed by Undo" absent "$work/a (copy 1).txt"
at=$(mark ops)
press ctrl+shift+z
expect_after ops "$at" "redo 1" "Redo to run"
wait_until "the copy to be back" exists "$work/a (copy 1).txt"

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
absent "$work/b.txt" || fail "the moved file is still where it was"
at=$(mark ops)
press ctrl+z
expect_after ops "$at" "undo 1" "Undo to run on the move"
wait_until "the move to be undone" exists "$work/b.txt"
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
press F10 Down Return
press Tab Return
empty() { [ -z "$(ls "$trash/files")" ] && [ -z "$(ls "$trash/info")" ]; }
wait_until "the trash to be emptied" empty
at=$(mark ops)
press alt+Left
expect_after ops "$at" "go $work" "Alt+Left to go back to the work folder"

# Shift+Delete asks first, and Escape leaves it alone.
select_file renamed.txt r e n
press shift+Delete
press Escape
sleep 0.2
exists "$work/renamed.txt" || fail "a deletion that was not confirmed went ahead"

kill "$files_pid" 2>/dev/null || true
wait "$files_pid" 2>/dev/null || true
if grep -q 'Sanitizer\|runtime error' "$run_dir/fm.log" "$run_dir/ops.log"; then
	fail "sanitizer report in tw-files"
fi
stop_tw
