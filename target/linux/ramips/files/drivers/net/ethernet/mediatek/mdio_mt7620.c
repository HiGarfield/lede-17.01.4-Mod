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
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/types.h>
#include <linux/errno.h>
#include <linux/mutex.h>

#include "mtk_eth_soc.h"
#include "gsw_mt7620.h"
#include "mdio.h"

void mt7620_mdio_reset(struct fe_priv *priv)
{
	struct mt7620_gsw *gsw;

	/* Keep the devm GSW object alive until this transaction ends.
	 * The reader count takes no lock, so it is safe from inside the
	 * mdiobus_register() reset callback.
	 */
	if (!fe_gsw_reader_enter())
		return;
	gsw = (struct mt7620_gsw *)priv->soc->swpriv;

	if (!gsw)
		goto out_reader;

	/* mii_bus->reset is invoked directly by mdiobus_register(), outside
	 * bus->mdio_lock, while the MT7621 link work already performs
	 * mt7530_mdio_* transactions. The PIAC is one command/status
	 * register, so this read-modify-write must take the same lock as
	 * every other user or it can clear START/BUSY in the middle of
	 * somebody else's transaction.
	 */
	mutex_lock(&gsw->mdio_lock);
	mtk_switch_w32(gsw,
		       mtk_switch_r32(gsw, MT7620A_GSW_REG_PIAC) &
		       ~GSW_MDIO_ACCESS,
		       MT7620A_GSW_REG_PIAC);
	mutex_unlock(&gsw->mdio_lock);
	udelay(10);
out_reader:
	fe_gsw_reader_exit();
}

/* The PIAC busy-wait runs while gsw->mdio_lock is held. jiffies only
 * advances from the timer interrupt, so on the UP targets (every ramips
 * subtarget except mt7621) a jiffies based timeout cannot be relied on
 * during a long transaction. Use a bounded retry count that does not
 * depend on the tick instead. The lock is now a mutex, so this wait no
 * longer disables local interrupts: a wedged engine can no longer stall
 * the timer tick or the FE interrupt for the whole retry window.
 */
#define GSW_MDIO_BUSY_RETRIES	2000

static int mt7620_mii_busy_wait(struct mt7620_gsw *gsw)
{
	unsigned int i;

	for (i = 0; i < GSW_MDIO_BUSY_RETRIES; i++) {
		if (!(mtk_switch_r32(gsw, MT7620A_GSW_REG_PIAC) & GSW_MDIO_ACCESS))
			return 0;
		udelay(1);
	}

	dev_err(gsw->dev, "mdio: MDIO timeout\n");
	/* Record the first failure for the hardware init sequence: the
	 * callers there issue dozens of transactions and otherwise have
	 * no way to tell that a page select or calibration write was
	 * dropped. Runtime users simply leave their accumulated error in
	 * this field; the hardware init helpers clear it before each
	 * attempt.
	 */
	if (!gsw->mdio_err)
		gsw->mdio_err = -ETIMEDOUT;
	/* without this recovery the busy bit would stay set and every
	 * later transfer would time out as well
	 */
	mtk_switch_w32(gsw,
		       mtk_switch_r32(gsw, MT7620A_GSW_REG_PIAC) &
		       ~GSW_MDIO_ACCESS,
		       MT7620A_GSW_REG_PIAC);
	udelay(10);
	return -ETIMEDOUT;
}

/* The PIAC command word has two 5-bit fields: the PHY address at
 * GSW_MDIO_ADDR_SHIFT (20) and the register at GSW_MDIO_REG_SHIFT (25).
 * Bits 31 (START/BUSY) and 16 (START) are control bits, so a register
 * value above 0x1f shifts straight into them and starts a bogus
 * transaction. The mii_bus callbacks forward their operands without
 * validation, so enforce the hardware field width here, where both the
 * bus ops and the direct swconfig/irq-work callers converge.
 */
static inline int mt7620_mii_check_addr(u32 phy_addr, u32 phy_reg)
{
	if ((phy_addr & ~0x1fu) || (phy_reg & ~0x1fu))
		return -EINVAL;

	return 0;
}

/* unlocked variants: the PIAC is a single command/status register,
 * so a complete transaction (wait - issue - wait - collect) must be
 * atomic wrt other users. Direct callers (swconfig, the MT7621 irq
 * handler) bypass the mdiobus mutex, hence this dedicated lock.
 */
static int __mt7620_mii_write(struct mt7620_gsw *gsw, u32 phy_addr,
			      u32 phy_register, u32 write_data)
{
	if (mt7620_mii_check_addr(phy_addr, phy_register))
		return -EINVAL;

	if (gsw->mdio_abort && gsw->mdio_err)
		return -ETIMEDOUT;

	if (mt7620_mii_busy_wait(gsw))
		return -ETIMEDOUT;

	write_data &= 0xffff;

	mtk_switch_w32(gsw, GSW_MDIO_ACCESS | GSW_MDIO_START | GSW_MDIO_WRITE |
		(phy_register << GSW_MDIO_REG_SHIFT) |
		(phy_addr << GSW_MDIO_ADDR_SHIFT) | write_data,
		MT7620A_GSW_REG_PIAC);

	if (mt7620_mii_busy_wait(gsw))
		return -ETIMEDOUT;

	return 0;
}

int _mt7620_mii_write(struct mt7620_gsw *gsw, u32 phy_addr,
		      u32 phy_register, u32 write_data)
{
	int ret;

	mutex_lock(&gsw->mdio_lock);
	ret = __mt7620_mii_write(gsw, phy_addr, phy_register, write_data);
	mutex_unlock(&gsw->mdio_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(_mt7620_mii_write);

static int __mt7620_mii_read(struct mt7620_gsw *gsw, int phy_addr,
			     int phy_reg, u16 *val)
{
	if (mt7620_mii_check_addr(phy_addr, phy_reg))
		return -EINVAL;

	if (gsw->mdio_abort && gsw->mdio_err)
		return -ETIMEDOUT;

	if (mt7620_mii_busy_wait(gsw))
		return -ETIMEDOUT;

	mtk_switch_w32(gsw, GSW_MDIO_ACCESS | GSW_MDIO_START | GSW_MDIO_READ |
		((u32)phy_reg << GSW_MDIO_REG_SHIFT) |
		((u32)phy_addr << GSW_MDIO_ADDR_SHIFT),
		MT7620A_GSW_REG_PIAC);

	if (mt7620_mii_busy_wait(gsw))
		return -ETIMEDOUT;

	*val = mtk_switch_r32(gsw, MT7620A_GSW_REG_PIAC) & 0xffff;

	return 0;
}

int _mt7620_mii_read(struct mt7620_gsw *gsw, int phy_addr, int phy_reg)
{
	u16 d;
	int ret;

	mutex_lock(&gsw->mdio_lock);
	ret = __mt7620_mii_read(gsw, phy_addr, phy_reg, &d);
	mutex_unlock(&gsw->mdio_lock);

	/* A PIAC timeout is not register value 0xffff. Returning a fake
	 * positive value lets a read-modify-write caller program 0xffff
	 * into the PHY, the exact failure mt7620_mii_read_reg() was
	 * introduced to avoid.
	 */
	if (ret)
		return ret;

	return d;
}

int mt7620_mii_read_reg(struct mt7620_gsw *gsw, int phy_addr, int phy_reg,
			u16 *val)
{
	int ret;

	mutex_lock(&gsw->mdio_lock);
	ret = __mt7620_mii_read(gsw, phy_addr, phy_reg, val);
	mutex_unlock(&gsw->mdio_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(mt7620_mii_read_reg);

int mt7620_mdio_write(struct mii_bus *bus, int phy_addr, int phy_reg, u16 val)
{
	struct fe_priv *priv = bus->priv;
	struct mt7620_gsw *gsw;
	int ret;

	/* mdiobus_write() already holds bus->mdio_lock here. A reader
	 * count takes no lock, so it cannot invert against the GSW
	 * teardown path that goes teardown_lock -> bus->mdio_lock.
	 */
	if (!fe_gsw_reader_enter())
		return -ENODEV;
	gsw = (struct mt7620_gsw *)priv->soc->swpriv;
	if (!gsw)
		ret = -ENODEV;
	else
		ret = _mt7620_mii_write(gsw, phy_addr, phy_reg, val);
	fe_gsw_reader_exit();

	return ret;
}

int mt7620_mdio_read(struct mii_bus *bus, int phy_addr, int phy_reg)
{
	struct fe_priv *priv = bus->priv;
	struct mt7620_gsw *gsw;
	u16 val;
	int ret;

	if (!fe_gsw_reader_enter())
		return -ENODEV;
	gsw = (struct mt7620_gsw *)priv->soc->swpriv;
	if (!gsw) {
		ret = -ENODEV;
	} else {
		ret = mt7620_mii_read_reg(gsw, phy_addr, phy_reg, &val);
		if (!ret)
			ret = val;
	}
	fe_gsw_reader_exit();

	return ret;
}

int mt7530_mdio_w32(struct mt7620_gsw *gsw, u32 reg, u32 val)
{
	int ret;

	/* the indirect-address write and the two data writes are one
	 * logical access: hold the lock across the whole sequence so no
	 * other transaction can clobber the address register in
	 * between. Abort on the first failed transaction.
	 */
	mutex_lock(&gsw->mdio_lock);
	ret = __mt7620_mii_write(gsw, 0x1f, 0x1f, (reg >> 6) & 0x3ff);
	if (!ret)
		ret = __mt7620_mii_write(gsw, 0x1f, (reg >> 2) & 0xf,
					 val & 0xffff);
	if (!ret)
		ret = __mt7620_mii_write(gsw, 0x1f, 0x10, val >> 16);
	mutex_unlock(&gsw->mdio_lock);

	return ret;
}
EXPORT_SYMBOL_GPL(mt7530_mdio_w32);

int mt7530_mdio_r32(struct mt7620_gsw *gsw, u32 reg, u32 *val)
{
	u16 high, low;
	int ret;

	mutex_lock(&gsw->mdio_lock);
	ret = __mt7620_mii_write(gsw, 0x1f, 0x1f, (reg >> 6) & 0x3ff);
	if (!ret)
		ret = __mt7620_mii_read(gsw, 0x1f, (reg >> 2) & 0xf, &low);
	if (!ret)
		ret = __mt7620_mii_read(gsw, 0x1f, 0x10, &high);
	mutex_unlock(&gsw->mdio_lock);

	if (ret)
		return ret;

	/* high/low are u16 and promote to a *signed* int. Shifting a high
	 * word of 0x8000 or above left by 16 overflows that int, which is
	 * undefined behaviour and can produce a sign-extended register
	 * value. Widen before shifting, as mt7530_read_reg() already does.
	 */
	*val = ((u32)high << 16) | (low & 0xffff);

	return 0;
}
EXPORT_SYMBOL_GPL(mt7530_mdio_r32);

/* The returned strings are read-only literals; declaring them as
 * unsigned char * mismatches both the literal type and the %s argument
 * it is passed to.
 */
static const char *fe_speed_str(int speed)
{
	switch (speed) {
	case 3:
	case 2:
	case SPEED_1000:
		/* The port status register encodes a forced gigabit link as
		 * either 2 or 3; esw_rt3050.c and mt7530.c both treat both
		 * values as 1000M. Without case 3 the link log printed
		 * "? Mbps" for exactly that state.
		 */
		return "1000";
	case 1:
	case SPEED_100:
		return "100";
	case 0:
	case SPEED_10:
		return "10";
	}

	return "? ";
}

int mt7620_has_carrier(struct fe_priv *priv)
{
	struct mt7620_gsw *gsw;
	int i, carrier = 1;

	/* a DT without a gsw node leaves swpriv NULL; report carrier
	 * rather than dereferencing it. This reader can run from fe_open
	 * or the PHY state machine with no lock held.
	 */
	if (!fe_gsw_reader_enter())
		return 1;
	gsw = (struct mt7620_gsw *)priv->soc->swpriv;
	if (gsw) {
		carrier = 0;
		for (i = 0; i < GSW_PORT6; i++)
			if (mtk_switch_r32(gsw,
					   GSW_REG_PORT_STATUS(i)) & 0x1) {
				carrier = 1;
				break;
			}
	}
	fe_gsw_reader_exit();

	return carrier;
}


void mt7620_handle_carrier(struct fe_priv *priv)
{
	if (!priv->phy)
		return;

	if (mt7620_has_carrier(priv))
		netif_carrier_on(priv->netdev);
	else
		netif_carrier_off(priv->netdev);
}
EXPORT_SYMBOL_GPL(mt7620_handle_carrier);

void mt7620_print_link_state(struct fe_priv *priv, int port, int link,
			     int speed, int duplex)
{
	if (link)
		netdev_info(priv->netdev, "port %d link up (%sMbps/%s duplex)\n",
			    port, fe_speed_str(speed),
			    (duplex) ? "Full" : "Half");
	else
		netdev_info(priv->netdev, "port %d link down\n", port);
}
EXPORT_SYMBOL_GPL(mt7620_print_link_state);

void mt7620_mdio_link_adjust(struct fe_priv *priv, int port)
{
	mt7620_print_link_state(priv, port, priv->link[port],
				priv->phy->speed[port],
				(priv->phy->duplex[port] == DUPLEX_FULL));
	mt7620_handle_carrier(priv);
}
