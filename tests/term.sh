#!/bin/sh
# The shell has a controlling terminal, receives typed keys and exits with
# a result that the window returns. While hidden the pty still drains.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
start_tw -b 0 -d
mkfifo "$run_dir/go"
mkdir "$run_dir/work"
fake_program new-shell 'pwd >"$XDG_RUNTIME_DIR/new-cwd"'
fake_program xdg-open 'printf "%s\n" "$@" >"$XDG_RUNTIME_DIR/url"'
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$5" copy 'text/plain;charset=utf-8=@106496' \
	>"$run_dir/clip.log" 2>&1 &
clip=$!
client_pids=$clip
wait_until "clipboard offer" grep -qx ready "$run_dir/clip.log"
env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" SHELL="$bin_dir/new-shell" \
	"$4" -d --working-directory "$run_dir" -e /bin/sh -ec '
		test -t 0 && test -t 1 && test -t 2 && test "$TERM" = xterm-256color || exit 2
		/usr/bin/stty size >size
		read -r line
		printf "%s\n" "$line" >answer
		read -r line <go
		printf "\007"
		/usr/bin/seq 9000
		printf "\033]133;A\007prompt\n"
		/usr/bin/seq 9001 10000
		/usr/bin/stty raw -echo
		# The status reply proves the terminal has reached the end of
		# the output and switched paste mode before we send any keys.
		printf "\033[32mhello\033[0m\033[?2004h\033[5n"
		/usr/bin/dd bs=1 count=4 of=reply 2>/dev/null
		: >drained
		read -r line <go
		/usr/bin/dd iflag=fullblock bs=106508 count=1 of=paste 2>/dev/null
		: >pasted
		/usr/bin/dd bs=1 count=1 of=key 2>/dev/null
		printf "\033[?2004l\033[>3u\033[?u"
		/usr/bin/dd bs=1 count=5 of=mode 2>/dev/null
		: >keyboard
		/usr/bin/dd bs=1 count=18 of=events 2>/dev/null
		printf "\033[<u\033[?2026h\033[H\033[2Jpartial\033[5n"
		/usr/bin/dd bs=1 count=4 of=status 2>/dev/null
		: >held
		read -r line <go
		printf "\033[H\033[2Jhttps://example.org/test\r\n👩‍💻 é 🇬🇧 👩‍💻 é 🇬🇧 \033[44m👩‍💻 é\033[m 界\033[1mbold\033[0m\033[?2026l"
		/usr/bin/dd bs=1 count=24 of=primary 2>/dev/null
		# A program that forgets to end its update must not freeze the window.
		printf "\033[?2026hforgotten"
		cd work
		: >../changed
		read -r line <../go
		exit 42
	' >"$run_dir/term.log" 2>&1 &
pid=$!
client_pids="$clip $pid"
wait_until "terminal focus" grep -qx keyboard "$run_dir/term.log"
wait_until "pty size" grep -Eq '^[1-9][0-9]* [1-9][0-9]*$' "$run_dir/size"
# A modifier can be the first input to use the pending keymap.
press shift+a b BackSpace c Return
wait_until "edited line" grep -qx Ac "$run_dir/answer"
press super+2
wait_until "suspension" grep -qx 'suspended on' "$run_dir/term.log"
before=$(grep -c '^draw ' "$run_dir/term.log")
echo go >"$run_dir/go"
wait_until "output drained while hidden" test -e "$run_dir/drained"
[ "$(cat "$run_dir/reply")" = "$(printf '\033[0n')" ] || fail "terminal status"
[ "$(grep -c '^draw ' "$run_dir/term.log")" = "$before" ] || fail "drew while hidden"
wait_until "the bell to mark the hidden window" grep -q 'urgent tw-term' "$run_dir/tw.log"
press super+u
wait_until "resume" grep -qx 'suspended off' "$run_dir/term.log"
redrawn() { [ "$(grep -c '^draw ' "$run_dir/term.log")" -gt "$before" ]; }
wait_until "new picture" redrawn
press ctrl+shift+v
# The child is still waiting on the FIFO. A paste larger than the pty
# must leave the window responsive and reach the child whole when it reads.

# Search inside history, change direction and reflow the grid while the
# search is open. Only the final x may reach the foreground program.
press ctrl+shift+Up
wait_until "older prompt" grep -Eq '^prompt offset [1-9]' "$run_dir/term.log"
press ctrl+shift+Down
wait_until "latest prompt" grep -qx 'prompt offset 0' "$run_dir/term.log"
press ctrl+shift+r 9 0 0 0 z
wait_until "failed search" grep -q '^find miss ' "$run_dir/term.log"
press BackSpace Return shift+Return
wait_until "history hit" grep -Eq '^find hit offset [1-9]' "$run_dir/term.log"
press super+shift+f
resized() { [ "$(grep -c '^grid ' "$run_dir/term.log")" -ge 2 ]; }
wait_until "terminal resize" resized
press ctrl+shift+c
copied() {
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 "$1" paste text/plain |
		grep -qx 'paste text/plain: 9000'
}
wait_until "copied match after resize" copied "$5"
press Escape ctrl+equal
wait_until "larger font" grep -qx 'font size 16' "$run_dir/term.log"
press ctrl+minus ctrl+minus
wait_until "smaller font" grep -qx 'font size 14' "$run_dir/term.log"
press ctrl+0
reset_size() { [ "$(grep -cx 'font size 15' "$run_dir/term.log")" -ge 2 ]; }
wait_until "reset font" reset_size
echo read >"$run_dir/go"
wait_until "paste completed" test -e "$run_dir/pasted"
press x
wait_until "keyboard mode query" test -e "$run_dir/keyboard"
[ "$(cat "$run_dir/mode")" = "$(printf '\033[?3u')" ] || fail "keyboard flags"
press ctrl+i
wait_until "synchronized output" test -e "$run_dir/held"
[ "$(cat "$run_dir/events")" = "$(printf '\033[105;5u\033[105;5:3u')" ] || fail "key events"
before=$(grep -c '^draw ' "$run_dir/term.log")
echo continue >"$run_dir/go"
wait_until "end of synchronized output" grep -qx 'sync off' "$run_dir/term.log"
wait_until "finished frame" redrawn
press "move:24,10:$screen_size" hold:ctrl click
wait_until "visible URL" grep -qx 'https://example.org/test' "$run_dir/url"
press "move:5,10:$screen_size" down "move:600,10:$screen_size" up click:274
wait_until "middle paste" test -e "$run_dir/changed"
[ "$(cat "$run_dir/primary")" = 'https://example.org/test' ] || fail "primary selection"
released() { [ "$(grep -cx 'sync off' "$run_dir/term.log")" -ge 2 ]; }
wait_until "abandoned synchronized update to expire" released
awk '/^sync on$/ { held = 1 } /^sync off$/ { held = 0 } /^draw / && held { exit 1 }' \
	"$run_dir/term.log" || fail "painted a partial update"
press ctrl+shift+n
wait_until "second shell in current directory" grep -qx "$run_dir/work" "$run_dir/new-cwd"
echo done >"$run_dir/go"
result=0
wait "$pid" || result=$?
client_pids=$clip
[ "$(cat "$run_dir/key")" = x ] || fail "search input reached the pty"
python3 -I -c '
import sys
expected = b"\033[200~" + b"abcdefghijklmnopqrstuvwxyz" * 4096 + b"\033[201~"
sys.exit(sys.stdin.buffer.read() != expected)
' <"$run_dir/paste" || fail "bracketed paste"
[ "$result" = 42 ] || fail "terminal exit status $result"
if grep -Eq 'Sanitizer|runtime error:' "$run_dir/term.log"; then
	fail "terminal sanitizer report"
fi
stop_tw
