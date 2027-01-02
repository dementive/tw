# tw-light

Sets the screen and keyboard brightness. tw runs it for the brightness keys.

```sh
tw-light screen            # print the current level
tw-light screen 5%+        # brighter by 5%
tw-light screen 40%        # set to 40%
tw-light keyboard 1-       # keyboard light down one step
```

Add `--print` to a change to print the new level. It sets the level through
logind, so it needs no root access or udev rules.

It works with laptop screens and keyboards. External monitors are not supported.

- How it works: [design.md](../../docs/design.md#the-screens-and-the-keyboards-light-tw-light)
