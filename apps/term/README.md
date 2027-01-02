# tw-term

The terminal. Mod+T opens a shell; Mod+Shift+T opens one in the
scratchpad. Each window runs its own shell and there is no terminal server.

![tw-term showing a directory listing](screenshot.png)

Run `tw-term -e command` to start a command, or use
`--working-directory DIR` to choose its starting folder. `-a NAME` sets
the Wayland app ID.

Select text by dragging; Ctrl+Shift+C copies it, Ctrl+Shift+V pastes, and
Ctrl+Shift+F searches scrollback. Ctrl+click opens an HTTP or HTTPS link.
Ctrl+Shift+N opens another shell in the current shell's folder.

- Keys and shell integration: [setup.md](../../docs/setup.md#tw-term)
- Settings: [config.h](config.h)
- How it works and limitations: [design.md](../../docs/design.md#tw-term)
