# Sourced after lib.sh by the tests of tw-shot-edit. Expects $shot_bin, and
# $look_bin and $clip_bin, which say what is in a PNG and on the clipboard. tw's
# keys run the real tw-shot, in a home of the test's own.

home=$run_dir/home
log=$run_dir/shot.log
mkdir "$home"
fake_program tw-shot "HOME='$home' XDG_CONFIG_HOME= exec '$shot_bin' -d \"\$@\" >>'$log' 2>&1"
fake_program notify-send "for last; do :; done; echo \"\$last\" >>'$run_dir/notify.log'"
: >"$run_dir/notify.log"
: >"$log"

count() { grep -c -- "$1" "$log" || true; }
more() { [ "$(count "$1")" -gt "$2" ]; }
# does <what it says> <description> <keys...>: presses them and waits for it.
does() {
	expected=$1
	description=$2
	shift 2
	said=$(count "$expected")
	press "$@"
	wait_until "$description" more "$expected" "$said"
}
files() { ls -A "$home/Pictures" 2>/dev/null | wc -l; }
newest() { grep '^/' "$log" | tail -n 1; }
size() { "$look_bin" "$(newest)" | head -n 1; }
colour() { "$look_bin" "$(newest)" "$1" | head -n 1 | cut -d ' ' -f 2; }
announced() { [ "$(wc -l <"$run_dir/notify.log")" = "$1" ]; }
copied() {
	pasted=$(XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$clip_bin" paste image/png)
	[ "$pasted" = "formats: image/png
paste image/png: $("$look_bin" "$(newest)" | tail -n 1)" ] || fail "the clipboard has '$pasted'"
}
# opened: the editor has come up by itself, one more than there had been.
editors() { editors_before=$(count '^keyboard'); }
opened() {
	wait_until "the editor" more '^keyboard' "$editors_before"
	wait_settled
	settled=$(rests)
}
# closes <name> <description>: the editor is gone, that client has the keyboard,
# and the strip is at rest again: what is taken next has no part of the way there.
closes() {
	expect_keyboard "$1" enter "$2"
	wait_until "the strip to come to rest without the editor" rests_above "$settled"
}
run() {
	XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 HOME="$home" XDG_CONFIG_HOME= \
		"$shot_bin" -d "$@" >>"$log" 2>&1
}
