# tw-shot

Screenshots. Quick captures are saved as PNGs in your pictures folder and
copied to the clipboard. In the editor you can save and copy separately, or
choose another format.

![The screenshot editor, with an arrow and a box drawn on a screenshot](screenshot.png)

| Key | Command | Captures |
| --- | --- | --- |
| Print | `tw-shot pick` | An area or window you select and can adjust first |
| Shift+Print | `tw-shot region` | An area or window, as soon as you select it |
| Ctrl+Print | `tw-shot window` | The focused window |
| Ctrl+Shift+Print | `tw-shot screen` | The focused monitor |

After Print, the screen freezes while you choose. Then Enter opens the editor,
Space saves, and S scrolls through the window to capture the whole page.
`tw-shot scroll` does the same for the focused window.

The editor has arrows, lines, boxes, ellipses, a pen, a highlighter, text,
numbered markers, blur and crop. It can save as PNG, JPEG or PDF. To open an
existing image in it, run `tw-shot edit <file.png>`.

The editor is a separate program, `tw-shot-edit`, so that the quick captures
start faster.

- Settings: [config.h](config.h) (file name, compression, editor colors)
- How it works: [design.md](../../docs/design.md#pictures-of-the-screen-tw-shot)
