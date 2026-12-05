# The reliability push: what is left

A working checklist, from the audit of 2026-12-05. It is temporary: a line is
ticked as its fix lands with a test, and the file is deleted when none is
left. Paths are as they were at commit 275e844. "Read" means the code was
read again after the audit reported it; the rest is the audit's reading and
needs a failing test before it is believed. One that cannot be reproduced is
struck out with the reason.

Order: the safety net, data loss and crashes, update-proofing, shared app
foundations, tw-files, tw-view, lock and notify, control, launch and
monitors, then keeping it that way. A batch is done when its CI run is green.

## 1. The safety net

- [x] md4c is built in, pinned; tw-view did not compile without it
- [x] CI: `tests/gpu.sh`, "the accessibility bus would not start": the
      container had no `/run/systemd`, and `systemd-analyze` failed before
      reading the condition
- [x] `tests/edit.sh`: not the editor. The test clicked while the window
      was still sliding in; it failed about half its runs under load
- [x] Codecs are meson features, on by default
- [x] CI builds with every codec and with none, with warnings as errors, a
      release build too, daily, and opens an issue when it fails
- [x] `tests/gpu.sh` failed once in a loaded run (load about 50): it gave
      programs set times to run beside each other; they wait on files now
- [x] `tests/edit.sh` timed out once in a release run. Reproduced by running
      the whole suite several times at once: waits of 5 s were too short for
      a save syncing to a busy disk (and once for tw-lock starting); 20 s

## 2. Data loss, crashes, safety

- [x] tw-files: moving with Skip or Skip All deletes the skipped files
      (`ops.c`, `copy_into`, `step_move`) (read)
- [x] tw-files: a job queued behind a running one segfaults (`ops.c:857-918`)
      (read)
- [x] tw-files: a click on one of several selected files keeps all selected;
      Delete then trashes all (`files.c:1469`) (read)
- [x] tw-files: Quick Look can delete or select the wrong file after a reload
      (`quick.c:92-254`)
- [x] tw-files: a reload of the trash selects every item of the same name;
      Delete purges them (`view.c:178-219`, `fs.c:138`)
- [x] tw-files: replacing a folder with a same-named file inside it removes
      the source; "into itself" compares strings only (`ops.c:348-420`)
- [x] tw-lock: spins and cannot unlock if the PAM child dies without an
      answer (`lock.c:968`) (read)
- [x] tw-control: power off and restart without a real confirmation: Return
      held down, or a click or the wheel leaves the question armed
      (`control.c:1647-1790`) (read)
- [x] tw-monitors: a screen that is off cannot be turned on: a disabled head
      has scale 0, a protocol error (`monitors.c:353`) (read)
- [x] Applying with the lid closed keeps the laptop's screen as "off"
      (`output.c:807-866`, `monitors.c:344`)
- [x] tw-monitors: "Keep this?" stops reverting on a hotplug, and does not
      revert a configuration applied in part (`monitors.c:866-931`). No test
      can cause either; fixed by reading
- [x] tw-lock: the right password may kill it if `locked` never arrived
      (`lock.c:452`, `src/lock.c:80`)

## 3. Update-proofing

- [x] mpv, libraw, libheif, libwebp and giflib are modules tw-view loads when
      a file needs one
- [x] A pacman hook and tw-session say which of tw's programs lost a library
- [x] docs/setup.md names every package, installed explicitly
- [x] `wpctl` and `brightnessctl` output is parsed by tested functions, and a
      row that cannot be read says so

## 4. Shared app foundations

- [x] `apps/common/seat.c` and `keys.c`: keyboard, repeat, pointer, scroll
      for box, win, lock and notify. Fixes: a touchpad scrolls far too fast;
      repeats replayed freeze the box; Shift or Ctrl pressed stops a repeat;
      Caps Lock breaks Ctrl shortcuts; no dead or compose keys
- [x] `apps/common/surface.c`: globals, buffers, scale, closing after
      dispatch; fixes the leaks in tw-notify and tw-lock when a screen goes
- [x] `apps/common/proc.c`: finding and starting programs, commands run
      without blocking and with a timeout
- [x] `apps/common/file.c`: atomic replace that follows links, `make_path`,
      `remove_tree`; one `say()`
- [x] A trash with a folder in it that may not be written to could not be
      emptied
- [x] tw-notify uses `common/dbus.c` (with `abstract=`); a full table of
      pending replies drops none; a dropped bus is unwatched (it made
      tw-control spin); a handler sending as the bus went read freed memory

## 5. tw-files

Refactors:

- [x] Entries keep an identity: a reload is a merge that keeps selection,
      cursor, anchor, rename, rubber band, thumbnails and Quick Look's list
- [x] A job keeps its own title and origin however many wait (the pipes stay
      one set: one runs at a time)
- [x] Trash, `statvfs` and bookmarks are probed beside the window; a
      selected folder is counted once, not at every redraw
- [ ] The view is passed, not a global

Bugs:

- [x] A reload breaks renaming in place: the field goes, keys still reach it
- [x] Every folder entered is read twice (`IN_IGNORED`, `files.c:139`)
- [x] The cursor is lost after a delete
- [x] Queued jobs are invisible, and take the running one's title and origin
- [x] Closing the window cancels a copy without asking
- [x] Freezes: dead mounts, `statvfs` on every redraw, copying thousands of
      names, bookmarks at startup
- [ ] Still waits on a drive that does not answer: opening the trash itself,
      and going into a folder of that drive (reading a folder is on the main
      loop)
- [x] No Ctrl+C, X, V, word motion or click to place the caret in any field
      of tw-files; the viewer's find bar has the keys
- [x] No click to place the caret in the viewer's find bar (batch 6)
- [x] The clipboard: a receiver that stops reading blocks or kills tw-files;
      paste blocks and truncates silently (a paste is still waited for, three
      seconds at most)
- [x] Rubber band: over-reads after a reload
- [x] Rubber band: loses what scrolls away, no scrolling at the edge
      (`files.c:1428`, `view.c:482`)
- [x] Back or Forward to a deleted folder sticks; a reload climbs only one
      parent
- [x] Up from a followed link goes to the target's parent
- [x] The wheel jumps in the compact view and does nothing in Open With;
      sideways scrolling is ignored (in `tw-files`; `tw-view` takes it in
      batch 6 if it wants it)
- [x] Thumbnails stop after leaving a big folder: the queue of 256 fills and
      what was waiting is not given up
- [x] A file that will not open says nothing (where no program is listed for
      it, or `xdg-open` is missing; one listed that then fails stays silent,
      since `xdg-open` runs for as long as what it opens)
- [x] Defaults are read only from the user's `mimeapps.list`, not the
      system's or a parent type's
- [x] A very long name cannot be copied, nor trashed
- [x] A move across filesystems deletes the source without a sync
- [x] Saving over a linked `mimeapps.list` or bookmarks file replaces the
      link (`apps.c:372`, `bookmarks.c:92`)
- [x] A conflict question cannot be answered by keyboard under Quick Look, and
      a second question replaces the first

## 6. tw-view

- [x] Split `text.c`: viewer and hex dump, search, editor, Markdown
- [x] A `.ts` source file opens as a video
- [x] Flipping through large pictures shows errors
- [x] A video's seek drag sticks if let go above the bar
- [x] A FIFO hangs the viewer
- [x] A file removed and made again never comes back
- [x] A picture that cannot be deleted says nothing
- [x] Closing the window with changes should ask
- [x] Searching or going to the end of a huge file blocks (`text.c:1191`)
- [x] Window states are ignored: fullscreen gets out of step
- [x] In a folder of two, reading ahead can free the picture shown (no
      visible failure could be made of it: the same place was taken again at
      once. It no longer looks)
- [x] Any `mkstemp` failure makes a save write over the file in place
      (`text.c:2342`)

## 7. Lock and notify

- [x] Keys typed while PAM checks are lost, and a hung check cannot be given
      up (`lock.c:687`)
- [x] A notification does not wake the screen while another is up
      (`layer.c:181`). Seen by its list growing; with `max_shown` up and one
      of the same height replacing the oldest, it does not

## 8. Control, launch, monitors

- [x] The wheel over the Wi-Fi or Bluetooth row switches the radio off, and
      never scrolls a list (`control.c:1780`)
- [x] Lists re-sort under the cursor (`control.c:600`, `853`)
- [x] "Connecting to…" is erased at once (`control.c:748`, `1708`)
- [x] Bluetooth discovery does not start again (`control.c:910`)
- [x] Volume and light changed by the media keys are not shown
- [x] Found by the new test: a typed Wi-Fi password never reached iwd (the
      answer to it was dropped since batch 4's shared D-Bus connection)
- [x] A long `wpctl status` loses the Output row (`control.c:95`)
- [x] tw-launch loses the use counts after an id with a space
      (`launch.c:328`) (read)
- [x] Two identical monitors with no serial share a saved entry
      (`monitors.c:90`). Unit tested: no headless screen has a make
- [x] tw-monitors divides by zero if every screen goes while it is open
      (`monitors.c:615`). Fixed by reading: no test can take a screen away

## 9. Keeping it that way

- [x] Fuzz targets for exif, mesh, dxf, markdown, bus, mime and desktop
      entries. Found and fixed: a PLY saying vertices twice leaked; a PLY
      element with no properties, and a glTF node that is its own child,
      loaded for ever; numbers in a PLY or glTF converted out of range; a
      glTF with no scene showed children twice; `qsort(NULL)` with no
      desktop entries
- [x] A pass of `gcc -fanalyzer` and `scan-build`. Fixed: a defaults list
      that could not be read was replaced by one line; bookmarks leaked a
      "file:" line with no path; `qsort(NULL)` in a launcher with nothing to
      offer; and, only when memory runs out, a use after free taking the
      clipboard's types, a CMYK JPEG that never finished and null step
      lists in tw-files
- [ ] Test sleeps become waits for a log line (edit, idle, overview first)
- [x] Compositor tests that failed now and then under load. `outputs`: a
      real bug, a column gliding into view was drawn on the monitor beside
      its own on every frame (`window_place()`). `pointer`: the mouse moved
      while columns still glided or were uncovered; the test waits now
- [ ] A column still being uncovered (75 ms) takes the pointer only over the
      part shown: a game confining the pointer as it opens can lose it for
      that long if the mouse moves past it
- [x] The test client leaks a 96-byte proxy in several modes: objects it held
      only on main's stack, which LeakSanitizer reports or not by chance
- [ ] design.md, testing.md and CLAUDE.md brought up to date; this file
      deleted
