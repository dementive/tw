#!/bin/sh
# Window rules, the scratchpad, and going back to the previous workspace and
# window. $3 = tw-test-keys.
#
# The rules are config.h's: "scratch" goes to the scratchpad at two thirds of
# the output's width, Firefox's Picture-in-Picture window floats, and so does
# pavucontrol. The screen is 1280x720 and there are no gaps.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3

on='activated=1 suspended=0'
hidden='activated=0 suspended=1'
width() { size=$(current_size "$1"); echo "${size%x*}"; }

# open <name> <app_id> [title] [client mode]: a window that says what it is
# when it first draws, as a program does that a rule is for.
open() {
	name=$1
	TW_TEST_APP_ID=$2
	export TW_TEST_APP_ID
	if [ -n "${3:-}" ]; then
		TW_TEST_TITLE=$3
		export TW_TEST_TITLE
	fi
	start_client "$name"
	unset TW_TEST_APP_ID TW_TEST_TITLE
}
on_workspace() { grep -q "map $2 [0-9]*x[0-9]* workspace=$3 " "$run_dir/tw.log"; } # <unused> <app_id> <number>

start_tw -d

# --- Rules ---------------------------------------------------------------------
open plain org.example.plain
expect_state plain "configure [0-9x]* $on fullscreen=0 tiled=1" "a window no rule matches to be tiled and focused"
# On a workspace of their own, where they stay.
press super+7
open pavu org.pulseaudio.pavucontrol
expect_state pavu "$on fullscreen=0 tiled=0" "a rule's floating window to be a dialog"
open pip firefox "Picture-in-Picture"
expect_state pip "$on fullscreen=0 tiled=0" "a rule matching app_id and title to float"
open browser firefox "Some page"
expect_state browser "$on fullscreen=0 tiled=1" "the same app_id with another title to be tiled"
press super+1
expect_state plain "$on" "the plain window to be focused again"

# A rule's workspace is a workspace of the focused monitor, and the window
# opens there without taking the focus. The scratchpad is the tenth.
open scratch scratch
expect_state scratch "$hidden" "a window for the scratchpad to open out of sight"
expect_state plain "$on" "the window in view to keep the focus"
wait_until "the log to say which workspace it opened on" on_workspace x scratch 10
# A rule's width is its column's, already when it is first configured.
[ "$(width scratch)" = 852 ] || fail "the scratch window is $(width scratch) wide, not two thirds of 1280"

# --- The scratchpad ------------------------------------------------------------
press super+s
expect_state scratch "$on" "Mod+S to show the scratchpad"
expect_state plain "$hidden" "the workspace it replaced to be hidden"
press super+s
expect_state plain "$on" "Mod+S again to go back"
expect_state scratch "$hidden" "the scratchpad to be hidden again"

# What opens while it is shown is a column of it.
press super+s
open second org.example.second
expect_state second "$on" "a window opened in the scratchpad to be focused"
wait_until "it to open on the scratchpad" on_workspace x org.example.second 10
press super+s
expect_state plain "$on" "Mod+S to leave the scratchpad"
expect_state second "$hidden" "what opened there to stay there"

# Mod+Shift+S puts the focused column away and leaves the focus alone; from
# the scratchpad it sends the column back where it was shown from.
press super+shift+s
expect_state plain "$hidden" "Mod+Shift+S to put the focused window in the scratchpad"
press super+s
expect_state plain "$on" "the window put away to be on the scratchpad, focused"
press super+shift+s
expect_state plain "$on" "Mod+Shift+S in the scratchpad to bring it back"
press super+s
expect_state scratch "suspended=0" "Mod+S to show the scratchpad again"
press super+s
expect_state plain "$on" "Mod+S to go back to where the window came out"

# Workspaces by number leave it too, and the overview, which has no card for
# it, opens on the workspace it was left for.
press super+s
expect_state scratch "suspended=0" "Mod+S to show the scratchpad"
press super+o
expect_state plain "$on" "the overview opened from the scratchpad to be on the workspace before"
expect_state scratch "$hidden" "the scratchpad to be left"
press super+s
expect_state scratch "$hidden" "Mod+S not to show the scratchpad in the overview"
press super+o
expect_state plain "$on" "Mod+O to close the overview"
press super+s
expect_state scratch "suspended=0" "Mod+S to work again once the overview is closed"
press super+3
expect_state scratch "$hidden" "Mod+3 to leave the scratchpad"
press super+1

# --- Back to the previous workspace and window ---------------------------------
press super+2
open two org.example.two
expect_state two "$on" "a window on workspace 2"
press super+1
expect_state plain "$on" "Mod+1 to show workspace 1"
press super+Tab
expect_state two "$on" "Mod+Tab to go back to the window focused before, on workspace 2"
expect_state plain "$hidden" "workspace 1 to be hidden"
press super+Tab
expect_state plain "$on" "Mod+Tab again to come back"
press super+shift+Tab
expect_state two "$on" "Mod+Shift+Tab to go back to the previous workspace"
press super+shift+Tab
expect_state plain "$on" "Mod+Shift+Tab again to come back"
# An empty workspace has no window to go back from, but it can be left.
press super+5
expect_state plain "$hidden" "workspace 5 to be shown"
press super+shift+Tab
expect_state plain "$on" "Mod+Shift+Tab to leave an empty workspace"
press super+5
press super+Tab
expect_state plain "$on" "Mod+Tab from an empty workspace to go back to the window focused before"
# What closed has no place to go back to.
press super+2
press super+q
expect_line two closed "Mod+Q to close the window on workspace 2"
press super+Tab
press super+1

stop_tw
echo "ok: window rules, the scratchpad, back to the previous workspace and window"
