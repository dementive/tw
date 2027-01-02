# tw-clip

Screen recording. Each recording is saved as an MP4 in your videos folder and
copied to the clipboard.

| Key | Command | Records |
| --- | --- | --- |
| Mod+Print | `tw-clip screen` | The focused monitor |
| Mod+Ctrl+Print | `tw-clip window` | The focused window, even when it is off screen |
| Mod+Shift+Print | `tw-clip region` | An area or window you select |

Press any of these again to stop. A red dot flashes when recording starts, and
the keyboard's Scroll Lock light stays on until it ends.

It records up to 60 frames per second, with the sound your speakers play. The
microphone is off by default. Video is encoded as H.264 on the GPU, or on the
CPU if the GPU can't do it.

GPU encoding has been tried on an NVIDIA RTX 4090 but not yet on Intel
graphics.

- Settings: [config.h](config.h) (frame rate, quality, sound, microphone, indicators)
- How it works: [design.md](../../docs/design.md#videos-of-the-screen-tw-clip)
