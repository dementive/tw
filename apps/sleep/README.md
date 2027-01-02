# tw-sleep

Puts the machine to sleep when nobody is using it. tw starts it after a period
without input and stops it at the next input.

This is off unless `sleep_after_seconds` is set for the machine in
[src/machines.h](../../src/machines.h).

It waits until nothing is holding sleep off:

- a program with a systemd inhibitor for `idle` or `sleep`
- a busy CPU
- sound playing

To keep the machine awake while a command runs:

```sh
systemd-inhibit --what=idle <command>
```

If a timer or the network wakes the machine, the screens stay off and it goes
back to sleep when the work is done. If a person wakes it, the screens turn on.

It doesn't suspend a system that runs from a USB drive.

- How it works: [design.md](../../docs/design.md#screen-off-and-lock)
