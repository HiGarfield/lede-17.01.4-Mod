/*   This program is free software; you can redistribute it and/or modify
 *   it under the terms of the GNU General Public License as published by
 *   the Free Software Foundation; version 2 of the License
 *
 *   This program is distributed in the hope that it will be useful,
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *   GNU General Public License for more details.
 *
 *   Copyright (C) 2009-2015 John Crispin <blogic@openwrt.org>
 *   Copyright (C) 2009-2015 Felix Fietkau <nbd@nbd.name>
 *   Copyright (C) 2013-2015 Michael Lee <igvtee@gmail.com>
 *   Copyright (C) 2016 Vittorio Gambaletta <openwrt@vittgam.net>
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/delay.h>
#include <linux/platform_device.h>
#include <asm/mach-ralink/ralink_regs.h>
#include <linux/of_irq.h>
#include <linux/of.h>

#include <linux/switch.h>

#include "mtk_eth_soc.h"

/* HW limitations for this switch:
 * - No large frame support (PKT_MAX_LEN at most 1536)
 * - Can't have untagged vlan and tagged vlan on one port at the same time,
 *   though this might be possible using the undocumented PPE.
 */

#define RT305X_ESW_REG_ISR		0x00
#define RT305X_ESW_REG_IMR		0x04
#define RT305X_ESW_REG_FCT0		0x08
#define RT305X_ESW_REG_PFC1		0x14
#define RT305X_ESW_REG_ATS		0x24
#define RT305X_ESW_REG_ATS0		0x28
#define RT305X_ESW_REG_ATS1		0x2c
#define RT305X_ESW_REG_ATS2		0x30
#define RT305X_ESW_REG_PVIDC(_n)	(0x40 + 4 * (_n))
#define RT305X_ESW_REG_VLANI(_n)	(0x50 + 4 * (_n))
#define RT305X_ESW_REG_VMSC(_n)		(0x70 + 4 * (_n))
#define RT305X_ESW_REG_POA		0x80
#define RT305X_ESW_REG_FPA		0x84
#define RT305X_ESW_REG_SOCPC		0x8c
#define RT305X_ESW_REG_POC0		0x90
#define RT305X_ESW_REG_POC1		0x94
#define RT305X_ESW_REG_POC2		0x98
#define RT305X_ESW_REG_SGC		0x9c
#define RT305X_ESW_REG_STRT		0xa0
#define RT305X_ESW_REG_PCR0		0xc0
#define RT305X_ESW_REG_PCR1		0xc4
#define RT305X_ESW_REG_FPA2		0xc8
#define RT305X_ESW_REG_FCT2		0xcc
#define RT305X_ESW_REG_SGC2		0xe4
#define RT305X_ESW_REG_P0LED		0xa4
#define RT305X_ESW_REG_P1LED		0xa8
#define RT305X_ESW_REG_P2LED		0xac
#define RT305X_ESW_REG_P3LED		0xb0
#define RT305X_ESW_REG_P4LED		0xb4
#define RT305X_ESW_REG_PXPC(_x)		(0xe8 + (4 * _x))
#define RT305X_ESW_REG_P1PC		0xec
#define RT305X_ESW_REG_P2PC		0xf0
#define RT305X_ESW_REG_P3PC		0xf4
#define RT305X_ESW_REG_P4PC		0xf8
#define RT305X_ESW_REG_P5PC		0xfc

#define RT305X_ESW_LED_LINK		0
#define RT305X_ESW_LED_100M		1
#define RT305X_ESW_LED_DUPLEX		2
#define RT305X_ESW_LED_ACTIVITY		3
#define RT305X_ESW_LED_COLLISION	4
#define RT305X_ESW_LED_LINKACT		5
#define RT305X_ESW_LED_DUPLCOLL		6
#define RT305X_ESW_LED_10MACT		7
#define RT305X_ESW_LED_100MACT		8
/* Additional led states not in datasheet: */
#define RT305X_ESW_LED_BLINK		10
#define RT305X_ESW_LED_ON		12

#define RT305X_ESW_LINK_S		25
#define RT305X_ESW_DUPLEX_S		9
#define RT305X_ESW_SPD_S		0

#define RT305X_ESW_PCR0_WT_NWAY_DATA_S	16
#define RT305X_ESW_PCR0_WT_PHY_CMD	BIT(13)
#define RT305X_ESW_PCR0_CPU_PHY_REG_S	8

#define RT305X_ESW_PCR1_WT_DONE		BIT(0)

#define RT305X_ESW_ATS_TIMEOUT		(5 * HZ)
#define RT305X_ESW_PHY_TIMEOUT		(5 * HZ)

#define RT305X_ESW_PVIDC_PVID_M		0xfff
#define RT305X_ESW_PVIDC_PVID_S		12

#define RT305X_ESW_VLANI_VID_M		0xfff
#define RT305X_ESW_VLANI_VID_S		12

#define RT305X_ESW_VMSC_MSC_M		0xff
#define RT305X_ESW_VMSC_MSC_S		8

#define RT305X_ESW_SOCPC_DISUN2CPU_S	0
#define RT305X_ESW_SOCPC_DISMC2CPU_S	8
#define RT305X_ESW_SOCPC_DISBC2CPU_S	16
#define RT305X_ESW_SOCPC_CRC_PADDING	BIT(25)

#define RT305X_ESW_POC0_EN_BP_S		0
#define RT305X_ESW_POC0_EN_FC_S		8
#define RT305X_ESW_POC0_DIS_RMC2CPU_S	16
#define RT305X_ESW_POC0_DIS_PORT_M	0x7f
#define RT305X_ESW_POC0_DIS_PORT_S	23

#define RT305X_ESW_POC2_UNTAG_EN_M	0xff
#define RT305X_ESW_POC2_UNTAG_EN_S	0
#define RT305X_ESW_POC2_ENAGING_S	8
#define RT305X_ESW_POC2_DIS_UC_PAUSE_S	16

#define RT305X_ESW_SGC2_DOUBLE_TAG_M	0x7f
#define RT305X_ESW_SGC2_DOUBLE_TAG_S	0
#define RT305X_ESW_SGC2_LAN_PMAP_M	0x3f
#define RT305X_ESW_SGC2_LAN_PMAP_S	24

#define RT305X_ESW_PFC1_EN_VLAN_M	0xff
#define RT305X_ESW_PFC1_EN_VLAN_S	16
#define RT305X_ESW_PFC1_EN_TOS_S	24

#define RT305X_ESW_VLAN_NONE		0xfff

#define RT305X_ESW_GSC_BC_STROM_MASK	0x3
#define RT305X_ESW_GSC_BC_STROM_SHIFT	4

#define RT305X_ESW_GSC_LED_FREQ_MASK	0x3
#define RT305X_ESW_GSC_LED_FREQ_SHIFT	23

#define RT305X_ESW_POA_LINK_MASK	0x1f
#define RT305X_ESW_POA_LINK_SHIFT	25

#define RT305X_ESW_PORT_ST_CHG		BIT(26)
#define RT305X_ESW_PORT0		0
#define RT305X_ESW_PORT1		1
#define RT305X_ESW_PORT2		2
#define RT305X_ESW_PORT3		3
#define RT305X_ESW_PORT4		4
#define RT305X_ESW_PORT5		5
#define RT305X_ESW_PORT6		6

#define RT305X_ESW_PORTS_NONE		0

#define RT305X_ESW_PMAP_LLLLLL		0x3f
#define RT305X_ESW_PMAP_LLLLWL		0x2f
#define RT305X_ESW_PMAP_WLLLLL		0x3e

#define RT305X_ESW_PORTS_INTERNAL					\
		(BIT(RT305X_ESW_PORT0) | BIT(RT305X_ESW_PORT1) |	\
		 BIT(RT305X_ESW_PORT2) | BIT(RT305X_ESW_PORT3) |	\
		 BIT(RT305X_ESW_PORT4))

#define RT305X_ESW_PORTS_NOCPU						\
		(RT305X_ESW_PORTS_INTERNAL | BIT(RT305X_ESW_PORT5))

#define RT305X_ESW_PORTS_CPU	BIT(RT305X_ESW_PORT6)

#define RT305X_ESW_PORTS_ALL						\
		(RT305X_ESW_PORTS_NOCPU | RT305X_ESW_PORTS_CPU)

#define RT305X_ESW_NUM_VLANS		16
/* 0xfff is RT305X_ESW_VLAN_NONE, the reserved "no VLAN" marker written
 * into every empty slot by esw_apply_config(). Only VIDs 0..4094 are
 * usable. swconfig takes this value as swdev->vlans and rejects any
 * port_vlan >= it, so defining it as the sentinel keeps the VLAN table,
 * set_vlan_ports(), get_vlan_ports() and the pvid check in sync.
 */
#define RT305X_ESW_NUM_VIDS		RT305X_ESW_VLAN_NONE
#define RT305X_ESW_NUM_PORTS		7
#define RT305X_ESW_NUM_LANWAN		6
#define RT305X_ESW_NUM_LEDS		5

#define RT5350_ESW_REG_PXTPC(_x)	(0x150 + (4 * _x))
#define RT5350_EWS_REG_LED_POLARITY	0x168
#define RT305X_RESET_ESW		BIT(23)
#define RT5350_RESET_EPHY		BIT(24)

enum {
	/* Global attributes. */
	RT305X_ESW_ATTR_ENABLE_VLAN,
	RT305X_ESW_ATTR_ALT_VLAN_DISABLE,
	RT305X_ESW_ATTR_BC_STATUS,
	RT305X_ESW_ATTR_LED_FREQ,
	/* Port attributes. */
	RT305X_ESW_ATTR_PORT_DISABLE,
	RT305X_ESW_ATTR_PORT_DOUBLETAG,
	RT305X_ESW_ATTR_PORT_UNTAG,
	RT305X_ESW_ATTR_PORT_LED,
	RT305X_ESW_ATTR_PORT_LAN,
	RT305X_ESW_ATTR_PORT_RECV_BAD,
	RT305X_ESW_ATTR_PORT_RECV_GOOD,
	RT5350_ESW_ATTR_PORT_TR_BAD,
	RT5350_ESW_ATTR_PORT_TR_GOOD,
};

struct esw_port {
	bool	disable;
	bool	doubletag;
	bool	untag;
	u8	led;
	u16	pvid;
};

struct esw_vlan {
	u8	ports;
	u16	vid;
};

enum {
	RT305X_ESW_VLAN_CONFIG_NONE = 0,
	RT305X_ESW_VLAN_CONFIG_LLLLW,
	RT305X_ESW_VLAN_CONFIG_WLLLL,
};

struct rt305x_esw {
	struct device		*dev;
	void __iomem		*base;
	int			irq;

	/* Protects against concurrent register r/w operations. */
	spinlock_t		reg_rw_lock;

	/* Serialises whole MDIO (PCR0/PCR1) transactions; a spinlock is
	 * unsuitable here because the busy-wait can last for an extended
	 * period on a hung PHY
	 */
	struct mutex		mii_lock;

	/* Records any timed-out PCR0/PCR1 transaction since the last
	 * esw_hw_init() reset. The calibration sequence issues dozens of
	 * writes whose return values cannot all be checked at the call
	 * site; esw_hw_init() reads this flag so a failed register page
	 * switch is still reported to probe/reset instead of being
	 * silently ignored.
	 */
	bool			mii_failed;
	/* Set only while esw_hw_init() runs so a timeout aborts the
	 * remaining calibration writes in that sequence without making
	 * later runtime port-power transitions fail permanently.
	 */
	bool			mii_abort;

	/* Serialises esw_apply_config() against the set callbacks that
	 * modify the software state it reads, so a VLANI/VMSC/PVIDC
	 * triple cannot be programmed half old, half new
	 */
	struct mutex		update_lock;

	unsigned char		port_map;
	unsigned char		port_disable;
	unsigned int		reg_initval_fct2;
	unsigned int		reg_initval_fpa2;
	unsigned int		reg_led_polarity;
	/* of_property_read_u32() succeeds with out_value == 0, so the
	 * numeric fields above cannot double as "property present" flags.
	 * Track presence separately: a DT that deliberately programs
	 * LAN_PMAP/FCT2/FPA2 to 0 must not silently receive the hard-coded
	 * defaults. Zero-initialised by devm_kzalloc() when absent.
	 */
	bool			port_map_valid;
	bool			fct2_valid;
	bool			fpa2_valid;

	/* Software accumulation for the 16-bit hardware packet counters,
	 * which wrap quickly on fast ports. Keep the accumulators 64 bit:
	 * a u32 one wraps after 4G packets and makes the exported counter
	 * jump back to zero. switch_val.value.i is u32, so the getters
	 * saturate the reported value instead of truncating it.
	 */
	u16			last_recv[RT305X_ESW_NUM_LANWAN][2];
	u64			accum_recv[RT305X_ESW_NUM_LANWAN][2];
	u16			last_tr[RT305X_ESW_NUM_LANWAN][2];
	u64			accum_tr[RT305X_ESW_NUM_LANWAN][2];

	struct switch_dev	swdev;
	bool			global_vlan_enable;
	bool			alt_vlan_disable;
	int			bc_storm_protect;
	int			led_frequency;
	struct esw_vlan vlans[RT305X_ESW_NUM_VLANS];
	struct esw_port ports[RT305X_ESW_NUM_PORTS];

};

static inline void esw_w32(struct rt305x_esw *esw, u32 val, unsigned reg)
{
	__raw_writel(val, esw->base + reg);
}

static inline u32 esw_r32(struct rt305x_esw *esw, unsigned reg)
{
	return __raw_readl(esw->base + reg);
}

static inline void esw_rmw_raw(struct rt305x_esw *esw, unsigned reg,
			       unsigned long mask, unsigned long val)
{
	unsigned long t;

	t = __raw_readl(esw->base + reg) & ~mask;
	/* Only the bits named by mask belong to this field. OR-ing an
	 * unmasked val lets a caller clobber unrelated configuration bits
	 * of the same register (e.g. SGC2's 6-bit LAN_PMAP with the
	 * 8-bit DT portmap value, which also set bits 30/31).
	 */
	__raw_writel(t | (val & mask), esw->base + reg);
}

static void esw_rmw(struct rt305x_esw *esw, unsigned reg,
		    unsigned long mask, unsigned long val)
{
	unsigned long flags;

	spin_lock_irqsave(&esw->reg_rw_lock, flags);
	esw_rmw_raw(esw, reg, mask, val);
	spin_unlock_irqrestore(&esw->reg_rw_lock, flags);
}

static u32 rt305x_mii_write(struct rt305x_esw *esw, u32 phy_addr,
			    u32 phy_register, u32 write_data)
{
	unsigned long t_start;
	int ret = 0;

	/* The two busy-waits and the PCR0 command write are one
	 * transaction: a concurrent writer would clobber the command
	 * word in between. mii_lock is a mutex, so the polling loop is
	 * allowed to sleep. usleep_range() yields the CPU and keeps the
	 * timer tick running while this path holds update_lock and the
	 * swconfig sw_mutex for up to the jiffies timeout; a udelay()
	 * loop here could spin for seconds and starve every other user.
	 */
	mutex_lock(&esw->mii_lock);
	/* A wedged MDIO engine already failed this calibration sequence;
	 * fail fast instead of paying another multi-second timeout for
	 * every remaining register write.
	 */
	if (esw->mii_abort && esw->mii_failed) {
		mutex_unlock(&esw->mii_lock);
		return 1;
	}
	/* Start the timeout only once the transaction owns the lock:
	 * waiting behind another multi-second transaction must not be
	 * reported as a hardware MDIO timeout.
	 */
	t_start = jiffies;

	/* NOTE on WT_DONE polarity: the first wait below breaks when
	 * WT_DONE is *clear*, the second when it is *set*. This is only
	 * self-consistent if issuing the PCR0 command clears a
	 * previously latched WT_DONE. The driver has always relied on
	 * that behaviour (a stuck flag would surface as an immediate
	 * MDIO timeout on the very first write); verify against the
	 * datasheet before "fixing" either condition.
	 */
	while (1) {
		if (!(esw_r32(esw, RT305X_ESW_REG_PCR1) &
		      RT305X_ESW_PCR1_WT_DONE))
			break;
		if (time_after(jiffies, t_start + RT305X_ESW_PHY_TIMEOUT)) {
			ret = 1;
			goto out;
		}
		usleep_range(5, 10);
	}

	write_data &= 0xffff;
	esw_w32(esw, (write_data << RT305X_ESW_PCR0_WT_NWAY_DATA_S) |
		      (phy_register << RT305X_ESW_PCR0_CPU_PHY_REG_S) |
		      (phy_addr) | RT305X_ESW_PCR0_WT_PHY_CMD,
		RT305X_ESW_REG_PCR0);

	t_start = jiffies;
	while (1) {
		if (esw_r32(esw, RT305X_ESW_REG_PCR1) &
			    RT305X_ESW_PCR1_WT_DONE)
			break;

		if (time_after(jiffies, t_start + RT305X_ESW_PHY_TIMEOUT)) {
			ret = 1;
			break;
		}
		usleep_range(5, 10);
	}
out:
	if (ret) {
		dev_err(esw->dev, "ramips_eth: MDIO timeout\n");
		/* Clear the command/data fields so a stuck WT_PHY_CMD or
		 * latched transaction state does not keep the MDIO engine
		 * wedged for the next attempt.
		 */
		esw_w32(esw, 0, RT305X_ESW_REG_PCR0);
		/* esw_hw_init() reads this flag under the same lock. Writing
		 * it after mutex_unlock() would leave the only shared state
		 * of the calibration sequence unprotected.
		 */
		esw->mii_failed = true;
	}
	mutex_unlock(&esw->mii_lock);
	return ret;
}

static unsigned esw_get_vlan_id(struct rt305x_esw *esw, unsigned vlan)
{
	unsigned s;
	unsigned val;

	s = RT305X_ESW_VLANI_VID_S * (vlan % 2);
	val = esw_r32(esw, RT305X_ESW_REG_VLANI(vlan / 2));
	val = (val >> s) & RT305X_ESW_VLANI_VID_M;

	return val;
}

static void esw_set_vlan_id(struct rt305x_esw *esw, unsigned vlan, unsigned vid)
{
	unsigned s;

	s = RT305X_ESW_VLANI_VID_S * (vlan % 2);
	esw_rmw(esw,
		       RT305X_ESW_REG_VLANI(vlan / 2),
		       RT305X_ESW_VLANI_VID_M << s,
		       (vid & RT305X_ESW_VLANI_VID_M) << s);
}

static unsigned esw_get_pvid(struct rt305x_esw *esw, unsigned port)
{
	unsigned s, val;

	s = RT305X_ESW_PVIDC_PVID_S * (port % 2);
	val = esw_r32(esw, RT305X_ESW_REG_PVIDC(port / 2));
	return (val >> s) & RT305X_ESW_PVIDC_PVID_M;
}

static void esw_set_pvid(struct rt305x_esw *esw, unsigned port, unsigned pvid)
{
	unsigned s;

	s = RT305X_ESW_PVIDC_PVID_S * (port % 2);
	esw_rmw(esw,
		       RT305X_ESW_REG_PVIDC(port / 2),
		       RT305X_ESW_PVIDC_PVID_M << s,
		       (pvid & RT305X_ESW_PVIDC_PVID_M) << s);
}

static unsigned esw_get_vmsc(struct rt305x_esw *esw, unsigned vlan)
{
	unsigned s, val;

	s = RT305X_ESW_VMSC_MSC_S * (vlan % 4);
	val = esw_r32(esw, RT305X_ESW_REG_VMSC(vlan / 4));
	val = (val >> s) & RT305X_ESW_VMSC_MSC_M;

	return val;
}

static void esw_set_vmsc(struct rt305x_esw *esw, unsigned vlan, unsigned msc)
{
	unsigned s;

	s = RT305X_ESW_VMSC_MSC_S * (vlan % 4);
	/* s reaches 24 for the fourth entry per register. Both operands of
	 * esw_rmw() are unsigned long: shifting the int constant 0xff by
	 * 24 overflows a signed int (UB) and would sign-extend into the
	 * upper half of a 64-bit unsigned long. Widen before shifting.
	 */
	esw_rmw(esw,
		       RT305X_ESW_REG_VMSC(vlan / 4),
		       (unsigned long)RT305X_ESW_VMSC_MSC_M << s,
		       (unsigned long)(msc & RT305X_ESW_VMSC_MSC_M) << s);
}

static unsigned esw_get_port_disable(struct rt305x_esw *esw)
{
	unsigned reg;

	reg = esw_r32(esw, RT305X_ESW_REG_POC0);
	return (reg >> RT305X_ESW_POC0_DIS_PORT_S) &
	       RT305X_ESW_POC0_DIS_PORT_M;
}

static void esw_phy_power(struct rt305x_esw *esw, int port, bool up)
{
	u32 val = up ? (BMCR_FULLDPLX | BMCR_ANENABLE | BMCR_ANRESTART |
			BMCR_SPEED100) : BMCR_PDOWN;

	if (rt305x_mii_write(esw, port, MII_BMCR, val))
		dev_warn(esw->dev, "port %d: PHY power-%s failed\n",
			 port, up ? "up" : "down");
}

static int esw_set_port_disable(struct rt305x_esw *esw, unsigned disable_mask)
{
	unsigned old_mask;
	unsigned enable_mask;
	unsigned changed;
	int ret = 0;
	int i;

	old_mask = esw_get_port_disable(esw);
	changed = old_mask ^ disable_mask;
	enable_mask = old_mask & disable_mask;

	/* enable before writing to MII */
	esw_rmw(esw, RT305X_ESW_REG_POC0,
		       (RT305X_ESW_POC0_DIS_PORT_M <<
			RT305X_ESW_POC0_DIS_PORT_S),
		       enable_mask << RT305X_ESW_POC0_DIS_PORT_S);

	for (i = 0; i < RT305X_ESW_NUM_LEDS; i++) {
		if (!(changed & (1 << i)))
			continue;
		if (disable_mask & (1 << i)) {
			/* disable */
			if (rt305x_mii_write(esw, i, MII_BMCR, BMCR_PDOWN)) {
				ret = -EIO;
				break;
			}
		} else {
			/* enable */
			if (rt305x_mii_write(esw, i, MII_BMCR,
					     BMCR_FULLDPLX |
					     BMCR_ANENABLE |
					     BMCR_ANRESTART |
					     BMCR_SPEED100)) {
				ret = -EIO;
				break;
			}
		}
	}

	/* disable after writing to MII; on failure leave the old POC0
	 * mask in place so the next apply still sees the pending delta
	 * and retries the failed PHY power write.
	 */
	if (ret) {
		esw_rmw(esw, RT305X_ESW_REG_POC0,
			       (RT305X_ESW_POC0_DIS_PORT_M <<
				RT305X_ESW_POC0_DIS_PORT_S),
			       old_mask << RT305X_ESW_POC0_DIS_PORT_S);
		return ret;
	}
	esw_rmw(esw, RT305X_ESW_REG_POC0,
		       (RT305X_ESW_POC0_DIS_PORT_M <<
			RT305X_ESW_POC0_DIS_PORT_S),
		       disable_mask << RT305X_ESW_POC0_DIS_PORT_S);

	return 0;
}

static void esw_set_gsc(struct rt305x_esw *esw)
{
	esw_rmw(esw, RT305X_ESW_REG_SGC,
		RT305X_ESW_GSC_BC_STROM_MASK << RT305X_ESW_GSC_BC_STROM_SHIFT,
		esw->bc_storm_protect << RT305X_ESW_GSC_BC_STROM_SHIFT);
	esw_rmw(esw, RT305X_ESW_REG_SGC,
		RT305X_ESW_GSC_LED_FREQ_MASK << RT305X_ESW_GSC_LED_FREQ_SHIFT,
		esw->led_frequency << RT305X_ESW_GSC_LED_FREQ_SHIFT);
}

static int esw_apply_config(struct switch_dev *dev);

static int esw_hw_init(struct rt305x_esw *esw)
{
	int i, ret;
	u32 poc0;
	u8 port_disable = 0;
	u8 port_map = RT305X_ESW_PMAP_LLLLLL;

	/* All calibration writes below share the PCR0/PCR1 command
	 * register. Start a fresh error record under mii_lock, which also
	 * guards the flag in rt305x_mii_write(): a previous apply may have
	 * flagged a timeout that has nothing to do with this init pass.
	 */
	mutex_lock(&esw->mii_lock);
	esw->mii_failed = false;
	esw->mii_abort = true;
	mutex_unlock(&esw->mii_lock);

	/* vodoo from original driver */
	esw_w32(esw, 0xC8A07850, RT305X_ESW_REG_FCT0);
	esw_w32(esw, 0x00000000, RT305X_ESW_REG_SGC2);
	/* Port priority 1 for all ports, vlan enabled. */
	esw_w32(esw, 0x00005555 |
		     (RT305X_ESW_PORTS_ALL << RT305X_ESW_PFC1_EN_VLAN_S),
		RT305X_ESW_REG_PFC1);

	/* Enable Back Pressure and Flow Control on all ports. A full
	 * 32-bit write also clears the DIS_PORT field (bits 23..29),
	 * which esw_get_port_disable() below is supposed to read back as
	 * the pre-existing port configuration; with the full write that
	 * read was always zero. Only touch the two BP/FC fields.
	 */
	poc0 = (RT305X_ESW_PORTS_ALL << RT305X_ESW_POC0_EN_BP_S) |
	       (RT305X_ESW_PORTS_ALL << RT305X_ESW_POC0_EN_FC_S);
	esw_rmw(esw, RT305X_ESW_REG_POC0, poc0, poc0);

	/* Enable Aging, and VLAN TAG removal */
	esw_w32(esw, ((RT305X_ESW_PORTS_ALL << RT305X_ESW_POC2_ENAGING_S) |
		      (RT305X_ESW_PORTS_NOCPU << RT305X_ESW_POC2_UNTAG_EN_S)),
		RT305X_ESW_REG_POC2);

	/* Use the presence flags, not the values: 0 is a legitimate
	 * register image and must not be replaced by the defaults.
	 */
	if (esw->fct2_valid)
		esw_w32(esw, esw->reg_initval_fct2, RT305X_ESW_REG_FCT2);
	else
		esw_w32(esw, 0x0002500c, RT305X_ESW_REG_FCT2);

	/* 300s aging timer, max packet len 1536, broadcast storm prevention
	 * disabled, disable collision abort, mac xor48 hash, 10 packet back
	 * pressure jam, GMII disable was_transmit, back pressure disabled,
	 * 30ms led flash, unmatched IGMP as broadcast, rmc tb fault to all
	 * ports.
	 */
	esw_w32(esw, 0x0008a301, RT305X_ESW_REG_SGC);

	/* Setup SoC Port control register */
	esw_w32(esw,
		(RT305X_ESW_SOCPC_CRC_PADDING |
		(RT305X_ESW_PORTS_CPU << RT305X_ESW_SOCPC_DISUN2CPU_S) |
		(RT305X_ESW_PORTS_CPU << RT305X_ESW_SOCPC_DISMC2CPU_S) |
		(RT305X_ESW_PORTS_CPU << RT305X_ESW_SOCPC_DISBC2CPU_S)),
		RT305X_ESW_REG_SOCPC);

	/* ext phy base addr 31, enable port 5 polling, rx/tx clock skew 1,
	 * turbo mii off, rgmi 3.3v off
	 * port5: disabled
	 * port6: enabled, gige, full-duplex, rx/tx-flow-control
	 */
	if (esw->fpa2_valid)
		esw_w32(esw, esw->reg_initval_fpa2, RT305X_ESW_REG_FPA2);
	else
		esw_w32(esw, 0x3f502b28, RT305X_ESW_REG_FPA2);
	esw_w32(esw, 0x00000000, RT305X_ESW_REG_FPA);

	/* Force Link/Activity on ports */
	esw_w32(esw, 0x00000005, RT305X_ESW_REG_P0LED);
	esw_w32(esw, 0x00000005, RT305X_ESW_REG_P1LED);
	esw_w32(esw, 0x00000005, RT305X_ESW_REG_P2LED);
	esw_w32(esw, 0x00000005, RT305X_ESW_REG_P3LED);
	esw_w32(esw, 0x00000005, RT305X_ESW_REG_P4LED);

	/* Copy disabled port configuration from device tree setup */
	port_disable = esw->port_disable;

	/* Disable nonexistent ports by reading the switch config
	 * after having enabled all possible ports above
	 */
	port_disable |= esw_get_port_disable(esw);

	for (i = 0; i < 6; i++)
		esw->ports[i].disable = (port_disable & (1 << i)) != 0;

	if (ralink_soc == RT305X_SOC_RT3352) {
		/* reset EPHY */
		fe_reset(RT5350_RESET_EPHY);

		rt305x_mii_write(esw, 0, 31, 0x8000);
		for (i = 0; i < 5; i++) {
			esw_phy_power(esw, i, !esw->ports[i].disable);
			/* TX10 waveform coefficient LSB=0 disable PHY */
			rt305x_mii_write(esw, i, 26, 0x1601);
			/* TX100/TX10 AD/DA current bias */
			rt305x_mii_write(esw, i, 29, 0x7016);
			/* TX100 slew rate control */
			rt305x_mii_write(esw, i, 30, 0x0038);
		}

		/* select global register */
		rt305x_mii_write(esw, 0, 31, 0x0);
		/* enlarge agcsel threshold 3 and threshold 2 */
		rt305x_mii_write(esw, 0, 1, 0x4a40);
		/* enlarge agcsel threshold 5 and threshold 4 */
		rt305x_mii_write(esw, 0, 2, 0x6254);
		/* enlarge agcsel threshold  */
		rt305x_mii_write(esw, 0, 3, 0xa17f);
		rt305x_mii_write(esw, 0, 12, 0x7eaa);
		/* longer TP_IDL tail length */
		rt305x_mii_write(esw, 0, 14, 0x65);
		/* increased squelch pulse count threshold. */
		rt305x_mii_write(esw, 0, 16, 0x0684);
		/* set TX10 signal amplitude threshold to minimum */
		rt305x_mii_write(esw, 0, 17, 0x0fe0);
		/* set squelch amplitude to higher threshold */
		rt305x_mii_write(esw, 0, 18, 0x40ba);
		/* tune TP_IDL tail and head waveform, enable power
		 * down slew rate control
		 */
		rt305x_mii_write(esw, 0, 22, 0x253f);
		/* set PLL/Receive bias current are calibrated */
		rt305x_mii_write(esw, 0, 27, 0x2fda);
		/* change PLL/Receive bias current to internal(RT3350) */
		rt305x_mii_write(esw, 0, 28, 0xc410);
		/* change PLL bias current to internal(RT3052_MP3) */
		rt305x_mii_write(esw, 0, 29, 0x598b);
		/* select local register */
		rt305x_mii_write(esw, 0, 31, 0x8000);
	} else if (ralink_soc == RT305X_SOC_RT5350) {
		/* reset EPHY */
		fe_reset(RT5350_RESET_EPHY);

		/* set the led polarity */
		esw_w32(esw, esw->reg_led_polarity & 0x1F,
			RT5350_EWS_REG_LED_POLARITY);

		/* local registers */
		rt305x_mii_write(esw, 0, 31, 0x8000);
		for (i = 0; i < 5; i++) {
			esw_phy_power(esw, i, !esw->ports[i].disable);
			/* TX10 waveform coefficient LSB=0 disable PHY */
			rt305x_mii_write(esw, i, 26, 0x1601);
			/* TX100/TX10 AD/DA current bias */
			rt305x_mii_write(esw, i, 29, 0x7015);
			/* TX100 slew rate control */
			rt305x_mii_write(esw, i, 30, 0x0038);
		}

		/* global registers */
		rt305x_mii_write(esw, 0, 31, 0x0);
		/* enlarge agcsel threshold 3 and threshold 2 */
		rt305x_mii_write(esw, 0, 1, 0x4a40);
		/* enlarge agcsel threshold 5 and threshold 4 */
		rt305x_mii_write(esw, 0, 2, 0x6254);
		/* enlarge agcsel threshold 6 */
		rt305x_mii_write(esw, 0, 3, 0xa17f);
		rt305x_mii_write(esw, 0, 12, 0x7eaa);
		/* longer TP_IDL tail length */
		rt305x_mii_write(esw, 0, 14, 0x65);
		/* increased squelch pulse count threshold. */
		rt305x_mii_write(esw, 0, 16, 0x0684);
		/* set TX10 signal amplitude threshold to minimum */
		rt305x_mii_write(esw, 0, 17, 0x0fe0);
		/* set squelch amplitude to higher threshold */
		rt305x_mii_write(esw, 0, 18, 0x40ba);
		/* tune TP_IDL tail and head waveform, enable power
		 * down slew rate control
		 */
		rt305x_mii_write(esw, 0, 22, 0x253f);
		/* set PLL/Receive bias current are calibrated */
		rt305x_mii_write(esw, 0, 27, 0x2fda);
		/* change PLL/Receive bias current to internal(RT3350) */
		rt305x_mii_write(esw, 0, 28, 0xc410);
		/* change PLL bias current to internal(RT3052_MP3) */
		rt305x_mii_write(esw, 0, 29, 0x598b);
		/* select local register */
		rt305x_mii_write(esw, 0, 31, 0x8000);
	} else if (ralink_soc == MT762X_SOC_MT7628AN || ralink_soc == MT762X_SOC_MT7688) {
		int i;

		/* reset EPHY */
		fe_reset(RT5350_RESET_EPHY);

		rt305x_mii_write(esw, 0, 31, 0x2000); /* change G2 page */
		rt305x_mii_write(esw, 0, 26, 0x0020);

		for (i = 0; i < 5; i++) {
			rt305x_mii_write(esw, i, 31, 0x8000);
			/* Copy disabled port configuration from device tree
			 * setup like the RT3352/RT5350/default branches do:
			 * powering up a PHY that portdisable asked to keep
			 * down contradicts ports[] and POC0 DIS_PORT.
			 */
			esw_phy_power(esw, i, !esw->ports[i].disable);
			rt305x_mii_write(esw, i, 30, 0xa000);
			rt305x_mii_write(esw, i, 31, 0xa000);
			rt305x_mii_write(esw, i, 16, 0x0606);
			rt305x_mii_write(esw, i, 23, 0x0f0e);
			rt305x_mii_write(esw, i, 24, 0x1610);
			rt305x_mii_write(esw, i, 30, 0x1f15);
			rt305x_mii_write(esw, i, 28, 0x6111);
			rt305x_mii_write(esw, i, 31, 0x2000);
			rt305x_mii_write(esw, i, 26, 0x0000);
		}

		/* 100Base AOI setting */
		rt305x_mii_write(esw, 0, 31, 0x5000);
		rt305x_mii_write(esw, 0, 19, 0x004a);
		rt305x_mii_write(esw, 0, 20, 0x015a);
		rt305x_mii_write(esw, 0, 21, 0x00ee);
		rt305x_mii_write(esw, 0, 22, 0x0033);
		rt305x_mii_write(esw, 0, 23, 0x020a);
		rt305x_mii_write(esw, 0, 24, 0x0000);
		rt305x_mii_write(esw, 0, 25, 0x024a);
		rt305x_mii_write(esw, 0, 26, 0x035a);
		rt305x_mii_write(esw, 0, 27, 0x02ee);
		rt305x_mii_write(esw, 0, 28, 0x0233);
		rt305x_mii_write(esw, 0, 29, 0x000a);
		rt305x_mii_write(esw, 0, 30, 0x0000);
	} else {
		rt305x_mii_write(esw, 0, 31, 0x8000);
		for (i = 0; i < 5; i++) {
			esw_phy_power(esw, i, !esw->ports[i].disable);
			/* TX10 waveform coefficient */
			rt305x_mii_write(esw, i, 26, 0x1601);
			/* TX100/TX10 AD/DA current bias */
			rt305x_mii_write(esw, i, 29, 0x7058);
			/* TX100 slew rate control */
			rt305x_mii_write(esw, i, 30, 0x0018);
		}

		/* PHY IOT */
		/* select global register */
		rt305x_mii_write(esw, 0, 31, 0x0);
		/* tune TP_IDL tail and head waveform */
		rt305x_mii_write(esw, 0, 22, 0x052f);
		/* set TX10 signal amplitude threshold to minimum */
		rt305x_mii_write(esw, 0, 17, 0x0fe0);
		/* set squelch amplitude to higher threshold */
		rt305x_mii_write(esw, 0, 18, 0x40ba);
		/* longer TP_IDL tail length */
		rt305x_mii_write(esw, 0, 14, 0x65);
		/* select local register */
		rt305x_mii_write(esw, 0, 31, 0x8000);
	}

	/* A present "mediatek,portmap" of 0 means no LAN ports; do not
	 * fall back to the all-LAN default just because the value is 0.
	 */
	if (esw->port_map_valid)
		port_map = esw->port_map;
	else
		port_map = RT305X_ESW_PMAP_LLLLLL;

	/* Unused HW feature, but still nice to be consistent here...
	 * This is also exported to userspace ('lan' attribute) so it's
	 * conveniently usable to decide which ports go into the wan vlan by
	 * default.
	 */
	esw_rmw(esw, RT305X_ESW_REG_SGC2,
		RT305X_ESW_SGC2_LAN_PMAP_M << RT305X_ESW_SGC2_LAN_PMAP_S,
		port_map << RT305X_ESW_SGC2_LAN_PMAP_S);

	/* make the switch leds blink */
	for (i = 0; i < RT305X_ESW_NUM_LEDS; i++)
		esw->ports[i].led = 0x05;

	/* Apply the empty config. */
	ret = esw_apply_config(&esw->swdev);

	/* The RT3352/RT5350/MT7628/default calibration sequences issue
	 * dozens of PHY writes whose individual return values are not
	 * checked. A timed-out write leaves the PHY on the wrong register
	 * page, so every later calibration value lands in an unrelated
	 * register (BMCR/ANAR included). Finish programming, like
	 * esw_apply_config() does for its own MII writes, but report the
	 * failure to esw_probe()/esw_reset_switch() instead of returning
	 * success. apply_config()'s own error takes precedence.
	 */
	mutex_lock(&esw->mii_lock);
	if (esw->mii_failed && !ret)
		ret = -EIO;
	esw->mii_failed = false;
	esw->mii_abort = false;
	mutex_unlock(&esw->mii_lock);

	/* Do not touch the IMR here: esw_reset_switch() calls this
	 * function with the handler already installed, and esw_probe()
	 * deliberately keeps every source masked until devm_request_irq()
	 * has registered the action. Unmasking here would leave an
	 * asserted port-change line with no handler during probe.
	 */
	return ret;
}

static irqreturn_t esw_interrupt(int irq, void *_esw)
{
	struct rt305x_esw *esw = (struct rt305x_esw *)_esw;
	u32 status, link;

	status = esw_r32(esw, RT305X_ESW_REG_ISR);
	/* The port-change source is the only one this handler owns. On a
	 * spurious/shared interrupt there is nothing to acknowledge:
	 * writing 0 into the W1C register clears no bit, and claiming
	 * IRQ_HANDLED hides a permanently asserted level line from the
	 * generic spurious-IRQ detection, which then re-enters forever.
	 */
	if (!(status & RT305X_ESW_PORT_ST_CHG))
		return IRQ_NONE;

	link = esw_r32(esw, RT305X_ESW_REG_POA);
	link >>= RT305X_ESW_POA_LINK_SHIFT;
	link &= RT305X_ESW_POA_LINK_MASK;
	dev_info(esw->dev, "link changed 0x%02X\n", link);
	/* The ISR is write-one-to-clear and only the port-change source is
	 * unmasked by esw_probe(). Writing back the whole snapshot also
	 * clears any status bit that became set while this handler was
	 * running, losing that event. Acknowledge only the bit this
	 * handler observed, as gsw_interrupt_mt7620() already does.
	 */
	esw_w32(esw, status & RT305X_ESW_PORT_ST_CHG, RT305X_ESW_REG_ISR);

	return IRQ_HANDLED;
}

static int esw_apply_config(struct switch_dev *dev)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	int i, ret;
	u8 disable = 0;
	u8 doubletag = 0;
	u8 en_vlan = 0;
	u8 untag = 0;

	mutex_lock(&esw->update_lock);

	for (i = 0; i < RT305X_ESW_NUM_VLANS; i++) {
		u32 vid, vmsc;
		if (esw->global_vlan_enable) {
			vid = esw->vlans[i].vid;
			vmsc = esw->vlans[i].ports;
			/* Empty slots are zero-initialised and VID 0 is a
			 * legal VLAN ID. Writing 0 into every unused slot
			 * fills the hardware table with duplicate VID 0
			 * entries and erases the 0xfff "no VLAN" sentinel
			 * used by the rest of the driver.
			 */
			if (vmsc == RT305X_ESW_PORTS_NONE)
				vid = RT305X_ESW_VLAN_NONE;
		} else {
			vid = RT305X_ESW_VLAN_NONE;
			vmsc = RT305X_ESW_PORTS_NONE;
		}
		esw_set_vlan_id(esw, i, vid);
		esw_set_vmsc(esw, i, vmsc);
	}

	for (i = 0; i < RT305X_ESW_NUM_PORTS; i++) {
		u32 pvid;
		disable |= esw->ports[i].disable << i;
		if (esw->global_vlan_enable) {
			doubletag |= esw->ports[i].doubletag << i;
			en_vlan   |= 1                       << i;
			untag     |= esw->ports[i].untag     << i;
			pvid       = esw->ports[i].pvid;
		} else {
			int x = esw->alt_vlan_disable ? 0 : 1;
			doubletag |= x << i;
			en_vlan   |= x << i;
			untag     |= x << i;
			pvid       = 0;
		}
		esw_set_pvid(esw, i, pvid);
		if (i < RT305X_ESW_NUM_LEDS)
			esw_w32(esw, esw->ports[i].led,
				      RT305X_ESW_REG_P0LED + 4*i);
	}

	esw_set_gsc(esw);
	/* finish programming the remaining registers even when a PHY
	 * write timed out, but report the failure to the caller instead
	 * of pretending the port state matches the request
	 */
	ret = esw_set_port_disable(esw, disable);
	esw_rmw(esw, RT305X_ESW_REG_SGC2,
		       (RT305X_ESW_SGC2_DOUBLE_TAG_M <<
			RT305X_ESW_SGC2_DOUBLE_TAG_S),
		       doubletag << RT305X_ESW_SGC2_DOUBLE_TAG_S);
	esw_rmw(esw, RT305X_ESW_REG_PFC1,
		       RT305X_ESW_PFC1_EN_VLAN_M << RT305X_ESW_PFC1_EN_VLAN_S,
		       en_vlan << RT305X_ESW_PFC1_EN_VLAN_S);
	esw_rmw(esw, RT305X_ESW_REG_POC2,
		       RT305X_ESW_POC2_UNTAG_EN_M << RT305X_ESW_POC2_UNTAG_EN_S,
		       untag << RT305X_ESW_POC2_UNTAG_EN_S);

	if (!esw->global_vlan_enable) {
		/*
		 * Still need to put all ports into vlan 0 or they'll be
		 * isolated.
		 * NOTE: vlan 0 is special, no vlan tag is prepended
		 */
		esw_set_vlan_id(esw, 0, 0);
		esw_set_vmsc(esw, 0, RT305X_ESW_PORTS_ALL);
	}

	mutex_unlock(&esw->update_lock);

	return ret;
}

static int esw_reset_switch(struct switch_dev *dev)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	/* serialise the state reset against concurrent set callbacks;
	 * esw_hw_init() calls esw_apply_config(), which takes the lock
	 * itself, so it must run unlocked here
	 */
	mutex_lock(&esw->update_lock);
	esw->global_vlan_enable = 0;
	/* reset the global attributes too: esw_apply_config() would
	 * otherwise write the stale storm-protection / LED / alt-vlan
	 * values back into the hardware on the re-init below
	 */
	esw->bc_storm_protect = 0;
	esw->led_frequency = 0;
	esw->alt_vlan_disable = 0;
	memset(esw->ports, 0, sizeof(esw->ports));
	memset(esw->vlans, 0, sizeof(esw->vlans));
	/* Only the software accumulators are reset. The 16-bit hardware
	 * packet counters (PXPC/PXTPC) are free-running: esw_hw_init()
	 * never writes them. Clearing last_recv/last_tr as well would make
	 * the first read after a reset compute (u16)(cur - 0) and report
	 * the whole counter value as up to 65535 phantom packets. Keep the
	 * baselines so the first read only folds in the increment since
	 * the previous one.
	 */
	memset(esw->accum_recv, 0, sizeof(esw->accum_recv));
	memset(esw->accum_tr, 0, sizeof(esw->accum_tr));
	mutex_unlock(&esw->update_lock);

	/* esw_hw_init() seeds ports[].disable from the hardware POC0
	 * DIS_PORT field. That field still contains the mask programmed
	 * by the last esw_apply_config(), so a plain re-init would put
	 * the runtime settings straight back into the just-cleared
	 * software state, and apply_config() would then write them to
	 * the hardware again. Clear the field first so a reset really
	 * falls back to the DT port_disable mask (and bootloader state
	 * is still honoured on the initial probe).
	 */
	esw_rmw(esw, RT305X_ESW_REG_POC0,
		RT305X_ESW_POC0_DIS_PORT_M << RT305X_ESW_POC0_DIS_PORT_S,
		0);

	return esw_hw_init(esw);
}

static int esw_get_vlan_enable(struct switch_dev *dev,
			   const struct switch_attr *attr,
			   struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	mutex_lock(&esw->update_lock);
	val->value.i = esw->global_vlan_enable;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_vlan_enable(struct switch_dev *dev,
			   const struct switch_attr *attr,
			   struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	/* swconfig does not enforce attr->max; reject out-of-range values
	 * like the other setters in this driver instead of silently
	 * normalising them to 1. */
	if (val->value.i > (u32)attr->max)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	esw->global_vlan_enable = val->value.i != 0;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_alt_vlan_disable(struct switch_dev *dev,
				const struct switch_attr *attr,
				struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	mutex_lock(&esw->update_lock);
	val->value.i = esw->alt_vlan_disable;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_alt_vlan_disable(struct switch_dev *dev,
				const struct switch_attr *attr,
				struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	/* swconfig does not enforce attr->max; see esw_set_vlan_enable(). */
	if (val->value.i > (u32)attr->max)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	esw->alt_vlan_disable = val->value.i != 0;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int
rt305x_esw_set_bc_status(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	/* swconfig does not enforce attr->max: values above it used to be
	 * silently wrapped by the field mask, so "set 4" returned success
	 * while programming 0 and "get" reported a different value than
	 * the one requested. Reject them like the other setters do.
	 */
	if (val->value.i > (u32)attr->max)
		return -EINVAL;

	/* esw_set_gsc() reads this field from esw_apply_config() while
	 * holding update_lock; the writer must use the same lock.
	 */
	mutex_lock(&esw->update_lock);
	esw->bc_storm_protect = val->value.i & RT305X_ESW_GSC_BC_STROM_MASK;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int
rt305x_esw_get_bc_status(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	mutex_lock(&esw->update_lock);
	val->value.i = esw->bc_storm_protect;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int
rt305x_esw_set_led_freq(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	/* swconfig does not enforce attr->max; see the bc_storm_protect
	 * setter above. Without this check an out-of-range value is
	 * silently wrapped to a different LED frequency.
	 */
	if (val->value.i > (u32)attr->max)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	esw->led_frequency = val->value.i & RT305X_ESW_GSC_LED_FREQ_MASK;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int
rt305x_esw_get_led_freq(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	mutex_lock(&esw->update_lock);
	val->value.i = esw->led_frequency;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_port_link(struct switch_dev *dev,
			 int port,
			 struct switch_port_link *link)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 speed, poa;

	if (port < 0 || port >= RT305X_ESW_NUM_PORTS)
		return -EINVAL;

	poa = esw_r32(esw, RT305X_ESW_REG_POA) >> port;

	link->link = (poa >> RT305X_ESW_LINK_S) & 1;
	link->duplex = (poa >> RT305X_ESW_DUPLEX_S) & 1;
	if (port < RT305X_ESW_NUM_LEDS) {
		speed = (poa >> RT305X_ESW_SPD_S) & 1;
	} else {
		if (port == RT305X_ESW_NUM_PORTS - 1)
			poa >>= 1;
		speed = (poa >> RT305X_ESW_SPD_S) & 3;
	}
	switch (speed) {
	case 0:
		link->speed = SWITCH_PORT_SPEED_10;
		break;
	case 1:
		link->speed = SWITCH_PORT_SPEED_100;
		break;
	case 2:
	case 3: /* forced gige speed can be 2 or 3 */
		link->speed = SWITCH_PORT_SPEED_1000;
		break;
	default:
		link->speed = SWITCH_PORT_SPEED_UNKNOWN;
		break;
	}

	return 0;
}

static int esw_get_port_bool(struct switch_dev *dev,
			 const struct switch_attr *attr,
			 struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 idx = val->port_vlan;

	if (idx >= RT305X_ESW_NUM_PORTS)
		return -EINVAL;

	/* esw_set_port_bool() only changes ports[] under update_lock and
	 * the registers are programmed later by esw_apply_config().
	 * Reading the hardware here returned the old value for a pending
	 * change and the stale value after a failed apply, contradicting
	 * esw_get_port_pvid()/esw_get_vlan_ports(), which already report
	 * the software state. Use the same source and the same lock.
	 */
	mutex_lock(&esw->update_lock);
	switch (attr->id) {
	case RT305X_ESW_ATTR_PORT_DISABLE:
		val->value.i = esw->ports[idx].disable;
		break;
	case RT305X_ESW_ATTR_PORT_DOUBLETAG:
		val->value.i = esw->global_vlan_enable ?
			esw->ports[idx].doubletag :
			(esw->alt_vlan_disable ? 0 : 1);
		break;
	case RT305X_ESW_ATTR_PORT_UNTAG:
		val->value.i = esw->global_vlan_enable ?
			esw->ports[idx].untag :
			(esw->alt_vlan_disable ? 0 : 1);
		break;
	case RT305X_ESW_ATTR_PORT_LAN: {
		unsigned char port_map = esw->port_map_valid ?
			esw->port_map : RT305X_ESW_PMAP_LLLLLL;

		if (idx >= RT305X_ESW_NUM_LANWAN) {
			mutex_unlock(&esw->update_lock);
			return -EINVAL;
		}
		/* read-only attribute: esw_hw_init() programs this value
		 * into SGC2 LAN_PMAP, so it is the authoritative source
		 */
		val->value.i = (port_map >> idx) & 1;
		break;
	}
	default:
		mutex_unlock(&esw->update_lock);
		return -EINVAL;
	}
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_port_bool(struct switch_dev *dev,
			 const struct switch_attr *attr,
			 struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 idx = val->port_vlan;

	if (idx >= RT305X_ESW_NUM_PORTS || val->value.i > 1)
		return -EINVAL;

	/* esw_probe() rejects bit 6 in the "mediatek,portdisable" DT
	 * property because the CPU port must never be shut down, but
	 * swconfig exposes "disable" for every port in swdev->ports.
	 * esw_apply_config() feeds ports[].disable straight into the
	 * POC0 DIS_PORT field, so allowing it here silently cuts the only
	 * path between the switch and the frame engine -- and the MII
	 * power-up loop in esw_set_port_disable() only covers ports 0..4,
	 * so nothing ever brings it back.
	 */
	if (attr->id == RT305X_ESW_ATTR_PORT_DISABLE &&
	    idx == (int)dev->cpu_port)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	switch (attr->id) {
	case RT305X_ESW_ATTR_PORT_DISABLE:
		esw->ports[idx].disable = val->value.i;
		break;
	case RT305X_ESW_ATTR_PORT_DOUBLETAG:
		esw->ports[idx].doubletag = val->value.i;
		break;
	case RT305X_ESW_ATTR_PORT_UNTAG:
		esw->ports[idx].untag = val->value.i;
		break;
	default:
		mutex_unlock(&esw->update_lock);
		return -EINVAL;
	}
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_port_recv_badgood(struct switch_dev *dev,
				 const struct switch_attr *attr,
				 struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 idx = val->port_vlan;
	int shift = attr->id == RT305X_ESW_ATTR_PORT_RECV_GOOD ? 0 : 16;
	u32 reg;

	if (idx >= RT305X_ESW_NUM_LANWAN)
		return -EINVAL;

	/* the hardware counters are only 16 bits wide and wrap within
	 * seconds on a busy port; fold each read into a software
	 * accumulator so userspace sees a monotonically growing value
	 */
	mutex_lock(&esw->update_lock);
	reg = esw_r32(esw, RT305X_ESW_REG_PXPC(idx));
	{
		u16 cur = (reg >> shift) & 0xffff;
		int w = shift ? 1 : 0;

		esw->accum_recv[idx][w] += (u16)(cur - esw->last_recv[idx][w]);
		esw->last_recv[idx][w] = cur;
		val->value.i = (u32)min_t(u64, esw->accum_recv[idx][w],
					  0xffffffffULL);
	}
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int
esw_get_port_tr_badgood(struct switch_dev *dev,
				 const struct switch_attr *attr,
				 struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	u32 idx = val->port_vlan;
	int shift = attr->id == RT5350_ESW_ATTR_PORT_TR_GOOD ? 0 : 16;
	u32 reg;

	if ((ralink_soc != RT305X_SOC_RT5350) && (ralink_soc != MT762X_SOC_MT7628AN) && (ralink_soc != MT762X_SOC_MT7688))
		return -EINVAL;

	if (idx >= RT305X_ESW_NUM_LANWAN)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	reg = esw_r32(esw, RT5350_ESW_REG_PXTPC(idx));
	{
		u16 cur = (reg >> shift) & 0xffff;
		int w = shift ? 1 : 0;

		esw->accum_tr[idx][w] += (u16)(cur - esw->last_tr[idx][w]);
		esw->last_tr[idx][w] = cur;
		val->value.i = (u32)min_t(u64, esw->accum_tr[idx][w],
					  0xffffffffULL);
	}
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_port_led(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 idx = val->port_vlan;

	if (idx >= RT305X_ESW_NUM_PORTS ||
	    idx >= RT305X_ESW_NUM_LEDS)
		return -EINVAL;

	/* The setter only writes ports[].led; the LED register is updated
	 * by esw_apply_config(). Report the requested state under the
	 * same lock instead of the stale hardware value.
	 */
	mutex_lock(&esw->update_lock);
	val->value.i = esw->ports[idx].led;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_port_led(struct switch_dev *dev,
			const struct switch_attr *attr,
			struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	u32 idx = val->port_vlan;

	if (idx >= RT305X_ESW_NUM_LEDS)
		return -EINVAL;

	/* swconfig does not enforce attr->max: a value above 15 would be
	 * truncated into the u8 led field and program a different LED
	 * mode than the one the user asked for.
	 */
	if (val->value.i > (u32)attr->max)
		return -EINVAL;

	/* esw_apply_config() programs ports[].led under update_lock */
	mutex_lock(&esw->update_lock);
	esw->ports[idx].led = val->value.i;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_port_pvid(struct switch_dev *dev, int port, int *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);

	if (port < 0 || port >= RT305X_ESW_NUM_PORTS)
		return -EINVAL;

	/* esw_set_port_pvid() only updates ports[].pvid; PVIDC is written
	 * by esw_apply_config(). The VLAN member getter was already moved
	 * to the software state (1a240ef2) because reading the registers
	 * reported stale data for a pending or failed configuration.
	 * Do the same here, under update_lock like the setter, so a
	 * "set pvid" is visible to "get pvid" before apply.
	 */
	mutex_lock(&esw->update_lock);
	/* With VLAN mode disabled esw_apply_config() forces PVID 0 and
	 * ignores the stored per-port value; report what was programmed.
	 */
	*val = esw->global_vlan_enable ? esw->ports[port].pvid : 0;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_port_pvid(struct switch_dev *dev, int port, int val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	bool exists = false, free_slot = false;
	int i;

	if (port < 0 || port >= RT305X_ESW_NUM_PORTS)
		return -EINVAL;

	/* 4095 doubles as RT305X_ESW_VLAN_NONE and must not be
	 * assignable as a PVID
	 */
	if (val < 0 || val >= RT305X_ESW_VLAN_NONE)
		return -EINVAL;

	mutex_lock(&esw->update_lock);
	/* swconfig_set_vlan_ports() calls set_port_pvid() before
	 * set_vlan_ports(). If the VLAN table is full and this VLAN does
	 * not exist yet, the later call is guaranteed to fail; reject the
	 * PVID update now instead of leaving ports pointing at a VLAN
	 * that will never be installed.
	 */
	for (i = 0; i < RT305X_ESW_NUM_VLANS; i++) {
		if (esw->vlans[i].ports == RT305X_ESW_PORTS_NONE) {
			free_slot = true;
			continue;
		}
		if (esw->vlans[i].vid == val) {
			exists = true;
			break;
		}
	}
	if (!exists && !free_slot) {
		mutex_unlock(&esw->update_lock);
		return -EINVAL;
	}
	esw->ports[port].pvid = val;
	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_get_vlan_ports(struct switch_dev *dev, struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	int vlan_idx = -1;
	int i;

	val->len = 0;

	if (val->port_vlan >= RT305X_ESW_NUM_VIDS)
		return -EINVAL;

	/* Read back the software state written by esw_set_vlan_ports():
	 * the set side only touches the hardware on apply, so reading
	 * the registers here returned stale data or -EINVAL for a
	 * pending configuration. Both the VLAN table and ports[].untag
	 * are written under update_lock, so read them under it too or
	 * a concurrent set/apply can produce a torn port list.
	 */
	mutex_lock(&esw->update_lock);

	for (i = 0; i < RT305X_ESW_NUM_VLANS; i++) {
		if (esw->vlans[i].vid == val->port_vlan &&
		    esw->vlans[i].ports != RT305X_ESW_PORTS_NONE) {
			vlan_idx = i;
			break;
		}
	}

	if (vlan_idx == -1) {
		mutex_unlock(&esw->update_lock);
		return -EINVAL;
	}

	for (i = 0; i < RT305X_ESW_NUM_PORTS; i++) {
		struct switch_port *p;
		int port_mask = 1 << i;

		if (!(esw->vlans[vlan_idx].ports & port_mask))
			continue;

		p = &val->value.ports[val->len++];
		p->id = i;
		if (esw->ports[i].untag)
			p->flags = 0;
		else
			p->flags = 1 << SWITCH_PORT_FLAG_TAGGED;
	}

	mutex_unlock(&esw->update_lock);

	return 0;
}

static int esw_set_vlan_ports(struct switch_dev *dev, struct switch_val *val)
{
	struct rt305x_esw *esw = container_of(dev, struct rt305x_esw, swdev);
	int ports;
	int vlan_idx = -1;
	int i;

	if (val->port_vlan >= RT305X_ESW_NUM_VIDS ||
	    val->len > RT305X_ESW_NUM_PORTS)
		return -EINVAL;

	mutex_lock(&esw->update_lock);

	/* one of the already defined vlans? */
	for (i = 0; i < RT305X_ESW_NUM_VLANS; i++) {
		if (esw->vlans[i].vid == val->port_vlan &&
		    esw->vlans[i].ports != RT305X_ESW_PORTS_NONE) {
			vlan_idx = i;
			break;
		}
	}

	/* select a free slot */
	for (i = 0; vlan_idx == -1 && i < RT305X_ESW_NUM_VLANS; i++) {
		if (esw->vlans[i].ports == RT305X_ESW_PORTS_NONE)
			vlan_idx = i;
	}

	/* bail if all slots are in use */
	if (vlan_idx == -1)
		goto out_unlock;

	/* validate everything first: modifying esw->ports[] while
	 * scanning and then bailing out on a bad port id left the
	 * software state half-updated
	 */
	for (i = 0; i < val->len; i++) {
		struct switch_port *p = &val->value.ports[i];

		if (p->id >= RT305X_ESW_NUM_PORTS)
			goto out_unlock;
	}

	ports = RT305X_ESW_PORTS_NONE;
	for (i = 0; i < val->len; i++) {
		struct switch_port *p = &val->value.ports[i];
		bool untagged;
		int port_mask;

		port_mask = 1 << p->id;
		untagged = !(p->flags & (1 << SWITCH_PORT_FLAG_TAGGED));

		ports |= port_mask;
		esw->ports[p->id].untag = untagged;
	}
	esw->vlans[vlan_idx].ports = ports;
	if (ports == RT305X_ESW_PORTS_NONE)
		esw->vlans[vlan_idx].vid = RT305X_ESW_VLAN_NONE;
	else
		esw->vlans[vlan_idx].vid = val->port_vlan;

	mutex_unlock(&esw->update_lock);

	return 0;

out_unlock:
	mutex_unlock(&esw->update_lock);

	return -EINVAL;
}

static const struct switch_attr esw_global[] = {
	{
		.type = SWITCH_TYPE_INT,
		.name = "enable_vlan",
		.description = "VLAN mode (1:enabled)",
		.max = 1,
		.id = RT305X_ESW_ATTR_ENABLE_VLAN,
		.get = esw_get_vlan_enable,
		.set = esw_set_vlan_enable,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "alternate_vlan_disable",
		.description = "Use en_vlan instead of doubletag to disable"
				" VLAN mode",
		.max = 1,
		.id = RT305X_ESW_ATTR_ALT_VLAN_DISABLE,
		.get = esw_get_alt_vlan_disable,
		.set = esw_set_alt_vlan_disable,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "bc_storm_protect",
		.description = "Global broadcast storm protection (0:Disable, 1:64 blocks, 2:96 blocks, 3:128 blocks)",
		.max = 3,
		.id = RT305X_ESW_ATTR_BC_STATUS,
		.get = rt305x_esw_get_bc_status,
		.set = rt305x_esw_set_bc_status,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "led_frequency",
		.description = "LED Flash frequency (0:30mS, 1:60mS, 2:240mS, 3:480mS)",
		.max = 3,
		.id = RT305X_ESW_ATTR_LED_FREQ,
		.get = rt305x_esw_get_led_freq,
		.set = rt305x_esw_set_led_freq,
	}
};

static const struct switch_attr esw_port[] = {
	{
		.type = SWITCH_TYPE_INT,
		.name = "disable",
		.description = "Port state (1:disabled)",
		.max = 1,
		.id = RT305X_ESW_ATTR_PORT_DISABLE,
		.get = esw_get_port_bool,
		.set = esw_set_port_bool,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "doubletag",
		.description = "Double tagging for incoming vlan packets "
				"(1:enabled)",
		.max = 1,
		.id = RT305X_ESW_ATTR_PORT_DOUBLETAG,
		.get = esw_get_port_bool,
		.set = esw_set_port_bool,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "untag",
		.description = "Untag (1:strip outgoing vlan tag)",
		.max = 1,
		.id = RT305X_ESW_ATTR_PORT_UNTAG,
		.get = esw_get_port_bool,
		.set = esw_set_port_bool,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "led",
		.description = "LED mode (0:link, 1:100m, 2:duplex, 3:activity,"
				" 4:collision, 5:linkact, 6:duplcoll, 7:10mact,"
				" 8:100mact, 10:blink, 11:off, 12:on)",
		.max = 15,
		.id = RT305X_ESW_ATTR_PORT_LED,
		.get = esw_get_port_led,
		.set = esw_set_port_led,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "lan",
		.description = "HW port group (0:wan, 1:lan)",
		.max = 1,
		.id = RT305X_ESW_ATTR_PORT_LAN,
		.get = esw_get_port_bool,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "recv_bad",
		.description = "Receive bad packet counter",
		.id = RT305X_ESW_ATTR_PORT_RECV_BAD,
		.get = esw_get_port_recv_badgood,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "recv_good",
		.description = "Receive good packet counter",
		.id = RT305X_ESW_ATTR_PORT_RECV_GOOD,
		.get = esw_get_port_recv_badgood,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "tr_bad",

		.description = "Transmit bad packet counter. rt5350 only",
		.id = RT5350_ESW_ATTR_PORT_TR_BAD,
		.get = esw_get_port_tr_badgood,
	},
	{
		.type = SWITCH_TYPE_INT,
		.name = "tr_good",

		.description = "Transmit good packet counter. rt5350 only",
		.id = RT5350_ESW_ATTR_PORT_TR_GOOD,
		.get = esw_get_port_tr_badgood,
	},
};

static const struct switch_attr esw_vlan[] = {
};

static const struct switch_dev_ops esw_ops = {
	.attr_global = {
		.attr = esw_global,
		.n_attr = ARRAY_SIZE(esw_global),
	},
	.attr_port = {
		.attr = esw_port,
		.n_attr = ARRAY_SIZE(esw_port),
	},
	.attr_vlan = {
		.attr = esw_vlan,
		.n_attr = ARRAY_SIZE(esw_vlan),
	},
	.get_vlan_ports = esw_get_vlan_ports,
	.set_vlan_ports = esw_set_vlan_ports,
	.get_port_pvid = esw_get_port_pvid,
	.set_port_pvid = esw_set_port_pvid,
	.get_port_link = esw_get_port_link,
	.apply_config = esw_apply_config,
	.reset_switch = esw_reset_switch,
};

static int esw_probe(struct platform_device *pdev)
{
	struct resource *res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	struct device_node *np = pdev->dev.of_node;
	struct switch_dev *swdev;
	struct rt305x_esw *esw;
	u32 v;
	int ret;

	esw = devm_kzalloc(&pdev->dev, sizeof(*esw), GFP_KERNEL);
	if (!esw)
		return -ENOMEM;

	esw->dev = &pdev->dev;
	esw->irq = irq_of_parse_and_map(np, 0);
	esw->base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(esw->base)) {
		if (esw->irq > 0)
			irq_dispose_mapping(esw->irq);
		return PTR_ERR(esw->base);
	}

	/* of_get_property(..., NULL) discarded the property length and
	 * unconditionally dereferenced four bytes: an empty or short DT
	 * property was an out-of-bounds read into the DT blob. Use the
	 * length-checked accessor for every cell value.
	 */
	if (!of_property_read_u32(np, "mediatek,portmap", &v)) {
		/* SGC2 LAN_PMAP is a 6-bit field. The old WARN_ON(v > 0xff)
		 * still clamped to 8 bits and truncated silently, so a
		 * value of 0x40..0xff programmed unrelated SGC2 bits.
		 * Reject values the hardware field cannot represent.
		 */
		if (v > RT305X_ESW_SGC2_LAN_PMAP_M) {
			dev_err(&pdev->dev, "invalid mediatek,portmap 0x%x\n", v);
			if (esw->irq > 0)
				irq_dispose_mapping(esw->irq);
			return -EINVAL;
		}
		esw->port_map = v;
		esw->port_map_valid = true;
	}

	if (!of_property_read_u32(np, "mediatek,portdisable", &v)) {
		/* esw_hw_init() only seeds ports[0..5] from this mask and
		 * the CPU port (bit 6) must never be disabled. Accepting
		 * up to the 7-bit hardware field silently ignored bit 6,
		 * leaving validate/apply/initialise disagreeing about the
		 * same value.
		 */
		if (v > RT305X_ESW_PORTS_NOCPU) {
			dev_err(&pdev->dev,
				"invalid mediatek,portdisable 0x%x\n", v);
			if (esw->irq > 0)
				irq_dispose_mapping(esw->irq);
			return -EINVAL;
		}
		esw->port_disable = v;
	}

	if (!of_property_read_u32(np, "ralink,fct2", &v)) {
		esw->reg_initval_fct2 = v;
		esw->fct2_valid = true;
	}

	if (!of_property_read_u32(np, "ralink,fpa2", &v)) {
		esw->reg_initval_fpa2 = v;
		esw->fpa2_valid = true;
	}

	if (!of_property_read_u32(np, "mediatek,led_polarity", &v))
		esw->reg_led_polarity = v;

	swdev = &esw->swdev;
	swdev->of_node = pdev->dev.of_node;
	swdev->name = "rt305x-esw";
	swdev->alias = "rt305x";
	swdev->cpu_port = RT305X_ESW_PORT6;
	swdev->ports = RT305X_ESW_NUM_PORTS;
	swdev->vlans = RT305X_ESW_NUM_VIDS;
	swdev->ops = &esw_ops;

	spin_lock_init(&esw->reg_rw_lock);
	mutex_init(&esw->mii_lock);
	mutex_init(&esw->update_lock);

	/* Preserve the bootloader's DIS_PORT configuration across the
	 * hardware reset: esw_hw_init() reads POC0 to honour ports that
	 * the bootloader left disabled.
	 */
	{
		u32 boot_disable = esw_get_port_disable(esw);

		/* The switch owns its reset line; pulse it before
		 * programming the hardware so a reset from the FE driver
		 * or bootloader cannot leave stale VLAN/port state behind.
		 */
		fe_reset(RT305X_RESET_ESW);
		if (boot_disable)
			esw_rmw(esw, RT305X_ESW_REG_POC0,
				RT305X_ESW_POC0_DIS_PORT_M <<
				RT305X_ESW_POC0_DIS_PORT_S,
				boot_disable << RT305X_ESW_POC0_DIS_PORT_S);
	}

	/* Programming the switch can raise port-change status. Keep all
	 * sources masked until the handler is actually registered below;
	 * register_switch() runs before devm_request_irq(), so an
	 * unmasked line would fire with no action installed and let the
	 * generic irq layer treat it as a spurious interrupt.
	 */
	esw_w32(esw, ~0, RT305X_ESW_REG_IMR);

	/*
	 * Program the hardware and apply the (still empty) software
	 * configuration before the switch becomes visible.  Both were
	 * previously done after register_switch(): esw_hw_init() ends with
	 * esw_apply_config(), which rewrites every VLAN ID, VLAN member
	 * and port override register from the zeroed esw->vlans[] and
	 * esw->ports[], so any write arriving through the switch API in
	 * that window was silently reverted.  reg_rw_lock was likewise
	 * initialised only after the device was reachable.
	 */
	ret = esw_hw_init(esw);
	/* esw_hw_init() reports -EIO for a transient MDIO busy-wait
	 * timeout in the PHY calibration sequence (dozens of writes,
	 * each with a multi-second timeout), or for a failed
	 * esw_apply_config() built on the same MDIO path. The
	 * programming loop still runs to completion, and every
	 * configuration can be replayed later through swconfig.
	 *
	 * Aborting probe here is terminal: -EIO is not -EPROBE_DEFER,
	 * so the driver core never retries, register_switch() is never
	 * reached and swconfig reports that no switch exists, with no
	 * way to recover because the reset command is only reachable
	 * through a registered switch device. Keep the switch visible
	 * and warn. esw_reset_switch() still returns this error to a
	 * caller that explicitly asks for a reset.
	 */
	if (ret)
		dev_warn(&pdev->dev,
			 "switch hardware init reported %d, continuing\n",
			 ret);

	/*
	 * External switch connected to RGMII interface; decide before
	 * registering anything instead of registering and unregistering
	 * the switch device again.  This must stay *after* esw_hw_init():
	 * the internal ESW is still in the data path on these boards, so
	 * bailing out before its hardware setup would leave the ports
	 * dead.
	 */
	if (!of_property_read_u32(np, "ralink,rgmii", &v) && v == 1) {
		dev_err(&pdev->dev, "RGMII mode, not exporting switch device.\n");
		if (esw->irq > 0)
			irq_dispose_mapping(esw->irq);
		return -ENODEV;
	}

	ret = register_switch(swdev, NULL);
	if (ret < 0) {
		dev_err(&pdev->dev, "register_switch failed\n");
		if (esw->irq > 0)
			irq_dispose_mapping(esw->irq);
		return ret;
	}

	platform_set_drvdata(pdev, esw);

	/* a missing interrupts property must not kill the whole switch:
	 * link status still reaches the FE driver through its carrier
	 * polling
	 */
	if (esw->irq > 0) {
		ret = devm_request_irq(&pdev->dev, esw->irq, esw_interrupt,
				       0, "esw", esw);
		if (ret) {
			unregister_switch(&esw->swdev);
			irq_dispose_mapping(esw->irq);
			return ret;
		}

		esw_w32(esw, RT305X_ESW_PORT_ST_CHG, RT305X_ESW_REG_ISR);
		esw_w32(esw, ~RT305X_ESW_PORT_ST_CHG, RT305X_ESW_REG_IMR);
	}

	return 0;
}

static int esw_remove(struct platform_device *pdev)
{
	struct rt305x_esw *esw = platform_get_drvdata(pdev);

	if (esw) {
		esw_w32(esw, ~0, RT305X_ESW_REG_IMR);
		unregister_switch(&esw->swdev);
		if (esw->irq > 0) {
			/* the irq was requested through devm, so its action
			 * is only released after this function returns; drop
			 * it first, otherwise irq_dispose_mapping() tears
			 * down (and possibly recycles) a mapping that still
			 * carries esw_interrupt
			 */
			devm_free_irq(&pdev->dev, esw->irq, esw);
			irq_dispose_mapping(esw->irq);
		}
		platform_set_drvdata(pdev, NULL);
	}

	return 0;
}

static const struct of_device_id ralink_esw_match[] = {
	{ .compatible = "ralink,rt3050-esw" },
	{},
};
MODULE_DEVICE_TABLE(of, ralink_esw_match);

static struct platform_driver esw_driver = {
	.probe = esw_probe,
	.remove = esw_remove,
	.driver = {
		.name = "rt3050-esw",
		.owner = THIS_MODULE,
		.of_match_table = ralink_esw_match,
	},
};

module_platform_driver(esw_driver);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("John Crispin <blogic@openwrt.org>");
MODULE_DESCRIPTION("Switch driver for RT305X SoC");
MODULE_VERSION(MTK_FE_DRV_VERSION);
