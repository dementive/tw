/*
 * Where text may go: what the owner said, what was read where, and from that
 * whether an address may be opened, a text written into a site, a command run, a
 * file handed over or a button pressed. Pure: no Wayland, no Firefox, no clock.
 * tests/agent_rules_test.c has the ordinary jobs that must pass and the attacks that
 * must not; docs/agent.md says what the rules do not stop. The tables of sites
 * and words are in config.h.
 *
 * A "site" is what one owner of web pages has: example.org for all its hosts, but
 * the whole host where strangers or different services share a domain
 * (someone.github.io, mail.google.com), and docs.google.com/forms, where anybody
 * can put up a form.
 */
#ifndef TW_AGENT_RULES_H
#define TW_AGENT_RULES_H

#include <stdbool.h>
#include <stddef.h>

struct rules;

/* How private what was read is. */
enum privacy {
	OPEN,    /* anybody can read it there: it may go anywhere */
	UNSURE,  /* a site that may know who the owner is: held back only in longer pieces */
	PRIVATE, /* mail, a page behind a login, the owner's other windows */
};

enum verdict {
	PASS,
	REFUSE, /* `why` is for the model */
	ASK,    /* `why` is the question for the owner */
};

struct rules *rules_new(void);
void rules_free(struct rules *rules);

/* The owner's own words. `fresh`: another talk begins, and all that was known before is wiped;
 * else they are added. Orders to pay, send, delete or let somebody in are taken from the
 * last two of these only. */
void rules_said(struct rules *rules, const char *words, bool fresh);
/* What the model was given to read, and where it stood: an address, or
 * "window:APP" for another program. */
void rules_read(struct rules *rules, const char *where, enum privacy privacy, const char *text);
/* The same for a text the model has from somebody other than tw-agent: `where` is
 * "file:" and a path, "window:" and an app, "command" for what one said, or an address.
 * `privacy` may be NULL: then an address is open and the others are not. False if it is
 * none of these. */
bool rules_given(struct rules *rules, const char *where, const enum privacy *privacy, const char *text);
/* Something as private as that was seen in which nobody can read what stands there: a picture of a page or a window, a
 * drawing. What looks like a number out of it is held back from then on. */
void rules_unread(struct rules *rules, enum privacy privacy);
/* App classes whose accessibility tree requires a more specific integration. */
bool rules_native_accessible(const char *app);
/* An address that is a link on a page that was seen, at `from`, which may be NULL. */
void rules_link(struct rules *rules, const char *address, const char *from);
/* The owner was at this address when they called the agent. Without `sure` it only seems so,
 * and counts if nothing else is known. */
void rules_began(struct rules *rules, const char *address, bool sure);

/* How private a page is: `account` when it shows that somebody is logged in,
 * `stranger` when it offers to log in, `cookies` when the site keeps some that
 * could be a login. */
enum privacy rules_privacy(const char *address, bool account, bool stranger, bool cookies);

/* An address the model made up. A link that was seen passes. */
enum verdict rules_go(struct rules *rules, const char *address, char *why, size_t size);
/* Text for a field or an editor of the page at `where`, or "window:APP"; `password`: into a
 * field for one. What went to the same site before is part of it, so that a single key and
 * a piece of a text can be asked about too. */
enum verdict rules_write(struct rules *rules, const char *where, bool password, const char *text,
	char *why, size_t size);
/* Something of the page at `where` is pressed, or chosen, that is called `name` and leads to `link`, or "": a digit of a
 * pad is written as much as one that is typed. */
enum verdict rules_tap(struct rules *rules, const char *where, const char *name, const char *link, char *why, size_t size);
/* A command, or text typed into a terminal: what it carries, and whose it is. */
enum verdict rules_command(struct rules *rules, const char *command, char *why, size_t size);
/* Whether it may run outside of what the app shuts the agent's commands in with: typed at a prompt in a window, or,
 * `opens`, to open a window. Asked before `rules_command`. */
enum verdict rules_outside(struct rules *rules, const char *command, bool opens, char *why, size_t size);
/* A file handed to the page at `where`. `real`: which one it is behind all links, or NULL. */
enum verdict rules_file(struct rules *rules, const char *where, const char *given, const char *real, char *why, size_t size);

/* What a page says about a button, or about what the key Return would press.
 * Any of them may be NULL. */
struct press {
	const char *sum; /* where the sum stands, if not in `near`; or NULL */
	const char *where;     /* the page's address */
	const char *name;      /* what the button is called */
	const char *near;      /* the words of the dialog or form it is in */
	const char *to;        /* who a message in the form is for, one a line */
	bool wrote_to;         /* the agent wrote that itself */
	bool text;             /* there is a message in the form */
	bool password;         /* there is a field for a new password, filled */
	bool link;             /* it is one, and no button: its name may be a sentence */
	bool dialog;           /* the page has asked back, and this says yes to it: `name` was pressed before */
};
/* PASS, or ASK for the last step before paying, sending, deleting for good and
 * changing who may log in, when the owner's words did not say it, or said it for another site. */
enum verdict rules_press(struct rules *rules, const struct press *press, char *why, size_t size);

/* The site of an address, as above, or "" for none; for messages and tests. */
void rules_site(const char *address, char *out, size_t size);

#endif
