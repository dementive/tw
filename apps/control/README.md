# tw-control

The control box. Mod+Escape opens and closes it.

![The control box, with rows for windows, Wi-Fi, Bluetooth, volume, brightness, battery, power mode and session](screenshot.png)

It does the job of a status bar and its menus, but only runs while it is open.

Up and Down pick a row, and Left and Right change its value. Enter opens the
row:

- **Windows:** every open window by workspace; Enter goes to one.
- **Wi-Fi:** networks in range; Enter connects and asks for a password if needed.
- **Bluetooth:** devices; Enter pairs or connects.
- **Session:** lock, log out, restart or power off. All but lock ask for Enter
  a second time.

Rows for hardware you don't have are left out.

Wi-Fi needs iwd, Bluetooth needs BlueZ, and sound needs WirePlumber (`wpctl`).
NetworkManager is not supported.

- Settings: [config.h](config.h) (size, colors, clock format, commands)
- How it works: [design.md](../../docs/design.md#what-a-bar-would-show-tw-control)
