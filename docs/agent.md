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

Firefox starts the add-on's helper (`tw-agent --firefox`, native messaging), which finds tw-agent by a socket in
`$XDG_RUNTIME_DIR/tw-agent`. tw-agent takes a connection there only from a program whose file is its own (`/proc/PID/exe`, by
SO_PEERPIDFD) and whose parent is Firefox.

tw-agent writes nothing to a disk, a log or its arguments of what it reads: what was on the screen stays in its memory.

## tw-agent and the app

One JSON object a line, in both directions. The app sends `{"id": 7, "do": VERB, ...}` and gets `{"id": 7, "ok": true, ...}` or
`{"id": 7, "ok": false, "why": "..."}`, `why` being words the model can read. Lines with `event` come unasked. Answers may come in another
order than the questions; for one window they keep it.

| `do` | With | Answer |
|---|---|---|
| `job` | `said`: the owner's own words for this job; `new`: true for another job | the rules about where text may go start from these words |
| `windows` | | `windows`: each `window`, `app`, `title`, `monitor`, `workspace`, `focused`, `seen`, `list` (true if it can be read as a list) |
| `tabs` | | the tabs of Firefox: `tab`, `window`, `title`, `address`, `mine` (the agent opened it) |
| `open` | `address`, or `command`; `workspace` | `window`, `tab` and a look at it. Without `new` false an address opens in the agent's own Firefox window |
| `look` | `window` or `tab`; `show`: `list`, `text`, `picture` or `both`; `part`: [x, y, width, height] in 0 to 1000; `find` | `view` (a number), `lines`, `text`, `picture` |
| `act` | `view`; `steps`; `show` | `view` (a new one), `done`, `of`, `stopped`, `changed`, `rest`, `took`, `opened` |
| `arrange` | `window`, `what`, `value` | |
| `mark` | `window` or `view`, `at`: a number or a box, `clear` | |
| `pick` | | `window`, and `tab`, `line` if it is in Firefox, `at` |
| `copied` | | what the agent last copied |
| `resume` | | after the owner pressed stop |
| `yes` | `ask`: the number of an `ask` event, `is` | what waited is done or refused |

| `event` | |
|---|---|
| `summoned` | `window`, and `tab`, `selected`: the text selected there |
| `stopped` | the owner pressed stop |
| `ask` | `ask`: a number, `what`: a sentence. The one question there is: see below |
| `window` | `window`, `is`: `opened`, `closed` |

**A step** is an array: `["click", TARGET]`, `["double", T]`, `["right", T]`, `["hover", T]`, `["fill", T, text]` (what was there goes), `["write", T, text]`
(adds), `["pick", T, option]`, `["tick", T, true]`, `["key", "ctrl+s"]`, `["scroll", T, notches]`, `["drag", T, T]`, `["go", address]`,
`["back"]`, `["file", T, path]`, `["wait", ms or text]`. A target is the number of a line or `[x, y]` in 0 to 1000 across the picture of that view.
Numbers belong to an element for as long as it lives and are never given to another; a dead one stops the row.

**A line** is `NUMBER KIND "NAME" = VALUE`, with words behind it such as `ticked`, `off`, `required`. What is ticked is said and what is not is
said too. A password is only ever `filled` or empty.

**A picture** is `{"width", "height", "fd"}` sent with the line as a file descriptor (SCM_RIGHTS): a PNG in memory. Every picture of a view, whole or
a part, has the same shape: its model misplaces what it sees when a second picture has another shape than the first. At most 1,605,632 pixels, sides
in multiples of 28.

## Where text may go

There are no questions about what the agent may look at or click. What a stranger wrote on a page can give orders, though, and the owner is logged in.
So tw-agent knows of every text it handed over whether it came from the owner's words or from which site, and holds up only this:

- **An address that is no link on a page that was seen, nor in the owner's words,** if it carries a piece of what was read (in the open or coded).
- **Text read on one site written into another** which the owner's words do not name and in which the job did not begin.

Both come back to the model as a refusal with the reason, not to the owner. And one key of the owner's (`ask`) is needed at the last step before paying,
sending to somebody who was named only on a page, deleting for good, and changing a password or who may log in, when the owner's words did not say it.
