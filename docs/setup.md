# Setting up a machine for tw

For CachyOS and Arch: everything tw needs, from packages to the first
login, and what to do when something goes wrong. Making the rest of the
system small (services, kernel settings, replacing KDE's parts) is not
tw's business and is in [system.md](system.md).

1. [Install](#1-install)
2. [What comes with tw](#2-what-comes-with-tw): the NVIDIA GPU, Bluetooth,
   Thunderbolt, power profiles, notifications, the launcher, Mod+Escape,
   the screens, sharing a window
3. [Sleep](#3-sleep)
4. [After a system update, and when something is wrong](#4-after-a-system-update-and-when-something-is-wrong)

Figures such as "7 MB in `btop`" were measured on one laptop
([g533zw.md](g533zw.md)) and will differ a little elsewhere.

## 1. Install

### Packages

To build:

```sh
sudo pacman -S meson ninja gcc git pkgconf wayland wayland-protocols libxkbcommon \
    libinput pixman libdrm mesa libglvnd systemd-libs seatd hwdata \
    vulkan-headers vulkan-icd-loader glslang \
    freetype2 fontconfig libutf8proc harfbuzz noto-fonts pam libpng \
    libjpeg-turbo libwebp giflib libheif libraw mpv ffmpeg
```

The Vulkan line is for [HDR](#hdr-on-a-monitor): headers and a shader
compiler to build with, and the library, which tw opens only when a monitor
first shows HDR. The last two lines are for tw's own programs: `tw-launch` and `tw-notify`
draw through FreeType and fontconfig, `tw-files` reads and writes its
pictures with libpng, `tw-lock` checks the password through PAM, and the
last line is what `tw-view` reads pictures, video and sound with, and
`tw-clip` makes videos with (ffmpeg, which mpv needs anyway). Without
`freetype2` and `fontconfig` tw builds without its apps and does not lock
either (`locker` in `src/config.h` then names a `tw-lock` that is not
there); without `pam` the build stops at `tw-lock`. A format of `tw-view`
can be left out: `-Draw=disabled`, and likewise `jpeg`, `webp`, `gif`,
`heif` and `mpv`, and `tw-clip` with `-Dclip=disabled`; otherwise a missing library stops the build and is named.

`pacman -S --needed` leaves alone what is there; either way, mark the
viewer's libraries as installed on purpose afterwards. Some are on a system
only because another program wanted them, and removing that program as an
orphan would take them with it:

```sh
sudo pacman -D --asexplicit libjpeg-turbo libwebp giflib libheif libraw mpv ffmpeg
```

Programs tw starts or works with. None is required to build, but each key
or feature does nothing without its program:

```sh
sudo pacman -S xwayland-satellite \
    wl-clipboard wireplumber libnotify \
    xdg-desktop-portal xdg-desktop-portal-gtk xdg-desktop-portal-wlr librsvg \
    ffmpeg micro xdg-utils breeze-icons
sudo pacman -D --asexplicit librsvg ffmpeg micro xdg-utils breeze-icons
```

| Program | What it is for |
| --- | --- |
| xwayland-satellite | X11 programs; started when one runs, stopped when the last has gone |
| wl-clipboard | `wl-copy` and `wl-paste`, the clipboard from a terminal |
| wireplumber | volume keys |
| librsvg | `rsvg-convert`, which `tw-files` runs to draw an icon's SVG the first time (Breeze's are all SVG; without it only PNG icons show), and `tw-view` to show an SVG |
| pipewire-audio | `pw-record`, the sound in `tw-clip`'s recordings; without it they have none. On a system with sound it is there |
| intel-media-driver | on a laptop whose Intel graphics drive the screen: `tw-clip` encodes with it. Without it, or on a card it is not for, the processor does, at a few cores |
| ffmpeg | the pictures `tw-view` has no library for: JPEG XL, BMP, TIFF, ICO and the rest |
| micro | the editor `tw-view` hands a file to (`editor_command` in `apps/view/config.h`) |
| xdg-utils | `xdg-open`, for the links in a Markdown page |
| breeze-icons | the icons `tw-files` falls back to |
| libnotify | `notify-send`, for the low-battery warning and the level the volume and brightness keys set. What shows it is `tw-notify`, which comes with tw |
| xdg-desktop-portal, -gtk, -wlr | file dialogs and screen capture (OBS, browsers) |

The lock screen is tw's own, `tw-lock`, and comes with tw. `swaylock` is no
longer needed: once `tw-lock` has unlocked the session once, `sudo pacman
-Rns swaylock` removes it and its `/etc/pam.d/swaylock` file. Another
ext-session-lock client does instead, named by `locker` in `src/config.h`.

A few more are named where a check below needs them: `bluez` and
`bluez-utils` (Bluetooth), `vulkan-tools` (the NVIDIA GPU).

### This machine's settings

What is compiled in about a machine is its screens (scale, position): an
entry per machine in
[src/machines.h](../src/machines.h), named after the machine's board, and
tw picks the entry as it starts, so one installed tw serves every machine
its disk boots. A machine without an entry gets the last one: every screen
at scale 1. That works everywhere, so this step can wait until
after the first login.

```sh
cat /sys/class/dmi/id/board_name    # the entry's .board
```

`tw -d` logs which entry it took (`machine G615LM`, or `machine other`) and
each screen's connector name (`output eDP-1`) for the entry's outputs.
Commit the entry: the next machine then builds from the same tree.

A monitor you carry between machines (or plug in through a dock) goes in
`monitors`, below the machines, by the name it gives itself: plug it in
under `tw -d` and copy the name from the line `output HDMI-A-1 is <make>
<model> <serial>`, leaving out the serial unless two of the same model are
on one desk. It then has its scale on every machine, at every port.

A build directory set up before machines were picked at startup may
remember the old `machine` option, and Meson then refuses to build in it
("Unknown options: machine"). Delete that directory and set it up again.

Three build options decide what else is installed. The defaults suit a
laptop; look at Bluetooth before installing on a desktop.

| Option | Default | Turn it off when |
| --- | --- | --- |
| `-Dbluetooth=false` | on | the machine needs Bluetooth from boot: a Bluetooth keyboard or mouse. Left on, Bluetooth is off until `tw-bluetooth on` |
| `-Dthunderbolt=false` | on | you want to be asked before a Thunderbolt device is let in |
| `-Dnotify=disabled` | on where FreeType and fontconfig are installed | you use another notification service |

Turning one off after an install is safe: the next install removes the
files the earlier one put there for it, and says which.

### Build and install

Meson downloads the pinned sources on the first `setup`. It builds wlroots
and libdisplay-info into tw, md4c into `tw-view` for Markdown, and libvterm
into `tw-term` for terminal parsing. Everything else comes from the
packages above. If one is missing or older than wlroots needs (Wayland
1.24, wayland-protocols 1.47, libdrm 2.4.129, xkbcommon 1.8, pixman 0.43),
`setup` stops and names it: update the system and run it again. It does not
fetch replacements for those system dependencies.

```sh
meson setup build-release --buildtype=release -Db_lto=true
meson test -C build-release --suite tw
sudo meson install -C build-release --no-rebuild --skip-subprojects
```

Options go on the first line (`-Dbluetooth=false`), or later with
`meson configure build-release -Dbluetooth=false`.

After a change, `meson compile -C build-release` and the last line again.
The install has systemd, udev and polkit read what
it brought, so nothing needs reloading by hand. A running session keeps the old `tw` until you log
out and in again. After upgrading from an older agent protocol, log out
and start `tw-session` again before using Mod+A. The new `tw-agent` needs
version 5 of the protocol in the running compositor.

Everything goes under `/usr/local`: `tw`, `tw-session`, `tw-lock`, `tw-notify`,
`tw-gpu`, `tw-power`, `tw-bluetooth` in `bin`, their root helpers in
`libexec`, units and rules under `lib` and `share`. Outside it go only
tw-agent's add-on (`/usr/lib/firefox/browser/extensions/tw-agent@tw.xpi`, and
`/usr/lib/mozilla/native-messaging-hosts/tw_agent.json`; `-Dfirefox_dir=` leaves both out) and
pacman's hooks in `/etc/pacman.d/hooks`, which `sudo ninja -C build-release
uninstall` takes away with the rest, and the copy of the source the hooks
build from, which `sudo rm -rf /var/lib/tw /var/log/tw-gate.log` does.

### Log in

For native accessibility in tw-agent, start the session with `TW_A11Y=1 tw-session`.
The system AT-SPI bus and accessibility support in the target application
are needed. [Native window observation](native-observation.md) describes
what the agent can use.

Pick "tw" in the login screen's session list, or log in on a text console
and type `tw-session`. The screen is black with a cursor until you open
something: there is no wallpaper and no bar. Mod is the Super key; Mod+T
opens a terminal, Mod+Shift+E quits, and Ctrl+Alt+F3 is a text console if
something goes wrong. The keys are in
[src/config.h](../src/config.h).

To try tw without logging out, run it in a window inside the current
session, where Mod is Alt: `./build-release/tw -s ./build-release/tw-term`. Do not run
`tw-session` there; it is for the real screen.

### tw-term

Mod+T opens `tw-term`. Mod+Shift+T opens the scratchpad terminal. The
launcher, Open Terminal Here and the viewer's terminal editor use it too.
No terminal server starts at login. Install `noto-fonts-emoji` for colour
emoji. Ctrl+click needs `xdg-open` from `xdg-utils`.

With no arguments it runs your shell. Try `tw-term -e vim` for a single
program, `--working-directory DIR` to start in a folder or `-a NAME` to
set the Wayland app ID.

| Key or gesture | Action |
| --- | --- |
| Drag, double-click, triple-click | Select text, a word or a row. Hold Shift when a program takes the mouse. |
| Ctrl+Shift+C / Ctrl+Shift+V | Copy the selection or paste from the clipboard |
| Middle-click | Paste the primary selection made by dragging |
| Ctrl+click | Open a visible HTTP or HTTPS link |
| Ctrl+Shift+N | Open another shell in the current shell's folder |
| Ctrl+Shift+Up / Down or Ctrl+Shift+Z / X | Jump to the previous / next marked prompt |
| Mod+U | Focus the last background window that rang the bell |
| Wheel or Shift+Page Up/Down | Scroll through history |
| Ctrl+Plus / Ctrl+Minus / Ctrl+0 | Enlarge, shrink or reset the font in this window |
| Ctrl+Shift+R or Ctrl+Shift+F | Search as you type, newest first. ASCII letters match either case. |
| Enter / Shift+Enter or Up / Down | Previous / next match, wrapping at either end |
| Ctrl+Shift+C while searching | Copy the highlighted match |
| Ctrl+U / Escape while searching | Clear the query / close search and return to the original view |

Prompt jumps use OSC 133 A. When starting the default shell, tw-term adds
a fish prompt event handler or sets Bash's `PROMPT_COMMAND` if unset.
For other shells, have the prompt print `printf '\033]133;A\007'` before
its first character.

A paste can include line breaks and can run commands in a shell that does
not ask for bracketed paste. See [what it handles](design.md#tw-term).

## 2. What comes with tw

Installed with it and working without setup. Each does nothing on a machine
without the hardware it is about.

| Part | What it does | Check after installing |
| --- | --- | --- |
| `tw-gpu` | keeps a laptop's NVIDIA GPU off until a program needs it | below |
| `tw-bluetooth` | keeps Bluetooth off until asked for | below |
| Thunderbolt rule | lets a dock in without boltd | below |
| `tw-power` | power-saver profile on battery, balanced on mains; plugged-in keyboards and mice asleep while the screen is off | `tw-power` says which profile is set |
| `tw-notify` | shows notifications, and runs only while one shows | `notify-send Hello there` |
| `tw-lock` | the lock screen: every screen covered, password checked through PAM and shown as an animal filling in | Mod+Alt+L, then type your password |
| `tw-shot`, `tw-shot-edit` | screenshots, saved in the pictures folder and copied, with an editor and scrolling through a whole page; `grim` and `slurp` are not needed any more (`sudo pacman -Rns grim slurp` removes them) but for a program that asks the desktop portal for a screenshot | Print, click a window, Enter, draw an arrow, Enter; or Shift+Print, click a window, paste it somewhere |
| `tw-clip` | a video of the screen, a window or a part of it, saved in the videos folder and copied; encoded on the graphics card when available, otherwise on the CPU | Mod+Print, wait, Mod+Print, and paste it into `tw-files`; `tw-clip -d screen` in a terminal says which encoder it used |
| `tw-agent` | what the assistant on this computer works in your windows with, and its add-on for Firefox; nothing runs without the assistant | after a restart of Firefox `about:addons` lists tw-agent |
| `tw-light` | the brightness and keyboard-light keys; `brightnessctl` is not needed any more (`sudo pacman -Rns brightnessctl` removes it, if nothing else wants it) | `tw-light screen` says how bright a laptop's screen is |
| Keyboard rule | lets a laptop's built-in USB keyboard sleep two seconds after the last key | nothing to do |
| Power key | a short press does nothing; hold it for five seconds, or type `systemctl poweroff`, to power off | a short press leaves everything running |

### The NVIDIA GPU: off until a program needs it

On a laptop with an Intel (or AMD) GPU and an NVIDIA one, tw draws with the
first. The NVIDIA GPU is switched off when you log in, unless a monitor is
plugged into one of its ports at that moment. Off means its driver is
unloaded and the GPU is taken off the PCI bus: it is powered down, the
memory the driver keeps (about 380 MB) is free, and nothing can switch it
back on by accident. Programs that only look at the GPU, such as `btop`,
`fastfetch` and `nvidia-smi`, see no NVIDIA GPU while it is off; without
that they would load the driver again every time they run.

A program gets the GPU in one of two ways:

- From the launcher, automatically, if its desktop entry asks for the
  discrete GPU with `PrefersNonDefaultGPU=true`. Steam and Blender ship
  that line. To give it to another program, copy its entry from
  `/usr/share/applications` to `~/.local/share/applications` and add the
  line.
- From a terminal or a script: `tw-gpu run <program>`. In Steam, a game's
  launch options can be `tw-gpu run %command%`, which keeps Steam itself on
  the first GPU.

The GPU is switched on before the program starts, which takes about two
seconds, and off when the program and everything it started have exited,
also if you close its terminal or press Ctrl-C. If something else still
has the GPU open at that point (`btop` watching it, for example), it goes
off as soon as that program has closed, if that is within ten minutes;
after that `tw-gpu` stops looking, and the next `tw-gpu off` or program
run with it switches the GPU off. NVIDIA's two daemons, `nvidia-powerd`
and `nvidia-persistenced`, do not count: they are stopped with the GPU,
and started again with it if they are enabled.

| Command | What it does |
| --- | --- |
| `tw-gpu run <program>` | runs a program on the NVIDIA GPU |
| `tw-gpu on` | switches it on and leaves it on until `tw-gpu off` |
| `tw-gpu off` | switches it off, or as soon as nothing uses it any more |
| `tw-gpu` | says whether it is on, and whether it is powered |

Check it on the machine, because no test can (`vkcube` is in
`vulkan-tools`):

```sh
tw-gpu run vkcube     # a spinning cube; close it
tw-gpu status         # a few seconds later: "off, powered down"
```

If the status says "off, but its slot is still powered", the GPU did not
power down once it was off the bus, and it uses more battery that way than
before. Run `tw-gpu on` to go back to how it was, and look into it. If
`tw-gpu on` ever fails, it says why or where to look
(`journalctl -b -u tw-gpu@on`); if it cannot bring the GPU back, a
reboot does.

Monitor ports wired to the first GPU work whenever you plug in. Ports wired
to the NVIDIA GPU (on many laptops, HDMI) only work if the monitor is
connected when you log in after a boot. If you have logged out and in
since, the GPU is still switched off and tw cannot see the monitor: run
`tw-gpu on`, then log out and in. `TW_ALL_GPUS=1 tw-session` uses every GPU
for the whole session, at the price of the second one's power and memory;
it also brings back a GPU switched off earlier in this boot.

### Bluetooth: off until you ask for it

From the first boot after installing, Bluetooth is off, and stays off until
you switch it on:

| Command | What it does |
| --- | --- |
| `tw-bluetooth on` | switches Bluetooth on, which takes about two seconds. Then `bluetoothctl` as ever; a device you paired before connects by itself when you turn it on |
| `tw-bluetooth off` | switches it off now, whatever is connected. Also the way to switch it off before the first reboot |
| `tw-bluetooth` | says which it is |

It also goes off by itself, ten minutes after the last device has
disconnected, or after `tw-bluetooth on` if nothing ever connected.

Off means the adapter's driver is not loaded. A file the install puts in
`/usr/local/lib/modprobe.d` keeps it from loading as the machine starts;
`tw-bluetooth on` loads it. Without the driver the kernel has no adapter,
so systemd, which otherwise starts `bluetoothd` whenever there is one, never
does, and `bluetooth.service` stays enabled as it is. What that frees:
`bluetoothd` (7 MB in `btop`) and the Bluetooth kernel modules.

Check it on the machine, because no test can (`bluez`, `bluez-utils`):

```sh
tw-bluetooth off
tw-bluetooth                  # Bluetooth: off
lsmod | grep -c bluetooth     # 0
tw-bluetooth on
bluetoothctl show | grep Powered    # Powered: yes
```

Three things to know.

- A mouse or keyboard that drops its connection to save its own battery,
  and comes back when touched, finds Bluetooth off if it was away for ten
  minutes. For one of those make the time longer (`OnActiveSec` in
  [data/tw-bluetooth-idle.timer](../data/tw-bluetooth-idle.timer)), or
  build with `-Dbluetooth=false`, which leaves Bluetooth as the
  distribution set it up.
- An adapter that is not on USB needs its driver named in
  [data/tw-bluetooth.conf](../data/tw-bluetooth.conf).
- If `tw-bluetooth on` ever fails, `journalctl -b -u tw-bluetooth@on` says
  why, and `sudo touch /run/tw-bluetooth && sudo modprobe btusb` does by
  hand what it does.

### Thunderbolt: a dock without a daemon

A Thunderbolt or USB4 port does not let a device's fast side in by itself:
a dock's network port and the disks on it, or an external GPU, stay off
until something approves the device. `boltd` (package `bolt`) is the
program for that. It is started at every boot, because the port itself
counts as a device, and stays (10 MB in `btop`, awake every eleven seconds)
for the day a dock is plugged in.

On a machine whose kernel shields its memory from such devices, `boltd`
approves every device without asking, and that needs no program. tw
installs the one udev rule the kernel's own guide gives for it. Whether
your machine is one of those:

```sh
cat /sys/bus/thunderbolt/devices/domain0/iommu_dma_protection   # 1: yes
```

If that reads 0, or you want to be asked before a device is let in, keep
`bolt` and build with `-Dthunderbolt=false`. If it reads 1, try the dock
without `boltd` before you remove it:

```sh
sudo systemctl mask --now bolt.service
```

Plug the dock in and try everything on it. Then one of:

```sh
sudo pacman -Rns bolt                    # it all works: boltd can go
sudo systemctl unmask bolt.service       # it does not: back to boltd, plug the dock in again
```

A device that is waiting can also be let in by hand, which shows whether
approval is what it lacks:
`grep . /sys/bus/thunderbolt/devices/*/authorized` (0 is waiting), then
`echo 1 | sudo tee /sys/bus/thunderbolt/devices/0-1/authorized` for that
device. A plain USB-C hub or dock, a charger and a monitor on USB-C are not
Thunderbolt devices: they never needed `boltd` and show nothing here.

### Power profiles, notifications

`tw-power` and `tw-notify` do the jobs of two daemons that would otherwise
stay for the session. With tw installed those can go:

```sh
sudo pacman -Rns power-profiles-daemon
sudo pacman -Rns <notification service>   # mako, dunst, fnott: whichever is installed
```

tw sets a profile only on a machine with a battery: as it starts, and as
the power cable goes in or out. `tw-power performance` (or `balanced`,
`saver`) sets one by hand, on any machine, until the cable next moves or
tw next starts.

As the screen goes off, `tw-power away` lets a USB keyboard or mouse that
is plugged in sleep, and `tw-power back` wakes it as the screen comes on.
While the screen is off, wake it with a key twice, or a click and a move:
some (a Corsair K70, a Logitech G502) lose the input that wakes them. An
install over an earlier tw needs its polkit rule, which lets the two run
without a password; nothing else is to be done.

`tw-notify`'s entry is in `/usr/local`, which D-Bus reads before `/usr`, so
it is the one used from the next login even while another service is still
installed. To check, after logging in again: `notify-send Hello there`
shows a box in the top right corner that goes after six seconds, and a
second later `pgrep -x tw-notify` prints nothing.

### The launcher

Mod+D (or Mod+Space) opens `tw-launch`: type part of a program's name,
Return starts it, Escape or the same key again closes it. It lists the
installed programs' desktop entries, the ones you start most first, and
nothing of it runs while it is closed. A launcher installed earlier can go:

```sh
sudo pacman -Rns fuzzel
```

Its look is in `apps/launch/config.h`.

### The file manager

`tw-files` (Mod+E, and "Files" in the launcher) is the file manager, laid out and
keyed as Thunar is. It needs nothing else: the trash is the freedesktop one,
as Thunar's and `gio trash`'s, so `gvfs` can stay out; thumbnails are kept in
`~/.cache/thumbnails` as Thunar's are, so the ones Thunar made are used, and
made by the programs in `/usr/share/thumbnailers` (`ffmpegthumbnailer`,
`glycin-thumbnailer` and the rest), so `tumbler` can stay out too, and
`tumblerd` (55 MB when it runs) with it; the icons are the icon theme GTK's
settings name (`breeze-dark` here). To make it what opens folders, and
Thunar can then go:

```sh
xdg-mime default tw-files.desktop inode/directory
sudo pacman -Rns thunar
```

Its look, keys and defaults (icon view at 250%, hidden files shown, sorted by
date) are in `apps/files/config.h`.

### The viewer

`tw-view` shows pictures, text and bytes: Space in `tw-files` shows the
selected file inside its window (arrows go through the folder, Escape or
Space closes, Enter opens a window of its own), and `tw-view file` is the
window on its own, with the other files of the folder one arrow key away. The
libraries it reads pictures, video and sound with are in part 1's build list;
WebP, GIF, HEIC, camera RAW and video are each a module of their own, in
`lib/tw/view/` under the prefix, loaded when such a file is opened.
SVG needs `librsvg` (`rsvg-convert`), and JPEG XL and the other formats ffmpeg reads (BMP, TIFF,
ICO...) need `ffmpeg`, both at run time. To make it open pictures and text
(it takes them from Firefox):

```sh
xdg-mime default tw-view.desktop image/png image/jpeg image/webp image/gif \
    image/avif image/heic image/jxl image/svg+xml image/bmp image/tiff
```

`meson install` also puts `tw-view.thumbnailer` in `thumbnailers/`, so that
`tw-files` (and Thunar, through tumbler) show a picture of a 3D model and the
first lines of source in the cache's thumbnails.

Its colours, sizes and the memory it may hold are in `apps/view/config.h`.

### Wi-Fi, Bluetooth, sound and the session: Mod+Escape

Mod+Escape opens `tw-control` (also "Control" in the launcher): the time,
then a row each for Wi-Fi, Bluetooth, volume, the sound output, the
microphone, brightness, the battery, the power mode,
the monitors, and the session. Up and Down pick a row, Left and Right
change it, Return opens or does it; Escape, or Mod+Escape again, closes it.
Return on Wi-Fi lists the networks in range (Return connects, and asks for
the password on the last line if iwd has none); Return on Bluetooth
switches it on, or lists the devices (Return pairs and connects).
Logging out, restarting and powering off ask for Return twice.

### The mouse: a G502's own buttons

With Mod held, the wheel, the thumb buttons and the middle and right
buttons drive the strip; `src/config.h` has them all. That
needs no setup. A Logitech G502 HERO's sniper button (G6) and the button
behind its wheel (G9) do too, but only once the mouse has been told to send
them to the computer: out of the box it handles them itself (G6 slows the
pointer while held, G9 switches its profile). tw takes G6, held, as Mod
for the mouse, and G9 opens the launcher. It is one setting, saved in the
mouse's own memory, so it holds on every machine and every system the
mouse is plugged into. G7 and G8 keep changing the pointer speed (DPI).

`libratbag` writes it, and is needed only for this. No `sudo`: `ratbagctl`
asks its service, which D-Bus starts.

```sh
sudo pacman -S libratbag
ratbagctl G502 info
```

Mind the profiles. A G502 HERO that was never set up with Logitech's own
program has nothing in its memory: `info` lists its five profiles as
`(disabled)` and runs on a default built into it. Saving anything saves the
whole active profile, its pointer speeds and lights included, and on the
owner's mouse that put one speed in it (6400, the four others at 100 and
switched off): the pointer went slow and G7 and G8 had nothing to step
through. So set the speeds and the lights in the same go, and the buttons
last, which saves it all at once (`--nocommit` holds each change until a
command without it). The speeds are the mouse's own out of the box, 1600
to start; `r` keeps the lines short:

```sh
p=$(ratbagctl G502 profile active get)
r() { ratbagctl --nocommit G502 profile "$p" "$@"; }
i=0; for dpi in 400 800 1600 2400 3200; do
	r resolution $i enabled set; r resolution $i dpi set $dpi; i=$((i + 1))
done
r resolution default set 2
r resolution active set 2
r led 0 set mode off   # the lights: off, or `set mode on` and `set color RRGGBB`
r led 1 set mode off
ratbagctl G502 profile "$p" enable
ratbagctl G502 info | grep Button
```

The list says `'resolution-alternate'` for G6 and `'profile-cycle-up'` for
G9, at numbers 5 and 8 on the owner's mouse; G7 and G8 are
`'resolution-down'` and `'resolution-up'`, which stay. Give G6 and G9 the
buttons 6 and 7, the second command saving everything:

```sh
r button 5 action set button 6
ratbagctl G502 profile "$p" button 8 action set button 7
ratbagctl G502 info   # the speeds, the lights and the buttons, nothing "(dirty)"
```

Check it under tw: hold G6 and turn the wheel, and the focus moves along
the strip; G9 opens the launcher; G7 and G8 change the speed. Then
libratbag can go:

```sh
sudo systemctl stop ratbagd
sudo pacman -Rns libratbag
```

To undo the buttons, the same two commands with `special
resolution-alternate` and `special profile-cycle-up` in place of `button 6`
and `button 7`. Another
mouse's extra buttons are bound in `src/config.h` the same way, by the
button number its tool gives them (button N arrives as `BTN_MOUSE + N - 1`).

### Setting the screens

"Monitors" in the launcher opens `tw-monitors`: the screens as they are
placed, and rows for the picked one's on or off, resolution and refresh
rate, scale and place. Up and Down pick a row, Left and Right change it,
Tab picks the next screen; Return applies, and Return again keeps it.
Anything not kept goes back by itself after 10 seconds, so a mode a
monitor cannot show fixes itself. What you keep is put back each time the
same monitors are plugged in together (the laptop alone, at the desk), from
`~/.config/tw-monitors`. `src/machines.h` still decides for monitors you
have never set this way.

### HDR on a monitor

Mod+Shift+H turns HDR on for the monitor that has the focus, and off again; a
notification says which, or that the screen has none. The screen may go black
for a second or two as the monitor changes over. **If it stays black, press
Mod+Shift+H again**: the keys work without a picture. If that does not bring
it back, Mod+Shift+E ends the session, and Ctrl+Alt+F3 is a text console. HDR
is never on at the next login unless a rule says so, so logging in again is
always a way out.

- The monitor's own menu may have to allow HDR on that input.
- Start a program after turning HDR on: only then does it find that it can
  draw in HDR. One already running goes on in ordinary colours.
- Films: `mpv --vo=gpu-next --target-colorspace-hint=yes film.mkv`.
- Windows games: Proton with its Wayland driver, `PROTON_ENABLE_WAYLAND=1
  PROTON_ENABLE_HDR=1 %command%` (Proton-GE or CachyOS's; not tried yet). A
  game that runs through X11 has no HDR.
- White too bright or too dim: `hdr_sdr_white` in `src/config.h`, in cd/m2.
- To have it from the login on, `true` in the `hdr` column of the monitor's
  line in `src/machines.h`, once it is known to work by the keys.
- Turn it off when it is not needed: the graphics card and memory do more
  with it on ([design.md](design.md#hdr)).

### Sharing a window (OBS, browsers)

Programs that record or share the screen ask xdg-desktop-portal-wlr, which
asks you what to share. tw installs `/etc/xdg/xdg-desktop-portal-wlr/tw`,
which has it ask through `tw-launch`: the screens and the windows, in the
same box as the launcher. It counts from the next login (the portal reads
it as it starts). A file of the same name in
`~/.config/xdg-desktop-portal-wlr/` comes first; delete one made for an
earlier tw.

In OBS the source is "Screen Capture (PipeWire)". A shared window is
recorded even while it is scrolled out of sight, at scale 1: on a screen
at 1.25 it comes out with 80% of the pixels it shows there, which sharing
the whole screen avoids.

### The screen back on when Claude Code is done

The screen goes off 5 minutes after the last input, and a notification
turns it back on. Claude Code can send one when it finishes and when it
needs an answer, through two hooks in `~/.claude/settings.json` (merged
into what is there; `/hooks` in Claude Code shows them):

```json
"hooks": {
  "Stop": [{"hooks": [{"type": "command", "command": "grep -qsx On /sys/class/drm/card*-*/dpms || notify-send -a 'Claude Code' 'Claude Code' 'Done, waiting for you' 2>/dev/null || true"}]}],
  "Notification": [{"hooks": [{"type": "command", "command": "grep -qsx On /sys/class/drm/card*-*/dpms || notify-send -a 'Claude Code' 'Claude Code' 'Needs your input' 2>/dev/null || true"}]}]
}
```

Each sends a notification only while every screen is off (no connector's
`dpms` reads `On`), so a reply watched as it comes needs none.

With the screen on, Mod+U goes to the terminal that rang its bell last,
whichever workspace it is on. To have Claude Code ring the bell, set this
in the same file.

```json
"preferredNotifChannel": "terminal_bell"
```

## 3. Sleep

The laptops have none. tw never suspends them, not after a time without
input and not on a low battery, and the logind drop-in tw installs
(`tw.conf` in `/usr/local/lib/systemd/logind.conf.d`) has closing the lid,
the suspend and hibernate keys and being idle do nothing. Sleep did not
come back dependably on either laptop ([g533zw.md](g533zw.md#sleep),
[g615lm.md](g615lm.md#sleep)), and work left running has to go on with
nobody there. The screen still goes off after five minutes and the session
locks after fifteen; closing the lid with no monitor plugged in locks it at
once. On battery the laptop runs until it is empty: the warning at 10% is
all there is, so plug in when it shows.

The desktop sleeps after ten minutes with nobody there
([desktop.md](desktop.md#sleep)): `sleep_after_seconds` in its entry in
`src/machines.h`. A program that works holds that off with
`systemd-inhibit --what=idle <command>`, and `systemd-inhibit --list` shows
who does; a busy processor and sound that plays hold it off as well. For a
download or another job that does little on the machine itself, use the
command. Give a machine a time only after `systemctl suspend` typed by hand
has been seen to wake.

The drop-in takes effect at `meson install`, which has logind read it
again. `systemctl suspend` typed by hand still suspends; to take that away
too, on a laptop:

```sh
sudo systemctl mask sleep.target suspend.target hibernate.target hybrid-sleep.target suspend-then-hibernate.target
```

Claude Code holds nothing off by itself on Linux. On a machine that sleeps,
hooks in `~/.claude/settings.json` hold an inhibitor for `idle` from a prompt
to the end of the answer.

## 4. After a system update, and when something is wrong

**Updating the system.** `sudo pacman -Syu`, as ever. Before pacman changes
anything, tw's hook (`/etc/pacman.d/hooks/20-tw-gate.hook`) tries the new
packages on tw: it lays them over a copy of the system, builds tw against
them there and runs its tests. It does so for any transaction that touches
something tw loads or is built with, which on a system update is nearly
always, and takes a few minutes at most (about a minute and a half on the G615LM); the log says what took the time.

| It says | What happened |
| --- | --- |
| "tw stands up to it" | pacman goes on, and the tw built against the new packages is installed after them. Log out and in when it suits you |
| "so pacman is stopped here" | the new packages would break tw, or leave its lock screen unable to check your password. Nothing on the system has changed; what failed is in `/var/log/tw-gate.log` |
| "could not install", after the packages are in | a file of the new tw could not be written (a full disk). The old one is in its place; once mended, `sudo /usr/local/libexec/tw-gate post` |
| "these tests failed once and then passed", "fail on the system as it is too" | the upgrade went ahead; a test of tw's wants mending |

When pacman is stopped, the whole upgrade waits until tw is mended. To go
ahead all the same, for that one transaction:

```sh
sudo /usr/local/libexec/tw-gate allow
sudo pacman -Syu
```

Once tw's source has been changed to go with the new packages, give the hook
the new source (installing it the usual way may not work yet, with the old
libraries still in place), and upgrade again:

```sh
sudo /usr/local/libexec/tw-gate source ~/dev/tw
sudo pacman -Syu
```

It builds from a copy of the source that `meson install` leaves in
`/var/lib/tw/source`, which only root can write, with the options of the
build it was installed from: what you are half way through in your own tree
is not what an upgrade is tried with. It needs `meson`, `ninja`, `gcc` and
`python` from pacman (not `uvx meson`), and removing one of them, or a
library tw loads, is refused as well.

**What this cannot try:** a new kernel, and a new NVIDIA driver, which draws
only once the machine has booted with its module. Mesa and the other
libraries under the screen are tried on the graphics card that is there.
If an update leaves the machine unwell, boot `linux-cachyos-lts`, or from a
text console install the old packages from `/var/cache/pacman/pkg`.

**You are also told when something did break**, as after an upgrade you let
through. Another hook runs `tw-check` after packages are upgraded or removed,
`tw-session` runs it at login, and you can run it whenever you like: it says
nothing when all is well, and otherwise names each of tw's programs and
format modules that cannot find a library, with the library, and any module
the lock screen's password check names that is missing or cannot load. If
`tw-lock` or its password check is among them, do not lock the session, or leave it long enough to lock by
itself, before tw is built again. A format module (`view-raw.so` and the
like) costs that one format in `tw-view`, which says "This format needs tw
rebuilt"; the rest works meanwhile.

The two libraries under tw that change their names with every release,
wlroots and libdisplay-info, are built into tw, as are md4c under
`tw-view` and libvterm under `tw-term`. A CachyOS that moves to a new wlroots changes nothing for tw: it
never uses the system's.

To build tw again from clean, in its source directory (from a text console if
tw itself no longer starts):

```sh
meson setup --wipe build-release
meson compile -C build-release
sudo meson install -C build-release --no-rebuild --skip-subprojects
```

`--wipe` keeps the build's options and needs no network once the four
sources are in `subprojects/`. The first build with `tw-term` fetches
libvterm. Its wrap pins a release archive by SHA-256. When changing that
pin update the directory in `data/tw-gate` and `tests/upgrade.sh`, the Meson
file and `tw.patch` in `subprojects/packagefiles/libvterm/` and the copy of its licence in
`data/libvterm.LICENSE` too.

If an older build already extracted libvterm and a rebuild reports missing
`putlines`, `putcodes` or `saved_pending` fields, run `meson subprojects update --reset libvterm`
from the repository root and rebuild. Meson applies the patch at extraction.

**Moving wlroots, libdisplay-info or md4c to a new version.** Each is pinned to
one commit in its `subprojects/*.wrap`, with the release's tag in the
comment above. A new wlroots release changes its API, so moving that pin
is a change of its own, with tw's code changed to match. To move one, find
the commit the release's tag names, put it in the wrap file as `revision`
along with the tag in the comment, and fetch it. For wlroots, also copy the
minimum versions its `meson.build` asks of the system libraries into the
list at the top of tw's `meson.build`:

```sh
git ls-remote https://gitlab.freedesktop.org/wlroots/wlroots.git 'refs/tags/<tag>^{}'
meson subprojects update --reset wlroots        # or delete subprojects/wlroots
meson setup --wipe build-release
```

`--reset` throws away anything changed by hand in that checkout and puts
back the wrap's patches, if it has any. Until a checkout matches its wrap
file, `meson setup` warns that the subproject "may be out of date"; the
same command silences it.

**Something else is wrong.**

| Symptom | Look at |
| --- | --- |
| tw exits or will not start | run `tw-session` from a text console: what it prints stays on screen. `tw -d` logs everything |
| building says "subprojects/wlroots lacks tw's patches" | the copy of wlroots there was fetched before tw patched it, or patched it again: `meson subprojects update --reset wlroots` in tw's directory, then build again |
| building says "this build directory builds wlroots without Vulkan" | it was set up before tw had HDR and keeps its old options: run the command it names, then build again |
| a key does nothing | its program is not installed (the table in part 1); `tw -d` logs "not installed" |
| the session is locked and no lock screen comes | any key starts the locker again. If none comes, `tw-lock` is failing: what it says is on the console tw was started from. To get back in, go to another console (Ctrl+Alt+F3), log in and run `XDG_RUNTIME_DIR="/run/user/$(id -u)" WAYLAND_DISPLAY=wayland-1 tw-lock` (the socket tw logged at start, `ls $XDG_RUNTIME_DIR`), then go back and type your password: any working locker can take over a lock that has none |
| pacman is stopped at "Seeing that tw stands up to this" | `/var/log/tw-gate.log`; see above |
| after a system update, one of tw's programs does not start, or `tw-view` says "This format needs tw rebuilt" | `tw-check` names the program or module and the library it misses; build tw again as above |
| the lock screen says "Cannot authenticate" | PAM refused for a reason other than a wrong password; the modules' messages are on the console tw was started from and in the journal. The stack is `/etc/pam.d/login`, as for a console login |
| Xwayland keeps running | [Keep the shell from starting Xwayland](system.md#keep-the-shell-from-starting-xwayland) |
| the NVIDIA GPU will not go off | `tw-gpu`, then `journalctl -b -u tw-gpu@off` names who has it open |
| `tw-gpu` says the running kernel's modules are gone, or `tw-bluetooth` that its driver "is not on the disk" | a kernel update removed the running kernel's modules; reboot. Until then the GPU or Bluetooth is left as it is rather than switched off for good |
| `tw-gpu` says no NVIDIA driver is installed | the machine has an NVIDIA GPU but no NVIDIA driver for the running kernel. Install one, or leave it: `tw-gpu off` still takes the GPU off the bus, and `tw-gpu run` runs programs on the first GPU |
| a program does not stay signed in | `secret-tool lookup` as in [the keyring step](system.md#the-keyring-oo7); `journalctl --user -u oo7-daemon` |
| where the memory goes | [g533zw.md](g533zw.md#memory) on how to read `/proc/meminfo` and `btop` |
