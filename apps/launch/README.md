# tw-launch

The launcher. Mod+D or Mod+Space opens it.

![The launcher: a search box with "i" typed and a list of matching programs](screenshot.png)

Type part of a program's name and press Enter to start it. Up, Down and Tab
move through the list, and Escape closes it. The mouse works too. Programs you
start often are listed first.

It lists the desktop entries installed on the system. A program whose entry
asks for the discrete GPU is started with `tw-gpu run`.

It can also be used from scripts like dmenu. It reads lines from stdin and
prints the one you pick:

```sh
printf 'one\ntwo\n' | tw-launch --dmenu -p 'Pick: '
```

The screen-sharing dialog uses this to ask which monitor or window to share.

- Settings: [config.h](config.h) (size, font, colors, terminal)
- How it works: [design.md](../../docs/design.md#the-launcher-tw-launch)
