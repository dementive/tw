# tw-agent

Lets a desktop AI assistant see and use your windows while you keep working in
others. It has its own pointer and input, so it doesn't take over your mouse,
keyboard or focus.

Mod+A starts the assistant, or calls it to the focused window. Mod+Shift+A stops
it immediately. The window it is working in has an orange outline.

tw-agent is only the connection between the assistant, tw and Firefox. The
assistant itself is a separate program that is not part of this repository. tw
starts the one named in `agent_program` in
[src/config.h](../../src/config.h), and no other program can connect. Without
it, Mod+A does nothing and tw-agent never runs.

tw-agent limits what the assistant can do:

- [rules.c](rules.c) decides where it may enter text and which actions need your
  approval first.
- It can't send input while the screen is locked.
- It can't read or control the assistant's own window.
- It doesn't write what it reads to disk or to a log.

Firefox pages are read through an add-on in [firefox/](firefox/), which is
installed with tw.

- Settings: [config.h](config.h) (Firefox, terminals, time limits, text rules)
- Protocol and limits: [agent.md](../../docs/agent.md)
- How it works: [design.md](../../docs/design.md#between-the-agent-and-the-desktop-tw-agent)
