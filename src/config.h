/*
 * Compile-time configuration: edit and rebuild.
 *
 * There is deliberately no config parser, so configuration costs no code,
 * no memory and no startup time.
 *
 * What depends on the machine (its screens) is not in this file but in machines.h, an entry per machine, which tw picks
 * as it starts.
 */
#ifndef TW_CONFIG_H
#define TW_CONFIG_H

#include <linux/input-event-codes.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_output_layout.h>
#include <xkbcommon/xkbcommon.h>

#include "tw.h"

/* --- Layout ------------------------------------------------------------------ */

/* Space between windows and around them, in logical pixels. 0: windows touch
 * each other and the screen edges. Windows have no borders either. */
static const int gap = 0;

/* Column widths as fractions of the output, cycled with Mod+R. */
static const struct tw_fraction column_widths[] = {{1, 3}, {1, 2}, {2, 3}};
static const size_t default_column_width = 1; /* index into column_widths */

/*
 * Mod+= and Mod+- make the focused column one step wider or narrower: this
 * fraction of the output, between one step and the whole output. Mod+R still
 * cycles through column_widths, Mod+Ctrl+F widens the column to the room the
 * others in view leave, and Mod+C centres it.
 */
static const struct tw_fraction resize_step = {1, 10};

/*
 * What a window is told when it first appears. The first rule whose app_id
 * (exactly) and title (a part of it) match is used; a rule leaves out what it
 * has no say in. `floating`: a dialog, centred at the size its program
 * chooses. `workspace`: 1 to 9, or 10 for the scratchpad (Mod+S). `output`: a
 * monitor, by connector ("eDP-1") or by its own name ("<make> <model>", as in
 * machines.h); one that is not here is the focused one. A window sent to
 * another workspace or monitor opens there without taking the focus from the
 * one in view. `width`: its column's width as a fraction of the output.
 * `maximized`: its column as wide as the output. `centered`: its column
 * opens centred, as Mod+C would. `unfocused`: it opens without
 * taking the focus (beside the focused column, or alone). `inhibit_idle`: the
 * screen is kept on while the window is on it, for a program that does not
 * ask (a fullscreen window already does). `pin`, for a floating window: it
 * stays in that corner of its monitor whichever workspace is shown, and is
 * hidden while a window there is fullscreen; Mod and the left button drop it
 * in another corner. Only what a program has set by its
 * first commit counts: look at what it says with `tw -d`, which logs each
 * window's app_id as it maps.
 */
static const struct tw_rule window_rules[] = {
	/* app_id                        title                 what */
	{.app_id = "scratch",                                          .workspace = TW_SCRATCH + 1,
	 .width = {2, 3}, .centered = true}, /* the scratchpad's terminal, Mod+Shift+T */
	{.app_id = "firefox", .title = "Picture-in-Picture",  .floating = true,
	 .pin = TW_PIN_BOTTOM_RIGHT, .unfocused = true},
	{.app_id = "org.pulseaudio.pavucontrol",              .floating = true},
	{.app_id = "tw-shot",                                 .maximized = true}, /* its editor */
	/* Not the app_id of any program: what tests/rules.sh opens to see each
	 * of the fields above at work. */
	{.app_id = "tw.test.maximized",                       .maximized = true},
	{.app_id = "tw.test.unfocused",                       .unfocused = true},
	{.app_id = "tw.test.unfocused-dialog",                .unfocused = true, .floating = true},
	{.app_id = "tw.test.idle",                            .inhibit_idle = true},
	{.app_id = "tw.test.output",                          .output = "HEADLESS-2"},
	{.app_id = "tw.test.output-workspace",                .output = "HEADLESS-2", .workspace = 4},
};

/*
 * Stiffness of the spring that glides the strip to its place. Higher is
 * snappier (niri uses 800); 0 turns the animation off and the strip jumps.
 * Nothing is drawn or computed once the strip has arrived.
 */
static const int scroll_stiffness = 800;

/*
 * How much the strip's glide is damped, in thousandths of critical damping.
 * 1000 lands on its place and stops; less overshoots it a little and settles
 * back (800 is about 1.5% past, 9 pixels on a 600 pixel scroll). It also takes
 * a few more frames to settle, so a lower figure costs a little more.
 */
static const int scroll_damping = 800;

/*
 * A touchpad swipe, or the strip held with Mod and the mouse, pulled past the
 * first or last column resists more and more: this many pixels past the end,
 * half of the movement is taken. The strip springs back when let go. 0: no
 * resistance.
 */
static const int swipe_rubber = 120;

/*
 * How long, in milliseconds, columns take to slide to their places when one
 * opens, closes, moves or changes width: neighbours glide apart or together
 * and a column that opens or grows is uncovered from its left edge, ease-out.
 * The same on mains and on battery. Windows are not resized in between (their
 * programs would redraw every frame), only moved and clipped. 0 turns it off.
 * Nothing is drawn or computed once the slide has ended.
 */
static const int slide_ms = 75;

/*
 * How long, in milliseconds, a workspace takes to slide in as another slides
 * out: from below going to a higher number, from above going to a lower one,
 * the scratchpad from below. Ease-out, so most of the way is behind it in the
 * first third. The switch itself is done at once: keys, clicks and the pointer
 * go to the windows of the new workspace, where they come to rest, from the
 * first moment. The windows left go on drawing until they are out of sight.
 * 0 turns it off.
 */
static const int workspace_slide_ms = 150;

/*
 * The same for the overview: how long the windows take to shrink from their
 * places to their cards as it opens, and to grow back as it closes, with the
 * dim and the shades fading along. 0 has it open and close at once.
 */
static const int overview_slide_ms = 170;

/*
 * Each monitor has nine workspaces of its own. A monitor that goes away (a
 * cable pulled, or one that disconnects itself while the screens are off) is
 * waited for this many seconds of the screens being on; its windows then go
 * to the same-numbered workspaces of the focused monitor, and back when it
 * returns.
 */
static const int monitor_wait_seconds = 5;

/*
 * The overview (Mod+O, or the pointer moved into a monitor's top-left pixel)
 * is exploded: every monitor shows the workspaces of its own desk that have
 * windows, each one's windows side by side, a column after another with a gap
 * between them, a fullscreen window at its own size and not over the rest.
 * The windows sit on the dimmed background, and the workspaces are told apart
 * by the space between them, which is overview_card_spacing times the space
 * between windows. That space, overview_gap, is a fraction of the monitor's
 * height before the zoom. The workspaces are one row each, from the top, all
 * at one zoom, the largest up
 * to overview_zoom at which they all fit. It is a view: clients keep their
 * sizes and are not configured. The shown workspace of each monitor keeps
 * drawing; the others stay suspended and show their last frame.
 * overview_backdrop_color is drawn
 * behind the windows (premultiplied, as wlroots takes it; alpha 0 draws
 * nothing). The selected window, the one Return goes to, is framed in
 * overview_outline_color, overview_outline_width pixels wide (less if the gap
 * between windows is narrower), and every other window is covered with
 * overview_dim_color; alpha 0 draws no frame, or no dim. The hot corner does
 * not open it while a fullscreen window is showing on any monitor; Mod+O
 * still works there.
 */
static const bool overview_hot_corner = true;
static const struct tw_fraction overview_zoom = {1, 2};
static const struct tw_fraction overview_gap = {1, 48};
static const int overview_card_spacing = 4;
static const float overview_backdrop_color[4] = {0.0f, 0.0f, 0.0f, 0.55f};
static const float overview_outline_color[4] = {0.5f, 0.75f, 1.0f, 1.0f};
static const int overview_outline_width = 2;
static const float overview_dim_color[4] = {0.0f, 0.0f, 0.0f, 0.45f};

/* --- The agent --------------------------------------------------------------- */

/*
 * The one program that may work in the windows, through a tw-agent that tw
 * starts with it (docs/agent.md): its app_id, and the command. Nothing happens
 * if it, or tw-agent, is not installed.
 */
static const struct tw_raise agent_program = {.app_id = "ai-desktop", .command = "ai-desktop"};

/* The outline around a window it works in, and its pointer there; and the
 * marks it puts around what it is talking about. */
static const float agent_outline_color[4] = {0.76f, 0.49f, 0.29f, 1.0f};
static const float agent_mark_color[4] = {1.0f, 0.35f, 0.55f, 1.0f};
static const int agent_outline_width = 2;
/* Around every screen while what the user does is noted (agent_note.c). */
static const float agent_note_color[4] = {1.0f, 0.3f, 0.3f, 1.0f};
static const int agent_note_width = 3;
/* How far a press must move to carry a window instead of clicking it. */
static const int overview_drag_threshold = 8;

/*
 * Variable refresh rate (VRR: FreeSync, "G-Sync compatible") while a window is
 * fullscreen on a screen that can do it: the screen waits for the game's next
 * frame instead of showing the last one again, so a game that falls short of
 * the refresh rate does not stutter. It goes off again when the window leaves
 * fullscreen; the desktop never runs with it. Some OLED and VA screens flicker
 * in brightness while the frame rate swings; false never asks for it.
 *
 * Tearing needs no setting: a fullscreen game that asks for it (vsync off in
 * its settings) gets it.
 */
static const bool fullscreen_vrr = true;

/*
 * How bright white is on a monitor that shows HDR, in cd/m2, for everything
 * that is not HDR itself: the desktop, windows, ordinary video. In HDR the
 * monitor's own brightness setting usually does nothing and this stands in
 * for it. 203 is what the standards take white for (BT.2408); an OLED holds
 * about 250 over the whole screen, and dims itself above that.
 */
static const float hdr_sdr_white = 203;

/* --- Keyboard and touchpad --------------------------------------------------- */

/* Keyboard layout comes from the XKB_DEFAULT_* environment variables. */
static const int repeat_rate = 25;   /* keys per second */
static const int repeat_delay = 600; /* milliseconds */

static const bool touchpad_tap = true;
static const bool touchpad_natural_scroll = true;
static const bool touchpad_disable_while_typing = true;

/*
 * The mouse. Flat: the pointer goes as far as the mouse does, however fast it
 * is moved, as games have it; false is libinput's own, where a quick movement
 * goes further than a slow one. mouse_speed is from -1 (slow) over 0 (one
 * pixel for each step the mouse counts, so its DPI buttons set the speed) to 1
 * (fast). Touchpads keep libinput's. A game that locks the pointer reads the
 * mouse itself and is not affected.
 */
static const bool mouse_flat = true;
static const double mouse_speed = 0.0;

/*
 * The pointer moved onto another window, or onto another monitor, gives that
 * window or monitor the focus. A key that moves the focus (or the focused
 * window) takes the cursor to the middle of where that window comes to rest,
 * unless it is in it already.
 */
static const bool focus_follows_mouse = true;
static const bool cursor_follows_focus = true;

/*
 * The pointer is hidden while a key is typed, and after it has not moved for
 * hide_cursor_after_seconds (0: never); the mouse, a button or the wheel
 * brings it back. A hidden pointer costs no cursor update and no wakeup;
 * `tw -c` overrides the delay.
 */
static const bool hide_cursor_when_typing = true;
static const int hide_cursor_after_seconds = 5;

/*
 * A swipe with this many fingers belongs to tw: sideways drags the strip,
 * up or down by at least swipe_workspace_distance pixels switches workspace.
 * Swipes with other finger counts, pinches and holds go to the application.
 */
static const unsigned swipe_fingers = 3;
static const int swipe_workspace_distance = 60;

/* --- Screen off and lock ------------------------------------------------------ */

/*
 * Darken the OLED screens (`oled` in machines.h) after this many seconds
 * without input; 0 never does. Each of their pixels makes its own light: a
 * darker picture draws less and wears them less, where a backlight would
 * shine on behind it. What holds blanking off holds this off too, so never
 * under a fullscreen window or a video. `tw -i` overrides this. dim_color is
 * drawn over everything (premultiplied; alpha 0 is no change, 1 is black): at
 * 0.4 text can still be read, for who reads longer than that without a key.
 */
static const int dim_after_seconds = 90;
static const float dim_color[4] = {0.0f, 0.0f, 0.0f, 0.4f};

/*
 * Turn the screen off after this many seconds without input; 0 never does.
 * Only the screen: programs go on working, nothing is locked, and any input
 * turns it back on. Windows are told to stop drawing while it is off. A
 * visible window that inhibits idling (a playing video) holds it off, and so
 * does a fullscreen window on screen: a video or a game, which are watched
 * and not typed at.
 * `tw -b` overrides this. The screen is 2.4 W of an idle laptop's 6.4
 * (docs/g533zw.md); five minutes leaves time to read what is on it.
 */
static const int blank_after_seconds = 300;

/*
 * Run as the screen goes off, and as it comes back on; "" runs nothing.
 * `tw-power away` lets the keyboards and mice plugged into the machine sleep
 * until then, and `tw-power back` wakes them (docs/design.md, "Screen off
 * and lock"). Awake, a keyboard or mouse polled every millisecond keeps the
 * processor out of its deepest sleep: a Corsair K70 and a Logitech G502
 * cost the G615LM 1.6 W at idle (docs/g615lm.md). Only while the screen is
 * off, because such a keyboard can lose what is typed as it wakes (the K70
 * loses 0.6 s), and such a mouse can wake on a click only: what turns the
 * screen back on is the second key, or a click and then a move.
 */
static const char screen_off_command[] = "tw-power away";
static const char screen_on_command[] = "tw-power back";

/*
 * Lock the session after this many seconds without input; 0 never does. The
 * screen is long off by then. What holds blanking off holds this off too. tw
 * locks at once and by itself, so nothing is visible or reachable before the
 * locker is up; the locker then draws the lock screen. `tw -l` overrides
 * this. A machine that is sent to sleep by itself is locked before.
 *
 * Also lock when the laptop lid closes with no monitor plugged in (docked,
 * the laptop's own screen just goes off). None of this does anything unless
 * the locker below is installed.
 */
static const int lock_after_seconds = 900;
static const bool lock_on_lid_close = true;

/*
 * Run when nobody has been at the machine for its sleep_after_seconds
 * (machines.h), and ended as soon as somebody is. It sends the machine to
 * sleep once nothing holds that off (apps/sleep/), and exits when a person
 * woke it.
 */
static const char sleep_command[] = "tw-sleep";

/* --- The graphics card ------------------------------------------------------- */

/*
 * A game wants all of the graphics card, and a program in the background that
 * fills it, as a language model does, has to let go of it. tw says how things
 * stand as they change: nothing wants the card, a program is open that shares
 * it, or a game runs. `tw-model` acts on it (data/tw-model).
 */
static const char *const graphics_commands[TW_GRAPHICS_STATES] = {
	[TW_GRAPHICS_FREE] = "tw-model free",
	[TW_GRAPHICS_SHARED] = "tw-model shared",
	[TW_GRAPHICS_TAKEN] = "tw-model taken",
};

/*
 * A game is a window that is fullscreen, on whichever workspace, and says or
 * is listed as nothing else: not one of these programs, by app_id, nor a
 * window that says it shows a video or a picture.
 */
static const char *const not_games[] = {
	"firefox", "mpv", "vlc", "tw-view", "tw-files", "foot", "scratch", "Alacritty",
	"com.obsproject.Studio", "claude-desktop", "Claude",
	"wlroots", /* a tw in a window */
};
/*
 * A game somebody is making is one in a window too: any program whose file is
 * in one of these directories of the home directory, but for the above. Not
 * under X11, where tw does not learn whose a window is.
 */
static const char *const own_games[] = {"dev"};
/* Programs, by app_id, that need room on the card but not all of it. They are
 * no game when they are fullscreen. */
static const char *const graphics_sharers[] = {
	"blender",
	"Blender", /* under X11 */
};

/* --- On battery -------------------------------------------------------------- */

/*
 * The kernel tells tw when the power cable goes in or out, so nothing is
 * polled, and on a machine without a battery none of this exists.
 *
 * On battery every output runs at the slowest rate it offers at its normal
 * size that is not below battery_refresh_hz, and at its full rate again on
 * mains. Whatever animates is drawn that many times a second and no more,
 * which is the saving: on a 300 Hz panel an animation took 16.5 W at 300
 * frames a second and about 12 W at 60. The screen may blink once as it
 * changes. 0 keeps the full rate on battery.
 */
static const int battery_refresh_hz = 60;

/*
 * On battery, once nobody has touched a key, the pointer or the touchpad for
 * battery_idle_after_seconds, each output shows at most battery_idle_fps new
 * frames a second; the next input brings the full rate back at once. A
 * screen's self-refresh (PSR) only starts once the picture has stood still for
 * about 100 ms, so a program that changes it a few times a second keeps the
 * display awake throughout: ten updates a second cost 1.7 W on the G533ZW, two
 * cost 0.2 W (docs/g533zw.md). The cap is off while a visible window inhibits
 * idling (a video, a game) or says it shows a video or a game, while a
 * window is fullscreen on that output,
 * while a program holds the pointer (a game, a 3D view) and while the
 * session is locked. 0 never caps.
 */
static const int battery_idle_fps = 2;
static const int battery_idle_after_seconds = 5;

/*
 * Run when the machine goes on battery and when it is back on mains, and
 * once at startup for whichever of the two holds then. "" runs nothing, and
 * so does a command that is not installed.
 */
static const char battery_command[] = "tw-power saver";
static const char mains_command[] = "tw-power balanced";

/*
 * A battery running low. tw has no bar to show the charge, so when it is
 * down to battery_warn_percent tw runs battery_warn_command, once. Plugging
 * in resets it. 0 never warns.
 */
static const int battery_warn_percent = 10;
static const char battery_warn_command[] =
	"notify-send --urgency=critical 'Battery low' 'Plug in the charger.'";

/* --- Programs ---------------------------------------------------------------- */

/* The launcher is tw's own (apps/launch): its settings are in
 * apps/launch/config.h. It starts a program whose desktop entry asks for the
 * discrete GPU through `tw-gpu run`, which switches the NVIDIA GPU on for it.
 * Any layer-shell launcher does instead; fuzzel's is
 * "fuzzel --launch-prefix='tw-gpu launch'". */
/* The terminal is a window of foot's server (started below, in autostart):
 * one process draws every terminal, so each after the first costs about
 * 10 MB less and opens sooner. -E gives the shell tw's environment, as a
 * foot started by tw would have. If the server is gone (it crashed, taking
 * its windows with it), a foot of its own. */
static const char terminal[] = "footclient -E -N || foot";
static const char launcher[] = "tw-launch";
/* The file manager is tw's own (apps/files): Thunar's layout and keys, with
 * the trash and thumbnails done by itself. Its settings are in
 * apps/files/config.h. */
static const char file_manager[] = "tw-files";
/* Wi-Fi, Bluetooth, sound, light, the battery, the power mode and the
 * session in one box (apps/control); the same key closes it. */
static const char control[] = "tw-control";
/* The lock screen is tw's own (apps/lock): it covers every screen, takes the
 * password and asks PAM (/etc/pam.d/login) to check it. Another
 * ext-session-lock client does instead; its name goes here. */
static const char locker[] = "tw-lock";
/* The scratchpad's terminal: the rule above sends app_id "scratch" there. */
static const char scratch_terminal[] = "footclient -E -N -a scratch || foot -a scratch";

/*
 * The volume, brightness and keyboard-light keys show the new level in a
 * notification, which the next press replaces rather than adds to (the hint
 * is the tag tw-notify replaces by). That is a few programs for a moment on
 * each press and tw-notify while it shows; nothing in between. A level
 * changed some other way does not show: watching for that would take a
 * program running all session.
 */
#define SHOW(tag, text) \
	" && notify-send --app-name=tw --urgency=low --expire-time=1500" \
	" --hint=string:x-canonical-private-synchronous:" tag " \"" text "\""
/* wpctl prints two decimal places. Strip the dot and leading zeroes as
 * text so that 0.08 is never interpreted as an octal number. */
#define VOLUME(device) \
	" && v=$(wpctl get-volume " device ") && v=${v#Volume: }" \
	" && case $v in *MUTED*) mute=', muted';; *) mute=;; esac" \
	" && v=${v%% *} && v=${v%.*}${v#*.} && v=${v#0} && v=${v#0}"
#define STRINGIFY_STEP(n) #n
#define STEP(n) STRINGIFY_STEP(n) "%"
/* Pictures of the screen, saved in the pictures folder and copied: tw-shot is
 * tw's own (apps/shot), and ends well only when it has taken one. Print stops
 * the screens for a part to be chosen, edited or scrolled through; the others
 * take theirs at once. */
#define SHOT(what) "tw-shot " what SHOW("screenshot", "Screenshot saved and copied")
static const char screenshot[] = SHOT("pick");
static const char screenshot_screen[] = SHOT("screen");
static const char screenshot_window[] = SHOT("window");
static const char screenshot_region[] = SHOT("region");
/* A video of the same (apps/clip/config.h), which any of the keys ends. */
static const char record[] = "tw-clip screen";
static const char record_window[] = "tw-clip window";
static const char record_region[] = "tw-clip region";

/* What HDR's key says. */
static const char hdr_on_command[] = "true" SHOW("hdr", "HDR on");
static const char hdr_off_command[] = "true" SHOW("hdr", "HDR off");
static const char hdr_refused_command[] = "true" SHOW("hdr", "No HDR on this screen");

/* tw-light is tw's own: it reads /sys and asks logind. */
#define LEVEL(change) "level=$(tw-light " change " --print)"
#include "../apps/common/audio.h"

static const char volume_up[] = "wpctl set-volume -l " VOLUME_LIMIT " " SPEAKERS " " STEP(VOLUME_STEP) "+" VOLUME(SPEAKERS)
	SHOW("volume", "Volume $v%$mute");
static const char volume_down[] = "wpctl set-volume " SPEAKERS " " STEP(VOLUME_STEP) "-" VOLUME(SPEAKERS)
	SHOW("volume", "Volume $v%$mute");
static const char volume_mute[] = "wpctl set-mute " SPEAKERS " toggle" VOLUME(SPEAKERS)
	SHOW("volume", "Volume $v%$mute");
static const char mic_mute[] = "wpctl set-mute " MICROPHONE " toggle" VOLUME(MICROPHONE)
	SHOW("microphone", "Microphone $v%$mute");
static const char brightness_up[] = LEVEL("screen 5%+")
	SHOW("brightness", "Brightness $level");
static const char brightness_down[] = LEVEL("screen 5%-")
	SHOW("brightness", "Brightness $level");
/* A keyboard light has a few steps (three on the G533ZW), not a scale. */
static const char keyboard_light_up[] = LEVEL("keyboard 1+")
	SHOW("keyboard-light", "Keyboard light $level");
static const char keyboard_light_down[] = LEVEL("keyboard 1-")
	SHOW("keyboard-light", "Keyboard light $level");
#undef SHOW
#undef VOLUME
#undef LEVEL
#undef STEP
#undef STRINGIFY_STEP

/*
 * Programs started with the session, as shell commands; the list ends with
 * NULL. Each is a process that stays in memory until you log out, so keep it
 * short, and leave out what can start by itself when it is needed. One that
 * is not installed is skipped.
 *
 * D-Bus starts tw-notify when a program sends a notification, and tw keeps
 * what was copied itself (clipboard_keep_bytes). foot's terminal server is
 * the one here: about 10 MB from login, then the first terminal is no
 * dearer than a foot of its own and every further one cheaper. It listens
 * on a socket named after this tw's display, so a tw run nested has its
 * own. It draws each window with 4 threads rather than one per CPU (20 on
 * the G533ZW): about 1 MB less, and still quick on a 4K monitor. Its bell asks
 * for attention, for Mod+U to go to, whatever foot.ini says.
 */
static const char *const autostart[] = {
	"foot --server -o main.workers=4 -o bell.urgent=yes",
	NULL,
};

/*
 * Run as the session starts and whenever a monitor is plugged in or
 * unplugged, to put back what was set for that set of monitors with the
 * monitors tool. It is gone again a moment later. "" runs nothing, and so
 * does a command that is not installed.
 */
static const char monitors_command[] = "tw-monitors --apply";

/*
 * X11 applications run through this helper, which starts Xwayland. tw starts
 * it when the first X11 application connects and not before. "" turns X11
 * support off.
 */
static const char x11_helper[] = "xwayland-satellite";

/*
 * The two are stopped again once no X11 application is connected, which tw
 * looks at this many seconds after starting them and after a window closed.
 * Starting them takes a moment, so this is long enough that a program asking
 * X11 one question after another does not restart them each time. 0 keeps
 * them for the rest of the session. `tw -x` overrides this.
 */
static const int x11_idle_seconds = 30;

/*
 * What is copied stays in the program it was copied from, and would be gone
 * when that program exits. tw reads each copy as it is made and offers it in
 * the program's place once the program is gone. This is the most it holds
 * for one copy at any moment, in bytes: the formats it has read, those with
 * the same bytes held once, and the one it is reading. A larger copy is left
 * alone and goes with its program. (A paste still under way when the copy is
 * replaced keeps its format until the reader has it all or closes the pipe.)
 * 0 keeps nothing.
 */
static const size_t clipboard_keep_bytes = 64 << 20;

/* --- The machine ------------------------------------------------------------- */

#define AUTO TW_AUTO
#include "machines.h"
#undef AUTO

/* --- Key bindings ------------------------------------------------------------ */

/*
 * Key bindings, following niri's defaults where tw has the feature.
 * Mod is Super on real hardware and Alt when tw runs inside another session,
 * where a Mod+Alt binding therefore does not exist.
 * Keys are written unshifted: Mod+Shift+E is {MOD | SHIFT, XKB_KEY_e}.
 */
#define MOD TW_MOD
/* The argument of action_raise_or_spawn: a program's app_id, and the command
 * that starts it. */
#define RAISE(app_id, command) {.raise = &(const struct tw_raise){app_id, command}}
#define SHIFT WLR_MODIFIER_SHIFT
#define CTRL WLR_MODIFIER_CTRL
#define ALT WLR_MODIFIER_ALT

/*
 * One direction key, four meanings:
 *   Mod+key             focus: left and right along the strip, and past
 *                       its end on to the monitor on that side; up and down
 *                       within a column
 *   Mod+Shift+key       workspaces: go to the monitor on that side; with no
 *                       monitor there, the previous (up, left) or next (down,
 *                       right) workspace
 *   Mod+Ctrl+key        move the focused column (left, right) or window (up,
 *                       down) that way; a column past the end of the strip
 *                       goes on to the monitor on that side
 *   Mod+Shift+Ctrl+key  take the focused column along to where Mod+Shift goes
 *
 * The mouse has its own bindings, below the keys'.
 */
#define DIRECTION(key, focus, focus_arg, move, move_arg, direction) \
	{MOD,                key, focus,                           {.i = focus_arg}}, \
	{MOD | CTRL,         key, move,                            {.i = move_arg}}, \
	{MOD | SHIFT,        key, action_workspace_toward,         {.i = direction}}, \
	{MOD | SHIFT | CTRL, key, action_move_to_workspace_toward, {.i = direction}}

/* Mod+N shows workspace N, Mod+Ctrl+N takes the focused column there. */
#define WORKSPACE(key, index) \
	{MOD,        key, action_workspace,         {.i = index}}, \
	{MOD | CTRL, key, action_move_to_workspace, {.i = index}}

static const struct tw_binding bindings[] = {
	/* modifiers    key                 action                              argument */
	{MOD,           XKB_KEY_t,          action_spawn,                       {.s = terminal}},
	{MOD,           XKB_KEY_e,          action_spawn,                       {.s = file_manager}},
	{MOD | SHIFT,   XKB_KEY_t,          action_spawn,                       {.s = scratch_terminal}},
	{MOD,           XKB_KEY_d,          action_spawn,                       {.s = launcher}},
	{MOD,           XKB_KEY_space,      action_spawn,                       {.s = launcher}},
	{MOD,           XKB_KEY_Escape,     action_spawn,                       {.s = control}},
	{MOD,           XKB_KEY_q,          action_close,                       {0}},
	{MOD | SHIFT,   XKB_KEY_e,          action_quit,                        {0}},
	/* The browser: its window wherever it is (the next one when the focused
	 * window is one too), else started. */
	{MOD,           XKB_KEY_b,          action_raise_or_spawn,              RAISE("firefox", "firefox")},

	/* The agent (agent_program): begins to talk to it, about the window with
	 * the focus; and cuts it off at once, whatever it is doing. */
	{MOD,           XKB_KEY_a,          action_agent,                       {0}},
	{MOD | SHIFT,   XKB_KEY_a,          action_agent_stop,                  {0}},

	/* Screen: lock, power off until the next input, screenshots; with Mod, a
	 * recording, begun and ended. */
	{MOD | ALT,     XKB_KEY_l,          action_lock,                        {0}},
	{MOD | SHIFT,   XKB_KEY_p,          action_blank,                       {0}},
	/* HDR on or off on the focused monitor. Should the screen stay black,
	 * the same keys again bring it back. */
	{MOD | SHIFT,   XKB_KEY_h,          action_hdr,                         {0}},
	{0,             XKB_KEY_Print,      action_spawn,                       {.s = screenshot}},
	{CTRL | SHIFT,  XKB_KEY_Print,      action_spawn,                       {.s = screenshot_screen}},
	{CTRL,          XKB_KEY_Print,      action_spawn,                       {.s = screenshot_window}},
	{SHIFT,         XKB_KEY_Print,      action_spawn,                       {.s = screenshot_region}},
	{MOD,           XKB_KEY_Print,      action_spawn,                       {.s = record}},
	{MOD | CTRL,    XKB_KEY_Print,      action_spawn,                       {.s = record_window}},
	{MOD | SHIFT,   XKB_KEY_Print,      action_spawn,                       {.s = record_region}},

	/* Directions: I up, J left, K down, L right, or the arrow keys. */
	DIRECTION(XKB_KEY_j,     action_focus,        -1, action_move,        -1, WLR_DIRECTION_LEFT),
	DIRECTION(XKB_KEY_l,     action_focus,        +1, action_move,        +1, WLR_DIRECTION_RIGHT),
	DIRECTION(XKB_KEY_i,     action_focus_window, -1, action_move_window, -1, WLR_DIRECTION_UP),
	DIRECTION(XKB_KEY_k,     action_focus_window, +1, action_move_window, +1, WLR_DIRECTION_DOWN),
	DIRECTION(XKB_KEY_Left,  action_focus,        -1, action_move,        -1, WLR_DIRECTION_LEFT),
	DIRECTION(XKB_KEY_Right, action_focus,        +1, action_move,        +1, WLR_DIRECTION_RIGHT),
	DIRECTION(XKB_KEY_Up,    action_focus_window, -1, action_move_window, -1, WLR_DIRECTION_UP),
	DIRECTION(XKB_KEY_Down,  action_focus_window, +1, action_move_window, +1, WLR_DIRECTION_DOWN),

	/* The ends of the strip. */
	{MOD,           XKB_KEY_Home,       action_focus_edge,                  {.i = -1}},
	{MOD,           XKB_KEY_End,        action_focus_edge,                  {.i = +1}},
	{MOD | CTRL,    XKB_KEY_Home,       action_move_edge,                   {.i = -1}},
	{MOD | CTRL,    XKB_KEY_End,        action_move_edge,                   {.i = +1}},

	/* Into and out of columns: a lone window joins the column on that side,
	 * a window sharing a column leaves it. */
	{MOD,           XKB_KEY_bracketleft,  action_consume_or_expel,          {.i = -1}},
	{MOD,           XKB_KEY_bracketright, action_consume_or_expel,          {.i = +1}},
	{MOD,           XKB_KEY_comma,      action_consume,                     {0}},
	{MOD,           XKB_KEY_period,     action_expel,                       {0}},

	/* Column width, and the way back: Mod+Tab to the window you were on,
	 * Mod+Shift+Tab to the workspace. */
	{MOD,           XKB_KEY_r,          action_cycle_width,                 {0}},
	{MOD,           XKB_KEY_equal,      action_resize_width,                {.i = +1}},
	{MOD,           XKB_KEY_minus,      action_resize_width,                {.i = -1}},
	{MOD | CTRL,    XKB_KEY_f,          action_expand_width,                {0}},
	{MOD,           XKB_KEY_c,          action_center_column,               {0}},
	{MOD,           XKB_KEY_Tab,        action_focus_previous,              {0}},
	{MOD | SHIFT,   XKB_KEY_Tab,        action_workspace_previous,          {0}},
	/* To the window that asked for attention (a terminal's bell), wherever
	 * it is; again, to the one that asked before it. */
	{MOD,           XKB_KEY_u,          action_focus_urgent,                {0}},
	/* The scratchpad, a tenth workspace of each monitor: Mod+S shows it and,
	 * again, goes back; Mod+Shift+S puts the focused column away in it, or
	 * brings it back out. */
	{MOD,           XKB_KEY_s,          action_scratchpad,                  {0}},
	{MOD | SHIFT,   XKB_KEY_s,          action_scratchpad_move,             {0}},
	/* A program that took the keyboard for itself (a virtual machine, a
	 * remote desktop) gets every key, even these; this key is the way out. */
	{MOD | SHIFT,   XKB_KEY_Escape,     action_shortcuts_override,          {0}},
	{MOD,           XKB_KEY_f,          action_maximize,                    {0}},
	{MOD | SHIFT,   XKB_KEY_f,          action_fullscreen,                  {0}},
	{MOD,           XKB_KEY_o,          action_overview,                    {0}},

	/* Workspaces by Page_Up and Page_Down too, and by number. */
	{MOD,           XKB_KEY_Page_Down,  action_workspace_relative,          {.i = +1}},
	{MOD,           XKB_KEY_Page_Up,    action_workspace_relative,          {.i = -1}},
	{MOD | CTRL,    XKB_KEY_Page_Down,  action_move_to_workspace_relative,  {.i = +1}},
	{MOD | CTRL,    XKB_KEY_Page_Up,    action_move_to_workspace_relative,  {.i = -1}},
	WORKSPACE(XKB_KEY_1, 0),
	WORKSPACE(XKB_KEY_2, 1),
	WORKSPACE(XKB_KEY_3, 2),
	WORKSPACE(XKB_KEY_4, 3),
	WORKSPACE(XKB_KEY_5, 4),
	WORKSPACE(XKB_KEY_6, 5),
	WORKSPACE(XKB_KEY_7, 6),
	WORKSPACE(XKB_KEY_8, 7),
	WORKSPACE(XKB_KEY_9, 8),

	/* Laptop keys. */
	{0,             XKB_KEY_XF86AudioRaiseVolume,  action_set_level,        {.s = volume_up}},
	{0,             XKB_KEY_XF86AudioLowerVolume,  action_set_level,        {.s = volume_down}},
	{0,             XKB_KEY_XF86AudioMute,         action_set_level,        {.s = volume_mute}},
	{0,             XKB_KEY_XF86AudioMicMute,      action_set_level,        {.s = mic_mute}},
	{0,             XKB_KEY_XF86MonBrightnessUp,   action_set_level,        {.s = brightness_up}},
	{0,             XKB_KEY_XF86MonBrightnessDown, action_set_level,        {.s = brightness_down}},
	{0,             XKB_KEY_XF86KbdBrightnessUp,   action_set_level,        {.s = keyboard_light_up}},
	{0,             XKB_KEY_XF86KbdBrightnessDown, action_set_level,        {.s = keyboard_light_down}},
};

/* --- Mouse bindings ---------------------------------------------------------- */

/*
 * Made for a Logitech G502 HERO, and as good for any mouse with a wheel and
 * thumb buttons. Its own extra buttons:
 *
 *   back, forward    (thumb)  BTN_SIDE, BTN_EXTRA: back and forward in the
 *                             program under the pointer; with Mod, along the
 *                             strip
 *   wheel tilt                scrolls sideways in the program; with Mod,
 *                             along the strip, with Mod+Shift to the
 *                             monitor or workspace on that side
 *   G6, "sniper"     (thumb)  held, it is Mod for the mouse: the mouse
 *                             alone scrolls the strip, drags it and carries
 *                             windows
 *   G9               (top)    the launcher
 *   G7, G8           (top)    the mouse's own: the pointer speed (DPI)
 *
 * G6 and G9 reach tw only once the mouse has been told to send buttons 6
 * and 7 for them: by itself it handles them itself (G6 slows the pointer
 * while held, G9 switches its profile), and tw never hears of them.
 * docs/setup.md, "The mouse", has how to tell it; the mouse keeps it in its
 * own memory.
 *
 * Mod and the left button pick up the window under the pointer, to let go
 * on another monitor or beside another column. Mod and the middle button
 * (pressing the wheel) take hold of the strip, which follows the mouse and
 * settles on the nearest column edge when let go, as after a swipe. Neither
 * is in the tables below. A button bound here is tw's, press and release:
 * the program under the pointer never hears of it.
 */
#define MOUSE_G6 (BTN_MOUSE + 5) /* "button 6" in ratbagctl */
#define MOUSE_G9 (BTN_MOUSE + 6) /* "button 7" */

/* Counts as Mod for the mouse while held. 0: no such button. */
static const uint32_t mod_button = MOUSE_G6;

static const struct tw_button_binding button_bindings[] = {
	/* modifiers    button      action                  argument */
	{MOD,           BTN_RIGHT,  action_cycle_width,     {0}},
	{MOD,           BTN_SIDE,   action_focus,           {.i = -1}},
	{MOD,           BTN_EXTRA,  action_focus,           {.i = +1}},
	{0,             MOUSE_G9,   action_spawn,           {.s = launcher}},
};

/*
 * The wheel, as the direction keys: Mod along the strip, Mod+Ctrl carrying
 * the column, Mod+Shift through the workspaces, Mod+Shift+Ctrl carrying the
 * column there. One notch is one step. The strip stops at its ends, so a
 * wheel spun freely does not run on to the next monitor; a workspace step
 * waits out a cooldown in milliseconds, so it does not run through all
 * nine. The tilt is the same sideways, as J and L: Mod along the strip,
 * Mod+Ctrl carrying the column, Mod+Shift to the monitor on that side or
 * else the previous or next workspace, Mod+Shift+Ctrl carrying the column
 * there. A mouse repeats a tilt held down; its cooldown makes one tilt one
 * step.
 */
static const struct tw_scroll_binding scroll_bindings[] = {
	/* modifiers          direction        action                              argument                       cooldown */
	{MOD,                 TW_SCROLL_UP,    action_focus_column,                {.i = -1},                     0},
	{MOD,                 TW_SCROLL_DOWN,  action_focus_column,                {.i = +1},                     0},
	{MOD | CTRL,          TW_SCROLL_UP,    action_move,                        {.i = -1},                     0},
	{MOD | CTRL,          TW_SCROLL_DOWN,  action_move,                        {.i = +1},                     0},
	{MOD | SHIFT,         TW_SCROLL_UP,    action_workspace_relative,          {.i = -1},                     150},
	{MOD | SHIFT,         TW_SCROLL_DOWN,  action_workspace_relative,          {.i = +1},                     150},
	{MOD | SHIFT | CTRL,  TW_SCROLL_UP,    action_move_to_workspace_relative,  {.i = -1},                     150},
	{MOD | SHIFT | CTRL,  TW_SCROLL_DOWN,  action_move_to_workspace_relative,  {.i = +1},                     150},
	{MOD,                 TW_SCROLL_LEFT,  action_focus_column,                {.i = -1},                     400},
	{MOD,                 TW_SCROLL_RIGHT, action_focus_column,                {.i = +1},                     400},
	{MOD | CTRL,          TW_SCROLL_LEFT,  action_move,                        {.i = -1},                     400},
	{MOD | CTRL,          TW_SCROLL_RIGHT, action_move,                        {.i = +1},                     400},
	{MOD | SHIFT,         TW_SCROLL_LEFT,  action_workspace_toward,            {.i = WLR_DIRECTION_LEFT},     400},
	{MOD | SHIFT,         TW_SCROLL_RIGHT, action_workspace_toward,            {.i = WLR_DIRECTION_RIGHT},    400},
	{MOD | SHIFT | CTRL,  TW_SCROLL_LEFT,  action_move_to_workspace_toward,    {.i = WLR_DIRECTION_LEFT},     400},
	{MOD | SHIFT | CTRL,  TW_SCROLL_RIGHT, action_move_to_workspace_toward,    {.i = WLR_DIRECTION_RIGHT},    400},
};
#undef MOUSE_G6
#undef MOUSE_G9
#undef DIRECTION
#undef WORKSPACE
#undef MOD
#undef SHIFT
#undef CTRL
#undef ALT

#endif
