# The owner's desktop

What is particular to it, as [g533zw.md](g533zw.md) and
[g615lm.md](g615lm.md) are for the laptops.

| | |
| --- | --- |
| Board | ASUS ROG STRIX Z790-A GAMING WIFI D4 (the name `src/machines.h` goes by) |
| GPU | NVIDIA RTX 4090, 24 GB, open kernel module 620.85.02 |
| Wi-Fi | Intel AX210, behind the PCI port 0000:00:1c.0 |
| Memory | 128 GB |
| Disk | the system is on the NVMe drive, on partitions of its own beside Windows |
| Monitor | Samsung Odyssey G60SD, an OLED: darkened after 90 s without input (`monitors` in `src/machines.h`) |
| Keyboard and mouse | the K70 and the G502 HERO, as on the laptops |

## Sleep

It becomes eligible to sleep after ten minutes with nobody there, the only
one of the owner's machines that does. Sleep waits for inhibitors, CPU activity
and sound to clear. They decided it on 2026-12-24: it runs a language model
and assistants that have to be there at any time, and is not to run at full
power all day for it. How it works is in
[design.md](design.md#screen-off-and-lock).

Seen on 2026-12-24, under tw, kernel 7.3.9, `mem_sleep` at `deep` (S3):

- Asleep for about 100 s and woken by the clock (`rtcwake`): the session, the
  GPU and every service as before, Wi-Fi back after a second.
- Woken over Wi-Fi by a phone opening a connection to it
  (`iw phy phy0 wowlan enable patterns ...`). `/sys/power/pm_wakeup_irq` then
  named the interrupt of the port 0000:00:1c.0. The setting is gone after a
  restart.
- The driver takes part in sleep by itself (`UseKernelSuspendNotifiers: 1`):
  `nvidia-suspend.service` is not enabled, and the session is not switched to
  another VT.

Not seen yet: tw's own sleep, waking by the keyboard (the kernel has it on for
the K70 and off for the G502), a sleep with the model loaded, a whole night.

The external SSD the laptops boot must not be the system in use here when it
sleeps: USB loses its power, and the system its disk. `tw-sleep` refuses there;
`systemctl suspend` does not.
