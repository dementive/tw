# Native window observation

With the current compositor and tw-agent, `inspect` takes a `view` and a
`kind` of `surface` or `changes`. It reports logical width and height, the
capture scale, visibility, focus, popup count and the enclosing popup box.
`geometry` reports the window's offset within its root surface and the root
surface's full size, including client-drawn margins. The drawing counters and
layout and visual revisions are specific to a window and its observation
lease. They start on the first observation of that lease. `quietMs` measures
the time since the last meaningful drawing or layout change. Repeated small
damage, such as a caret blink, still counts under `damage`.
Moving or restacking a subsurface changes the layout revision even when its
buffer stays the same.

`changes` compares the current observation to the one saved with the view.
It reports changes in layout, drawing, popups, visibility and focus, with
counts for commits and damage. `comparable: false` means the observations
come from different leases or that the view has no saved observation. The
current surface is returned in either case. The compositor collects
observations on request using the existing window listeners.

## Opt-in accessibility

Start a new session with `TW_A11Y=1 tw-session` to let native applications
advertise their accessibility trees. Launch the applications in that session.
This uses the system's AT-SPI bus, which tw-session leaves disabled by default.
tw-agent connects to it for an individual observation or reference check and
closes the connection when the request finishes.

Use `look` with `show: "list"`, `"text"` or `"both"` to read a window. If
the accessible tree is unavailable, a look can return the picture and
`accessibilityUnavailable`. `inspect` with `kind: "accessibility"` takes
an optional `query` to filter labels or roles and returns a fresh `view`.
Its native lines have a `ref`, `role`, `name`, and a bounding box in
logical window pixels, as well as focus, checked and selected state. An
`actionable` reference can be used with `["click", REF]`. A reference
belongs to its view. `mark` can outline its box, and a native `pick` can
return a single matching `thing` and a view for it. Marking and clicking
require a current view. Native verification can wait for a visible label to
appear or disappear with `expect`. A disappearance requires two complete
observations without the label. A tree that is stale, unavailable or
truncated cannot verify the result. This includes a name shortened to the
240-byte display limit, even when a filter omits it from the list.
A stale or defunct container can hide an entire subtree. Its siblings
remain readable, but the observation cannot establish absence.

tw-agent matches the accessibility peer's D-Bus process credentials to
the native Wayland client, then matches a unique top-level by exact title.
It checks that the title and app ID came from the observed layout. Geometry
must agree with the compositor. For clicks it rechecks the role,
name, state, bounds and what lies at the point. The click goes through tw's
ordinary input path, which refuses stale revisions, a lock, a stop, or
input overtaken by the owner. X11, browser windows, known terminals and
password managers have no native tree through this bridge. Firefox uses its
own add-on.

The bridge reads visible, named controls and labels from the selected
window. It skips password and editable controls and their descendants,
and leaves text and value interfaces unread. Native labels that are returned
are recorded as private window text. Toolkit support varies. The result
can be partial, and an application's accessible names and geometry remain
its own claims.
