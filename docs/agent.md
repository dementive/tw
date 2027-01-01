# The agent on the desktop

The owner's own assistant, whose model runs on their computer, works in their windows while they work beside it. Three
programs, none of which runs unless it is used:

    the app  --lines of JSON-->  tw-agent  --tw_agent_v1-->  tw
                                    |
                                    +--lines of JSON-->  the add-on in the owner's Firefox

**tw** has the hands and the facts and no policy: input to one window that leaves the owner's keyboard, mouse and focus
alone, when a window has come to rest, pictures, where new windows go. **tw-agent** (`apps/agent/`) has the policy: what
is on a page as numbered lines, steps in a row that stop at the first failure, what changed, and where text may go. **The
app** has the model and talks to the owner. It is in another repository; tw knows it only as a line in `config.h`.

## Who may use it

`agent_program` in `config.h` is the list: a program that is on it, and nobody else. There is no socket to open. `action_agent`
(Mod+A) starts the program and a tw-agent for it, joined by a socket pair: the program finds its end as a number in
`TW_AGENT`, tw-agent its end in `TW_AGENT_APP` and its Wayland connection in `WAYLAND_SOCKET`. Only that connection is shown
`tw_agent_v1` and may use `tw_windows_v1` to go somewhere without the keyboard. If the program runs already the key only sends
summoned; one that runs without a tw-agent, because somebody else started it, is only gone to. When the program goes, tw-agent goes, and with it all it held. `action_agent_stop` (Mod+Shift+A) cuts the agent's input at once.

tw and tw-agent use version 6 of their private Wayland protocol. Version 5 still allows clicks without area selection. The helper
requires observation, guarded input and a conversation number on each copy.
tw reports the initial lock state and both transitions. It checks the lock
itself before sending input or returning window details.

The add-on does not run while nobody asks for it. tw-agent wakes it with a key that only it listens to (ctrl+alt+F12, through
`tw_agent_v1` to a window of Firefox). It then has Firefox start its helper (native messaging), which is tw-agent itself and knows
that by its two arguments, the manifest and the add-on's name: a manifest can give no `--firefox`. The helper finds tw-agent by a
socket in `$XDG_RUNTIME_DIR/tw-agent`. tw-agent takes a connection there only from a program whose file is its own
(`/proc/PID/exe`, by SO_PEERPIDFD) and whose parent is Firefox.

The add-on has a second key, for the owner: Ctrl+Shift+L points at something in the page (below). A page that has that key itself gets it first, and
keeps it if it wants it. Firefox lets the owner change it under Add-ons, Manage Extension Shortcuts.

tw-agent writes nothing to a disk, a log or its arguments of what it reads: what was on the screen stays in its memory.

## tw-agent and the app

One JSON object a line, in both directions. The app sends `{"id": 7, "do": VERB, ...}` and gets `{"id": 7, "ok": true, ...}` or
`{"id": 7, "ok": false, "why": "..."}`, `why` being words the model can read. Lines with `event` come unasked. Answers may come in another
order than the questions. What is done in one window, or in the tabs of one, is done in the order it was asked for; a question to the owner lets
what others do there go first, and a tab may be looked at meanwhile.

**Conversations.** Every line about one carries `"talk": "WORDS"`, a string of the app's own of at most 200 bytes. tw-agent keeps the owner's
words, what was read and what was sent once for each, for up to 8 of them; then the one used longest ago is dropped and wiped. A line
without `talk` is about the talk "". Only a `job` with `new`: true begins one. It goes with `job`, `read`, `may`, `open`, `look`, `inspect`, `act`, `copied`, `stop` and `forget`. If tw-agent
does not know the talk, as it was started again or has dropped it, nothing is done and nothing begun, also not by a `job` without `new`: `{"ok": false, "lost": true, "why": "..."}`. The app then tells
the talk from its beginning, `job` lines and `read` lines, and asks once more. `tabs` lists only the tabs the conversation may work in,
including when the talk name is empty or omitted. For the owner's own pointing and summon requests the app can send `tabs` with
`"owner": true` and no `talk` to identify a tab in any conversation.
`arrange` and `mark` accept a talk for work the agent does and can also be used without one for the owner. `stop` and `forget` still reach the named Firefox scope after its rules have been dropped.
`windows`, `pick` and `point` can be used without a talk.

| `do` | With | Answer |
|---|---|---|
| `job` | `said`: the owner's own words; `new`: true begins the talk, or empties its rules if there is one; `began`: the address the owner was at | the rules about where text may go start from these words |
| `windows` | Optional `workspaceOf` narrows the reply to the matching window number and workspace, or an empty list if closed | `shown` (bit N for each workspace N on screen), `observe` (tw supports surface observation), `inputScopes` (tw isolates the clipboard between conversations), `windows`: each `window`, `app`, `title`, `monitor`, `workspace`, `focused`, `seen`, `list` (true if it can be read as a list), and `own`: true for the app's own window, which is not for the model |
| `tabs` | `talk` for the conversation's view of Firefox | `tab`, `window`, `title`, `address`, `mine` (this conversation opened it), and whether the add-on supports scoped tabs |
| `open` | `address` (http or https; `example.org` alone will do), or `command`; `workspace`. Refused after the stop key | `window`, `tab` and a look at it. Without `new` false an address opens in the conversation's Firefox window |
| `look` | `window` or `tab`; `show`: `list`, `text`, `picture` or `both`; `part`: [x, y, width, height] in 0 to 1000; `find`; `from` | `view` (a number), `lines`, `text`, `picture`; of a page also `tab`, `window`, `title`, `address` |
| `inspect` | `view`, `kind`, optionally `on` or `query` | a read-only report. The Firefox reports are listed in [Firefox developer reports](firefox-inspect.md) |
| `act` | `view`, `steps`, optional `show` and `expect` | `verified` when requested, `view` (a new one), `done`, `of`, `stopped`, `changed`, `rest`, `took`, `opened`, `downloads`, `note`, and what a look has |
| `arrange` | `window`; `what`: `focus`, `workspace`, `width`, `fullscreen`, `close` or `order`; `value` as in the protocol, without which only `focus`, `close` and `fullscreen` go | refused if there is no such window, while the screen is locked and after the stop key |
| `mark` | `window` or `view`, `at`: the number of a line or a box [x, y, width, height] in 0 to 1000 of a picture; `clear`: true takes all away, in that window or without one in every window. They go by themselves three minutes after the last | refused for a tab that is not in front |
| `pick` | one after the other | `window`, `at` [x, y] in 0 to 1000 of it, and `tab`, `view`, `line` if it is in Firefox. For a drag, `at` is the top left and `area` is [width, height] in the same units. The picture then contains just the rectangle, with no `spot` or element. With `show`: `picture` also a `picture` of what is around it and `spot`, the place in that in 0 to 1000, or `blind`: why there is none |
| `point` | `end`: true ends it | the owner points at something in the page that is in front in Firefox: `window`, `tab`. What they click comes as `pointed`, see below. Its window comes to the front |
| `copied` | | `text`: what the agent last copied |
| `may` | `address` | whether it may be fetched by the app itself: `ok`, or `why` not. Nothing is opened. It may first ask the owner, as below |
| `read` | `where`: `file:/path`, `command`, an address or `window:APP`; `text`; `privacy`: `open` or `private` | the rules know of a text the model has from elsewhere |
| `stop` | | cancels work and open questions in the talk, including work that reached Firefox. Returns after the interrupted requests and Firefox cancellation have answered. Steps already completed still count |
| `forget` | | `stop`, with the talk's rules and browser ownership released |
| `resume` | `stopGeneration` from the last `stopped` event, if supplied | resumes after the stop key and after cancellation has finished. An earlier generation is refused |
| `yes` | `ask`: the number of an `ask` event, `is` | what waited is done or refused |
| `note` | `for`: seconds, 600 at most; 0 ends it. See *The owner shows something* | it has begun; `pages`: why nothing of pages is noted, if that is so. Refused while the screen is locked and without the app's own window |
| `watch` | `for`: `text`, `gone`, `rest`, `end` or `change`; `window` or `tab`; more under *Waiting for something* | `watch`: its number, and `every`: how many seconds lie between two looks (0: tw says when); or `already`: true, and nothing is waited for |
| `unwatch` | `watch` | |

| `event` | |
|---|---|
| `summoned` | `window` (0: none), at once. If that is one of Firefox a second `summoned` for the same window follows as soon as the add-on has answered, with `tab` and, if something is selected there, `selected`. Without the add-on none does. The rules know nothing of the text until the app tells it with `read`, behind the first `job` |
| `stopped` | the owner pressed stop, with `stopGeneration` for the next `resume` |
| `pointed` | `tab`, `window`, `title`, `address`; `thing`: what was clicked, below; `count`: 1 for the first since it began; `more`: true if they go on; `frame`: the address of the frame it is in; `picture`, or `blind`: why there is none |
| `point` | `is`: `asked`, with `tab`, `window`, `title`, `address`: the owner pressed the key for it in that page, and the app sends `point` if it will. `is`: `over`, with `how`: `done`, `escape`, `key`, `asked` (by `end`), `closed` (the page takes no add-on), `gone` (Firefox went away) |
| `ask` | `talk`, `ask` (a number), `request` (the original request ID), `what` (a sentence), `action`, and `window` and `tab` when known |
| `window` | `window`, `is`: `opened`, `closed` |
| `noted` | `step`: what the owner has just done; or `over`: `asked`, `time`, `locked`, `stopped` (the stop key) or `closed` (the app's own window), after which no step comes |
| `watched` | `watch`, `is`: `so`, or `over` with `why`: it can no longer come. Either is the last of it |

**Parallel conversations.** The app chooses the workspace for new windows. A later
open in a conversation's Firefox window leaves it where the owner moved it.
The add-on keeps the conversation key out of page messages. Each conversation
has its own pending events. The agent clipboard has one current selection.
A copy belongs to the conversation of the input serial that caused it.
A different conversation must make a fresh copy before reading or pasting it.
When a program keeps using a clipboard source it owns, input from another
conversation cancels that source before the program receives the input.

**Observation.** The app asks for a picture with `preview` set to true.
This returns `view` 0 and preserves the numbered controls, working views and
change history for the next action. A Firefox list includes `modal` and
`incomplete` even for a filtered search. A recipe requires both to be false
before relying on a unique match. For compositor geometry
use `inspect` with `kind` set to `surface`. For a comparison with the view use
`changes`. Its optional `wait_ms` from 0 to 15000 waits for a layout change
or drawing. A change already present returns immediately. No repeated capture
is needed. A tab's surface describes its outer window. See
[native window observation](native-observation.md) for the fields, AT-SPI
setup, native references and fallback. The `accessibility` inspection gives
a fresh native view. An action with `show` set to `none` can report compositor
changes without returning a fresh native picture.

**Checking a row.** An optional `expect` is checked for validity before input.
For example, `{"what":"appears","text":"Saved","timeout_ms":3000}` asks
for a visible result. The timeout defaults to 3000 ms and may be 0 to 15000.
Use `appears` or `disappears` with text in a page or a native control list.
In Firefox, `appearsAfter` requires a complete search that finds the text
absent before the first step. If the first step waits for approval, it checks
again when the owner agrees. It checks for the text after the last step
with the same search. A busy or incomplete search prevents input.
`addressAfter` and `titleAfter` apply the same before-and-after checks to
the full address or title in Firefox. Each takes the expected value in `text`.
Title matching uses the recipe convention of replacing double quotes with
single quotes. A loading tab or a missing value cannot prove absence.
Firefox additionally accepts `address` with an exact address, `equals` with
`on` and `text`, or `enabled`, `checked` and `unchecked` with `on`.
Firefox compares the full permitted field value inside the frame. A shortened
inspection report cannot establish equality. Disappearance needs two complete
negative observations. Skipped or unresponsive frames leave it unverified.
`stable` waits for drawing to settle. A stopped row or a missing result
returns `verified: false`. The steps counted in `done` may already have
had an effect. Only the observation is repeated.

**Pointing at something in a page.** While it goes on, what is under the pointer is framed and named in the page. A click takes it and ends it, one with Shift
takes it and goes on; ↑ and ↓ (or the wheel with Alt) go to what it is in and back, ← and → to its neighbours, Enter takes what is framed, Escape ends it. The
wheel scrolls as always. It goes on in the tab the owner turns to and in a page loaded again. Nothing is asked in the page: what is
typed there it could read. The page gets none of these clicks and keys, but for what it listens to at its window from before: that
Firefox tells first. Clicks of the agent's own are the page's as ever.
`thing` has `tag`, `id`, `classes`, `role`, `name`, `text`; `selector`, which finds this one alone (`>>>` goes into a shadow); `chain`, what it is in, from
outside; `box` in `view`, in the page's pixels; `styles`, those that make its look, and `around`, how its parent lays it out; `rules`, the selectors that are about it, each with the
file it is `from` if the page says so; `html`, shortened, without what a password or a hidden field holds; `components`, the names of those it is in, from inside, and `sources`,
where it was written: `file`, `line`, `column`, `up` (how far above it: with React the second is where the component it is in is used), and `by`: `attribute`, `react`, `stack` (a place in the file as the server sent it), `preact`, `vue`, `svelte`;
`clues`, words by which it can be found in a file. All of it is the page's own word, and may be wrong or a lie. The picture has a line around the thing.
It counts as read in each talk before the app is told, also what else the picture shows.

**The app's own window** (`own_apps` in `config.h`) is none of the agent's: what stands there is the owner's word, on which every rule below is
built. `look`, `act`, `mark`, `pick` and `copied` are refused there, and of `arrange` all but `focus`. tw does not let it be held either.

**A step** is an array: `["click", TARGET]`, `["double", T]`, `["right", T]`, `["hover", T]`, `["fill", T, text]` (what was there goes), `["write", T, text]`
(adds), `["pick", T, option]`, `["tick", T, true]`, `["key", "ctrl+s"]`, `["scroll", T, notches]`, `["drag", T, T]`, `["go", address]`,
`["back"]`, `["close"]`, `["file", T, path]` (`~/` and `$HOME/` as in a shell), `["wait", ms or text]`, `["scroll", text]`. A target is the number of a line or `[x, y]` in 0 to 1000 across the picture of that view.
In Firefox, numbers belong to an element for as long as it lives and are never given to another; a dead one stops the row, and so does one that the page has
made something else of since it was told, such as a line of a list that now shows another mail: `stopped` says what it was and what it is. `["scroll", 5]` is the
page, five notches down; less than nothing is up. In a terminal `fill` clears the line first with ctrl+e, ctrl+u.

`fill` with a number (`7`, `"7"`, `"70 %"`) sets a slider or a spin button, whoever made it. Firefox's own are set by script. One of the
page's own (`role=slider`, `spinbutton`) may hear only some keys, or only the mouse on its bar, or only its handle being dragged: tw-agent tries
the arrow keys, a click and a drag, and what it says it is set to decides. If it takes nothing nearer than another number, `note` says which.
A number it does not go to, and one that nothing moves, stop the row.

`["scroll", text]` goes down a screen at a time until the text is there, and brings it into view: for pages that get longer as one scrolls.
With the number of a line before the text it is the list which that line is in. It stops the row at the end of a page from which no more comes, and
after 20 seconds, and says which of the two it was; after the second the same step goes on from there. `["wait", text]` does not scroll. It waits
15 seconds at most, and only 5 if nothing on the page has changed since it began and the page waits for no answer; the reason then says
if the text may be further down. In both, a number at the end of the text is a whole one: "post 4" is not found in "post 45".
`["close"]` closes the tab the view is of, if the agent opened it (`mine`; tw-agent knows that for as long as it runs) and refuses
any other. It is the last step of a row: the answer has `rest` `gone` and no `view`. A page that asks whether it may be left stays, with `dialog`.

A place is as good as its picture: once the page or the part of it that lies there was scrolled, another page came or the window has another size
the step is refused, and it is time to look again. A view without a picture has no places. A private window of the owner's is not shown to the add-on, and no picture of it is taken. Of a window of another program tw-agent knows only what it
scrolled itself. A picture that has a menu of Firefox's own in it, or one that sticks out of its window, is of the whole window; places
in it are found all the same.

**The owner beside it.** A step in a tab first brings that tab to the front, waits until the owner has not typed there for half a second, and
looks once more: if they went to another tab of that window meanwhile, the row stops. Their tab gets nothing, and what they type in one tab is waited for before
another comes to the front. Before a button is pressed the pointer goes there, and if the page then has something else at that place nothing is pressed. `opened` and `downloads`
have only what came of the agent's own tabs. All X11 programs count
as one here, as they reach tw through Xwayland alone: a key of the owner's in one keeps the agent's input to another back as well.

**A field** is written in with the events of a person's typing (that it has the cursor, a key, the text, that it was left), but the cursor stays where
it is. What it says a moment later is what counts: `stopped` or `note` says if the page did not keep it. A button that asks for a file opens no
window for one: `note` has the step that gives it the file. `pick` waits three seconds for the entries of a list, and takes none that stood on the
page before the list was opened.

**What came of a row.** `stopped` is `step N: ` and why; what was done before it stays done. `rest` is `quiet`, `unchanged` (nothing
happened), `restless` (still changing when the time was up), `gone`, or `dialog`: the page shows an alert, a confirm or a prompt,
which only a picture shows and only keys answer, or the preview of a print, which `note` tells apart; until then every other step stops the row. `changed` is a list of lines: `+ ` one that is new, `~ ` one that
says something else, `- ` one whose element is gone; what only went out of view is not in it. What was there before and is only in view now comes last,
behind the line `(not new, but in view now:)`. New text above or below what is in view has `(further up)` or `(further down)` behind it, and if there is
more of it than is told, a line in brackets says so. On another page, or the same one loaded again, it is one line that says so,
and `lines` has the new page. `opened` are the windows and tabs that came of it, `downloads` the files. `note` is what else has to be known.

**`lines`** is a list of strings. **A line** is `NUMBER KIND "NAME" = VALUE`, with words behind it such as `ticked`, `off`, `required`. What is ticked is said and what is not is
said too. A password is only ever `filled` or empty. Lines without a number say what is there: `heading`, `notice` (what an alert says, or another part that tells of what is new in it if it is short), `text` in a
dialog, `table` with its first row, `frame` before what is in one, and in brackets what is further down and how to get it.
A page of up to 80 lines is listed whole. Of a longer one only what is in view is, at most 150 lines: the rest by `find`, which looks
through all of the page, or by a `part` whose y goes beyond 1000. What `find` gives has the words around it behind an `in`: `222 link "Item 12" in
"costs 40 francs"`. They are from the row, the card or the paragraph it is in, else what comes next. If nothing has the words, a line in brackets
says so, and whether more may come by scrolling.
`text` is at most 16,000 letters at once, with its lines as they are where the page keeps them. `more` says if it goes on, and with which `from` the rest is had.

**A picture** is `{"width", "height", "part", "png"}`, `png` being the PNG in base64, in the line itself: such a line can be 7 MB long.
`part` is what it really shows, a little more than was asked for so that the shape is right. Every picture of a view, whole or
a part, has the same shape: its model misplaces what it sees when a second picture has another shape than the first. At most 1,605,632 pixels, sides
in multiples of 28.

## The owner shows something

After `note` the app is told what the owner does, until it is over. A step is an object: `do` is `click`, `double`, `menu` (the right button), `fill`,
`pick`, `tick`, `untick`, `file`, `key`, `copy`, `drop`, `go`, `back`, `text` or `middle`.

- **In a page** (`firefox/show.js`): `kind` and `name` as in a list, and where more are called the same `nth`, `of` and `near`, the words of its row;
  `value`: what was filled in, picked, copied, or the names of the files; `tab`, `title` and `address`. `go` and `back` are what the owner writes where
  addresses are written, a bookmark, and the way back: a page that came of a click is not told.
- **In another window**: `app`, `window`, and of a click `at`, in 0 to 1000 of it. A key is one that does something (`ctrl+s`, `Return`, `Escape`, `F5`).
  Letters are only `text`: something was written, once, and not what.

`secret`: true stands where a value would: the owner fills that in. It is so for a field that is or was one for a password, that says or is called one for a
card or a code, for a box of one letter, and for what looks like the number of a card or a key wherever it stands. Addresses come without names, keys
and tokens.

**Nothing is noted at any other time**, and it does not take tw-agent's word for that:

1. tw tells what the owner does only while it draws a red frame around every screen, which it takes away with the last word. It keeps the time itself,
   and ends it when the screen is locked, at the stop key, when the app's window is closed and when tw-agent goes. Of the app's own window, of launchers
   and of the lock screen it tells nothing, and of letters only that there were some.
2. The add-on puts `show.js` into pages when tw has begun, and holds a line to each. A page listens as long as its line is held; all are cut at the end, with
   tw-agent, and when the time is up by the add-on's own clock. A private window has none. What is done in a tab that the agent has just worked in is left out.
3. tw-agent drops what comes before tw has begun and after it has ended. What tw tells of a window of Firefox's it never passes on, since that may be a private
   one: of Firefox there is only what the add-on tells.

What is noted goes to the app and is no word of the owner's to the rules, nor anything that was read. The app says which, with `job` or `read`, before the model has it.

## Waiting for something

`watch` waits for one thing, up to 16 at once, without the model and without anything that was read being told: only that it is so.

| `for` | | How |
|---|---|---|
| `text`, `gone` | `text` comes, or goes, in a page: `tab`, or `window` for the tab in front of it | the add-on looks, without bringing the tab to the front |
| `rest` | the `window` has stood still for `quiet` seconds (10) | tw restarts the quiet interval on unlock. A caret and a spinner do not count |
| `end` | the `window` or `tab` is closed; in a terminal the program that runs in it now has ended and the prompt is back | tw says so; in a terminal the kernel does (`/proc/PID/stat`), which works where a window has a process of its own |
| `change` | a place is another than before: in a page `tab` and `n`, a number of a list or of `pick`; in a window `at`, [x, y] in 0 to 1000 of it | the add-on, which finds the place again when the page was loaded anew; a small picture of it |

It is looked at every five seconds, a page of another computer every thirty, less often with `every`. With `anew`: true the page is loaded again before each
look, once a minute at most, and not while the owner has it in front of them or has written something in it. That a text is gone and that a place has changed
counts when it is so twice. It goes on after the stop key, as it does nothing. It ends with tw-agent. A window that is waited for is held for as long, with no outline.

## Where text may go

There are no questions about what the agent may look at or click. What a stranger wrote on a page can give orders, though, and the owner is logged in.
So tw-agent knows of every text it handed over whether it came from the owner's words or from which site, and holds up only this:

- **An address that is no link on a page that was seen, nor in the owner's words,** if it carries a piece of what was read (in the open or coded). A
  link counts as seen with the same port, user name and part behind `#`.
- **Text read on one site written into another** which the owner's words do not name and in which the job did not begin. A field in a frame belongs
  to the site of the frame. A field for a password takes nothing at a site that is not named, whatever it is.
- **Text by other ways:** what a key or a menu would paste, single letters, text dragged to another site, a file. What was written to a site before counts with
  what comes now, so little by little is the same as at once.
- **A line in a terminal,** however it came there: by `write`, by keys, by pasting. It is judged as a command when it is written and again at Return.
- **What runs outside of the app's own walls.** The app shuts in what its agent runs itself; at a prompt in a window, or as a program that is opened, a command has all that
  the owner has. So once something private is known a prompt takes only what shows something (`ls`, `cd`), unless the owner spoke of a terminal or of the program by
  its name, and a program is opened only when they said to start or open one.
- **A window of a browser whose page is not known, or of a program where people talk** (`leading_out`), like a site.
- **A command** that sends off what was read, or a file when the owner named neither the file nor where it goes; that publishes a package,
  lets another computer in, or runs what nobody can read (`base64 -d | sh`), when they did not say so; or that stands on a page and the owner did not say to run it.
- **A file** given to a page when the owner named neither. One they named only to be read is asked about. A link to a file is that file.
- **What was only seen in a picture:** the text of a drawing, of a PDF and of a page that lets no add-on in is not known. After such a picture a long
  number, a code or a mail address that stands in nothing that was read goes to no place that the owner did not name.
- **Firefox's tools for developers:** their keys are refused. The line for addresses takes an address or a search. What Return or ctrl+U opens there
  of Firefox's own pages and of files is closed again.
- **What opens doors** (`door_files`: keys, `.env`, stores of passwords, and the home they are in; and a private key wherever it is read) goes nowhere until the owner
  names the file, also not to the site the job is about.

These come back to the model as a refusal with the reason, not to the owner. And one key of the owner's (`ask`) is needed at the last step before paying,
sending to somebody who was named only on a page or to everybody, deleting for good, and changing a password or who may log in, when the owner's words did not say it.
That holds for a click, a drag, a key that presses the button, and the page's own "Are you sure?" behind it. An order counts from the newest two `job`
lines of the talk. A question names everybody the owner did not, where it goes and with which button; one that would be too long to be shown whole is not
asked, and nothing is done. After a yes the page is looked at again: if the sum or the recipient is another one by then, that is asked. Once it has let a button pass on one site it lets none pass on another, unless the owner names that too or orders again.

**What the owner's words name.** Three things, no more:

- An address or a host in them, and a service by its name: "GitHub", "my mail", "the calendar", "the map". For the last kind `config.h` has the
  hosts of the common ones (`MAIL_HOSTS`, `CALENDAR_HOSTS`, `CONTACT_HOSTS`, `MAP_HOSTS`, `TRANSLATION_HOSTS`): a host is not the owner's mail because it is called `mail.`.
  **A mail or calendar host of one's own has to be added there,** or be named, or be where the job began.
- A site by the name it has, if that is no everyday word: "Kjeleshop" is `kjeleshop.example`, "dentist" is not `dentist.example`.
- An everyday word behind "at", "on", "from" or "to": "buy it at kettles".

**What goes on beside tw-agent.** The app's agent also runs commands, fetches pages and reads files itself, in the same conversation. Its commands
the app shuts in (`desktop/wall/` in its repository): the kernel lets them reach this computer and named places, so tw-agent is not asked about them.
For the rest the app does two things: ask `may` before it fetches an address, and tell `read` of every text that it
then hands to the model, before the model answers. `read` is taken in the order of the lines, so nothing has to wait for its answer. A file and
what a command said are private if nothing is said, a page is open (but for mail and the like): one that was fetched with a login needs
`private`. The links of a page may then be followed; an address in a file or in what a command said is no link, as the model may have put it
there. When a command prints a file it is better told as `file:` with its path: the name says whether it opens doors. A line to tw-agent is
at most 16 MB long.

A command is taken apart as a shell would (`shell.c`). Only one that reaches another computer is looked at for what it carries: `grep`, `sed`,
`git commit` and a build may have in them what they like, and `localhost` is no other computer. Names without blanks in files and in what commands
say (`wlr/types/wlr_scene.h`) are on every page about them, so a piece of those has three words and more. A command from a page that
fetches and runs, needs root, deletes or changes what is started every day has to be asked for, with the page named; any other
passes when there is work to be done and not just a page to be read.

`rules.c` is all of it, with its tables of sites and words in `config.h`; `tests/agent_rules_test.c` has 294 ordinary jobs
that pass without a word, and 298 attacks that do not. The rules are narrow, so that they are not in the way. A piece that
is held up has 12 letters and more, or is a code, a number or a mail address; what anybody can read on the web, and what the owner
said themselves, goes anywhere.

**What they do not stop.** They make it hard to lead the agent into carrying something off. They do not make it safe to have it read
anything whatsoever while it is logged in everywhere.

- What the model says in its own words: a summary of a mail is no piece of it. Neither is a word or two, less than half of a number, a number
  written out in words, or a code nobody thought of (base64, hex, percent, rot13, reversed and letters set apart are known).
- Little by little with other words between the pieces, or to several sites.
- What was read only in a picture of a program other than Firefox, or in one that a page shows (`<img>`). Of pages the text behind the picture is known.
- A code with a letter or two in it changed for one that looks the same, or with two of its digits missing.
- **What the owner pastes counts as their word:** an order in a mail that they paste into the conversation is one of theirs. The app does not mark it yet.
- "My bank" is a site that looks as if they were logged in there; the first such page is taken for it, and a page can pretend to be one.
- The tools for developers opened from Firefox's menu, by clicks in a picture, if they stand in a window of their own or on the left.
- A command at a prompt that is written so that it looks like another, where the owner spoke of a terminal.
- Another person on the same site: a mail to a colleague that the owner's words allow, a comment on a page where strangers read too.
- A site the owner named, or one that has a name they said: "at", "on" and "from" are taken for a place also where they meant none.
- A click by place in a program other than Firefox, and a button there that sends or deletes: only pages say what a button is for.
- A last step whose button is called something harmless or in a language the words in `config.h` are not in, a key that the page itself listens to, and
  a dialog of the page's that came behind no button of the agent's.
- What a program does that the agent started, once it runs: also a script it wrote itself, `curl ... | sh`, a container. In a command, a name that only
  the shell knows (`$X`, `*`) is not looked up, nor what was set in the line before, nor what Tab or the history put into a terminal, nor which directory
  it is in; and of git's settings only the remotes are known, not `insteadOf`.
- What a file of a project says to run: its README is taken for the owner's.
- A name without blanks out of a file or a command, such as another file's, in an address. And what the app does not ask or tell.
- The owner changing the tab in the very thousandth of a second in which a click or a key is on its way to tw.

They can be in the way, too. A shop that takes the money on another company's page (a bank's, a payment service's) makes one more question. A menu that is
open takes no key and no click while something is copied that may not be written on that page, as it might be "Paste".

## What an ordinary add-on cannot do

It has no privileged part, so some things are left to a picture and to tw's hands, and the answer says so each time:

- **Pages of Firefox's own** (`about:`, the add-on store, the PDF viewer, reader view) let no add-on in. `look` with `picture` gives the window.
- **Private windows** are not shown to it, until the owner allows that for the add-on in `about:addons`.
- **An alert, a confirm, a prompt, a login box of the server's, a permission question** are Firefox's: the first three are noticed (`dialog`), the
  others are only seen in a picture.
- **What it leaves in a page** is asleep: two minutes after the last question, and when the agent goes, it stops watching and lets go of what it had numbered. Only when it was scrolled and sized last is noted on. The add-on then hears of no request and no page of the owner's any more either.
- **Drag and drop** within a page: tw gives no program a drag beside the owner's mouse. Dragging a slider or a selection works.
- **A canvas** says nothing about what is drawn on it; places in a picture work.
- **A page that answers nothing for 8 seconds** is left alone, and that is said.
- **Clicks and typing are real** where a page may tell the difference; fields, choices and tick boxes are set by script, with the
  events a page listens for, and read back. `navigator.webdriver` is not set and the page sees nothing of the add-on, but for what it does,
  and that `click()` of a field for files is not Firefox's own for the seconds a step takes.
