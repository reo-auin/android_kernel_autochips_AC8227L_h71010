/* Shared selector/tuple parser for the host harness and the kernel candidate. */
#ifndef PANEL_TUPLE_PARSER_H
#define PANEL_TUPLE_PARSER_H

enum panel_selector { PANEL_INPUT_INVALID = -1, PANEL_INPUT_DPI = 0,
		      PANEL_INPUT_DSI = 1 };

struct panel_tuple {
	unsigned int width, height, clock_mhz;
	unsigned int hpw, hbp, hfp, vpw, vbp, vfp, format;
	enum panel_selector selector;
};

/* Kernel build supplies simple_strtol; the host harness supplies a shim. */
extern long simple_strtol(const char *, char **, unsigned int);

static int panel_arg_u32(const char *cmdline, const char *name,
			 unsigned int *value)
{
	const char *p = cmdline;
	char *end;
	long parsed;

	while ((p = strstr(p, name)) != NULL) {
		if ((p == cmdline || p[-1] == ' ') && p[strlen(name)] == '=')
			break;
		p += strlen(name);
	}
	if (!p)
		return 0;
	parsed = simple_strtol(p + strlen(name) + 1, &end, 10);
	if (end == p + strlen(name) + 1 || (*end && *end != ' '))
		return 0;
	*value = (unsigned int)parsed;
	return 1;
}

static enum panel_selector panel_parse_tuple(const char *cmdline,
					     struct panel_tuple *out)
{
	unsigned int clk, wh, hsync, hfront, format;
	struct panel_tuple t;

	if (!panel_arg_u32(cmdline, "dp_clk", &clk) ||
	    !panel_arg_u32(cmdline, "dp_width", &wh) ||
	    !panel_arg_u32(cmdline, "dp_hpw", &hsync) ||
	    !panel_arg_u32(cmdline, "dp_hfp", &hfront) ||
	    !panel_arg_u32(cmdline, "se1_68", &format))
		return PANEL_INPUT_INVALID;

	t.width = wh >> 16;
	t.height = wh & 0xffff;
	t.clock_mhz = clk >> 24;
	t.vpw = (clk >> 16) & 0xff;
	t.vbp = (clk >> 8) & 0xff;
	t.vfp = clk & 0xff;
	t.hpw = hsync >> 16;
	t.hbp = hsync & 0xffff;
	t.hfp = hfront & 0xffff;
	t.selector = (hfront >> 24) ? PANEL_INPUT_DSI : PANEL_INPUT_DPI;
	t.format = format & 1;
	if (t.width < 320 || t.width > 1920 || t.height < 320 ||
	    t.height > 2160 || t.clock_mhz < 25 || t.clock_mhz > 250 ||
	    !t.hpw || !t.hbp || !t.hfp || !t.vpw || !t.vbp || !t.vfp)
		return PANEL_INPUT_INVALID;
	*out = t;
	return t.selector;
}
#endif
