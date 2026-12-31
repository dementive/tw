# Firefox developer reports

`inspect` takes a Firefox `view`, a `kind`, and optionally `on` for an
element number or `query` for a CSS selector. An element number selects
its frame. A selector by itself is evaluated in the top frame. `>>>`
steps into a shadow root. The report is bounded and leaves the page's
position, focus, and controls as they were.

| Kind | Report |
| --- | --- |
| `dom` | Matching elements and a trimmed HTML excerpt for a single match. Form values and private selector attributes are omitted. |
| `css` | Computed styles and matching declarations with their readable stylesheet locations. With `on`, `query` can name one CSS property. Rules in cross-origin stylesheets are unavailable. |
| `layout` | Box, scroll size, overflow, positioning, flex or grid parent, and possible ancestor clipping. |
| `source` | Component names and source locations that the page exposes. |
| `accessibility` | Landmark and heading hints and possible missing labels. On an element it reports its inferred role, name, tab index and ARIA attributes. |
| `performance` | Navigation and paint milestones and slow Resource Timing entries. |
| `network` | Recent request outcomes in the top frame while tw-agent is working there, and Resource Timing entries. `query` filters the entries. |
| `console` | Runtime errors, failed resource loads and CSP violations observed in the current document since the first console request. `query` filters the entries. |
| `responsive` | The current viewport, document size, device pixel ratio, and matching media queries. `query` evaluates one media query at the current size. |
| `interaction`, `state` | Visibility, focus and control state, with a sampled pointer hit test in `interaction`. Passwords, hidden values, file inputs and recognized credential fields are excluded. |

The add-on keeps one home window per conversation while its background
process is alive. Tabs opened by one conversation do not appear in another's
tab list. A conversation gets only its own pending opened tabs and downloads.
Firefox does not identify a download's source tab, so an ambiguous match
across conversations is discarded. Forgetting a conversation discards its
pending events and leaves its tabs open for the user. Another conversation
cannot claim them by reusing the same name. A stop cancels queued opens and
prevents pending requests from issuing further input or navigation when a
Firefox call returns. An action already dispatched to Firefox may have taken
effect. The extension keeps no conversation identifiers in page scripts or
in the Firefox profile.

An owner's preview preserves the control numbers and change history the
agent saw. A list search reports an open modal even when the words match
only one control. It reports incomplete results when it skipped a frame
or ran out of room. A check for disappearing words requires two complete,
quiet observations. The check searches at most ten child frames, so more
frames or an unreadable frame prevent confirmation. An exact field check
compares the full value in the frame and returns only the result of the
comparison. The exclusions for `state` also apply to this check.

`tests/firefox/run.py --scale 1 browser_inspection browser_expect scoped_browser incomplete dialogs reused`
runs these paths with an empty profile and loopback-only fixtures.
`node tests/firefox/cancel.mjs` holds simulated Firefox calls in flight to
test the order of a stop, new work and forgetting a conversation.
