# tw-view

The file viewer. Press Space on a file in [tw-files](../files/), or run
`tw-view <file>`.

![The viewer showing a 3D model of a knot](screenshot.png)

| Type | Formats |
| --- | --- |
| Text | Source code with highlighting, Markdown as a formatted page, a hex dump for binary files |
| Images | PNG, JPEG, WebP, GIF, AVIF, HEIC, JPEG XL, SVG, camera RAW, and others through ffmpeg |
| Video and audio | Anything mpv plays |
| 3D models | STL, OBJ, PLY, glTF |
| Drawings | DXF |

Left and Right go to the previous and next file in the folder, `i` shows
details about the file, and Escape closes it. The other keys depend on the type:

- **Text:** `/` searches, `e` edits, `E` opens it in a terminal editor, `w`
  toggles line wrapping. In Markdown, `s` switches between the page and its source.
- **Images:** `+` and `-` zoom, `0` fits to the window, `1` shows actual size,
  `r` rotates, Delete moves the file to the trash.
- **Video:** `p` pauses, `,` and `.` skip 5 seconds, Up and Down change the
  volume, `f` is fullscreen.
- **3D models:** drag to turn, `1` to `7` pick a fixed view, `w` shows the
  wireframe.

JPEG, WebP, GIF, HEIF, RAW and video support are build options, enabled by
default; see
[meson.options](../../meson.options).

- Settings: [config.h](config.h) (fonts, colors, memory limits, external editor)
- How it works: [design.md](../../docs/design.md#the-viewer-tw-view)
