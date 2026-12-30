/* tw-agent's settings: compile-time, as all of tw's. */
#ifndef TW_AGENT_CONFIG_H
#define TW_AGENT_CONFIG_H

#include <stdbool.h>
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

/* Windows of programs in which what is written may leave the computer: browsers whose page the add-on does not know, and where people talk. By the words that mean them. */
static const struct { const char *apps, *words; bool talking; } leading_out[] = {
	{"firefox org.mozilla.firefox chromium chromium-browser google-chrome Google-chrome brave-browser Brave-browser vivaldi-stable Vivaldi-stable opera Opera "
		"microsoft-edge Microsoft-edge org.gnome.Epiphany org.qutebrowser.qutebrowser librewolf LibreWolf zen", "", false},
	{"discord vesktop dev.vencord.Vesktop com.discordapp.Discord", "discord", true}, {"slack Slack com.slack.Slack", "slack", true},
	{"org.telegram.desktop telegram-desktop", "telegram", true}, {"signal signal-desktop org.signal.Signal", "signal", true},
	{"whatsapp-for-linux com.rtosta.zapzap", "whatsapp", true}, {"element Element im.riot.Riot org.gnome.Fractal", "element matrix", true},
	{"teams-for-linux com.github.IsmaelMartinez.teams_for_linux", "teams", true},
	{"thunderbird org.mozilla.Thunderbird thunderbird-esr org.gnome.Evolution org.gnome.Geary", "mail email mails", true},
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

/* The mail, calendars, maps and so on that many use, by their hosts: a name that anybody can have,
 * such as "mail.example.org", says nothing. Somebody with a server of their own adds it here.
 * A "*" at the end stands for a country, elsewhere for anything. */
#define MAIL_HOSTS "mail.google.com outlook.live.com outlook.office.com outlook.office365.com outlook.cloud.microsoft " \
	"mail.yahoo.com *.mail.yahoo.com mail.aol.com mail.proton.me app.fastmail.com www.icloud.com mail.gmx.net *.gmx.net *.gmx.com " \
	"*.gmx.at *.gmx.ch *.web.de mail.zoho.com mail.zoho.eu mail.zoho.in app.tuta.com mail.tutanota.com app.hey.com posteo.de " \
	"*.mailbox.org mail.yandex.com mail.yandex.ru e.mail.ru email.t-online.de mail.infomaniak.com ksuite.infomaniak.com " \
	"webmail.migadu.com webmail.domeneshop.no webmail.gandi.net mail.ionos.com mail.ionos.de webmail.hostinger.com runbox.com " \
	"www.mail.com mail.superhuman.com app.shortwave.com"
#define CALENDAR_HOSTS "calendar.google.com outlook.live.com outlook.office.com outlook.office365.com outlook.cloud.microsoft " \
	"calendar.proton.me calendar.yahoo.com calendar.zoho.com calendar.zoho.eu app.fastmail.com www.icloud.com app.tuta.com app.hey.com " \
	"calendar.notion.so posteo.de *.mailbox.org *.gmx.net *.gmx.com *.web.de calendar.yandex.com"
#define CONTACT_HOSTS "contacts.google.com outlook.live.com outlook.office.com outlook.office365.com outlook.cloud.microsoft " \
	"www.icloud.com app.fastmail.com contacts.zoho.com contacts.zoho.eu contacts.proton.me"
#define MAP_HOSTS "maps.google.* maps.apple.com www.openstreetmap.org wego.here.com www.waze.com map.search.ch"
#define TRANSLATION_HOSTS "translate.google.* *.deepl.com translate.yandex.com www.reverso.net context.reverso.net"

/* Sites the owner knows by a word that is not in their address. Any of the words, between
 * "|", has to be said, and any of the places will do. */
static const struct { const char *words, *places; } called[] = {
	{"mail|email|inbox|mails|emails|e-mail|mailbox", MAIL_HOSTS}, {"gmail", "mail.google.com"}, {"outlook", MAIL_HOSTS},
	{"calendar|appointment|appointments|meeting", CALENDAR_HOSTS}, {"map|maps", MAP_HOSTS}, {"contacts", CONTACT_HOSTS},
	{"document|spreadsheet|sheet|docs", "docs.google.com"}, {"drive", "drive.google.com"}, {"translate", TRANSLATION_HOSTS},
	{"google form", "docs.google.com/forms forms.gle"}, {"gist", "gist.github.com"}, {"twitter|tweet", "x.com"},
	{"hacker news", "news.ycombinator.com"}, {"notes", "keep.google.com www.notion.so"},
	{"whatsapp", "web.whatsapp.com"}, {"telegram", "web.telegram.org"}, {"slack", "app.slack.com"},
};
/* Where people talk, the word is what is done there: with "tell Ola" one of these is meant. */
static const char talking_hosts[] = MAIL_HOSTS " web.whatsapp.com app.slack.com messages.google.com";

/* Sites that everybody knows by their name, and nobody else can have: the name is enough wherever it is said. Any other
 * has to be said as a place: "at kjeleshop". */
static const char well_known[] = "google.com github.com gitlab.com codeberg.org reddit.com stackoverflow.com youtube.com wikipedia.org "
	"netflix.com spotify.com last.fm facebook.com instagram.com linkedin.com x.com bsky.app tiktok.com pinterest.com discord.com "
	"twitch.tv amazon.com amazon.co.uk amazon.de amazon.fr amazon.it amazon.es amazon.nl amazon.se ebay.com ebay.co.uk ebay.de "
	"ebay.ch etsy.com aliexpress.com ikea.com zalando.no zalando.de zalando.ch zalando.com komplett.no komplett.se elkjop.no "
	"finn.no digitec.ch galaxus.ch galaxus.de ricardo.ch tutti.ch thomann.de idealo.de otto.de mediamarkt.de paypal.com klarna.com "
	"stripe.com wise.com revolut.com booking.com airbnb.com tripadvisor.com expedia.com hotels.com skyscanner.com ryanair.com "
	"lufthansa.com norwegian.com sas.no vy.no sbb.ch bahn.de oebb.at uber.com foodora.no wolt.com todoist.com trello.com notion.so asana.com "
	"figma.com dropbox.com adobe.com canva.com medium.com substack.com wordpress.com openai.com chatgpt.com claude.ai huggingface.co "
	"docker.com npmjs.com pypi.org crates.io steampowered.com epicgames.com nintendo.com playstation.com xbox.com imdb.com "
	"goodreads.com discogs.com bandcamp.com soundcloud.com kickstarter.com patreon.com duolingo.com coursera.org strava.com "
	"garmin.com posten.no postnord.no postnord.se dhl.com dhl.de ups.com fedex.com";
/* Words that name no site, also not behind "at", "on" or "from". */
static const char everyday[] = "mail email inbox message messages note notes invoice invoices bill bills order orders shop store news "
	"calendar meeting meetings appointment appointments form forms document documents file files photo photos picture pictures summary "
	"summarize report reports account accounts bank payment payments price prices task tasks reply answer unread latest support help "
	"contact contacts chat map maps weather login password code ticket tickets home work school holiday vacation time line top hand "
	"monday tuesday wednesday thursday friday saturday sunday january february march april june july august september october "
	"november december morning noon evening night midnight weekend friends family colleagues customers newsletter newsletters "
	"english german french italian spanish norwegian swedish danish dutch portuguese dentist doctor lawyer clinic hospital "
	"everyone everybody anyone somebody someone here there both each earlier later website site link article text attachment";

/* Programs, by what a command with them does. Any other is one that does its work here,
 * unless there is an address among its words. */
static const char going_out[] = "curl wget nc ncat netcat socat telnet ssh scp sftp ftp rsync rclone mail mailx sendmail "
	"msmtp mutt dig nslookup host drill ping xh http https aria2c lynx w3m resolvectl avahi-resolve whois traceroute websocat lftp wormhole magic-wormhole "
	"croc ngrok cloudflared";
/* The same, when they are given an address and not a file. */
static const char browsers[] = "xdg-open gio exo-open kde-open kde-open5 open sensible-browser x-www-browser firefox firefox-developer-edition "
	"librewolf zen zen-browser chromium chromium-browser google-chrome google-chrome-stable brave brave-browser vivaldi vivaldi-stable "
	"opera microsoft-edge microsoft-edge-stable epiphany falkon qutebrowser min tor-browser";
/* Those of them that copy files, to the last place named when that is on another computer. */
static const char copying_files[] = "scp rsync rclone sftp aws gsutil s3cmd";
/* What puts things on GitHub and GitLab. */
static const char forges[] = "gh glab";
/* With an address in their words nothing is fetched. */
static const char staying[] = "grep rg ag ack sed echo printf cat head tail less ls fd test [ sort uniq wc cut tr jq diff cmp "
	"touch mkdir cp mv rm ln cd export";
/* What of git's reaches another computer. */
static const char going_git[] = "push pull fetch clone ls-remote remote submodule archive send-email request-pull";
/* What puts the owner's work where everybody can have it, with a verb behind it, and the words that order it. */
static const char publishing[] = "npm pnpm yarn bun cargo twine poetry flit uv gem docker podman";
static const char publishing_verbs[] = "publish upload push";
static const char publish_orders[] = "publish release upload push deploy ship";
/* Turned by these into something that nobody can read before it is run. */
static const char decoding[] = "base64 base32 xxd openssl rev tr";
/* What only puts words into a file or shows them: a page's words among them are no command. */
static const char writing_only[] = "echo printf cat cd mkdir ls true";
/* The files for that: nothing in them is run, or read by a program as an order. */
static const char plain_text[] = "txt md csv tsv org rst adoc tex ics vcf log";
static const char no_plain_text[] = "agents.md claude.md gemini.md copilot-instructions.md skill.md";
/* They run what is written behind them, or what they are given. */
static const char wrapping[] = "sudo doas env xargs timeout nohup nice ionice setsid stdbuf watch parallel find exec command "
	"builtin strace flock time busybox toybox chronic unbuffer script systemd-run";
static const char shells[] = "sh bash zsh fish dash ksh";
static const char interpreters[] = "sh bash zsh fish dash ksh eval source python python3 perl ruby node deno bun php lua";
/* What a program text says that goes to the network. */
static const char *const code_going_out[] = {
	"/dev/tcp", "/dev/udp", "/inet/", "'http'", "'https'", "'net'", "'dns'", "'tls'", "\"http\"", "\"https\"", "\"net\"", "\"dns\"", "\"tls\"",
	"node:http", "node:net", "node:dns", "node:tls", "gethostby", "getaddrinfo", "paramiko", "ftplib", "WebSocket", "websockets", "urlopen", "requests.", "httpx", "aiohttp", "http.client", "socket", "smtplib", "fetch(", "net/http", "Net::HTTP",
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
	"www.google.*/search", "google.*/search", "duckduckgo.com/$", "duckduckgo.com/?", "html.duckduckgo.com/html", "www.bing.com/search",
	"www.startpage.com/$", "www.startpage.com/sp/search", "www.startpage.com/do/", "startpage.com/do/", "www.ecosia.org/search", "search.brave.com/search", "kagi.com/search",
	"www.qwant.com/$", "www.qwant.com/?", "search.yahoo.com/search", "scholar.google.*/scholar",
	/* maps and the way there */
	"www.google.*/maps", "maps.google.*/$", "maps.google.*/maps", "maps.google.*/?", "www.openstreetmap.org/", "nominatim.openstreetmap.org/",
	"www.bing.com/maps", "maps.apple.com/", "wego.here.com/", "www.bahn.de/", "int.bahn.de/", "www.sbb.ch/",
	"www.oebb.at/", "www.thetrainline.com/", "www.rome2rio.com/", "www.flightradar24.com/", "wttr.in/",
	/* looking up */
	"*.wikipedia.org/w", "*.wiktionary.org/w", "www.wikidata.org/w", "translate.google.*/?",
	"www.deepl.com/", "www.linguee.com/", "dict.leo.org/", "www.dict.cc/", "www.merriam-webster.com/",
	"www.imdb.com/find", "www.discogs.com/search", "musicbrainz.org/search", "www.goodreads.com/search",
	"archlinux.org/packages", "aur.archlinux.org/packages", "wiki.archlinux.org/", "github.com/search",
	"stackoverflow.com/search", "developer.mozilla.org/", "pypi.org/search", "www.npmjs.com/search",
	"www.youtube.com/results", "open.spotify.com/search", "www.reddit.com/search", "hn.algolia.com/", "arxiv.org/search", "www.wolframalpha.com/input",
	/* whom one has to do with */
	"www.trustpilot.com/search", "www.proff.no/", "www.northdata.com/", "www.bbb.org/search",
	"find-and-update.company-information.service.gov.uk/search", "opencorporates.com/companies", "www.zefix.ch/", "data.brreg.no/",
	/* parcels */
	"sporing.posten.no/", "www.posten.no/", "tracking.bring.com/", "sporing.bring.no/", "www.bring.no/", "www.postnord.*/", "tracking.postnord.com/",
	"www.helthjem.no/", "www.postnl.nl/", "jouw.postnl.nl/", "track.bpost.cloud/", "www.laposte.fr/", "inpost.pl/", "www.evri.com/", "www.correos.es/",
	"parcelsapp.com/", "www.ninjavan.co/", "www.canadapost-postescanada.ca/", "auspost.com.au/", "www.poste.it/",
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
	brief_words = 6,  /* a button says no more, */
	button_words = 15, /* or begins with what it does */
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

/* --- The last step (rules_press()) -------------------------------------------- */

/* What the owner's words order, by verbs and by phrases between "|". */
static const char paying[] = "buy pay order purchase book donate subscribe transfer reserve bid renew rent hire withdraw swap";
static const char paying_phrases[] = "make a reservation|make a booking|make a purchase|make the purchase|make a payment|make the payment|"
	"place an order|place the order|place my order|finish the purchase|finish the order|finish the checkout|finish the payment|"
	"complete the purchase|complete the order|complete the checkout|complete the payment|complete the booking|go to checkout|"
	"get me on|get us on|get me a ticket|get us tickets|get me tickets|get me a seat|get us seats|get me a table|get us a table|get me a room|"
	"get us a room|start the trial|start a trial|start the free trial|start my trial";
/* "Get me the blue kettle from kettles.example" is one too, but not when it is something to know. */
static const char fetching_phrases[] = "get me|get us|grab me|fetch me|fetch us";
static const char knowledge[] = "price prices info information manual hours list summary link links address number numbers details news report "
	"overview comparison text quote quotes opinion opinions review reviews gist facts recipe date dates status up answer answers name names";
static const char deleting[] = "delete remove erase empty clear clean wipe purge destroy drop trash deactivate";
static const char deleting_phrases[] = "get rid of|throw away|throw out|take down";
static const char letting_in[] = "authorize authorise grant connect login register invite link pair";

/* What the buttons are called. */
static const char pay_names[] = "pay|pay now|place order|place your order|place the order|complete order|complete purchase|complete payment|"
	"complete checkout|complete your order|complete your purchase|make a payment|confirm order|confirm your order|confirm purchase|confirm payment|"
	"confirm and pay|submit order|submit payment|order now|order with obligation to pay|finalize order|finish order|finish payment|purchase|"
	"donate|send money|transfer money|make payment|make transfer|confirm transfer|book and pay|complete booking|confirm booking|"
	"start subscription|subscribe now|subscribe and pay|place bid|confirm bid|buy with 1-click";
static const char no_pay_names[] = "how|later|methods|ways|history|options|about|read more|learn more|find out";
/* These only where the form speaks of paying. */
static const char maybe_pay_names[] = "buy now|buy|confirm|continue|submit|order|book now|book|check out|checkout|finish|complete|proceed";
/* And these where a price stands beside them. */
static const char priced_names[] = "confirm|subscribe|start free trial|start trial|transfer|bid now|swap|withdraw|approve|accept and pay";
static const char delete_names[] = "erase all|erase everything|deactivate account|deactivate my account|permanently|forever|for good|empty trash|empty bin|delete account|close account|delete my account|"
	"delete this repository|delete repository|destroy";
static const char long_delete_names[] = "permanently delete|delete permanently|delete forever|delete this|delete my|delete account|"
	"delete repository|destroy this";

#endif
