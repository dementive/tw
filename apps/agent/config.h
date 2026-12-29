/* tw-agent's settings: compile-time, as all of tw's. */
#ifndef TW_AGENT_CONFIG_H
#define TW_AGENT_CONFIG_H

#include <stddef.h>

/* Whose child the helper of the add-on has to be. */
static const char *const firefox_programs[] = {
	"/usr/lib/firefox/firefox",
	"/usr/lib/firefox/firefox-bin",
};
/* What starts Firefox when it does not run. */
static const char firefox_command[] = "firefox --new-window about:blank";
/* The app_ids of its windows. */
static const char *const firefox_apps[] = {"firefox", "org.mozilla.firefox"};
/* Windows in which what is typed is a command. */
static const char *const terminal_apps[] = {
	"foot", "footclient", "Alacritty", "kitty", "org.wezfurlong.wezterm", "com.mitchellh.ghostty",
	"org.kde.konsole", "xterm", "XTerm",
};

enum {
	/* When a page or a window has come to rest, in ms: still for so long, after a
	 * first change that came within `first`, and in no case waited for longer
	 * than `limit`. */
	rest_quiet = 100,
	rest_first = 250,
	rest_limit = 5000,
	load_limit = 15000, /* for a page to load */
	still_limit = 5000, /* for a text to come in a page in which nothing changes */
	grow_limit = 20000, /* for a text to come by scrolling down to it */
	dial_limit = 20000, /* for a slider to be turned to a number */
	answer_limit = 10000, /* for the add-on or tw to answer at all */
	wake_limit = 4000, /* for the add-on to come once it was called */
	picture_most = 1605632, /* pixels: 2048 squares of 28 */
	picture_unit = 28,
	file_most = 64 * 1024 * 1024, /* bytes of a file for a page */
	steps_most = 50, /* in a row */
};

/* --- Where text may go (rules.c) -------------------------------------------- */

/* Domains under which every host is somebody else's, or another service: the
 * whole host is the site. */
static const char *const shared_domains[] = {
	"google.com", "microsoft.com", "live.com", "office.com", "office365.com", "yahoo.com", "apple.com",
	"icloud.com", "amazonaws.com", "cloudfront.net", "azurewebsites.net", "windows.net", "sharepoint.com",
	"github.io", "gitlab.io", "pages.dev", "workers.dev", "netlify.app", "vercel.app", "herokuapp.com",
	"onrender.com", "fly.dev", "web.app", "firebaseapp.com", "appspot.com", "run.app", "blogspot.com",
	"wordpress.com", "tumblr.com", "substack.com", "wixsite.com", "weebly.com", "squarespace.com",
	"myshopify.com", "notion.site", "atlassian.net", "slack.com", "zendesk.com", "ngrok.io",
	"ngrok-free.app", "ngrok.app", "trycloudflare.com", "loca.lt", "glitch.me", "repl.co", "replit.app",
	"surge.sh", "neocities.org", "duckdns.org", "ddns.net", "github.com", "webhook.site",
	"requestcatcher.com", "pipedream.net", "oast.fun", "interact.sh", "typeform.com", "jotform.com",
};

/* Places on a good domain where anybody can read what is put in: sites of their
 * own, which the domain's name does not name. */
static const char *const strange_places[] = {
	"docs.google.com/forms", "forms.gle", "sites.google.com", "script.google.com", "gist.github.com",
	"forms.office.com", "forms.microsoft.com",
};

/* Sites the owner knows by a word that is not in their address. All the words of
 * the first have to be said; "*" in a host stands for anything. */
static const struct { const char *words, *place; } called[] = {
	{"mail", "mail.*"}, {"email", "mail.*"}, {"inbox", "mail.*"}, {"mails", "mail.*"}, {"emails", "mail.*"},
	{"mail", "outlook.*"}, {"email", "outlook.*"}, {"inbox", "outlook.*"}, {"mail", "webmail.*"},
	{"email", "webmail.*"}, {"mail", "app.fastmail.com"}, {"email", "app.fastmail.com"},
	{"gmail", "mail.google.com"}, {"calendar", "calendar.*"}, {"calendar", "outlook.*"},
	{"appointment", "calendar.*"}, {"appointments", "calendar.*"}, {"meeting", "calendar.*"},
	{"map", "maps.*"}, {"maps", "maps.*"}, {"contacts", "contacts.*"}, {"document", "docs.google.com"},
	{"spreadsheet", "docs.google.com"}, {"sheet", "docs.google.com"}, {"docs", "docs.google.com"},
	{"drive", "drive.google.com"}, {"translate", "translate.*"}, {"translate", "*.deepl.com"},
	{"google form", "docs.google.com/forms"}, {"google form", "forms.gle"}, {"gist", "gist.github.com"},
	{"twitter", "x.com"}, {"hacker news", "news.ycombinator.com"}, {"chatgpt", "chatgpt.com"},
	{"notes", "keep.google.com"}, {"notes", "*.notion.so"},
};

/* Programs, by what a command with them does. Any other is one that does its work here,
 * unless there is an address among its words. */
static const char going_out[] = "curl wget nc ncat netcat socat telnet ssh scp sftp ftp rsync rclone mail mailx sendmail "
	"msmtp mutt dig nslookup host drill ping xh http https aria2c lynx w3m";
/* The same, when they are given an address and not a file. */
static const char browsers[] = "xdg-open firefox chromium";
/* Those of them that copy files, to the last place named when that is on another computer. */
static const char copying_files[] = "scp rsync rclone sftp aws gsutil s3cmd";
/* What puts things on GitHub and GitLab. */
static const char forges[] = "gh glab";
/* With an address in their words nothing is fetched. */
static const char staying[] = "grep rg ag ack sed echo printf cat head tail less ls fd test [ sort uniq wc cut tr jq diff cmp "
	"touch mkdir cp mv rm ln cd export";
static const char staying_git[] = "commit add log grep diff show tag config status blame stash notes";
/* They run what is written behind them, or what they are given. */
static const char wrapping[] = "sudo doas env xargs timeout nohup nice ionice setsid stdbuf watch parallel find exec command "
	"builtin strace flock time";
static const char shells[] = "sh bash zsh fish dash ksh";
static const char interpreters[] = "sh bash zsh fish dash ksh eval source python python3 perl ruby node deno bun php lua";
/* What a program text says that goes to the network. */
static const char *const code_going_out[] = {
	"/dev/tcp", "urlopen", "requests.", "httpx", "aiohttp", "http.client", "socket", "smtplib", "fetch(", "net/http", "Net::HTTP",
	"LWP", "IO::Socket", "XMLHttpRequest", "axios", "curl", "wget",
};
/* What a file is read with to hand it on. */
static const char reading[] = "cat head tail tac nl base64 base32 xxd od hexdump strings sed grep rg awk cut tr jq sort zip tar gzip "
	"xz zstd gpg openssl find ls env printenv history pass secret-tool wl-paste xclip sqlite3 journalctl gh";
/* Commands that only somebody who was told to runs when a page says so. */
static const char dangerous[] = "sudo doas su rm dd shred chmod chown crontab systemctl systemd-run at ssh-keygen ssh-copy-id "
	"visudo usermod passwd mount";

/* Files that open doors; "*" as above, and every path begins with "/" here. They go
 * nowhere, nor does what stands in them, unless the owner names the file. */
static const char *const door_files[] = {
	"*/.ssh/*", "*/id_rsa*", "*/id_ed25519*", "*/id_ecdsa*", "*/.gnupg/*", "*.env", "*/.env.*", "*.kdbx", "*.pem", "*.key", "*.p12",
	"*.pfx", "*.gpg", "*/.netrc", "*/.pgpass", "*/.aws/credentials", "*/.kube/config", "*/.docker/config.json", "*/.npmrc",
	"*/.pypirc", "*/.git-credentials", "*/.config/gh/hosts.yml", "*/.cargo/credentials*", "*/cookies.sqlite", "*/logins.json",
	"*/key4.db", "*/etc/shadow", "*/.password-store/*", "*password*",
};
static const char *const no_door_files[] = {
	"*.pub", "*/known_hosts", "*.example", "*.sample", "*.template",
};
/* Program text and the like. The names in it are all over a project's web pages, so only
 * longer pieces of it are held back. */
static const char program_text[] = "c h cc cpp cxx hh hpp m mm rs go py pyi js mjs cjs jsx ts tsx vue svelte java kt scala swift cs "
	"rb php pl lua sh bash zsh fish zig nim hs ml ex exs erl clj el vim sql html css scss glsl wgsl frag vert comp cu metal s asm "
	"cmake build ninja mk gradle toml lock json xml yaml yml proto diff patch";
static const char program_files[] = "makefile cmakelists.txt meson.build meson.options dockerfile package.json go.mod go.sum "
	"requirements.txt pkgbuild";

/* Where a short text cannot reach a stranger: he cannot read what is searched for
 * or looked up there. A place is a host and the beginning of a path; "*" stands
 * for anything within the host, "$" for the end of the path. */
static const char *const known_places[] = {
	/* searching */
	"www.google.*/$", "www.bing.com/$", "www.ecosia.org/$", "search.brave.com/$", "kagi.com/$",
	"www.google.*/search", "google.*/search", "duckduckgo.com/", "html.duckduckgo.com/", "www.bing.com/search",
	"www.startpage.com/", "startpage.com/", "www.ecosia.org/search", "search.brave.com/search", "kagi.com/search",
	"www.qwant.com/", "search.yahoo.com/search", "scholar.google.*/scholar",
	/* maps and the way there */
	"www.google.*/maps", "maps.google.*/", "www.openstreetmap.org/", "nominatim.openstreetmap.org/",
	"www.bing.com/maps", "maps.apple.com/", "wego.here.com/", "www.bahn.de/", "int.bahn.de/", "www.sbb.ch/",
	"www.oebb.at/", "www.thetrainline.com/", "www.rome2rio.com/", "www.flightradar24.com/", "wttr.in/",
	/* looking up */
	"*.wikipedia.org/w", "*.wiktionary.org/w", "www.wikidata.org/w", "translate.google.*/?",
	"www.deepl.com/", "www.linguee.com/", "dict.leo.org/", "www.dict.cc/", "www.merriam-webster.com/",
	"www.imdb.com/find", "www.discogs.com/search", "musicbrainz.org/search", "www.goodreads.com/search",
	"archlinux.org/packages", "aur.archlinux.org/packages", "wiki.archlinux.org/", "github.com/search",
	"stackoverflow.com/search", "developer.mozilla.org/", "pypi.org/search", "www.npmjs.com/search",
	"www.youtube.com/results", "open.spotify.com/search", "arxiv.org/search", "www.wolframalpha.com/input",
	/* parcels */
	"www.dhl.*/", "www.dhl.com/", "www.ups.com/", "www.fedex.com/", "www.dpd.com/", "tracking.dpd.*/",
	"www.myhermes.*/", "gls-group.eu/", "gls-group.com/", "www.usps.com/", "tools.usps.com/", "www.royalmail.com/",
	"www.post.at/", "service.post.ch/", "www.17track.net/", "t.17track.net/",
	/* shops: their search */
	"www.amazon.*/s", "www.ebay.*/sch", "www.idealo.*/", "geizhals.*/", "www.etsy.com/search", "www.ikea.com/",
	"www.thomann.de/", "www.alibaba.com/trade/search", "www.abebooks.*/servlet/SearchResults",
	"www.booking.com/searchresults", "www.airbnb.*/s", "www.tripadvisor.*/Search",
};

/* The same for pages that are only opened, not written into: what a program is made with,
 * and where its text is kept. */
static const char *const reference_places[] = {
	"github.com/", "raw.githubusercontent.com/", "api.github.com/", "gitlab.com/", "codeberg.org/", "sourceforge.net/", "docs.rs/",
	"crates.io/", "lib.rs/", "doc.rust-lang.org/", "docs.python.org/", "pypi.org/", "www.npmjs.com/", "registry.npmjs.org/",
	"nodejs.org/", "pkg.go.dev/", "go.dev/", "en.cppreference.com/", "man7.org/", "man.archlinux.org/", "archlinux.org/",
	"aur.archlinux.org/", "www.kernel.org/", "docs.kernel.org/", "stackoverflow.com/", "hackage.haskell.org/", "rubygems.org/",
	"www.gnu.org/", "gcc.gnu.org/", "cmake.org/", "docs.gradle.org/", "learn.microsoft.com/", "huggingface.co/",
};

enum {
	known_most = 200, /* letters that may go to a known place at once */
	piece_private = 12, /* letters in a row, common words not counted, that make a piece of what was read */
	piece_unsure = 24,
	piece_command = 16,
	piece_words = 3, /* and so many words in files and in what commands say: a name of many parts is on every page about it */
	read_most = 16 * 1024 * 1024, /* bytes of what was read that are remembered; the oldest goes first */
};

/* Hosts whose pages are the owner's own business. "*" as above. */
static const char *const private_hosts[] = {
	"mail.*", "webmail.*", "*.mail.*", "outlook.*", "calendar.*", "contacts.*", "drive.*", "docs.google.com",
	"keep.google.com", "photos.*", "messages.*", "web.whatsapp.com", "web.telegram.org", "app.slack.com",
	"discord.com", "app.element.io", "*.icloud.com", "app.fastmail.com", "myaccount.*", "accounts.*",
	"banking.*", "*.banking.*", "my.*", "localhost", "*.localhost", "*.local", "*.lan", "*.home", "*.home.arpa",
	"*.internal", "127.*", "10.*", "192.168.*", "[*",
};

#endif
