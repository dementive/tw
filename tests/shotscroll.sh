#!/bin/sh
# tw-shot scrolling through a window: from its first row to its last under a
# header that stands still, the mouse put back; stopped by a key, with what there
# is kept; given up where nothing fits; and a window that does not scroll.
#
# $3 = tw-test-keys, $4 = tw-shot, $5 = shot-test, which says what is in a PNG,
# $6 = tw-test-clip, $7 = tw-shot-edit, which tw-shot starts from beside itself.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
shot_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
look_bin=$5
clip_bin=$6

on='activated=1 suspended=0'
. "$(dirname "$0")/shotlib.sh"

start_tw -d
start_client under
expect_state under "$on" "the window to have the focus"
wait_settled

# --- Scrolled through -----------------------------------------------------------------------
# Not from its top, where it goes first; and under a header.
TW_TEST_PAGE=2200,40 start_client page
expect_state page "$on" "the page to have the focus"
wait_settled
press "move:900,300:$screen_size" wheel:10
editors
does '^worded' "the chooser" Print
does '^scrolled through' "the page to be scrolled through" "move:900,301:$screen_size" s
grep '^scrolled through' "$log" | tail -n 1 | grep -qx 'scrolled through 640x2200' ||
	fail "$(grep '^scrolled through' "$log" | tail -n 1)"
opened
does '^Saved as' "it to be saved" ctrl+s
"$look_bin" page "$(newest)" 2200 40 >"$run_dir/look.out" || fail "it is not the page: $(cat "$run_dir/look.out")"
press Escape
expect_keyboard page enter "Escape to close it"
# The mouse is where it was, over the page: 260 from its left edge.
last_line_matches page 'pointer enter' ' 260 301$' || fail "the mouse was not put back"
press super+q
expect_line page closed "the page to close"

# Any key stops, and what there is is kept.
TW_TEST_PAGE=400000,40 start_client long
expect_state long "$on" "the long page to have the focus"
wait_settled
editors
run scroll &
going() { [ "$(sed -n '/^scrolled through 640x2200/,$p' "$log" | grep -c '^down .*moved')" -ge 4 ]; }
wait_until "it to be on its way" going
does '^scrolled through .*: Stopped here' "a key to stop it" x
opened
does '^Saved as' "it to be saved" ctrl+s
rows=$(size)
"$look_bin" page "$(newest)" "${rows#*x}" 40 >"$run_dir/look.out" || fail "stopped: $(cat "$run_dir/look.out")"
[ "${rows#*x}" -gt 1000 ] || fail "stopped, it is $rows"
press Escape
expect_keyboard long enter "Escape to close it"
press super+q
expect_line long closed "the long page to close"

# Something else each time: the first picture and no more.
TW_TEST_PAGE=9000,0,0 start_client wild
expect_state wild "$on" "the page like no other to have the focus"
wait_settled
# It has no top to go to either: a key has it begin where it is.
ups=$(count '^up ')
editors
run scroll &
wait_until "it to look for the top" more '^up ' $((ups + 3))
press x
wait_until "it to be given up" more '^scrolled through 640x720: The pictures did not fit together' 0
opened
grep '^The pictures did not fit together' "$log" >/dev/null || fail "the editor does not say so"
press Escape d
expect_keyboard wild enter "the editor to close"
rested=$(rests)
press super+q
expect_line wild closed "that page to close"
wait_until "the strip to come to rest without it" rests_above "$rested"
# One that does not scroll.
expect_keyboard under enter "the first window to have the keyboard"
editors
run scroll &
wait_until "it to be told apart" more '^scrolled through 640x720: This did not scroll' 0
opened
press Escape d
expect_keyboard under enter "the editor to close"

stop_tw
echo "ok: all of a page under its header, the mouse put back; stopped by a key; given up; one that does not scroll"
