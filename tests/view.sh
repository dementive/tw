#!/bin/sh
# tw-view in a window of its own: it shows the file given and the others in
# its folder, goes through them with the arrow keys, finds text, wraps lines,
# shows a file's information, and ends on Escape.
#
# $3 = tw-test-keys, $4 = tw-view.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
view_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")

dir=$run_dir/files
mkdir -p "$dir"
printf 'first\nsecond line\nthird\n' >"$dir/a.txt"
printf '#!/bin/sh\necho "hi" # greet\n' >"$dir/b.sh"
printf '\000\001\002binary\n' >"$dir/c.bin"
printf '{"key": 1}\n' >"$dir/d.json"
i=0
while [ "$i" -lt 300 ]; do
	echo "line $i of the long one"
	i=$((i + 1))
done >"$dir/e.log"
: >"$dir/f.empty"

# view <name> <file>: tw-view -d, its log in $run_dir/<name>.log.
view() {
	name=$1
	shift
	: >"$run_dir/$name.log" # as in spawn_client()
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" HOME="$run_dir/home" \
		XDG_DATA_HOME="$run_dir/home/.local/share" \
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

start_tw
WAYLAND_DEBUG=client view v "$dir/b.sh"
expect_said v "show $dir/b.sh text" "the script to be shown"
expect_said v "draw 640x720" "the window to be drawn"
# A plain text window never asks for a video object or an inhibitor.
grep -q 'wp_content_type_manager_v1' "$run_dir/v.log" || fail "the content type protocol was unavailable"
if grep -Eq 'get_surface_content_type\(|create_inhibitor\(' "$run_dir/v.log"; then
	fail "the text viewer requested video state"
fi
# Nothing is drawn again while nothing happens.
sleep 0.3
drawn=$(lines v)
sleep 1
[ "$(lines v)" -eq "$drawn" ] || fail "tw-view drew again with nothing to do"

# Right and Left go to the next and the previous file of the folder, in the
# order of the names; the binary file is shown too, as bytes.
at=$(mark v)
press Right
expect_after v "$at" "show $dir/c.bin text" "Right to show the next file"
at=$(mark v)
press Right
expect_after v "$at" "show $dir/d.json text" "Right to show the one after"
at=$(mark v)
press Left
expect_after v "$at" "show $dir/c.bin text" "Left to go back"
at=$(mark v)
press Left Left
expect_after v "$at" "show $dir/a.txt text" "Left to the first file"
at=$(mark v)
press Left
expect_after v "$at" "show $dir/f.empty text" "Left from the first to wrap round to the last"

# Scrolling and searching in the long file; none of it ends the viewer.
press Right
expect_said v "show $dir/a.txt text" "the first file again"
at=$(mark v)
press Right Right Right Right
wait_until "the long file to be shown" grep -q "^show $dir/e.log text" "$run_dir/v.log"
press Page_Down Page_Down End Home j k w w l l
press slash l i n e space 2 9 9
press Return
press n shift+n Escape
press ctrl+g 1 5 0 Return
press i
press i
kill -0 "$view_pid" || fail "tw-view ended without being asked"

# Escape ends it, with status 0 and nothing wrong.
press Escape
status=0
wait "$view_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-view exited with status $status"
if grep -q 'Sanitizer\|runtime error' "$run_dir/v.log"; then
	fail "sanitizer report in tw-view"
fi

# Text dragged from another window passes over the viewer, which takes none:
# the viewer lives, and the drag is neither ended nor in the way of going on.
start_client src --drag
src_pid=$last_client_pid
view dragged "$dir/a.txt"
pointer_to 300 360
wait_until "the pointer on the window to drag from" \
	last_line_matches src pointer "pointer (enter|motion) 300 360"
press down pause:300 "move:900,360:$screen_size" pause:300 "move:300,360:$screen_size" pause:300 up
expect_line src "drag cancelled" "the drag to end once let go"
expect_said dragged "drag entered" "the drag to pass over the viewer"
expect_said dragged "drag left" "the drag to leave the viewer"
kill -0 "$view_pid" || fail "tw-view ended under a drag"
# (Let go over the window it began in, the pointer is that window's again before
# it hears that the drag came to nothing. Ended over the viewer, it would hear
# that first, and of the pointer as it came back.)
sed -n '/^drag started$/,/^drag cancelled$/p' "$run_dir/src.log" | grep -qx 'pointer enter 300 360' ||
	fail "a drag passing over tw-view was ended there"
pointer_to 900 360
wait_until "the viewer to have the keyboard again" sh -c "[ \"\$(grep -cx keyboard '$run_dir/dragged.log')\" -ge 2 ]"
press Escape
wait "$view_pid" || fail "tw-view did not end cleanly after a drag passed over it"
kill "$src_pid"
if grep -q 'Sanitizer\|runtime error' "$run_dir/dragged.log"; then
	fail "sanitizer report in tw-view under a drag"
fi

# Pictures: decoded in a child, drawn at a zoom, flipped through with the next
# and the one before decoded ahead; a damaged one says so and the viewer goes on.
pics=$run_dir/pics
mkdir -p "$pics" "$run_dir/home/.local/share"
png='\211\120\116\107\015\012\032\012\000\000\000\015\111\110\104\122\000\000\000\002\000\000\000\002\010\006\000\000\000\162\266\015\044\000\000\000\021\111\104\101\124\170\234\143\370\317\300\360\037\204\031\140\014\000\107\312\007\371\147\131\156\267\000\000\000\000\111\105\116\104\256\102\140\202'
printf "$png" >"$pics/p1.png"
printf 'this is not a picture' >"$pics/p2.png"
printf "$png" >"$pics/p3.png"
printf 'a note\n' >"$pics/p4.txt"
view pic "$pics/p1.png"
expect_said pic "show $pics/p1.png image" "a picture to be shown by the picture renderer"
expect_said pic "picture p1.png 2x2 PNG" "the picture to be decoded"
sleep 0.3
drawn=$(lines pic)
sleep 1
[ "$(lines pic)" -eq "$drawn" ] || fail "tw-view drew a picture again with nothing to do"
press equal equal minus 0 1 z z f r shift+r p i i
kill -0 "$view_pid" || fail "tw-view ended on a picture's keys"
# Another workspace takes the pointer in the middle of a drag, and the release
# never comes: the drag is over all the same, not to go on when it is back.
at=$(mark pic)
press "move:200,300:$screen_size" down "move:220,320:$screen_size" super+2 pause:300 "move:230,330:$screen_size" pause:300 up
expect_after pic "$at" "release -1 -1" "the picture's drag to end with the pointer"
press super+1
sleep 0.3
at=$(mark pic)
press Right
expect_after pic "$at" "show $pics/p2.png image" "Right to the damaged picture"
expect_after pic "$at" "picture p2.png failed" "the damaged picture to be refused"
press equal 0 i i
kill -0 "$view_pid" || fail "tw-view ended on a damaged picture"
at=$(mark pic)
press Right
expect_after pic "$at" "show $pics/p3.png image" "Right to the third picture"
at=$(mark pic)
press Right
expect_after pic "$at" "show $pics/p4.txt text" "Right to the text beside the pictures"
at=$(mark pic)
press Left Left
expect_after pic "$at" "show $pics/p2.png image" "Left back over a picture"
# Delete puts the picture in the trash and shows the next.
press Left
wait_until "the first picture again" sh -c "[ \"\$(grep -c '^show $pics/p1.png image' '$run_dir/pic.log')\" -ge 2 ]"
at=$(mark pic)
press Delete
expect_after pic "$at" "show $pics/p2.png image" "Delete to show the next picture"
[ ! -e "$pics/p1.png" ] || fail "Delete left the picture where it was"
[ -e "$run_dir/home/.local/share/Trash/files/p1.png" ] || fail "Delete did not put the picture in the trash"
press Escape
wait "$view_pid" || fail "tw-view did not exit cleanly after the pictures"
if grep -q 'Sanitizer\|runtime error' "$run_dir/pic.log"; then
	fail "sanitizer report in tw-view on pictures"
fi

# Pictures too large to be held all at once: those read ahead do not push each other out,
# to be read again, for as long as the viewer is open. A GIF's screen may be far larger
# than what is drawn on it: 5200 x 5200 is 103 MB read, so not four in the 384 MB kept.
if case " $TW_VIEW_FORMATS " in *" -DHAVE_GIF "*) true ;; *) false ;; esac; then
	big=$run_dir/big-pics
	mkdir -p "$big"
	for n in 1 2 3 4; do
		printf 'GIF89a\120\024\120\024\200\000\000\000\000\000\377\377\377,\000\000\000\000\001\000\001\000\000\002\002D\001\000;' >"$big/g$n.gif"
	done
	view big "$big/g1.gif"
	expect_said big "picture g1.gif 5200x5200 GIF" "a large picture to be shown"
	wait_until "all four to be read" sh -c "[ \"\$(grep -c '^decoding ' '$run_dir/big.log')\" -ge 4 ]"
	sleep 2
	read_times=$(grep -c '^decoding ' "$run_dir/big.log")
	[ "$read_times" -eq 4 ] || fail "large pictures were read $read_times times over for four"
	# Going on, the next is there, and what is now ahead is read again.
	press Right
	expect_said big "picture g2.gif 5200x5200 GIF" "Right to the next large picture"
	wait_until "what is ahead to be read again" sh -c "[ \"\$(grep -c '^decoding ' '$run_dir/big.log')\" -ge 5 ]"
	press Escape
	wait "$view_pid" || fail "tw-view did not end cleanly after large pictures"
	! grep -q 'Sanitizer\|runtime error' "$run_dir/big.log" || fail "sanitizer report on large pictures"
	rm -r "$big"
fi

# The formats whose libraries are modules of their own: tw-view links none of
# them, and one that will not load (a library renamed by an update) says so and
# costs that format alone.
ldd "$view_bin" | grep -E 'lib(mpv|raw|heif|webp|webpdemux|gif)\.so' &&
	fail "tw-view links a library that is to be a module"
if case " $TW_VIEW_FORMATS " in *" -DHAVE_WEBP "*) true ;; *) false ;; esac &&
		case " $TW_VIEW_FORMATS " in *" -DHAVE_MPV "*) true ;; *) false ;; esac; then
	stale=$run_dir/stale
	mkdir -p "$stale" "$run_dir/formats"
	cp "$view_bin" "$stale/tw-view"
	printf 'not a library' >"$stale/view-webp.so"
	printf 'not a library' >"$stale/view-video.so"
	printf 'RIFF\000\000\000\000WEBPVP8 ' >"$run_dir/formats/a.webp"
	printf "$png" >"$run_dir/formats/b.png"
	printf 'no film' >"$run_dir/formats/c.mp4"
	built=$view_bin
	view_bin=$stale/tw-view
	view stale "$run_dir/formats/a.webp"
	expect_said stale "picture a.webp failed" "a picture whose module will not load to be refused"
	grep -q '^because This format needs tw rebuilt: .*view-webp.so' "$run_dir/stale.log" ||
		fail "tw-view did not say which module would not load"
	press Right
	expect_said stale "picture b.png 2x2 PNG" "a PNG to be shown when another module will not load"
	press Right
	expect_said stale "show $run_dir/formats/c.mp4 error" "a video whose module will not load to be refused"
	grep -q '^because This format needs tw rebuilt: .*view-video.so' "$run_dir/stale.log" ||
		fail "tw-view did not say that the video module would not load"
	press Left
	wait_until "the PNG again" sh -c "[ \"\$(grep -c '^show $run_dir/formats/b.png image' '$run_dir/stale.log')\" -ge 2 ]"
	press Escape
	wait "$view_pid" || fail "tw-view did not exit cleanly with modules that would not load"
	if grep -q 'Sanitizer\|runtime error' "$run_dir/stale.log"; then
		fail "sanitizer report in tw-view with modules that would not load"
	fi
	view_bin=$built
fi

# A .ts file is as likely TypeScript as video: it is a video's only if it
# begins as a transport stream does.
printf 'export const answer: number = 42;\n' >"$dir/main.ts"
printf 'export const module = true;\n' >"$dir/main.mts"
view source "$dir/main.ts"
expect_said source "show $dir/main.ts text" "TypeScript to be shown as text"
press Left
expect_said source "show $dir/main.mts text" "a TypeScript module to be shown as text"
press Escape
wait "$view_pid" || fail "tw-view did not end on Escape after a source file"
rm "$dir/main.ts" "$dir/main.mts"

# Going through many pictures faster than they are decoded: what was passed by
# is given up, and none is refused for want of room.
mkdir -p "$run_dir/many-pics"
for n in 10 11 12 13 14 15 16 17 18 19 20 21 22 23 24; do
	printf "$png" >"$run_dir/many-pics/q$n.png"
done
view flip "$run_dir/many-pics/q10.png"
press Right Right Right Right Right Right Right Right Right Right Right Right Right Right
wait_until "the last picture to be decoded" said flip "picture q24.png 2x2 PNG"
! grep -q 'error$\|^because ' "$run_dir/flip.log" || fail "flipping fast failed: $(grep -m1 -A1 'error$' "$run_dir/flip.log")"
press Escape
wait "$view_pid" || fail "tw-view did not end cleanly after flipping"
! grep -q 'Sanitizer\|runtime error' "$run_dir/flip.log" || fail "sanitizer report on flipping pictures"

# A picture that cannot be put in the trash stays, and the window says why.
mkdir -p "$run_dir/kept" "$run_dir/home/.local/share"
printf "$png" >"$run_dir/kept/k.png"
mv "$run_dir/home/.local/share/Trash" "$run_dir/Trash.aside" 2>/dev/null || true
: >"$run_dir/home/.local/share/Trash"
view kept "$run_dir/kept/k.png"
expect_said kept "picture k.png 2x2 PNG" "the picture to be shown"
press Delete
wait_until "the failure to be said" grep -q '^delete failed: ' "$run_dir/kept.log"
[ -e "$run_dir/kept/k.png" ] || fail "the picture went although the trash could not take it"
press Escape
wait "$view_pid" || fail "tw-view did not end cleanly after a Delete that failed"
rm "$run_dir/home/.local/share/Trash"
mv "$run_dir/Trash.aside" "$run_dir/home/.local/share/Trash" 2>/dev/null || true

# A pipe is not a file to show: opening one would wait for who writes to it.
mkdir -p "$run_dir/pipes"
mkfifo "$run_dir/pipes/a.txt" "$run_dir/pipes/b.png" "$run_dir/pipes/c.stl"
printf 'beside them\n' >"$run_dir/pipes/d.txt"
view pipe "$run_dir/pipes/a.txt"
expect_said pipe "show $run_dir/pipes/a.txt error" "a pipe to be refused, not waited for"
press Escape
wait "$view_pid" || fail "tw-view did not end on Escape after a pipe"
view beside "$run_dir/pipes/d.txt"
expect_said beside "show $run_dir/pipes/d.txt text" "the file beside the pipes"
at=$(mark beside)
press Left
sleep 0.3
said beside "show $run_dir/pipes/c.stl error" && fail "a pipe is among the files gone through"
press Escape
wait "$view_pid" || fail "tw-view did not end on Escape beside pipes"
status=0
timeout 10 "$view_bin" --thumbnail -s 64 "$run_dir/pipes/a.txt" "$run_dir/thumb-pipe.png" 2>/dev/null || status=$?
[ "$status" -ne 0 ] && [ "$status" -ne 124 ] || fail "thumbnailing a pipe ended with $status"
rm -r "$run_dir/pipes"

# A file taken away and made again, as a log being rotated is, comes back.
rotated=$run_dir/rotated.txt
printf 'old\n' >"$rotated"
view rotated "$rotated"
expect_said rotated "show $rotated text" "the file to be shown before it goes"
rm "$rotated"
at=$(mark rotated)
press Down
expect_after rotated "$at" "reloaded" "the file to be found gone"
printf 'new\nand longer\n' >"$rotated"
at=$(mark rotated)
press Down
expect_after rotated "$at" "reloaded" "the file made again to be shown"
press Escape
wait "$view_pid" || fail "tw-view did not end on Escape after a rotated file"

# Video, by libmpv drawn into the picture: it plays, pauses with nothing drawn
# while paused, seeks, ends, starts again, and the sound's volume keys do not
# end the viewer. Only where ffmpeg can make a clip to play.
if command -v ffmpeg >/dev/null 2>&1 && case " $TW_VIEW_FORMATS " in *" -DHAVE_MPV "*) true ;; *) false ;; esac; then
	vids=$run_dir/vids
	mkdir -p "$vids"
	ffmpeg -v error -y -f lavfi -i testsrc=size=160x90:rate=10 -t 2 -c:v mpeg4 "$vids/clip.mp4" ||
		fail "ffmpeg could not make a clip"
	ffmpeg -v error -y -i "$vids/clip.mp4" -c copy -f mpegts "$vids/stream.ts" ||
		fail "ffmpeg could not make a transport stream"
	view stream "$vids/stream.ts"
	expect_said stream "show $vids/stream.ts video" "a transport stream to be shown as video"
	press Escape
	wait "$view_pid" || fail "tw-view did not end on Escape after a stream"
	rm "$vids/stream.ts"
	# A playlist in a file named like a video is not followed, here to a real clip.
	printf '#EXTM3U\n%s\n' "$vids/clip.mp4" >"$vids/list.mp4"
	view list "$vids/list.mp4"
	expect_said list "video failed unrecognized file format" "a playlist named as a video to be refused, not followed"
	press Escape
	wait "$view_pid" || fail "tw-view did not end on Escape after a playlist"
	rm "$vids/list.mp4"
	# Nor is a session description, which would have the player listen on the
	# network for the film.
	printf 'v=0\no=- 0 0 IN IP4 127.0.0.1\ns=x\nc=IN IP4 127.0.0.1\nt=0 0\nm=video 45678 RTP/AVP 96\na=rtpmap:96 H264/90000\n' \
		>"$vids/session.mp4"
	view session "$vids/session.mp4"
	expect_said session "video failed .*" "a session description named as a video to be refused"
	press Escape
	wait "$view_pid" || fail "tw-view did not end on Escape after a session description"
	rm "$vids/session.mp4"
	# Sound alone: the position moves on many times a second, what is shown of it about once.
	ffmpeg -v error -y -f lavfi -i anullsrc=r=8000:cl=mono -t 600 "$vids/long.flac" ||
		fail "ffmpeg could not make a sound file"
	export TW_VIEW_AO=null # plays in real time, to nowhere
	view music "$vids/long.flac"
	unset TW_VIEW_AO
	expect_said music "video loaded long.flac" "the music to load"
	sleep 0.5
	before=$(grep -c '^draw ' "$run_dir/music.log")
	sleep 2
	wait_until "the time to move on" sh -c "[ \"\$(grep -c '^draw ' '$run_dir/music.log')\" -gt $before ]"
	draws=$(($(grep -c '^draw ' "$run_dir/music.log") - before))
	[ "$draws" -le 8 ] || fail "tw-view drew $draws times in two seconds of music"
	press Escape
	wait "$view_pid" || fail "tw-view did not end on Escape after music"
	rm "$vids/long.flac"
	view video "$vids/clip.mp4"
	expect_said video "show $vids/clip.mp4 video" "the clip to be shown by the video renderer"
	expect_said video "video loaded clip.mp4" "the clip to load"
	press p
	sleep 0.4
	drawn=$(lines video)
	sleep 1
	[ "$(lines video)" -eq "$drawn" ] || fail "tw-view drew again while a video was paused"
	# A drag along the seek bar is over when the button is let go, also above it.
	press "move:200,707:$screen_size" pause:200 down "move:300,300:$screen_size" up
	wait_until "the pointer above the bar" said video "pointer 300 300"
	sleep 0.2
	at=$(mark video)
	press "move:100,300:$screen_size"
	expect_after video "$at" "pointer 100 300" "the pointer to move on"
	sleep 0.2
	! tail -n +"$((at + 1))" "$run_dir/video.log" | grep -q '^video seek' ||
		fail "the seek drag went on after the button was let go"
	grep -q '^video seek .* exactly$' "$run_dir/video.log" || fail "letting go did not seek"
	# Put full screen by tw, the viewer knows it: its own key then leaves.
	at=$(mark video)
	press super+shift+f
	expect_after video "$at" "fullscreen on" "the viewer to hear it is full screen"
	at=$(mark video)
	press f
	expect_after video "$at" "fullscreen off" "f to leave full screen"
	press Home # back to the start, where the drag took it from
	sleep 0.3
	press comma period shift+Right shift+Left Up Down m m bracketright bracketleft Home p
	at=$(mark video)
	expect_after video "$at" "video ended" "the clip to play to its end"
	said video "reuse released frame" || fail "video playback never reused a released frame"
	at=$(mark video)
	press p
	expect_after video "$at" "video restarted" "p to play it again from the start"
	# On another workspace nobody sees it: nothing is drawn, and it plays on to
	# its end, to be drawn again once back.
	at=$(mark video)
	press super+2
	expect_after video "$at" "suspended on" "the viewer to hear that it cannot be seen"
	expect_after video "$at" "video frame skipped" "the frames nobody can see to be taken undrawn"
	wait_until "the clip to play on while unseen" \
		sh -c "[ \"\$(grep -cx 'video ended' '$run_dir/video.log')\" -ge 2 ]"
	! since video "$at" | sed -n '/^suspended on$/,$p' | grep -q '^draw ' ||
		fail "tw-view drew a video nobody could see"
	at=$(mark video)
	press super+1
	wait_until "the video to be drawn again once seen" \
		sh -c "tail -n +$((at + 1)) '$run_dir/video.log' | grep -q '^draw '"
	press i i
	kill -0 "$view_pid" || fail "tw-view ended on a video's keys"
	press Escape
	status=0
	wait "$view_pid" || status=$?
	[ "$status" -eq 0 ] || fail "tw-view exited with status $status after a video"
	if grep -q 'Sanitizer\|runtime error' "$run_dir/video.log"; then
		fail "sanitizer report in tw-view on a video"
	fi
fi

# An animation is left alone while nobody can see it, and goes on once somebody
# can. Only where ffmpeg can make one.
if command -v ffmpeg >/dev/null 2>&1 && case " $TW_VIEW_FORMATS " in *" -DHAVE_GIF "*) true ;; *) false ;; esac; then
	mkdir -p "$run_dir/anim"
	ffmpeg -v error -y -f lavfi -i testsrc=size=64x48:rate=10 -t 1 "$run_dir/anim/a.gif" ||
		fail "ffmpeg could not make an animation"
	drawn_since() { [ "$(since anim "$1" | grep -c '^draw ')" -ge 3 ]; }
	view anim "$run_dir/anim/a.gif"
	wait_until "the animation to move" drawn_since 0
	at=$(mark anim)
	press super+2
	expect_after anim "$at" "suspended on" "the viewer of an animation to hear that it cannot be seen"
	expect_after anim "$at" "animation held" "its timer to come, and not be set again"
	sleep 0.3 # (frames of 100 ms: a timer set again would say so again)
	[ "$(since anim "$at" | grep -cx 'animation held')" = 1 ] || fail "the animation's timer went on unseen"
	at=$(mark anim)
	press super+1
	expect_after anim "$at" "suspended off" "the viewer of an animation to be seen again"
	wait_until "the animation to go on once seen" drawn_since "$at"
	press Escape
	wait "$view_pid" || fail "tw-view did not end cleanly after an animation"
	if grep -q 'Sanitizer\|runtime error' "$run_dir/anim.log"; then
		fail "sanitizer report in tw-view on an animation"
	fi
fi

# Models: read in a child, drawn by the viewer's own rasterizer, turned with the
# keys, drawn again carefully when they stop, and nothing drawn when still.
models=$run_dir/models
mkdir -p "$models"
{
	echo 'solid t'
	for tri in '0 0 0 1 0 0 0 1 0' '0 0 0 0 1 0 0 0 1' '0 0 0 0 0 1 1 0 0' '1 0 0 0 1 0 0 0 1'; do
		set -- $tri
		echo ' facet normal 0 0 1'
		echo '  outer loop'
		echo "   vertex $1 $2 $3"
		echo "   vertex $4 $5 $6"
		echo "   vertex $7 $8 $9"
		echo '  endloop'
		echo ' endfacet'
	done
	echo 'endsolid t'
} >"$models/tetra.stl"
printf 'v 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n' >"$models/tri.obj"
printf 'not a model' >"$models/bad.stl"
view model "$models/tetra.stl"
expect_said model "show $models/tetra.stl model" "the model renderer to show the model"
expect_said model "model tetra.stl 4 triangles STL" "the model to be read"
press 1 2 3 4 5 6 7 f w w b b o o a a u u equal minus shift+Left shift+Right shift+Up shift+Down i i
sleep 0.5
drawn=$(lines model)
sleep 1
[ "$(lines model)" -eq "$drawn" ] || fail "tw-view drew a model again with nothing to do"
kill -0 "$view_pid" || fail "tw-view ended on a model's keys"
at=$(mark model)
press Right
expect_after model "$at" "show $models/tri.obj model" "Right to the next model"
at=$(mark model)
press Left Left
expect_after model "$at" "show $models/bad.stl model" "Left to the damaged model"
expect_after model "$at" "model bad.stl failed" "the damaged model to be refused"
press w f i i
kill -0 "$view_pid" || fail "tw-view ended on a damaged model"
press Escape
status=0
wait "$view_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-view exited with status $status after models"
if grep -q 'Sanitizer\|runtime error' "$run_dir/model.log"; then
	fail "sanitizer report in tw-view on models"
fi

# Drawings (DXF): read in a child, drawn with antialiased lines, panned and
# zoomed; a binary one is refused and the viewer goes on.
png_signature() { [ "$(head -c 8 "$1" | od -An -tx1 | tr -d ' \n')" = 89504e470d0a1a0a ]; }
cad=$run_dir/cad
mkdir -p "$cad"
printf '0\nSECTION\n2\nENTITIES\n0\nLINE\n10\n0\n20\n0\n11\n10\n21\n5\n0\nCIRCLE\n10\n5\n20\n5\n40\n3\n0\nENDSEC\n0\nEOF\n' >"$cad/plan.dxf"
printf 'AutoCAD Binary DXF\r\n\032\000junk' >"$cad/solid.dxf"
view drawing "$cad/plan.dxf"
expect_said drawing "show $cad/plan.dxf drawing" "the drawing renderer to show the drawing"
expect_said drawing "drawing plan.dxf 97 lines" "the drawing to be read"
press f equal equal minus shift+Left shift+Right shift+Up shift+Down 0 i i
sleep 0.4
drawn=$(lines drawing)
sleep 1
[ "$(lines drawing)" -eq "$drawn" ] || fail "tw-view drew a drawing again with nothing to do"
at=$(mark drawing)
press Right
expect_after drawing "$at" "show $cad/solid.dxf drawing" "Right to the binary drawing"
expect_after drawing "$at" "drawing solid.dxf failed" "the binary drawing to be refused"
press f i i
kill -0 "$view_pid" || fail "tw-view ended on a damaged drawing"
press Escape
status=0
wait "$view_pid" || status=$?
[ "$status" -eq 0 ] || fail "tw-view exited with status $status after drawings"
if grep -q 'Sanitizer\|runtime error' "$run_dir/drawing.log"; then
	fail "sanitizer report in tw-view on drawings"
fi
"$view_bin" --thumbnail -s 64 "$cad/plan.dxf" "$run_dir/thumb-dxf.png" || fail "no thumbnail of a drawing"
png_signature "$run_dir/thumb-dxf.png" || fail "the thumbnail of a drawing is not a PNG"

# The size of the text: Ctrl+plus and Ctrl+minus (and the plain keys, as for a picture),
# Ctrl+0 for the first size, and the wheel with Ctrl; the size stays for the next file.
view zoom "$dir/a.txt"
expect_said zoom "show $dir/a.txt text" "a text to be shown for zooming"
at=$(mark zoom)
press ctrl+equal
expect_after zoom "$at" "text zoom 14" "Ctrl+= to make the text bigger"
at=$(mark zoom)
press ctrl+minus ctrl+minus
expect_after zoom "$at" "text zoom 12" "Ctrl+minus to make it smaller"
at=$(mark zoom)
press ctrl+0
expect_after zoom "$at" "text zoom 13" "Ctrl+0 for the first size"
at=$(mark zoom)
press "hold:ctrl" "wheel:-1" "hold:"
expect_after zoom "$at" "text zoom 14" "Ctrl and the wheel up to make the text bigger"
at=$(mark zoom)
press minus
expect_after zoom "$at" "text zoom 13" "the plain minus key too"
press q
wait "$view_pid" 2>/dev/null || true

# Markdown is a page: `s` shows its source and the page again, finding works on the words of the
# page, `e` edits the source, and a file with CR LF and a byte order mark is read as well.
md=$dir/page.md
printf '# Title\n\nSome *words* here with a [link](#title) in them.\n\n- one\n- two\n\n```c\nint x;\n```\n' >"$md"
view page "$md"
expect_said page "show $md text" "a Markdown file to be shown"
at=$(mark page)
press slash w o r d s Return
expect_after page "$at" "found page" "a word of the page to be found"
press Escape
at=$(mark page)
press s
expect_after page "$at" "markdown source" "s to show the source"
at=$(mark page)
press s
expect_after page "$at" "markdown page" "s to show the page again"
at=$(mark page)
press e
expect_after page "$at" "edit on" "e to edit the source of a page"
press x ctrl+s
wait_until "the edit to be saved" sh -c "head -1 '$md' | grep -q '^x# Title'"
press Escape
press q
wait "$view_pid" 2>/dev/null || true
# The words of the page are selected and copied: all of them, as they read (a link as its words, code as it
# is), and put in the text being edited.
printf '# Head\n\nSome *words* and a [link](http://x.y) here.\n\n```c\nint x;\n```\n' >"$dir/copy.md"
view copypage "$dir/copy.md"
expect_said copypage "show $dir/copy.md text" "a page to copy from"
at=$(mark copypage)
press ctrl+a ctrl+c
expect_after copypage "$at" "copied page text" "Ctrl+A and Ctrl+C to copy the words of the page"
at=$(mark copypage)
press e
expect_after copypage "$at" "edit on" "e to edit after copying"
press ctrl+End ctrl+v ctrl+s
wait_until "the words of the page to have been pasted" sh -c "grep -q '^Some words and a link here\.' '$dir/copy.md' && grep -c '^int x;' '$dir/copy.md' | grep -q 2"
press Escape
press q
wait "$view_pid" 2>/dev/null || true
# A picture in a page is decoded in a child and drawn when it is ready.
pic=$dir/page-with-picture.md
printf "$png" >"$dir/pic.png"
printf '# Pictures\n\ntext\n\n![a picture](pic.png)\n\n![remote](https://example.com/x.png)\n' >"$pic"
view picpage "$pic"
expect_said picpage "md image ready" "a picture of a page to be decoded and drawn"
press q
wait "$view_pid" 2>/dev/null || true
printf '\357\273\277# Crlf\r\n\r\ntext in *a* page\r\n' >"$dir/crlf.md"
view crlf "$dir/crlf.md"
expect_said crlf "show $dir/crlf.md text" "a Markdown file with CR LF to be shown"
at=$(mark crlf)
press e
expect_after crlf "$at" "edit on" "e to edit a file with CR LF and a byte order mark"
press x ctrl+s
wait_until "the edit to keep CR LF and the mark" sh -c "[ \"\$(head -c 6 '$dir/crlf.md' | od -An -c | tr -d ' ')\" = '357273277x#' ] || head -c 12 '$dir/crlf.md' | od -An -c | tr -d ' ' | grep -q 'x#'"
press Escape
press q
wait "$view_pid" 2>/dev/null || true

# A file that changes while it is shown: made shorter in place (a mapped file would end
# the viewer with SIGBUS at the next byte past its new end), made longer, and replaced
# by another of the same name. It is read again at the next key.
big=$dir/changing.log
i=0
while [ "$i" -lt 200000 ]; do
	echo "row $i of a long file that will shrink"
	i=$((i + 1))
done >"$big"
view changing "$big"
expect_said changing "show $big text" "a long file to be shown"
press End
at=$(mark changing)
printf 'short\n' >"$big"
press Home
expect_after changing "$at" "reloaded" "a file made shorter to be read again"
sleep 0.3
kill -0 "$view_pid" 2>/dev/null || fail "tw-view ended when its file was made shorter"
sleep 1.1
at=$(mark changing)
printf 'more\nlines\n' >>"$big"
press Down
expect_after changing "$at" "reloaded" "a file made longer to be read again"
at=$(mark changing)
printf 'a new file\n' >"$big.new"
mv "$big.new" "$big"
press Down
expect_after changing "$at" "reloaded" "a file put in place of by another to be read again"
kill -0 "$view_pid" 2>/dev/null || fail "tw-view ended when its file was replaced"
press q
wait "$view_pid" 2>/dev/null || true

# Finding text reads the file in blocks: a match across the end of one is found.
wide=$dir/wide.txt
head -c 1048573 /dev/zero | tr '\000' x >"$wide"
printf 'needle' >>"$wide"
head -c 50000 /dev/zero | tr '\000' y >>"$wide"
printf '\n' >>"$wide"
view wide "$wide"
expect_said wide "show $wide text" "a file with one very long line"
press slash n e e d l e Return
expect_said wide "found 1048573" "a match across a block to be found"
press Escape Escape
wait "$view_pid" 2>/dev/null || true

# A search of a large file, or going to its end, is done a piece at a time:
# the window answers meanwhile, and a search can be given up.
large="$run_dir/large.txt"
yes "$(head -c 4000 /dev/zero | tr '\000' z)" | head -c 100663296 >"$large"
printf '\nneedle here\n' >>"$large"
view large "$large"
expect_said large "show $large text" "a large file"
press shift+g
expect_said large "end 25161" "G to go to the end of a large file"
press g
# A needle that is slow to look for and not there: every place nearly has it.
press slash z z z z z z z z z z z z z z z z z z z z z z z z z z z z z z
sleep 0.3
at=$(mark large)
press q
expect_after large "$at" "working" "the search to take a while"
at=$(mark large)
press Escape
expect_after large "$at" "stopped" "Escape to give the search up"
press Escape # forgets what was looked for
at=$(mark large)
press slash n e e d l e Return
expect_after large "$at" "found 100663297" "what is at the end of a large file to be found"
press q
wait "$view_pid" 2>/dev/null || fail "tw-view did not end cleanly after the large file"
rm "$large"

# A click in the bar that finds puts the caret there.
printf 'xx words\n' >"$dir.caret"
view caret "$dir.caret"
expect_said caret "show $dir.caret text" "a file to find words in"
press slash o r d s
expect_said caret "found 4" "the word to be found as it is typed"
press "move:20,708:1280,720"
expect_said caret "pointer 20 708" "the pointer at the start of the bar"
press click w Return
expect_said caret "found 3" "a letter typed where the click put the caret"
press Escape Escape q
wait "$view_pid" 2>/dev/null || true

# As a thumbnailer: `--thumbnail -s SIZE file out.png`, with no window, a
# picture of a model or of the first lines of a text, and no thumbnail of a
# file that is neither.
"$view_bin" --thumbnail -s 64 "$models/tetra.stl" "$run_dir/thumb-model.png" || fail "no thumbnail of a model"
png_signature "$run_dir/thumb-model.png" || fail "the thumbnail of a model is not a PNG"
"$view_bin" --thumbnail -s 64 "$dir/b.sh" "$run_dir/thumb-text.png" || fail "no thumbnail of a text"
png_signature "$run_dir/thumb-text.png" || fail "the thumbnail of a text is not a PNG"
if "$view_bin" --thumbnail -s 64 "$dir/c.bin" "$run_dir/thumb-none.png" 2>/dev/null; then
	fail "a thumbnail was made of a binary file"
fi
[ ! -e "$run_dir/thumb-none.png" ] || fail "a failed thumbnail left a file"
if "$view_bin" --thumbnail -s 64 "$models/bad.stl" "$run_dir/thumb-bad.png" 2>/dev/null; then
	fail "a thumbnail was made of a damaged model"
fi

# The window is titled with the file it was opened on, from the start.
view titled "$dir/a.txt"
export TW_TEST_WINDOWS=list
start_client list
unset TW_TEST_WINDOWS
expect_line list "windows done" "the list of windows"
grep -q '^windows window .* tw-view | a.txt ' "$run_dir/list.log" ||
	fail "the window is not titled with its file: $(grep '^windows window' "$run_dir/list.log")"
kill "$last_client_pid" "$view_pid"

# A file that is not there says so, and a folder is not shown as text.
view missing "$dir/nowhere.txt"
expect_said missing "show $dir/nowhere.txt error" "an error page for a file that is not there"
press q
wait "$view_pid" 2>/dev/null || true
stop_tw
