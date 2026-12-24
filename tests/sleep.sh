#!/bin/sh
# Sending the machine to sleep. tw-sleep against a made-up logind on a bus of
# the test's own, a made-up /sys and a made-up /proc: when it asks for sleep,
# what holds that off, and what it makes of each way of waking. Then tw with a
# stand-in for tw-sleep: when it starts and ends it, and that the screens come
# on for a person only. No machine is sent to sleep; that one wakes is not
# covered (docs/testing.md).
# $3 = tw-test-keys, $4 = tw-sleep, $5 = tw-test-radios.
set -eu
. "$(dirname "$0")/lib.sh"
keys_bin=$3
sleep_bin=$(cd "$(dirname "$4")" && pwd)/$(basename "$4")
radios_bin=$(cd "$(dirname "$5")" && pwd)/$(basename "$5")

# --- tw-sleep ---------------------------------------------------------------------
if command -v dbus-daemon >/dev/null 2>&1 && command -v busctl >/dev/null 2>&1; then
	sys=$run_dir/sleep-sys
	proc=$run_dir/sleep-proc
	bus=$run_dir/bus
	port=$sys/bus/pci/devices/0000:00:1c.0
	mkdir -p "$sys/power" "$sys/kernel/irq/124" "$sys/kernel/irq/9" "$port/0000:05:00.0" \
		"$proc/driver" "$proc/asound/card0/pcm0p/sub0" "$proc/asound/card0/pcm0c/sub0"
	echo IR-PCI-MSI-0000:00:1c.0 >"$sys/kernel/irq/124/chip_name"
	echo IR-IO-APIC >"$sys/kernel/irq/9/chip_name"
	echo 0x028000 >"$port/0000:05:00.0/class"
	quiet() {
		echo '0.30 0.90 2.00 1/600 100' >"$proc/loadavg"
		echo closed >"$proc/asound/card0/pcm0p/sub0/status"
		echo 'state: RUNNING' >"$proc/asound/card0/pcm0c/sub0/status" # a microphone
		: >"$sys/inhibited"
		rm -f "$sys/refuse-sleep"
	}
	# alarm <time>: the clock says 05:30:10, and its alarm was set for that.
	alarm() {
		printf '%s\n' 'rtc_time	: 05:30:10' 'rtc_date	: 2026-12-24' \
			"alrm_time	: $1" 'alrm_date	: 2026-12-24' >"$proc/driver/rtc"
	}
	cat >"$bus.conf" <<EOF
<busconfig>
  <type>session</type>
  <listen>unix:path=$bus</listen>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
</busconfig>
EOF
	dbus-daemon --config-file="$bus.conf" --nofork >"$run_dir/bus.log" 2>&1 &
	dbus=$!
	client_pids="$client_pids $dbus"
	wait_until "the bus" test -S "$bus"
	quiet
	DBUS_SYSTEM_BUS_ADDRESS="unix:path=$bus" "$radios_bin" logind "$sys" >"$run_dir/logind.log" 2>&1 &
	logind=$!
	client_pids="$client_pids $logind"
	wait_until "the stand-in for logind" grep -qx ready "$run_dir/logind.log"

	begin() { # [settle seconds]
		: >"$run_dir/sleep.log"
		asked=$(suspends)
		DBUS_SYSTEM_BUS_ADDRESS="unix:path=$bus" TW_SYS="$sys" TW_PROC="$proc" \
			"$sleep_bin" -d -s "${1:-1}" 2>"$run_dir/sleep.log" &
		sleeper=$!
		client_pids="$client_pids $sleeper"
	}
	suspends() { grep -cx suspend "$run_dir/logind.log" || true; }
	slept() { [ "$(suspends)" -eq $((asked + $1)) ]; } # so many times since begin
	says() { grep -q "$1" "$run_dir/sleep.log"; }
	tell() { busctl --address="unix:path=$bus" call org.freedesktop.login1 / test.Radios "$1" >/dev/null; }
	end() { kill "$sleeper" 2>/dev/null || true; wait "$sleeper" 2>/dev/null || true; }

	# A system that runs from a USB drive is not sent to sleep.
	mkdir -p "$proc/self" "$sys/class/block" "$sys/devices/pci0000:00/usb4/4-2/sdz2" \
		"$sys/devices/pci0000:00/nvme/nvme9n1p5"
	ln -s "$sys/devices/pci0000:00/usb4/4-2/sdz2" "$sys/class/block/sdz2"
	ln -s "$sys/devices/pci0000:00/nvme/nvme9n1p5" "$sys/class/block/nvme9n1p5"
	echo '29 1 8:2 / / rw,relatime shared:1 - xfs /dev/sdz2 rw' >"$proc/self/mountinfo"
	alarm 00:00:00
	begin 60
	if wait "$sleeper"; then fail "it did not refuse on a USB drive"; fi
	says 'USB drive' || fail "it does not say that the system is on USB"
	slept 0 || fail "a system on a USB drive was sent to sleep"
	{
		echo '29 1 259:5 / / rw,relatime shared:1 - xfs /dev/nvme9n1p5 rw'
		echo '31 29 8:2 / /mnt rw,relatime shared:2 - xfs /dev/sdz2 rw'
	} >"$proc/self/mountinfo"

	# Nothing holds it off: at once, whatever the time to settle.
	alarm 00:00:00
	begin 60
	wait_until "sleep to be asked for" slept 1

	# Woken by the clock: it stays, and asks again after the time to settle.
	end
	begin
	wait_until "sleep to be asked for" slept 1
	alarm 05:30:00
	tell Woken
	wait_until "the clock to be seen" says 'woken by the clock'
	slept 1 || fail "asked for sleep again at once"
	wait_until "sleep to be asked for again" slept 2
	# Then by the network.
	alarm 00:00:00
	echo 124 >"$sys/power/pm_wakeup_irq"
	tell Woken
	wait_until "the network to be seen" says 'woken by the network'
	wait_until "sleep to be asked for a third time" slept 3
	# Then by a person: whatever is neither of the two.
	echo 9 >"$sys/power/pm_wakeup_irq"
	tell Woken
	wait "$sleeper" || fail "did not end with 0 when a person woke the machine"
	says 'woken by a person' || fail "did not say that a person woke it"
	# No interrupt noted, and an alarm that is yet to come.
	rm "$sys/power/pm_wakeup_irq"
	alarm 05:30:40
	begin
	wait_until "sleep to be asked for" slept 1
	tell Woken
	wait "$sleeper" || fail "took an alarm still to come for the one that woke it"

	# Somebody works: not before they are done, and the time to settle is over.
	alarm 00:00:00
	echo shutdown:idle >"$sys/inhibited"
	begin
	sleep 1.5
	slept 0 || fail "asked for sleep while an inhibitor for idle was held"
	echo handle-lid-switch >"$sys/inhibited"
	tell Changed
	wait_until "the end of the work to be seen" says 'free to sleep'
	slept 0 || fail "asked for sleep the moment the work ended"
	wait_until "sleep to be asked for after the work" slept 1
	end
	echo sleep >"$sys/inhibited"
	begin
	sleep 0.7
	slept 0 || fail "asked for sleep while an inhibitor for sleep was held"
	end

	# The processor is busy, or sound plays.
	quiet
	echo '1.20 0.10 0.10 3/600 100' >"$proc/loadavg"
	begin
	wait_until "the work to be seen" says 'at work'
	slept 0 || fail "asked for sleep with the processor at work"
	end
	quiet
	echo 'state: RUNNING' >"$proc/asound/card0/pcm0p/sub0/status"
	begin
	wait_until "the sound to be noticed" says 'at work'
	slept 0 || fail "asked for sleep while sound played"
	end

	# Refused: not asked again at once.
	quiet
	: >"$sys/refuse-sleep"
	begin
	wait_until "the refusal" says 'refused'
	sleep 1.5
	[ "$(grep -c 'refused' "$run_dir/sleep.log")" = 1 ] || fail "asked again at once after a refusal"
	end

	# The bus goes: that is a failure, not a person.
	quiet
	echo idle >"$sys/inhibited"
	begin
	sleep 0.5
	kill "$dbus"
	wait "$sleeper" && fail "ended well though the bus went"
	said_bus="; tw-sleep: the clock, the network, a person, inhibitors, work, a refusal"
	DBUS_SYSTEM_BUS_ADDRESS="unix:path=$run_dir/none" "$sleep_bin" 2>/dev/null &&
		fail "ended well without a bus"
else
	said_bus="; tw-sleep not run: no dbus-daemon or busctl"
fi

# --- tw ------------------------------------------------------------------------------
on='activated=1 suspended=0'
ran=$run_dir/sleeper.log
: >"$ran"
# Waits as tw-sleep does; a file says that a person woke the machine, or that
# it could not do its work.
fake_program tw-sleep "echo start >>'$ran'
trap 'echo ended >>\"$ran\"; exit 143' TERM
while :; do
	[ -e '$run_dir/person' ] && { echo person >>'$ran'; exit 0; }
	[ -e '$run_dir/broken' ] && { echo broken >>'$ran'; exit 1; }
	/bin/sleep 0.05
done"
counted() { [ "$(grep -cx "$1" "$ran")" = "$2" ]; }

# Not on a machine that may not sleep, which every unknown one is.
start_tw -b 1
start_client a
expect_state a "suspended=1" "the screen to turn off"
sleep 1.5
counted start 0 || fail "tw-sleep was started on a machine that may not sleep"
stop_tw
# By the machine's name, the owner's desktop may, and only after ten minutes.
mkdir -p "$run_dir/sys/class/dmi/id"
echo 'ROG STRIX Z790-A GAMING WIFI D4' >"$run_dir/sys/class/dmi/id/board_name"
TW_SYS=$run_dir/sys "$tw_bin" -h | grep -q 'never; default 600 on this machine' ||
	fail "the desktop is not sent to sleep after ten minutes"
echo G615LM >"$run_dir/sys/class/dmi/id/board_name"
TW_SYS=$run_dir/sys "$tw_bin" -h | grep -q 'never; default 0 on this machine' ||
	fail "a laptop is sent to sleep"

# The screen goes off with it if it is not off yet, and the session is locked.
fake_program tw-lock "exec '$client_bin' --lock >>'$run_dir/locker.log' 2>&1"
start_tw -b 0 -l 60 -z 2
start_client b
expect_state b "$on" "the window to start visible"
wait_until "tw-sleep to be started" counted start 1
expect_line locker locked "the session to be locked before"
expect_state b "suspended=1" "the window to be hidden"
# A key ends it, and the clock starts over.
press x
wait_until "a key to end tw-sleep" counted ended 1
wait_until "the key to go to the lock screen" grep -q '^key ' "$run_dir/locker.log"
press Return
expect_state b "$on" "the locker to unlock"
wait_until "tw-sleep to be started again" counted start 2
stop_tw
wait_until "tw-sleep to end with tw" counted ended 2

# A person woke the machine: the screen comes on, with no key pressed.
rm "$bin_dir/tw-lock"
start_tw -b 1 -z 2
start_client c
expect_state c "suspended=1" "the screen to turn off"
wait_until "tw-sleep to be started" counted start 3
sleep 0.5
last_line_matches c configure "suspended=1" || fail "the screen came on as tw-sleep started"
: >"$run_dir/person"
expect_state c "$on" "the screen to come on for a person"
rm "$run_dir/person"
# It could not do its work: not started over and over, but after the next input.
: >"$run_dir/broken"
wait_until "tw-sleep to fail" counted broken 1
sleep 2.5
counted broken 1 || fail "tw-sleep was started again though it failed and nobody came"
press x
wait_until "tw-sleep to be tried again after a key" counted broken 2
stop_tw
echo "ok: locked, dark, asleep, ended by a key, screens on for a person only$said_bus"
