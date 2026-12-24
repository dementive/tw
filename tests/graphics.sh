#!/bin/sh
# What tw says the graphics card is wanted for (src/graphics.c), with a
# stand-in for tw-model: a game is a fullscreen window that is nothing else,
# for as long as it is there; an editor for games is one by its app_id.
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
ran=$run_dir/model.log
: >"$ran"
fake_program tw-model "echo \"\$*\" >>'$ran'"
said() { [ "$(tr '\n' ' ' <"$ran")" = "$1" ]; }
expect_said() { wait_until "$2 (said: $(tr '\n' ' ' <"$ran"))" said "$1"; }

start_tw
start_client a
sleep 0.3
said "" || fail "something was said for an ordinary window"

# A game, until it is gone; also while another workspace is looked at.
start_client game --fullscreen
game=$last_client_pid
expect_said "taken " "the game to take the card"
press super+2
sleep 0.3
said "taken " || fail "looking at another workspace let go of the card"
press super+1
kill "$game"
expect_said "taken free " "the card to be free after the game"

# One that goes fullscreen later, by the key, and leaves it.
press super+shift+f
expect_said "taken free taken " "a window made fullscreen to take the card"
press super+shift+f
expect_said "taken free taken free " "leaving fullscreen to free the card"

# A browser's fullscreen video is no game.
TW_TEST_APP_ID=firefox start_client firefox --fullscreen
browser=$last_client_pid
expect_state firefox "fullscreen=1" "the browser to be fullscreen"
sleep 0.3
said "taken free taken free " || fail "a fullscreen browser was taken for a game"
kill "$browser"

# An editor shares it, and is no game when it is fullscreen; a game over it
# takes it, and gives it back to the editor.
TW_TEST_APP_ID=org.godotengine.Editor start_client editor --fullscreen
expect_said "taken free taken free shared " "the editor to share the card"
start_client game2 --fullscreen
kill_game=$last_client_pid
expect_said "taken free taken free shared taken " "the game to take it from the editor"
kill "$kill_game"
expect_said "taken free taken free shared taken shared " "the editor to have it back"

# tw goes, and the windows with it.
stop_tw
expect_said "taken free taken free shared taken shared free " "the card to be free after tw"

# An editor left open holds nothing while the screens are off.
: >"$ran"
start_tw -b 1
TW_TEST_APP_ID=org.godotengine.Editor start_client editor
expect_said "shared free " "the card to be free once the screens went off"
press super+2
expect_said "shared free shared " "the editor to share it again with somebody there"
# The last word is waited for: it is written into the directory that goes next.
stop_tw
expect_said "shared free shared free " "the card to be free after tw"
echo "ok: a game, a browser, an editor, a game over the editor, the end of tw, nobody there"
