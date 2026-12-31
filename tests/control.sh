#!/bin/sh
# tw-control against stand-ins: wpctl, tw-power, tw-bluetooth, systemctl,
# tw-lock and tw-monitors keep their state in files and write down how they
# were run, and the battery and the screen's backlight are made-up ones. The
# real tw-light runs for tw's keys, against that backlight. What each row
# shows, Left, Right and Return on each, the session actions and the second
# Return they ask for, one box at a time, and logging out.
#
# Where dbus-daemon is there, tests/radios.c stands in for logind, which sets
# the light, and later for iwd and BlueZ, each on a bus of the test's own; the
# real ones are not covered (docs/testing.md). Without it no light is changed,
# and until then Wi-Fi is "not available" either way.
#
# $3 = tw-test-keys, $4 = tw-control, $5 = tw-test-radios, $6 = tw-light.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
control_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
radios_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")
light_bin=$(cd "$(dirname "$6")" && pwd)/$(basename "$6")

state=$run_dir/state
ran=$run_dir/ran
sys=$run_dir/control-sys
mkdir -p "$state" "$sys/class/bluetooth" "$sys/class/power_supply/BAT0"
for pair in type=Battery capacity=74 status=Discharging energy_now=40000000 power_now=10000000; do
	echo "${pair#*=}" >"$sys/class/power_supply/BAT0/${pair%%=*}"
done
echo 40 >"$state/volume"
echo 0 >"$state/muted"
echo 0 >"$state/mic"
echo 48 >"$state/output"
light=$sys/class/backlight/intel_backlight
mkdir -p "$light"
echo raw >"$light/type"
echo 500 >"$light/brightness"
echo 1000 >"$light/max_brightness"
echo balanced >"$state/profile"

# stand_in <name> <script>: a program for tw-control's PATH, with $state,
# $ran and $sys set and every run written down.
stand_in() {
	{
		echo '#!/bin/sh'
		echo "state='$state' ran='$ran' sys='$sys'"
		echo 'echo "${0##*/}${*:+ $*}" >>"$ran"'
		cat
	} >"$bin_dir/$1"
	chmod +x "$bin_dir/$1"
}
stand_in wpctl <<'EOF'
read volume <"$state/volume"; read muted <"$state/muted"; read mic <"$state/mic"
read output <"$state/output"
case $1 in
get-volume)
	if [ "$2" = @DEFAULT_AUDIO_SOURCE@ ]; then
		[ "$mic" = 1 ] && echo 'Volume: 1.00 [MUTED]' || echo 'Volume: 1.00'
	else
		printf 'Volume: %d.%02d%s\n' $((volume / 100)) $((volume % 100)) \
			"$([ "$muted" = 1 ] && echo ' [MUTED]')"
	fi ;;
set-volume)
	eval "to=\${$#}" # the last word: a step, with or without a limit before it
	step=${to%%%*}
	case $to in *+) volume=$((volume + step)) ;; *) volume=$((volume - step)) ;; esac
	[ $volume -gt 100 ] && volume=100; [ $volume -lt 0 ] && volume=0
	echo $volume >"$state/volume" ;;
set-mute)
	if [ "$2" = @DEFAULT_AUDIO_SOURCE@ ]; then echo $((1 - mic)) >"$state/mic"
	else echo $((1 - muted)) >"$state/muted"; fi ;;
set-default) echo "$2" >"$state/output" ;;
status)
	echo 'PipeWire'
	echo ''
	echo 'Audio'
	echo ' ├─ Devices:'
	echo ' │      42. Built-in Audio                      [alsa]'
	echo ' │  '
	echo ' ├─ Sinks:'
	echo " │  $([ "$output" = 48 ] && echo '*' || echo ' ')   48. Speakers                    [vol: 0.40]"
	echo " │  $([ "$output" = 67 ] && echo '*' || echo ' ')   67. Headphones                  [vol: 1.00]"
	echo ' │  '
	echo ' ├─ Sources:'
	echo ' │  *   50. Microphone                  [vol: 1.00]'
	echo ''
	echo 'Video' ;;
esac
EOF
stand_in tw-power <<'EOF'
read profile <"$state/profile"
[ $# = 0 ] && echo "Power profile: $profile (platform: quiet, CPUs: power)" || echo "$1" >"$state/profile"
EOF
stand_in tw-bluetooth <<'EOF'
[ "$1" = on ] && : >"$sys/class/bluetooth/hci0"
EOF
for program in systemctl tw-lock tw-monitors; do
	stand_in "$program" </dev/null
done

# control <name>: the box, saying what it does in $run_dir/<name>.log.
control() {
	env XDG_RUNTIME_DIR="$run_dir" WAYLAND_DISPLAY=wayland-0 PATH="$bin_dir" TW_SYS="$sys" \
		DBUS_SYSTEM_BUS_ADDRESS="unix:path=${system_bus:-$run_dir/no-bus}" \
		"$control_bin" -d 2>"$run_dir/$1.log" &
	box=$!
	client_pids="$client_pids $box"
	wait_until "the box to have the keyboard" grep -qx keyboard "$run_dir/$1.log"
}
# row <name> <line>: the box shows that row now, as its last change said.
row() { grep '^row ' "$run_dir/$1.log" | grep "^row ${2%%:*}:" | tail -n 1 | grep -qxF "row $2"; }
expect_row() { wait_until "the row '$2'" row "$1" "$2"; }
# whole <name>: every row is there, before moving or clicking by where rows are.
# The outputs are the last that wpctl is asked, and make a row of their own.
whole() { wait_until "the box to be whole" grep -q '^row Output: ' "$run_dir/$1.log"; }
was_run() { grep -qxF "$1" "$ran"; }
gone() { ! kill -0 "$1" 2>/dev/null; }

# bus <name>: a bus of the test's own at $run_dir/<name>.
bus() {
	cat >"$run_dir/$1.conf" <<EOF
<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:path=$run_dir/$1</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
	rm -f "$run_dir/$1"
	dbus-daemon --config-file="$run_dir/$1.conf" --nofork >"$run_dir/$1.log" 2>&1 &
	bus_pid=$!
	client_pids="$client_pids $bus_pid"
	wait_until "the bus $1" test -S "$run_dir/$1"
}
# stands_in <name> <bus> <file>: tests/radios.c as <name> on that bus.
stands_in() {
	DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/$2" \
		"$radios_bin" "$1" "$3" >"$run_dir/radios-$1.log" 2>&1 &
	client_pids="$client_pids $!"
	wait_until "the stand-in for $1" grep -qx ready "$run_dir/radios-$1.log"
}
login=
system_bus=
if command -v dbus-daemon >/dev/null 2>&1; then
	bus login-bus
	stands_in logind login-bus "$sys"
	login=$run_dir/login-bus
	system_bus=$login
fi
# The real tw-light, for tw's keys. Setting the current level needs no bus.
[ "$(TW_SYS="$sys" "$light_bin" screen 50% --print)" = "50%" ] || fail "tw-light did not print the level"
stand_in tw-light <<EOF
TW_SYS="$sys" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/login-bus" exec "$light_bin" "\$@"
EOF

start_tw

# --- What it shows ---------------------------------------------------------------
control a
# It waits only a moment for the programs it asks before it opens: on a loaded
# machine rows come after, and a key moves by the rows that are there.
for line in "Windows: none" "Wi-Fi: not available" "Bluetooth: off" "Volume: 40%" "Output: Speakers" \
		"Microphone: on" "Brightness: 50%" \
		"Battery: 74%, 4 h 0 min left" "Power mode: balanced" "Monitors: open" "Session: Lock"; do
	expect_row a "$line"
done

# The volume and light keys, which tw handles, while the box is up: it reads the
# levels again once tw's command has ended.
press XF86AudioRaiseVolume
expect_row a "Volume: 45%"
press XF86AudioLowerVolume
expect_row a "Volume: 40%"
if [ -n "$login" ]; then
	press XF86MonBrightnessUp
	expect_row a "Brightness: 55%"
	press XF86MonBrightnessDown
	expect_row a "Brightness: 50%"
fi

# --- Changing it -------------------------------------------------------------------
# Down past Wi-Fi and Bluetooth to Volume; Right raises it, Return mutes.
press Down Down Down Right
expect_row a "Volume: 45%"
press Return
expect_row a "Volume: 45%, muted"
press Down Right
expect_row a "Output: Headphones"
press Down Return
expect_row a "Microphone: muted"
press Down
if [ -n "$login" ]; then
	press Left
	expect_row a "Brightness: 45%"
	# The row changes as the key is taken; logind hears of it after.
	wait_until "logind to be asked for that level" \
		grep -qx "light backlight intel_backlight 450" "$run_dir/radios-logind.log"
	: >"$sys/refuse"
	press Left
	wait_until "to be told it was refused" \
		grep -qx "status: The brightness could not be set." "$run_dir/a.log"
	expect_row a "Brightness: 45%"
	rm "$sys/refuse"
fi
# Past the battery to the power mode, which tw-power changes.
press Down Down Right
expect_row a "Power mode: performance"
wait_until "tw-power to be run" was_run "tw-power performance"
# Bluetooth: Right switches it on through tw-bluetooth.
press Up Up Up Up Up Up Right
wait_until "tw-bluetooth to be run" was_run "tw-bluetooth on"

# A key held while the box is busy with a slow command: what repeated meanwhile
# is not all played back once it is let go.
cp "$bin_dir/wpctl" "$run_dir/wpctl.real"
stand_in wpctl <<EOF
[ "\$1" != set-volume ] || /bin/sleep 0.3
exec "$run_dir/wpctl.real" "\$@"
EOF
before=$(grep -c '^wpctl set-volume' "$ran")
press Down long:Right:1500
sleep 2
after=$(grep -c '^wpctl set-volume' "$ran")
[ "$((after - before))" -le 8 ] ||
	fail "$((after - before)) volume changes for a key held 1.5 s with a slow wpctl"
sleep 1
[ "$(grep -c '^wpctl set-volume' "$ran")" -eq "$after" ] || fail "the box was still working through repeats"
mv "$run_dir/wpctl.real" "$bin_dir/wpctl"
press Up

# --- The session -------------------------------------------------------------------
# Restart asks for a second Return; Escape keeps it from happening.
press Down Down Down Down Down Down Down Down Down Down Right Right
expect_row a "Session: Restart"
press Return
wait_until "a second Return to be asked for" grep -q '^status: Return again to restart' "$run_dir/a.log"
press Escape
gone "$box" && fail "Escape after the question closed the box"
was_run "systemctl reboot" && fail "restarted without a second Return"
# Held down, Return asks and no more.
press long:Return:1500
sleep 0.2
was_run "systemctl reboot" && fail "a Return held down restarted"
# The question is about what was asked: the wheel turning Restart into Power off
# asks anew, and so does a click back on the row after one elsewhere. (The rows
# are 28 high; the box, 520x418, is in the middle of the screen.)
pointer_to 640 486 # Session, the eleventh row
press wheel:-1
expect_row a "Session: Power off"
press Return
sleep 0.2
was_run "systemctl poweroff" && fail "the wheel left the question to restart answered for power off"
pointer_to 640 402 # the battery
click
pointer_to 640 486
click
sleep 0.2
was_run "systemctl poweroff" && fail "a click elsewhere left the question armed"
press Escape Left
expect_row a "Session: Restart"
press Return Return
wait_until "systemctl reboot to be run" was_run "systemctl reboot"
wait_until "the box to go" gone "$box"

# The wheel over what is only on or off does not switch it: a list scrolled
# past Bluetooth must not turn it off, nor mute the microphone.
control w
whole w
expect_row w "Microphone: muted"
pointer_to 640 262 # Bluetooth, the third row
press wheel:1 wheel:1
pointer_to 640 346 # the microphone, the sixth
press wheel:1
sleep 0.3
! was_run "tw-bluetooth off" || fail "the wheel switched Bluetooth off"
row w "Microphone: muted" || fail "the wheel unmuted the microphone"
press Escape
wait_until "the box to go" gone "$box"

# Lock needs one Return and locks through the locker.
control b
whole b
press Up Up Up Up Up Up Up Up Up Up Up Up
for n in 1 2 3 4 5 6 7 8 9 10 11; do press Down; done
press Right Right
expect_row b "Session: Restart"
# Losing a helper must not move the session row under the cursor.
mv "$bin_dir/tw-monitors" "$run_dir/monitors.real"
press Left Left
expect_row b "Session: Lock"
mv "$run_dir/monitors.real" "$bin_dir/tw-monitors"
press Return
wait_until "the locker to be run" was_run "tw-lock"
wait_until "the box to go" gone "$box"

# Monitors opens tw-monitors.
control c
whole c
for n in 1 2 3 4 5 6 7 8 9; do press Down; done
press Return
wait_until "tw-monitors to be run" was_run "tw-monitors"
# Gone before the next starts, or the next would take itself for the key
# pressed again and close it.
wait_until "the box to go" gone "$box"

# The language model's row is there only with its service, and says what an
# open game means for it. Left and Right go through off, automatic and on.
echo auto >"$state/model"
stand_in tw-model <<'EOF'
read model <"$state/model"
case ${1:-} in
'') [ "$model" = off ] && card=taken || card=shared
	echo "Model: $model (graphics card: $card)" ;;
*) echo "$1" >"$state/model" ;;
esac
EOF
: >"$run_dir/local-llm.service"
TW_MODEL_SERVICE=$run_dir/local-llm.service
export TW_MODEL_SERVICE
control m
whole m
expect_row m "Model: automatic only when asked"
for n in 1 2 3 4 5 6 7 8 9; do press Down; done
press Left
wait_until "tw-model to be run" was_run "tw-model off"
expect_row m "Model: off"
press Right Escape
wait_until "tw-model to be run again" was_run "tw-model auto"
wait_until "the box to go" gone "$box"
unset TW_MODEL_SERVICE
rm "$bin_dir/tw-model"

# One box at a time: a second one closes the first.
control d
first=$box
env XDG_RUNTIME_DIR="$run_dir" "$control_bin" -d 2>"$run_dir/e.log" </dev/null ||
	fail "the second box failed"
grep -qx "closed the one that was open" "$run_dir/e.log" || fail "the second box did not close the first"
wait_until "the first box to go" gone "$first"

# --- Windows and workspaces ----------------------------------------------------
# The first row lists them, workspace by workspace; Return on a window goes to
# it, and on a workspace shows it. One window on workspace 1, one on 2.
alpha() { # <name> <app_id> <title>
	TW_TEST_APP_ID=$2 TW_TEST_TITLE=$3
	export TW_TEST_APP_ID TW_TEST_TITLE
	start_client "$1"
	unset TW_TEST_APP_ID TW_TEST_TITLE
}
on='activated=1 suspended=0'
alpha one org.example.alpha Alpha
press super+2
alpha two org.example.beta Beta
press super+1
expect_state one "$on" "the window on workspace 1 to be focused"
control g
expect_row g "Windows: 2 open"
press Return
expect_row g "Workspace 1:  shown"
expect_row g "alpha: Alpha focused"
expect_row g "Workspace 2: "
expect_row g "beta: Beta"
# Down to the window on workspace 2 and go there.
press Down Down
press Return
wait_until "the box to go" gone "$box"
expect_state two "$on" "Return on a window to go to it, on its workspace"
expect_state one "suspended=1" "the workspace it was on to be left"
expect_keyboard two enter "the window to have the keyboard once the box is gone"
# The wheel over a list goes down it, wherever the pointer is.
control scrolled
expect_row scrolled "Windows: 2 open"
press Return Up Up Up
pointer_to 640 206 # the first row of the list
press wheel:1 wheel:1 wheel:1 Return
wait_until "the box to go" gone "$box"
expect_state two "$on" "the wheel to have gone down the list to the window on workspace 2"
press super+1
expect_state one "$on" "back on workspace 1"
# A workspace row shows that workspace: workspace 1, which is two rows up.
control h
expect_row h "Windows: 2 open"
press Return Up Up Up Return
wait_until "the box to go" gone "$box"
expect_state one "$on" "Return on a workspace to show it, with the focus on what it had"
expect_keyboard one enter "the window to have the keyboard once the box is gone"
press super+q
expect_line one closed "Mod+Q to close the window"
press super+2
press super+q
expect_line two closed "Mod+Q to close the other"
press super+1
# The cursor starts on the focused window of the list tw gives as the page is
# opened, not of the one it gave as the box was: a window before it closes in
# between.
alpha left org.example.left Left
left=$last_client_pid
alpha middle org.example.middle Middle
alpha right org.example.right Right
press super+j
expect_state middle "$on" "the middle window to have the focus"
control k
expect_row k "Windows: 3 open"
kill "$left"
wait_until "the window on the left to go" gone "$left"
press Return
wait_until "the list without it" grep -q '^windows: 2 on' "$run_dir/k.log"
point=$(lines middle)
press Return
wait_until "the box to go" gone "$box"
back_to_middle() { since middle "$point" | grep -q '^keyboard enter'; }
wait_until "Return to go to the window that had the focus" back_to_middle
press super+q
expect_line middle closed "Mod+Q to close the middle window"
press super+q
expect_line right closed "Mod+Q to close the right window"

# --- Programs that say what it cannot read ---------------------------------------
# A release of wpctl that prints something else, and a backlight that says
# what is no level: the row says so instead of going. A source that prints nothing is no microphone.
cp "$bin_dir/wpctl" "$run_dir/wpctl.real"
stand_in wpctl <<'EOF'
case "$1 ${2-}" in
"get-volume @DEFAULT_AUDIO_SINK@") echo 'Level: forty percent' ;;
esac
EOF
cp "$light/brightness" "$run_dir/brightness.real"
echo lots >"$light/brightness"
control unread
expect_row unread "Volume: cannot read wpctl"
expect_row unread "Brightness: cannot read the backlight"
# "reading…" is what its row may say before the source has answered.
! grep '^row Microphone' "$run_dir/unread.log" | grep -qv 'reading' ||
	fail "a row for a microphone that is not there"
press Escape
wait_until "the box to go" gone "$box"
# wpctl failing altogether, as with PipeWire gone.
stand_in wpctl <<'EOF'
exit 1
EOF
control silent
expect_row silent "Volume: cannot read wpctl"
press Escape
wait_until "the box to go" gone "$box"
mv "$run_dir/wpctl.real" "$bin_dir/wpctl"
mv "$run_dir/brightness.real" "$light/brightness"
# A machine with no backlight has no row for one.
mv "$light" "$run_dir/no-light"
control dark
expect_row dark "Battery: 74%, 4 h 0 min left"
! grep -q '^row Brightness' "$run_dir/dark.log" || fail "a row for a backlight that is not there"
press Escape
wait_until "the box to go" gone "$box"
mv "$run_dir/no-light" "$light"

# A status as long as a desktop full of programs makes it: the outputs, which
# come after the programs, are still found.
cp "$bin_dir/wpctl" "$run_dir/wpctl.real"
stand_in wpctl <<EOF
if [ "\$1" = status ]; then
	echo 'PipeWire'
	echo ' └─ Clients:'
	n=0
	while [ \$n -lt 400 ]; do
		echo "        \$n. some program with a long enough name         [1.4.0, user@host, pid:1000]"
		n=\$((n + 1))
	done
fi
exec "$run_dir/wpctl.real" "\$@"
EOF
control long
wait_until "the outputs to be found in a long status" grep -q '^row Output: ' "$run_dir/long.log"
press Escape
wait_until "the box to go" gone "$box"
mv "$run_dir/wpctl.real" "$bin_dir/wpctl"

# --- Programs that hang -------------------------------------------------------
cp "$bin_dir/wpctl" "$run_dir/wpctl.real"
# wpctl answering nothing at all, as a PipeWire that hangs has it: the box
# opens and takes keys all the same, the rest of it is there, and after a while
# the row says so.
stand_in wpctl <<'EOF'
/bin/sleep 20
EOF
control hung
wait_until "the rest of the box" grep -q '^row Brightness: [0-9]*%$' "$run_dir/hung.log"
expect_row hung "Volume: cannot read wpctl"
press Escape
wait_until "the box to go" gone "$box"
# A change that hangs does not keep the box from closing either.
stand_in wpctl <<EOF
[ "\$1" != set-volume ] || exec /bin/sleep 20
exec "$run_dir/wpctl.real" "\$@"
EOF
control stuck
press Down Down Down Right
wait_until "the change to be asked for" was_run "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ 5%+"
press Escape
wait_until "the box to go with a change hanging" gone "$box"
# Switching Bluetooth on takes a moment, and goes on after the box has gone:
# the stand-in ends only once told to. It gives up by itself in time, so as
# not to be left running by a test that failed before telling it.
rm -f "$sys/class/bluetooth/hci0"
cp "$bin_dir/tw-bluetooth" "$run_dir/tw-bluetooth.real"
stand_in tw-bluetooth <<'EOF'
n=0
until [ -e "$state/go" ]; do
	n=$((n + 1))
	[ "$n" -le 400 ] || exit 1
	/bin/sleep 0.05
done
: >"$state/switched"
EOF
control switching
press Down Down Right
wait_until "tw-bluetooth to be run" grep -q '^run tw-bluetooth on' "$run_dir/switching.log"
press Escape
wait_until "the box to go" gone "$box"
[ ! -e "$state/switched" ] || fail "the switch was over before the box had gone"
: >"$state/go"
wait_until "Bluetooth to be switched after the box has gone" test -e "$state/switched"
mv "$run_dir/tw-bluetooth.real" "$bin_dir/tw-bluetooth"
mv "$run_dir/wpctl.real" "$bin_dir/wpctl"

# --- A bus that goes ------------------------------------------------------------
# The system bus restarting, as with an update: the box says what it can no
# longer reach and goes back to waiting, rather than spinning on the dead
# connection.
if [ -n "$login" ]; then
	bus system-bus
	system_bus=$run_dir/system-bus control bus
	kill "$bus_pid"
	wait_until "the box to hear that the bus has gone" grep -qx "the system bus has gone" "$run_dir/bus.log"
	# Its time on the processor, in ticks, over a second of nothing to do.
	ticks() { awk '{ print $14 + $15 }' "/proc/$box/stat"; }
	before=$(ticks)
	sleep 1
	spent=$(($(ticks) - before))
	[ "$spent" -lt 20 ] || fail "the box spent $spent ticks of a quiet second after the bus went"
	press Escape
	wait_until "the box to go" gone "$box"

	# --- Wi-Fi and Bluetooth ------------------------------------------------
	bus system-bus
	cat >"$run_dir/iwd" <<EOF
powered 1
network alpha Alpha psk -50 0 1
network beta Beta psk -60 0 0
EOF
	cat >"$run_dir/bluez" <<EOF
powered 1
device one Mouse -40 1 0
device two Keys -60 1 0
EOF
	for radio in iwd bluez; do
		stands_in "$radio" system-bus "$run_dir/$radio"
	done
	radio() { # <destination> <member>
		busctl --address="unix:path=$run_dir/system-bus" call "$1" / test.Radios "$2" >/dev/null
	}
	asked() { grep -qx "call $2" "$run_dir/radios-$1.log"; }
	hint() { [ "$(grep '^hint ' "$run_dir/$1.log" | tail -n 1)" = "hint $2" ]; }
	: >"$sys/class/bluetooth/hci0"
	system_bus=$run_dir/system-bus control radio
	expect_row radio "Wi-Fi: not connected"
	press Down Return
	expect_row radio "▂▄▆: Beta secured"
	press Down Down # Beta
	# A stronger network turns up, and the weaker one gains: the rows stay
	# where they are, the new one under them, and the cursor on Beta.
	cat >"$run_dir/iwd" <<EOF
powered 1
network gamma Gamma psk -40 0 0
network alpha Alpha psk -45 0 1
network beta Beta psk -50 0 0
EOF
	radio net.connman.iwd Changed
	wait_until "the new network" grep -q '^row .*: Gamma secured$' "$run_dir/radio.log"
	# Held down, Return asks and no more: it does not answer the password
	# question that follows with nothing typed.
	press long:Return:1500
	wait_until "Beta, still under the cursor, to be asked for" asked iwd 'Connect /net/connman/iwd/0/3/beta'
	wait_until "its password to be asked for" grep -qx "password asked" "$run_dir/radio.log"
	press p w Return
	wait_until "the password to be given" grep -qx "secret pw" "$run_dir/radios-iwd.log"
	wait_until "the box to go on saying it is connecting" hint radio "Connecting to Beta…"
	# Another network picked while that one is under way: what is said of each
	# names it.
	press Up Return
	wait_until "to hear that the other connected" hint radio "Connected to Alpha."
	radio net.connman.iwd Finish
	wait_until "to hear that it connected" hint radio "Connected to Beta."
	press Escape
	# Bluetooth: it looks for devices while the list is open, again after being
	# off, and its rows keep their places too.
	press Down Down Return
	wait_until "looking for devices" asked bluez 'StartDiscovery /org/bluez/hci0'
	expect_row radio ": Keys paired"
	press Down Down # Keys
	cat >"$run_dir/bluez" <<EOF
powered 1
device pad Pad -20 1 0
device two Keys -30 1 0
device one Mouse -70 1 0
EOF
	radio org.bluez Changed
	wait_until "the new device" grep -q '^row .*: Pad paired$' "$run_dir/radio.log"
	press Return
	wait_until "Keys, still under the cursor, to be asked for" asked bluez 'Connect /org/bluez/hci0/two'
	sed -i 's/^powered 1/powered 0/' "$run_dir/bluez"
	radio org.bluez Changed
	expect_row radio "Bluetooth: off"
	sed -i 's/^powered 0/powered 1/' "$run_dir/bluez"
	radio org.bluez Changed
	looked_twice() { [ "$(grep -c '^call StartDiscovery ' "$run_dir/radios-bluez.log")" -ge 2 ]; }
	wait_until "looking for devices again once Bluetooth is back" looked_twice
	# A new device is paired, and another picked while that takes its time:
	# what follows the pairing is still for the first.
	echo "device new Ball -10 0 0" >>"$run_dir/bluez"
	radio org.bluez Changed
	wait_until "the unpaired device" grep -qx 'row : Ball' "$run_dir/radio.log"
	press Up Up Up Up Up Down Down Down Down Return
	wait_until "it to be paired" asked bluez 'Pair /org/bluez/hci0/new'
	press Up Up Up Return
	wait_until "to hear that the other connected" hint radio "Connected to Mouse."
	radio org.bluez Finish
	wait_until "the new device to be connected" hint radio "Connected to Ball."
	asked bluez 'Set /org/bluez/hci0/new' || fail "the device paired was not trusted"
	asked bluez 'Connect /org/bluez/hci0/new' || fail "the device paired was not connected"
	press Escape Escape
	wait_until "the box to go" gone "$box"
	# More strangers about than the lists hold: the user's own are in them.
	{
		echo "powered 1"
		for n in 1 2 3 4 5 6 7; do
			for m in 0 1 2 3 4 5 6 7 8 9; do echo "device d$n$m Phone$n$m -80 0 0"; done
		done
		echo "device mine Headphones -90 1 1"
	} >"$run_dir/bluez"
	{
		echo "powered 1"
		for n in 1 2 3 4 5 6 7; do
			for m in 0 1 2 3 4 5 6 7 8 9; do echo "network n$n$m Other$n$m psk -80 0 0"; done
		done
		echo "network home Home psk -90 1 1"
	} >"$run_dir/iwd"
	system_bus=$run_dir/system-bus control crowd
	expect_row crowd "Bluetooth: on, Headphones"
	expect_row crowd "Wi-Fi: Home"
	press Escape
	wait_until "the box to go" gone "$box"
fi

# Logging out stops tw, as Mod+Shift+E does.
control f
for n in 1 2 3 4 5 6 7 8 9 10; do press Down; done
press Right Return Return
wait_until "tw to stop" gone "$tw_pid"
code=0
wait "$tw_pid" || code=$?
[ "$code" = 0 ] || fail "tw exited with status $code after logging out"
tw_pid=
for log in "$run_dir"/*.log; do
	! grep -q 'Sanitizer\|runtime error' "$log" || fail "sanitizer report in $(basename "$log")"
done
echo "ok: rows, sound, light, power mode, Bluetooth, windows and workspaces, session actions and their question, one at a time, logging out"
