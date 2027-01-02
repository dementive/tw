# tw-monitors

Monitor settings. Open it from the launcher ("Monitors") or from the control
box.

![The monitor settings box, with two monitors side by side and rows for mode, scale and place](screenshot.png)

It turns monitors on and off and sets their resolution, refresh rate, scale and
position.

Up and Down pick a row, Left and Right change it, and Tab picks the next
monitor. Enter applies the changes, and Enter again keeps them. If you don't
confirm within 10 seconds, they are undone, so a mode your monitor can't show
fixes itself.

Settings are saved in `~/.config/tw-monitors` for each set of monitors that are
plugged in together. tw restores them at login and whenever a monitor is
plugged in or unplugged, by running `tw-monitors --apply`.

`tw-monitors --list` prints the current settings.

- Settings: [config.h](config.h) (size, colors, available scales, confirmation time)
- How it works: [design.md](../../docs/design.md#setting-the-screens-tw-monitors)
