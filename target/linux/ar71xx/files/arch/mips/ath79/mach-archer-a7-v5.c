/*
 * TP-LINK Archer A7 v5 board support
 *
 * Copyright (C) 2018 Karl-Felix Glatzer
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 */

#include <linux/gpio.h>
#include <linux/init.h>
#include <linux/platform_device.h>

#include <linux/ar8216_platform.h>

#include <asm/mach-ath79/ath79.h>
#include <asm/mach-ath79/ar71xx_regs.h>

#include "common.h"
#include "dev-eth.h"
#include "dev-gpio-buttons.h"
#include "dev-leds-gpio.h"
#include "dev-m25p80.h"
#include "dev-usb.h"
#include "dev-wmac.h"
#include "machtypes.h"
#include "pci.h"

#define ARCHER_A7_V5_GPIO_LED_SYSTEM		6
#define ARCHER_A7_V5_GPIO_LED_WLAN2G		14
#define ARCHER_A7_V5_GPIO_LED_WLAN5G		9
#define ARCHER_A7_V5_GPIO_LED_USB		7
#define ARCHER_A7_V5_GPIO_LED_WAN		21
#define ARCHER_A7_V5_GPIO_LED_WAN_FAIL		20
#define ARCHER_A7_V5_GPIO_LED_LAN1		8
#define ARCHER_A7_V5_GPIO_LED_LAN2		17
#define ARCHER_A7_V5_GPIO_LED_LAN3		16
#define ARCHER_A7_V5_GPIO_LED_LAN4		15
#define ARCHER_A7_V5_GPIO_LED_WPS		1

#define ARCHER_A7_V5_GPIO_BTN_RESET		11
#define ARCHER_A7_V5_GPIO_BTN_WPS		2

#define ARCHER_A7_V5_GPIO_USB_POWER		19

#define ARCHER_A7_V5_KEYS_POLL_INTERVAL		20	/* msecs */
#define ARCHER_A7_V5_KEYS_DEBOUNCE_INTERVAL	(3 * ARCHER_A7_V5_KEYS_POLL_INTERVAL)

#define ARCHER_A7_V5_MAC_OFFSET			0x1ff40008
#define ARCHER_A7_V5_ART_ADDR			0x1fff0000
#define ARCHER_A7_V5_WMAC_CALDATA_OFFSET	0x1000

static struct gpio_led archer_a7_v5_leds_gpio[] __initdata = {
	{
		.name		= "tp-link:green:system",
		.gpio		= ARCHER_A7_V5_GPIO_LED_SYSTEM,
		.active_low	= 1,
		.default_state	= LEDS_GPIO_DEFSTATE_ON,
	}, {
		.name		= "tp-link:green:wlan2g",
		.gpio		= ARCHER_A7_V5_GPIO_LED_WLAN2G,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:wlan5g",
		.gpio		= ARCHER_A7_V5_GPIO_LED_WLAN5G,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:usb",
		.gpio		= ARCHER_A7_V5_GPIO_LED_USB,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:wan",
		.gpio		= ARCHER_A7_V5_GPIO_LED_WAN,
		.active_low	= 1,
	}, {
		.name		= "tp-link:orange:wan",
		.gpio		= ARCHER_A7_V5_GPIO_LED_WAN_FAIL,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:lan1",
		.gpio		= ARCHER_A7_V5_GPIO_LED_LAN1,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:lan2",
		.gpio		= ARCHER_A7_V5_GPIO_LED_LAN2,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:lan3",
		.gpio		= ARCHER_A7_V5_GPIO_LED_LAN3,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:lan4",
		.gpio		= ARCHER_A7_V5_GPIO_LED_LAN4,
		.active_low	= 1,
	}, {
		.name		= "tp-link:green:wps",
		.gpio		= ARCHER_A7_V5_GPIO_LED_WPS,
		.active_low	= 1,
	},
};

static struct gpio_keys_button archer_a7_v5_gpio_keys[] __initdata = {
	{
		.desc			= "Reset button",
		.type			= EV_KEY,
		.code			= KEY_RESTART,
		.debounce_interval	= ARCHER_A7_V5_KEYS_DEBOUNCE_INTERVAL,
		.gpio			= ARCHER_A7_V5_GPIO_BTN_RESET,
		.active_low		= 1,
	}, {
		.desc			= "WPS button",
		.type			= EV_KEY,
		.code			= KEY_WPS_BUTTON,
		.debounce_interval	= ARCHER_A7_V5_KEYS_DEBOUNCE_INTERVAL,
		.gpio			= ARCHER_A7_V5_GPIO_BTN_WPS,
		.active_low		= 1,
	},
};

/* GMAC0 of the QCA8337 switch is connected to the QCA9563 SoC via SGMII */
static struct ar8327_pad_cfg archer_a7_v5_qca8337_pad0_cfg = {
	.mode = AR8327_PAD_MAC_SGMII,
	.sgmii_delay_en = true,
};

static struct ar8327_platform_data archer_a7_v5_qca8337_data = {
	.pad0_cfg = &archer_a7_v5_qca8337_pad0_cfg,
	.port0_cfg = {
		.force_link = 1,
		.speed = AR8327_PORT_SPEED_1000,
		.duplex = 1,
		.txpause = 1,
		.rxpause = 1,
	},
};

static struct mdio_board_info archer_a7_v5_mdio0_info[] = {
	{
		.bus_id = "ag71xx-mdio.0",
		.phy_addr = 0,
		.platform_data = &archer_a7_v5_qca8337_data,
	},
};

static void __init archer_a7_v5_setup(void)
{
	u8 *mac = (u8 *) KSEG1ADDR(ARCHER_A7_V5_MAC_OFFSET);
	u8 *art = (u8 *) KSEG1ADDR(ARCHER_A7_V5_ART_ADDR);
	u8 tmpmac[ETH_ALEN];

	ath79_register_m25p80(NULL);

	mdiobus_register_board_info(archer_a7_v5_mdio0_info,
				    ARRAY_SIZE(archer_a7_v5_mdio0_info));
	ath79_register_mdio(0, 0x0);

	ath79_eth0_data.phy_if_mode = PHY_INTERFACE_MODE_SGMII;
	ath79_eth0_data.speed = SPEED_1000;
	ath79_eth0_data.duplex = DUPLEX_FULL;
	ath79_eth0_data.phy_mask = BIT(0);
	ath79_eth0_data.mii_bus_dev = &ath79_mdio0_device.dev;
	ath79_init_mac(ath79_eth0_data.mac_addr, mac, 0);
	ath79_register_eth(0);

	ath79_init_mac(tmpmac, mac, 0);
	ath79_register_wmac(art + ARCHER_A7_V5_WMAC_CALDATA_OFFSET, tmpmac);

	ath79_register_pci();

	gpio_request_one(ARCHER_A7_V5_GPIO_USB_POWER,
			 GPIOF_OUT_INIT_HIGH | GPIOF_EXPORT_DIR_FIXED,
			 "USB power");
	ath79_register_usb();

	ath79_register_leds_gpio(-1, ARRAY_SIZE(archer_a7_v5_leds_gpio),
				 archer_a7_v5_leds_gpio);
	ath79_register_gpio_keys_polled(-1, ARCHER_A7_V5_KEYS_POLL_INTERVAL,
					ARRAY_SIZE(archer_a7_v5_gpio_keys),
					archer_a7_v5_gpio_keys);
}

MIPS_MACHINE(ATH79_MACH_ARCHER_A7_V5, "ARCHER-A7-V5", "TP-LINK Archer A7 v5",
	     archer_a7_v5_setup);
