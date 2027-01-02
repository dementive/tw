#!/bin/sh
# What tw says the graphics card is wanted for (src/graphics.c), with a
# stand-in for tw-model: a game is a fullscreen window that is nothing else,
# for as long as it is there, or one in a window whose program lies in ~/dev; a
# program that shares the card is one by its app_id.
# $3 = tw-test-keys.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
ran=$run_dir/model.log
: >"$ran"
fake_program tw-model "echo \"\$*\" >>'$ran'"
said() { [ "$(tr '\n' ' ' <"$ran")" = "$1" ]; }
expect_said() { wait_until "$2 (said: $(tr '\n' ' ' <"$ran"))" said "$1"; }

# A home of its own: this one's programs may lie in the real one's ~/dev.
export HOME="$run_dir/home"
mkdir -p "$HOME/dev/game/build" "$HOME/devices"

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

TW_TEST_APP_ID=tw-term start_client terminal --fullscreen
terminal=$last_client_pid
expect_state terminal "fullscreen=1" "the terminal to be fullscreen"
kill "$terminal"

# Blender shares it, and is no game when it is fullscreen; a game over it
# takes it, and gives it back to Blender.
TW_TEST_APP_ID=blender start_client blender --fullscreen
expect_said "taken free taken free shared " "Blender to share the card"
start_client game2 --fullscreen
kill_game=$last_client_pid
expect_said "taken free taken free shared taken " "the game to take it from Blender"
kill "$kill_game"
expect_said "taken free taken free shared taken shared " "Blender to have it back"

# A game somebody is making takes it in a window too, before it has drawn
# anything and until it is gone; a program beside ~/dev does not.
theirs=$client_bin
cp "$theirs" "$HOME/dev/game/build/game"
cp "$theirs" "$HOME/devices/tool"
: >"$ran"
client_bin=$HOME/devices/tool
start_client tool
sleep 0.3
said "" || fail "a program outside ~/dev was taken for a game"
client_bin=$HOME/dev/game/build/game
TW_TEST_APP_ID=tw-files start_client files
sleep 0.3
said "" || fail "a program that is listed as no game was taken for one"
start_client mine
mine=$last_client_pid
expect_said "taken " "a game in a window to take the card"
client_bin=$theirs
kill "$mine"
expect_said "taken shared " "the card to go back to Blender after it"

# tw goes, and the windows with it.
stop_tw
expect_said "taken shared free " "the card to be free after tw"

# Blender left open holds nothing while the screens are off.
: >"$ran"
start_tw -b 1
TW_TEST_APP_ID=blender start_client blender
expect_said "shared free " "the card to be free once the screens went off"
press super+2
expect_said "shared free shared " "Blender to share it again with somebody there"
# The last word is waited for: it is written into the directory that goes next.
stop_tw
expect_said "shared free shared free " "the card to be free after tw"
echo "ok: a game, a browser, Blender, a game over Blender, a game of one's own, the end of tw, nobody there"
