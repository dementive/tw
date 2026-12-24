/*
 * tw-sleep: sends the machine to sleep, for as long as nobody is there.
 *
 *   tw-sleep       what tw runs once nobody has touched the machine for a
 *                  while (sleep_command in src/config.h), and ends as soon as
 *                  somebody does
 *   -d             say what it does, on stderr
 *   -s <seconds>   how long the machine stays up after the last work, and
 *                  after waking (default 120)
 *
 * Whoever works holds that off the way systemd has it, with an inhibitor for
 * "idle" or "sleep" (`systemd-inhibit --what=idle <command>`), and this
 * program knows none of them. It also waits while the processor is at work or
 * sound plays, for the build or the music nobody thought of saying so for.
 *
 * Woken by the clock or over the network, the machine has something to do and
 * nobody sits at it: the screens stay dark, and it sleeps again once that is
 * done. Woken by anything else, it was a person: this program exits with 0,
 * and tw turns the screens on. Anything but 0 says that it could not do its
 * work.
 *
 * It waits on the system bus, where logind tells of inhibitors and of sleep:
 * no wakeups but one a minute while a machine nobody is at is at work.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "dbus.h"
#include "say.h"

enum {
	busy_wait_ms = 60000,  /* between looks at a machine that is at work */
	retry_ms = 600000,     /* after logind refused */
	answer_ms = 25000,     /* a question logind does not answer */
	alarm_late_s = 60,     /* how long after its alarm a machine is up */
};

#define LOGIND "org.freedesktop.login1"
#define LOGIND_PATH "/org/freedesktop/login1"
#define LOGIND_MANAGER "org.freedesktop.login1.Manager"

static int settle_ms = 120000;
static const char *sys = "/sys", *proc = "/proc"; /* the tests' own, for them */

static bool held = true;   /* somebody holds sleep off, or that is not known yet */
static bool asking;        /* whether they do */
static bool ask_again;
static bool sleeping;      /* logind was asked, or says it is about to */
static int64_t due_ms;     /* not before this */
static int64_t asked_ms;
static bool person;        /* woke the machine */
static bool lost;

/* Stands still while the machine sleeps. */
static int64_t now_ms(void) {
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static bool line_read(const char *path, char *line, size_t size) {
	FILE *stream = fopen(path, "r");
	bool found = stream != NULL && fgets(line, (int)size, stream) != NULL;
	if (stream != NULL) {
		fclose(stream);
	}
	line[found ? strcspn(line, "\n") : 0] = '\0';
	return found;
}

/* --- Whether the machine is at work ------------------------------------------- */

/* A sound card that plays: /proc/asound/card0/pcm0p/sub0/status says RUNNING. */
static bool sound_plays(void) {
	char dir[512], path[2048], line[64];
	snprintf(dir, sizeof(dir), "%s/asound", proc);
	DIR *cards = opendir(dir);
	struct dirent *card, *device;
	bool plays = false;
	while (cards != NULL && !plays && (card = readdir(cards)) != NULL) {
		if (strncmp(card->d_name, "card", 4) != 0 || strlen(card->d_name) > 32) {
			continue;
		}
		snprintf(dir, sizeof(dir), "%s/asound/%s", proc, card->d_name);
		DIR *devices = opendir(dir); /* NULL for the file "cards" */
		while (devices != NULL && !plays && (device = readdir(devices)) != NULL) {
			size_t length = strlen(device->d_name);
			if (strncmp(device->d_name, "pcm", 3) != 0 || device->d_name[length - 1] != 'p') {
				continue;
			}
			/* The first of its streams: desktop sound servers use no other. */
			snprintf(path, sizeof(path), "%s/%s/sub0/status", dir, device->d_name);
			plays = line_read(path, line, sizeof(line)) && strstr(line, "RUNNING") != NULL;
		}
		if (devices != NULL) {
			closedir(devices);
		}
	}
	if (cards != NULL) {
		closedir(cards);
	}
	return plays;
}

/* One program at work or more, over the last minute. */
static bool processor_works(void) {
	char path[512], line[64];
	snprintf(path, sizeof(path), "%s/loadavg", proc);
	return line_read(path, line, sizeof(line)) && strtod(line, NULL) >= 0.9;
}

/* --- Whether it would live through sleep ----------------------------------------- */

/* The system's own disk hangs on USB, which loses its power in sleep: the disk
 * comes back as another, and the running system has none. */
static bool disk_on_usb(void) {
	char path[2048], line[1024], where[512], source[512] = "";
	snprintf(path, sizeof(path), "%s/self/mountinfo", proc);
	FILE *stream = fopen(path, "r");
	while (stream != NULL && fgets(line, sizeof(line), stream) != NULL) {
		/* 29 1 259:5 / / rw,relatime shared:1 - xfs /dev/nvme0n1p5 rw */
		const char *rest = strstr(line, " - ");
		if (rest != NULL && sscanf(line, "%*s %*s %*s %*s %511s", where) == 1 &&
				strcmp(where, "/") == 0) {
			(void)sscanf(rest, " - %*s %511s", source);
		}
	}
	if (stream != NULL) {
		fclose(stream);
	}
	/* A disk by another name (/dev/mapper/..., /dev/disk/...) is a link. */
	char *real = realpath(source, NULL);
	const char *device = real != NULL ? real : source, *name = strrchr(device, '/');
	snprintf(path, sizeof(path), "%s/class/block/%s", sys, name != NULL ? name + 1 : device);
	free(real);
	char *place = name != NULL ? realpath(path, NULL) : NULL;
	bool found = place != NULL && strstr(place, "/usb") != NULL;
	free(place);
	return found;
}

/* --- What woke it --------------------------------------------------------------- */

/* The clock's alarm has just gone by. The kernel goes on telling when it was
 * set for, in the clock's own time, whichever zone that is in. */
static bool clock_woke(void) {
	char path[512], line[128], date[2][32] = {"", ""}, at[2][32] = {"", ""};
	snprintf(path, sizeof(path), "%s/driver/rtc", proc);
	FILE *stream = fopen(path, "r");
	while (stream != NULL && fgets(line, sizeof(line), stream) != NULL) {
		(void)(sscanf(line, "rtc_date : %31s", date[0]) == 1 ||
			sscanf(line, "rtc_time : %31s", at[0]) == 1 ||
			sscanf(line, "alrm_date : %31s", date[1]) == 1 ||
			sscanf(line, "alrm_time : %31s", at[1]) == 1);
	}
	if (stream != NULL) {
		fclose(stream);
	}
	time_t when[2];
	for (int i = 0; i < 2; i++) {
		struct tm tm = {0};
		if (sscanf(date[i], "%d-%d-%d", &tm.tm_year, &tm.tm_mon, &tm.tm_mday) != 3 ||
				sscanf(at[i], "%d:%d:%d", &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 3) {
			return false;
		}
		tm.tm_year -= 1900;
		tm.tm_mon -= 1;
		when[i] = timegm(&tm);
	}
	return when[0] >= when[1] && when[0] - when[1] <= alarm_late_s;
}

/* The interrupt that woke it is of a PCI port with a network card behind it. */
static bool network_woke(void) {
	char path[2048], line[128];
	snprintf(path, sizeof(path), "%s/power/pm_wakeup_irq", sys);
	if (!line_read(path, line, sizeof(line))) {
		return false; /* none was noted */
	}
	int irq = atoi(line);
	snprintf(path, sizeof(path), "%s/kernel/irq/%d/chip_name", sys, irq);
	/* "IR-PCI-MSI-0000:00:1c.0": the port is what follows the last dash. */
	const char *port = line_read(path, line, sizeof(line)) ? strrchr(line, '-') : NULL;
	if (port == NULL) {
		return false;
	}
	char dir[1024];
	snprintf(dir, sizeof(dir), "%s/bus/pci/devices/%s", sys, port + 1);
	DIR *devices = opendir(dir);
	struct dirent *device;
	bool found = false;
	while (devices != NULL && !found && (device = readdir(devices)) != NULL) {
		if (strlen(device->d_name) > 64) {
			continue;
		}
		snprintf(path, sizeof(path), "%s/%s/class", dir, device->d_name);
		char class[32];
		found = device->d_name[0] != '.' && line_read(path, class, sizeof(class)) &&
			strncmp(class, "0x02", 4) == 0;
	}
	if (devices != NULL) {
		closedir(devices);
	}
	return found;
}

static void woke(void) {
	sleeping = false;
	due_ms = now_ms() + settle_ms;
	bool by_clock = clock_woke();
	if (by_clock || network_woke()) {
		say("woken by the %s", by_clock ? "clock" : "network");
	} else {
		say("woken by a person");
		person = true;
	}
}

/* --- logind -------------------------------------------------------------------- */

static void held_ask(void);

/* "sleep:idle:handle-lid-switch", say. */
static bool names_sleep(const char *what) {
	while (*what != '\0') {
		size_t length = strcspn(what, ":");
		if ((length == 5 && strncmp(what, "sleep", 5) == 0) ||
				(length == 4 && strncmp(what, "idle", 4) == 0)) {
			return true;
		}
		what += length + (what[length] == ':');
	}
	return false;
}

static void held_answer(const struct bus_message *reply, void *data) {
	(void)data;
	asking = false;
	if (reply == NULL || reply->type != BUS_RETURN) {
		say("logind does not say who holds sleep off");
		lost = true;
		return;
	}
	struct bus_reader body = reply->body;
	bus_read_signature(&body);
	const char *what = bus_read_string(&body);
	bool now = body.failed || names_sleep(what);
	if (held && !now && due_ms != 0) {
		/* The last work has just ended. Not so at the first answer: then
		 * nobody has been there for long already. */
		due_ms = now_ms() + settle_ms;
	}
	if (now != held) {
		say("%s", now ? "held off" : "free to sleep");
	}
	if (due_ms == 0) {
		due_ms = 1;
	}
	held = now;
	if (ask_again) {
		held_ask();
	}
}

static void held_ask(void) {
	if (asking) {
		ask_again = true;
		return;
	}
	ask_again = false;
	asking = true;
	asked_ms = now_ms();
	struct bus_writer *call = dbus_call(LOGIND, LOGIND_PATH,
		"org.freedesktop.DBus.Properties", "Get", "ss");
	bus_write_string(call, LOGIND_MANAGER);
	bus_write_string(call, "BlockInhibited");
	dbus_send(held_answer, NULL);
}

static void suspend_answer(const struct bus_message *reply, void *data) {
	(void)data;
	if (reply != NULL && reply->type == BUS_RETURN) {
		return; /* on its way: PrepareForSleep tells of the rest */
	}
	say("logind refused");
	sleeping = false;
	due_ms = now_ms() + retry_ms;
}

static void suspend(void) {
	say("to sleep");
	sleeping = true;
	struct bus_writer *call = dbus_call(LOGIND, LOGIND_PATH, LOGIND_MANAGER, "Suspend", "b");
	bus_write_u32(call, 0); /* nobody is there to be asked for a password */
	dbus_send(suspend_answer, NULL);
}

static void incoming(const struct bus_message *message) {
	if (message->type != BUS_SIGNAL) {
		return;
	}
	if (strcmp(message->member, "PropertiesChanged") == 0) {
		held_ask();
	} else if (strcmp(message->member, "PrepareForSleep") == 0) {
		struct bus_reader body = message->body;
		if (bus_read_u32(&body) != 0) {
			sleeping = true;
		} else {
			woke();
		}
	}
}

static void gone(int fd) {
	(void)fd;
	lost = true;
}

int main(int argc, char *argv[]) {
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-d") == 0) {
			verbose = true;
		} else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc && atoi(argv[i + 1]) > 0) {
			settle_ms = atoi(argv[++i]) * 1000;
		} else {
			fprintf(stderr, "usage: %s [-d] [-s seconds]\n"
				"Sends the machine to sleep once nothing holds that off.\n", argv[0]);
			return 2;
		}
	}
	sys = getenv("TW_SYS") != NULL ? getenv("TW_SYS") : sys;
	proc = getenv("TW_PROC") != NULL ? getenv("TW_PROC") : proc;
	if (disk_on_usb()) {
		fprintf(stderr, "tw-sleep: the system runs from a USB drive, which sleep takes away\n");
		return 1;
	}
	if (!dbus_open(DBUS_SYSTEM, incoming, gone)) {
		fprintf(stderr, "tw-sleep: no system bus\n");
		return 1;
	}
	dbus_match("type='signal',sender='" LOGIND "',path='" LOGIND_PATH "',"
		"interface='org.freedesktop.DBus.Properties',member='PropertiesChanged'");
	dbus_match("type='signal',sender='" LOGIND "',path='" LOGIND_PATH "',"
		"interface='" LOGIND_MANAGER "',member='PrepareForSleep'");
	held_ask();

	while (!lost && !person) {
		int64_t now = now_ms(), wait = -1;
		if (asking) {
			wait = asked_ms + answer_ms - now;
			if (wait <= 0) {
				break;
			}
		} else if (!held && !sleeping) {
			if (now >= due_ms && (processor_works() || sound_plays())) {
				say("the machine is at work");
				due_ms = now + busy_wait_ms;
			}
			if (now >= due_ms) {
				suspend();
				continue;
			}
			wait = due_ms - now;
		}
		struct pollfd bus = {dbus_fd(), POLLIN, 0};
		int ready = poll(&bus, 1, (int)wait);
		if ((ready < 0 && errno != EINTR) || (ready > 0 && !dbus_read())) {
			break;
		}
	}
	dbus_close();
	if (!person) {
		fprintf(stderr, "tw-sleep: logind is gone or does not answer\n");
	}
	return person ? 0 : 1;
}
