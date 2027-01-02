# tw-lock

The lock screen. Mod+Alt+L locks the session. tw also locks it after 15 minutes
without input, and when a laptop's lid closes with no monitor connected.

![The lock screen: an animal made of dots, partly filled in](screenshot.png)

Type your password and press Enter. There is no text field. Instead, an animal
made of dots fills in as you type. If the password is wrong, a different, empty
animal appears.

The animal is full at the length of your last correct password. That length
is stored in `~/.local/state/tw-lock`, readable only by you. Anyone watching the
screen can tell roughly how long your password is.

Passwords are checked through PAM, using the same rules as a console login. If
tw-lock crashes, the session stays locked.

- Settings: [config.h](config.h) (size, colors, PAM service)
- How it works: [design.md](../../docs/design.md#the-lock-screen-tw-lock)
