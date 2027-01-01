/*
 * What depends on the machine tw runs on: its screens, and whether tw may
 * send it to sleep. As it starts, tw reads the board's name
 * (`cat /sys/class/dmi/id/board_name`) and takes the entry of that name, or
 * else the last one, which is for every other machine. So one installed tw
 * suits every machine its disk boots, as the owner's SSD boots two laptops
 * (docs/g533zw.md, docs/g615lm.md). `tw -d` logs which entry it took.
 *
 * Included by config.h, in the place where these settings belong.
 *
 * outputs: up to TW_MACHINE_OUTPUTS, by connector name, or by the monitor's
 * own name as in `monitors` below (`tw -d` logs both as each one appears).
 * Scales may be fractional. x and y are where the output's top left corner
 * goes in the combined screen area, in logical pixels; AUTO puts the output
 * to the right of the others, in the order they were plugged in. An output
 * neither here nor in `monitors` is at scale 1, at AUTO. hdr has it show HDR
 * as it appears, if it can; Mod+Shift+H turns that on and off (src/hdr.c).
 * oled: its pixels make their own light, so it is darkened a while before it
 * goes off (dim_after_seconds in config.h).
 *
 * sleep_after_seconds: with nobody at the machine for this long it is locked
 * and sleeps as soon as nothing holds that off (apps/sleep/). Only for a
 * machine that was seen to wake, and by itself: the laptops are never sent to
 * sleep (docs/g533zw.md). `tw -z` overrides this.
 */
static const struct tw_machine machines[] = {
	{
		/* ASUS ROG Strix G533ZW: a 1920x1080 panel that runs at 300 Hz,
		 * an Intel GPU that drives it and an NVIDIA one behind HDMI. */
		.board = "G533ZW",
		.outputs = {
			/* name     scale   x     y     hdr    oled */
			{"eDP-1",   1.25f,  AUTO, AUTO, false, false}, /* the laptop's own screen */
		},
	},
	{
		/* ASUS ROG Strix G16 G615LM: a 2560x1600 panel that runs at 240
		 * Hz, an Intel GPU that drives it and an NVIDIA one behind HDMI
		 * and a DisplayPort. See docs/g615lm.md. */
		.board = "G615LM",
		.outputs = {
			/* name     scale   x     y     hdr    oled */
			{"eDP-1",   1.25f,  AUTO, AUTO, false, false}, /* the laptop's own screen */
			/* The same panel, should the firmware's switch give it to the
			 * NVIDIA GPU; not tried. */
			{"eDP-2",   1.25f,  AUTO, AUTO, false, false},
		},
	},
	{
		/* The owner's desktop: an NVIDIA GPU, and Wi-Fi that can wake it.
		 * Its disk stays in it. See docs/desktop.md. */
		.board = "ROG STRIX Z790-A GAMING WIFI D4",
		.sleep_after_seconds = 600,
	},
	{
		/* Every other machine: every screen at scale 1. */
		.board = NULL,
	},
};

/*
 * Monitors that go from machine to machine, by the name each gives itself:
 * "<make> <model>", or "<make> <model> <serial>" to tell two alike apart.
 * `tw -d` logs it as the monitor appears ("output HDMI-A-1 is <name>"). A
 * monitor here has the same scale on every machine and at every connector,
 * through a dock or not. What a machine's own entry says of an output comes
 * first. The list ends with a NULL name.
 */
static const struct tw_output_rule monitors[] = {
	/* name                                  scale   x     y     hdr    oled */
	{"Samsung Electric Company Odyssey G60SD", 1.0f, AUTO, AUTO, false, true},
	{"HEADLESS-1",                           1.0f,   AUTO, AUTO, false, true}, /* for the tests */
	{NULL, 0, 0, 0, false, false},
};
