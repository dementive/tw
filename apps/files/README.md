# tw-files

The file manager. Mod+E opens it.

![The file manager showing a folder as icons, with thumbnails of text files](screenshot.png)

The layout and keys follow Thunar. It has tabs, icon and list views,
thumbnails, trash, undo, file search and pinned folders. There is no background
service.

| Key | Action |
| --- | --- |
| Space | Preview the selected file with [tw-view](../view/) |
| Ctrl+L | Type a path; folders are suggested as you type |
| Ctrl+S | Search for files below this folder |
| Ctrl+D | Pin or unpin this folder in the side pane |
| Ctrl+1, 2, 3 | Icons, detailed list, compact list |
| Ctrl+H | Show or hide hidden files |
| Ctrl+Z | Undo the last file operation |
| Alt+T | Open a terminal here |

It can also act as a file picker for other programs: `tw-files --pick-files`
and `tw-files --pick-folder` print the chosen paths, each ending in a NUL byte.

To open folders with it by default:

```sh
xdg-mime default tw-files.desktop inode/directory
```

- Settings: [config.h](config.h) (all keys, default view, sorting, custom menu actions, colors)
- How it works: [design.md](../../docs/design.md#the-file-manager-tw-files)
