/*
 * Copyright (C) 2015 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#ifndef BUILD_LK
#include <linux/string.h>
#include <linux/init.h>
#include <linux/kernel.h>
#endif
#ifdef BUILD_LK
#include <platform/mt_gpio.h>
#include <platform/mt_pmic.h>
#include <debug.h>
#include <platform/upmu_common.h>

#elif (defined BUILD_UBOOT)
#include <asm/arch/mt6577_gpio.h>
#else
#endif
#include "lcm_drv.h"
#include <linux/of_gpio.h>

/* ---------------------------------------------------------------------------
 *  Local Constants
 * ---------------------------------------------------------------------------
 */

#define STOCK_FRAME_WIDTH 720
#define STOCK_FRAME_HEIGHT 1280
#define STOCK_PIXEL_CLOCK_MHZ 190
#define STOCK_HSYNC_PULSE 30
#define STOCK_HSYNC_BACK 40
#define STOCK_HSYNC_FRONT 40
#define STOCK_VSYNC_PULSE 4
#define STOCK_VSYNC_BACK 16
#define STOCK_VSYNC_FRONT 16

#define UDELAY(n) (lcm_util.udelay(n))
#define MDELAY(n) (lcm_util.mdelay(n))
/* ---------------------------------------------------------------------------
   Local Variables
   ---------------------------------------------------------------------------
 */
static LCM_UTIL_FUNCS lcm_util = {0};
static unsigned int GPIO_LCD_PWR_EN;
static bool fgisfirst = true;

#ifndef BUILD_LK
#include "panel_tuple_parser.h"
#endif

void lcm_get_gpio(void)
{
	static struct device_node *node;

	node = of_find_compatible_node(NULL, NULL, "mediatek,lcm");

	GPIO_LCD_PWR_EN = of_get_named_gpio(node, "lcm_power_gpio", 0);
}

/* ---------------------------------------------------------------------------
    Local Functions
   ---------------------------------------------------------------------------
*/
static void lcm_set_gpio_output(unsigned int GPIO, unsigned int output)
{
	gpio_direction_output(GPIO, output);
	gpio_set_value(GPIO, output);
}

/* ---------------------------------------------------------------------------
    LCM Driver Implementations
   ---------------------------------------------------------------------------
*/
static void lcm_set_util_funcs(const LCM_UTIL_FUNCS *util)
{
	memcpy(&lcm_util, util, sizeof(LCM_UTIL_FUNCS));
}

static void lcm_get_params(LCM_PARAMS *params)
{
	struct panel_tuple tuple;
	unsigned int width = STOCK_FRAME_WIDTH, height = STOCK_FRAME_HEIGHT;
	unsigned int clock_mhz = STOCK_PIXEL_CLOCK_MHZ;
	unsigned int hpw = STOCK_HSYNC_PULSE, hbp = STOCK_HSYNC_BACK;
	unsigned int hfp = STOCK_HSYNC_FRONT, vpw = STOCK_VSYNC_PULSE;
	unsigned int vbp = STOCK_VSYNC_BACK, vfp = STOCK_VSYNC_FRONT;
	unsigned int format = 0;
#ifndef BUILD_LK
	enum panel_selector selector = panel_parse_tuple(saved_command_line, &tuple);
	bool metadata_present = saved_command_line &&
		(strstr(saved_command_line, "dp_clk=") ||
		 strstr(saved_command_line, "dp_width=") ||
		 strstr(saved_command_line, "dp_hpw=") ||
		 strstr(saved_command_line, "dp_hfp=") ||
		 strstr(saved_command_line, "se1_68="));
	if (selector != PANEL_INPUT_INVALID) {
		width = tuple.width;
		height = tuple.height;
		clock_mhz = tuple.clock_mhz;
		hpw = tuple.hpw;
		hbp = tuple.hbp;
		hfp = tuple.hfp;
		vpw = tuple.vpw;
		vbp = tuple.vbp;
		vfp = tuple.vfp;
		format = tuple.format;
	}
#endif
	memset(params, 0, sizeof(LCM_PARAMS));
#ifndef BUILD_LK
	if (metadata_present && selector == PANEL_INPUT_INVALID) {
		params->type = (LCM_TYPE)0xff;
		pr_info("H7 LCM input tuple rejected before interface setup\n");
		return;
	}
	if (selector == PANEL_INPUT_DSI) {
		params->type = LCM_TYPE_DSI;
		params->ctrl = LCM_CTRL_NONE;
		params->width = width;
		params->height = height;
		params->density = 0;
		params->dsi.mode = SYNC_PULSE_VDO_MODE;
		params->dsi.LANE_NUM = LCM_FOUR_LANE;
		params->dsi.data_format.color_order = LCM_COLOR_ORDER_RGB;
		params->dsi.data_format.trans_seq = LCM_DSI_TRANS_SEQ_MSB_FIRST;
		params->dsi.data_format.padding = LCM_DSI_PADDING_ON_LSB;
		params->dsi.data_format.format = LCM_DSI_FORMAT_RGB888;
		params->dsi.PS = LCM_PACKED_PS_24BIT_RGB888;
		params->dsi.packet_size = 256;
		params->dsi.vertical_sync_active = vpw;
		params->dsi.vertical_backporch = vbp;
		params->dsi.vertical_frontporch = vfp;
		params->dsi.vertical_active_line = height;
		params->dsi.horizontal_sync_active = hpw;
		params->dsi.horizontal_backporch = hbp;
		params->dsi.horizontal_frontporch = hfp;
		params->dsi.horizontal_active_pixel = width;
		params->dsi.PLL_CLOCK = clock_mhz;
		params->dsi.ssc_disable = 1;
		params->dsi.CLK_HS_POST = 36;
		pr_info("H7 parsed DSI tuple %ux%u clock=%uMHz; caller gate rejects DSI before interface I/O\n",
			width, height, clock_mhz);
		return;
	}
#endif
	params->type = LCM_TYPE_DPI;
	params->ctrl = LCM_CTRL_SERIAL_DBI;
	params->width = width;
	params->height = height;
	params->io_select_mode = 0;
	params->density = 0;
	params->dpi.PLL_CLOCK = clock_mhz;
	params->dpi.clk_pol = LCM_POLARITY_FALLING;
	params->dpi.de_pol = LCM_POLARITY_RISING;
	params->dpi.vsync_pol = LCM_POLARITY_FALLING;
	params->dpi.hsync_pol = LCM_POLARITY_FALLING;
	params->dpi.hsync_pulse_width = hpw;
	params->dpi.hsync_back_porch = hbp;
	params->dpi.hsync_front_porch = hfp;
	params->dpi.vsync_pulse_width = vpw;
	params->dpi.vsync_back_porch = vbp;
	params->dpi.vsync_front_porch = vfp;
	params->dpi.lvds_tx_en = 1;
	params->dpi.ssc_disable = 1;
	params->dpi.format = (format & 1) ? LCM_DPI_FORMAT_RGB666 : LCM_DPI_FORMAT_RGB888;
	params->dpi.rgb_order = LCM_COLOR_ORDER_RGB;
	params->dpi.is_serial_output = 0;
	params->dpi.intermediat_buffer_num = 0;
#ifndef BUILD_LK
	pr_info("H7 LCM inputs: %s %ux%u clock=%uMHz H=%u/%u/%u V=%u/%u/%u se1_68=%u\n",
		selector == PANEL_INPUT_DPI ? "LK-DPI" : "verified-stock-fallback",
		width, height, clock_mhz, hpw, hbp, hfp, vpw, vbp, vfp, format & 1);
#endif
}

static void lcm_init(void)
{
}

static void lcm_suspend(void)
{
	lcm_set_gpio_output(GPIO_LCD_PWR_EN, 0);
	if (fgisfirst) {
		fgisfirst = false;
		lcm_vgp_supply_enable();
	}

	MDELAY(20);
	lcm_vgp_supply_disable();
}

static void lcm_resume(void)
{
	lcm_vgp_supply_enable();
	MDELAY(30);
	lcm_set_gpio_output(GPIO_LCD_PWR_EN, 1);
}

LCM_DRIVER cpt_clap070wp03xg_lvds_lcm_drv = {
	.name = "cpt_clap070wp03xg_lvds",
	.set_util_funcs = lcm_set_util_funcs,
	.get_params = lcm_get_params,
	.init = lcm_init,
	.suspend = lcm_suspend,
	.resume = lcm_resume,
};
