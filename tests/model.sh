#!/bin/sh
# tw-model and its root helper against a made-up /run, with a stand-in for
# systemctl that runs the helper the way the unit does and keeps whether the
# model's service runs in a file. The real service is not touched. What it
# cannot show: that the polkit rule lets the units be started, and that the
# service stops before the machine sleeps.
# $1 = the data/ directory of the source tree.
set -eu
data=$1
tmp=$(mktemp -d "$PWD/model-test.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
bin=$tmp/bin
run=$tmp/run
log=$tmp/log
mkdir -p "$bin" "$run" "$tmp/user"
: >"$log"

fail() {
	echo "FAIL: $*" >&2
	sed 's/^/  log: /' "$log" >&2
	exit 1
}
cat >"$bin/systemctl" <<EOF
#!/bin/sh
echo "\$*" >>"$log"
case "\$*" in
"start tw-model@"*".service")
	[ ! -e "$tmp/denied" ] || exit 1
	word=\${2#tw-model@}
	TW_RUN="$run" "$data/tw-model-root" "\${word%.service}" ;;
"--quiet is-active local-llm.service") [ -e "$tmp/runs" ] ;;
"stop local-llm.service") rm -f "$tmp/runs" ;;
"start --no-block local-llm.service") : >"$tmp/runs" ;;
"try-restart local-llm.service") ;;
*) echo "not expected: \$*" >&2; exit 1 ;;
esac
EOF
chmod +x "$bin/systemctl"
model() { PATH="$bin:$PATH" TW_RUN="$run" XDG_RUNTIME_DIR="$tmp/user" "$data/tw-model" "$@"; }
root() { PATH="$bin:$PATH" TW_RUN="$run" "$data/tw-model-root" "$@"; }
runs() { [ -e "$tmp/runs" ]; }
expect() { # <what tw-model says> <runs or not> <after what>
	[ "$(model)" = "$1" ] || fail "$3: '$(model)', not '$1'"
	if [ "$2" = runs ]; then runs || fail "$3: the service does not run"; else
		! runs || fail "$3: the service runs"; fi
}

: >"$tmp/runs"
expect "Model: auto (graphics card: free)" runs "at first"
model free
[ ! -s "$log" ] || fail "something was started though nothing changed"
model taken
expect "Model: auto (graphics card: taken)" stopped "a game started"
[ "$(cat "$run/graphics-card")" = taken ] || fail "the word is not there for others to read"
model shared
expect "Model: auto (graphics card: shared)" runs "back in the editor"
model free
expect "Model: auto (graphics card: free)" runs "the editor closed"

# An editor opens with the model loaded: the service lets go of it, and runs on.
# After a game it was started just now.
anew() { grep -c '^try-restart' "$log" || true; }
[ "$(anew)" = 0 ] || fail "started anew though it was just started after the game"
model shared
expect "Model: auto (graphics card: shared)" runs "the editor opened"
[ "$(anew)" = 1 ] || fail "the model kept the card as the editor opened"
model shared
[ "$(anew)" = 1 ] || fail "started anew though the editor was open already"
model free

# By hand: whatever tw says, until it is automatic again.
model off
expect "Model: off (graphics card: taken)" stopped "switched off"
model shared
expect "Model: off (graphics card: taken)" stopped "switched off, the editor open"
model on
expect "Model: on (graphics card: free)" runs "switched on"
model taken
expect "Model: on (graphics card: free)" runs "switched on, a game running"
model auto
expect "Model: auto (graphics card: taken)" stopped "automatic again during the game"

# Sleep during the game: the service stays stopped after, until the game ends.
root sleep
root wake
expect "Model: auto (graphics card: taken)" stopped "slept during a game"
model free
expect "Model: auto (graphics card: free)" runs "the game ended after a sleep"
root sleep
runs && fail "the service ran on into sleep"
root wake
expect "Model: auto (graphics card: free)" runs "slept"

# A service somebody stopped is not started.
rm "$tmp/runs"
model taken
model free
root sleep
root wake
expect "Model: auto (graphics card: free)" stopped "a game, with the service stopped before"

# Refused: said, and tried again the next time.
: >"$tmp/runs"
: >"$tmp/denied"
model taken 2>/dev/null && fail "ended well though the unit was refused"
rm "$tmp/denied"
model taken
expect "Model: auto (graphics card: taken)" stopped "tried again after a refusal"
model nonsense 2>/dev/null && fail "took a word it does not know"
root nonsense 2>/dev/null && fail "the helper took a word it does not know"
echo "ok: games, the editor, by hand, sleep, a service stopped before, a refusal"
