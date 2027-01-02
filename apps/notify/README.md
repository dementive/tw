# tw-notify

Notifications, shown in the top right corner.

![Two notifications, the urgent one with a red border](screenshot.png)

Each one has a title and up to four lines of text. There are no icons, buttons
or sounds.

Click a notification to close it. A left click also tells the program that sent
it, which can then bring its window forward. Notifications disappear after 6
seconds unless the program asks for a different time. Urgent ones have a red
border and stay until you click them.

D-Bus starts tw-notify when a program sends a notification, and it exits one
second after the last one closes. To try it:

```sh
notify-send 'Hello' 'This is a notification.'
```

- Settings: [config.h](config.h) (size, font, colors, timeout)
- How it works: [design.md](../../docs/design.md#notifications-tw-notify)
