# tw

tw is a scrolling-tiling Wayland compositor written in C on wlroots. Windows
sit in columns on a horizontal strip that scrolls.

It is built to do no work when idle, use little memory, respond quickly and
stay small, in that order.

![tw with three columns: the file manager, source code in the viewer, and tw-term](docs/screenshot.png)

There are no bars, borders or gaps in the normal window layout.

## How it works

### The strip

![Animation: five columns of windows in a row, wider than the monitor. The monitor frame moves along the row to whichever window has the focus.](docs/strip.svg)

A workspace can be wider than your monitor. Opening a window adds a column next
to the focused one and leaves the other windows at their size. When you focus a
window that is off screen, the strip scrolls just far enough to show it.
Columns can be any width up to the full screen and can hold several windows
stacked on top of each other.

Each monitor has nine of these strips as workspaces, plus a scratchpad. If you
unplug a monitor, tw waits briefly before moving its windows to another one;
they return when you plug it back in.

### The overview

![The overview: two workspaces as two rows of shrunken windows, with the focused window outlined](docs/overview.png)

Mod+O shows every window on every workspace, one row per workspace. Pick one
with the arrow keys, or drag windows between workspaces.

### Processes

![Chart of an example session. tw runs throughout and tw-term while its window is open. tw-monitors runs briefly at login, tw-launch until a program is picked, xwayland-satellite until 30 seconds after the last X11 program closes, tw-notify while a notification shows, and tw-lock while the screen is locked.](docs/processes.svg)

The compositor manages windows, input and screens, and keeps clipboard contents
after the copying program exits. Other desktop functions run in separate
programs, started when needed. On a laptop, the NVIDIA GPU is normally off until a program needs it; Bluetooth
is off until you turn it on.

### When you step away

![Timing diagram. OLED screen: dimmed at 90 s, off at 5 min. Other screens: off at 5 min. Apps: drawing paused at 5 min, on battery 2 frames a second from 5 s. Keyboard and mouse: may sleep from 5 min. Desktop: locked and eligible to sleep at 10 min. Laptops: locked at 15 min, never asleep.](docs/idle.svg)

The diagram shows the defaults without an idle inhibitor. A visible fullscreen
window, a window covered by an idle-inhibition rule, or a visible client that
requests idle inhibition holds off dimming, blanking, locking and sleep. A
notification can turn a blanked screen back on without resetting the lock
timer. Sleep is enabled for the desktop in `src/machines.h` and waits for
inhibitors, CPU activity and sound to clear. Locking requires an installed
locker.

## Resource use

- **CPU:** the release budget test requires zero wakeups in 3 seconds with
  three idle clients. On a machine with a battery, kernel power-supply
  notifications can also wake tw.
- **Memory:** one headless measurement with the GPU renderer found 8.8 MB
  of tw’s own memory. A real login depends on the driver and screen; see
  [the measurements](docs/testing.md#the-budgets).
- **Battery:** on battery, outputs use the slowest available mode at their
  preferred size that is at least 60 Hz. On a 300 Hz
  laptop, that cut the power draw of the whole machine during an animation from
  16.5 W to about 12 W.

## Included programs

| Program | What it does |
| --- | --- |
| [`tw-launch`](apps/launch/) | Launcher |
| [`tw-term`](apps/term/) | Terminal with searchable scrollback, prompt navigation and partial redraws (Mod+T) |
| [`tw-files`](apps/files/) | File manager with tabs, thumbnails, trash and undo |
| [`tw-view`](apps/view/) | Viewer for text, Markdown, images, video, 3D models and DXF drawings, with basic text editing |
| [`tw-shot`](apps/shot/) | Screenshots of a screen, window, area or whole scrolling page, with an editor |
| [`tw-clip`](apps/clip/) | Screen recording, encoded on the GPU where possible |
| [`tw-control`](apps/control/) | Wi-Fi, Bluetooth, sound, brightness, battery, power mode and session |
| [`tw-monitors`](apps/monitors/) | Monitor resolution, refresh rate, scale and position, remembered per set of monitors |
| [`tw-notify`](apps/notify/) | Notifications |
| [`tw-lock`](apps/lock/) | Lock screen |
| [`tw-agent`](apps/agent/) | Lets a desktop AI assistant work in windows alongside you |
| [`tw-light`](apps/light/) | Screen and keyboard brightness |
| [`tw-sleep`](apps/sleep/) | Puts an unused machine to sleep, where that is turned on |
| [`tw-gpu`](docs/setup.md#the-nvidia-gpu-off-until-a-program-needs-it) | Runs a program on a laptop's NVIDIA GPU, which can power off when no longer in use |

## Install

On CachyOS or Arch, install the [packages](docs/setup.md#packages), then:

```sh
meson setup build-release --buildtype=release -Db_lto=true
meson test -C build-release --suite tw
sudo meson install -C build-release --no-rebuild --skip-subprojects
```

Pick "tw" at the login screen, or run `tw-session` from a text console.

To try it in a window inside your current session, run
`./build-release/tw -s ./build-release/tw-term`. Mod is Alt there.

The screen starts out black. In a regular session Mod is the Super key:
Mod+T opens a terminal, Mod+D the launcher, and Mod+Shift+E quits.

The install also adds a pacman hook. When an update touches something tw
depends on, the hook builds and tests tw against the new packages first, and
stops the update if tw would break.

## Configuration

The compositor and programs use compile-time settings. Edit the source, run
`meson compile -C build-release`, and install again. Programs also keep user
data such as saved monitor arrangements and launcher history.

| File | Settings |
| --- | --- |
| [src/config.h](src/config.h) | Key and mouse bindings, layout, window rules, timeouts, default programs |
| [src/machines.h](src/machines.h) | Monitor scale and position, OLED screens, and sleep, per machine |
| `apps/*/config.h` | Settings for included programs that have a config header |

To start programs with the session without rebuilding, put them in
`~/.config/tw/autostart`, an executable script.

## Status

tw is a personal project, written for its owner's two ASUS laptops and one
desktop, all running CachyOS. Other hardware and distributions are untested.

HDR, variable refresh rate and tearing for fullscreen games are implemented
but have not been tested on real monitors yet.
[docs/testing.md](docs/testing.md) lists what has been checked and what has
not.

## Documentation

- [docs/setup.md](docs/setup.md): installation, hardware setup, updates and troubleshooting
- [docs/system.md](docs/system.md): optional steps to slim down the system around tw
- [docs/design.md](docs/design.md): how each part works and why
- [docs/testing.md](docs/testing.md): what the tests cover
- [AGENTS.md](AGENTS.md): code map and rules for changing the code

## License

MIT, see [LICENSE](LICENSE). Files in `protocols/` have their own licenses,
stated at the top of each file.
