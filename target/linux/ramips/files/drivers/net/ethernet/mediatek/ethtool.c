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

#include <linux/mutex.h>

#include "mtk_eth_soc.h"

static const char fe_gdma_str[][ETH_GSTRING_LEN] = {
#define _FE(x...)	# x,
FE_STAT_REG_DECLARE
#undef _FE
};

static int fe_get_settings(struct net_device *dev,
			   struct ethtool_cmd *cmd)
{
	struct fe_priv *priv = netdev_priv(dev);
	struct phy_device *phydev = priv->phy_dev;
	int err;

	if (!phydev)
		goto out_gset;

	/* The PHY state machine holds phydev->lock across its status
	 * read and field updates; take the same lock so an ethtool read
	 * cannot race a poll or observe torn link/speed/duplex state.
	 */
	mutex_lock(&phydev->lock);
	/* refresh the state for both attachment styles; the PORT branch
	 * used to report stale cached values
	 */
	err = phy_read_status(phydev);
	if (!err)
		err = phy_ethtool_gset(phydev, cmd);
	mutex_unlock(&phydev->lock);
	/* an MDIO failure is not a missing PHY: report the real error
	 * instead of collapsing it into -ENODEV
	 */
	return err;

out_gset:
	return -ENODEV;
}

/* Apply ethtool settings without racing the PHY state machine, and
 * propagate phy_start_aneg() failures that Linux 4.4's
 * phy_ethtool_sset() silently discards. Calling phy_ethtool_sset()
 * under phydev->lock would deadlock because it calls phy_start_aneg(),
 * which takes the same mutex.
 */
static int fe_apply_phy_settings(struct phy_device *phydev,
				 struct ethtool_cmd *cmd)
{
	u32 speed = ethtool_cmd_speed(cmd);
	int old_autoneg, old_speed, old_duplex;
	u32 old_advertising, old_lp_advertising;
	u8 old_mdix;
	int err;

	if (cmd->phy_address != phydev->addr)
		return -EINVAL;

	cmd->advertising &= phydev->supported;

	if (cmd->autoneg != AUTONEG_ENABLE && cmd->autoneg != AUTONEG_DISABLE)
		return -EINVAL;

	if (cmd->autoneg == AUTONEG_ENABLE && cmd->advertising == 0)
		return -EINVAL;

	if (cmd->autoneg == AUTONEG_DISABLE &&
	    ((speed != SPEED_1000 && speed != SPEED_100 &&
	      speed != SPEED_10) ||
	     (cmd->duplex != DUPLEX_HALF && cmd->duplex != DUPLEX_FULL)))
		return -EINVAL;

	mutex_lock(&phydev->lock);
	old_autoneg = phydev->autoneg;
	old_speed = phydev->speed;
	old_duplex = phydev->duplex;
	old_advertising = phydev->advertising;
	old_lp_advertising = phydev->lp_advertising;
	old_mdix = phydev->mdix;
	phydev->autoneg = cmd->autoneg;
	phydev->speed = speed;
	phydev->advertising = cmd->advertising;
	if (cmd->autoneg == AUTONEG_ENABLE)
		phydev->advertising |= ADVERTISED_Autoneg;
	else
		phydev->advertising &= ~ADVERTISED_Autoneg;
	phydev->duplex = cmd->duplex;
	phydev->mdix = cmd->eth_tp_mdix_ctrl;
	mutex_unlock(&phydev->lock);

	err = phy_start_aneg(phydev);
	if (err < 0) {
		/* The hardware write failed: do not leave the software
		 * PHY state describing settings that were not applied.
		 */
		mutex_lock(&phydev->lock);
		phydev->autoneg = old_autoneg;
		phydev->speed = old_speed;
		phydev->duplex = old_duplex;
		phydev->advertising = old_advertising;
		phydev->lp_advertising = old_lp_advertising;
		phydev->mdix = old_mdix;
		mutex_unlock(&phydev->lock);
		return err;
	}

	return 0;
}

static int fe_set_settings(struct net_device *dev,
			   struct ethtool_cmd *cmd)
{
	struct fe_priv *priv = netdev_priv(dev);
	struct phy_device *new_phy = NULL;
	unsigned long flags;
	u32 new_flags = 0;
	int ret, i;

	/* cmd->phy_address is an MDIO bus address, not an eth-port id.
	 * The eight-slot phy[]/phy_node[]/link[]/speed[] arrays are keyed
	 * by port id; mii_bus->phy_map[] and the DT PHY "reg" property use
	 * the full PHY_MAX_ADDR range. A PHY described by "phy-handle" is
	 * attached by of_phy_connect(), which resolves the address from
	 * the node itself, so it may legitimately sit at address 8..31.
	 * phy_ethtool_gset() reports phydev->addr in this field and
	 * phy_ethtool_sset() requires it to match, so using the port array
	 * length as the bound made such a PHY impossible to configure,
	 * including a plain speed/duplex change on the current phy_dev.
	 *
	 * Bound by PHY_MAX_ADDR instead: that is the real limit of both
	 * phy_map[] and the phy_attached bitmap indexing below. Reject
	 * larger values before the priv->phy NULL check; PHY_MAX_ADDR is
	 * a compile-time constant, so no dereference happens here.
	 */
	if (cmd->phy_address >= PHY_MAX_ADDR)
		return -EINVAL;

	if (!priv->phy_dev || !priv->phy)
		goto out_sset;

	if (cmd->phy_address != priv->phy_dev->addr) {
		/* Serialise the switch against other set_settings() calls
		 * and the MDIO paths that hold phy->lock. The other ethtool
		 * readers are lockless, so the sset call below must use the
		 * local snapshot instead of re-reading priv->phy_dev after
		 * the lock has been dropped.
		 */
		spin_lock_irqsave(&priv->phy->lock, flags);

		/* phy[] and phy_node[] are indexed by eth-port id, while
		 * cmd->phy_address is an MDIO address. Since phy[] was
		 * changed to be port-indexed the two are no longer
		 * interchangeable: locate the described PHY by its real
		 * bus address instead of subscripting those arrays.
		 */
		for (i = 0; i < ARRAY_SIZE(priv->phy->phy); i++) {
			if (priv->phy->phy[i] &&
			    priv->phy->phy[i]->addr == cmd->phy_address) {
				new_phy = priv->phy->phy[i];
				new_flags = FE_PHY_FLAG_PORT;
				break;
			}
		}

		/* Fall back to a bus-scanned PHY only when this driver
		 * actually attached it: phy_ethtool_sset() ends up in
		 * phydev->drv and must not run on an unattached phydev.
		 * PHY_MAX_ADDR bounds both the phy_map[] index and the
		 * phy_attached bit number. fe_phy_connect() only sets bits
		 * 0..7, so addresses 8..31 can never match this fallback;
		 * they are reachable solely through the port-indexed phy[]
		 * loop above, via a DT phy-handle.
		 */
		if (!new_phy &&
		    priv->mii_bus &&
		    priv->mii_bus->phy_map[cmd->phy_address] &&
		    test_bit(cmd->phy_address, &priv->phy->phy_attached)) {
			new_phy = priv->mii_bus->phy_map[cmd->phy_address];
			new_flags = FE_PHY_FLAG_ATTACH;
		}

		if (!new_phy) {
			spin_unlock_irqrestore(&priv->phy->lock, flags);
			goto out_sset;
		}
		spin_unlock_irqrestore(&priv->phy->lock, flags);

		/* Validate and apply the settings to the PHY that was
		 * selected before publishing it as priv->phy_dev. A failed
		 * phy_ethtool_sset() must not leave the selection pointing
		 * at a different PHY than before the rejected request.
		 * RTNL serialises ethtool ioctls and device teardown, so
		 * the snapshot cannot be detached while sset runs.
		 */
		ret = fe_apply_phy_settings(new_phy, cmd);
		if (ret)
			return ret;

		spin_lock_irqsave(&priv->phy->lock, flags);
		priv->phy_dev = new_phy;
		priv->phy_flags = new_flags;
		spin_unlock_irqrestore(&priv->phy->lock, flags);

		return 0;
	}

	return fe_apply_phy_settings(priv->phy_dev, cmd);

out_sset:
	return -ENODEV;
}

static void fe_get_drvinfo(struct net_device *dev,
			   struct ethtool_drvinfo *info)
{
	struct fe_priv *priv = netdev_priv(dev);

	strlcpy(info->driver, priv->dev->driver->name, sizeof(info->driver));
	strlcpy(info->version, MTK_FE_DRV_VERSION, sizeof(info->version));
	strlcpy(info->bus_info, dev_name(priv->dev), sizeof(info->bus_info));

	/* Advertise exactly the counters this device can actually report.
	 * The counter object is per-netdev; deriving its existence from a
	 * module-wide register table allowed n_stats to disagree with the
	 * installed ethtool ops when that table was replaced.
	 */
	if (priv->hw_stats)
		info->n_stats = ARRAY_SIZE(fe_gdma_str);
}

static u32 fe_get_msglevel(struct net_device *dev)
{
	struct fe_priv *priv = netdev_priv(dev);

	return priv->msg_enable;
}

static void fe_set_msglevel(struct net_device *dev, u32 value)
{
	struct fe_priv *priv = netdev_priv(dev);

	priv->msg_enable = value;
}

static int fe_nway_reset(struct net_device *dev)
{
	struct fe_priv *priv = netdev_priv(dev);
	struct phy_device *phydev = priv->phy_dev;
	int old_autoneg, old_speed, old_duplex;
	u32 old_advertising, old_lp_advertising, old_supported;
	int err;

	if (!phydev)
		return -EOPNOTSUPP;

	mutex_lock(&phydev->lock);
	old_autoneg = phydev->autoneg;
	old_speed = phydev->speed;
	old_duplex = phydev->duplex;
	old_advertising = phydev->advertising;
	old_lp_advertising = phydev->lp_advertising;
	old_supported = phydev->supported;
	mutex_unlock(&phydev->lock);

	/* phy_start_aneg() takes phydev->lock and invokes the PHY
	 * driver's own config_aneg() callback; genphy_restart_aneg()
	 * did an unlocked BMCR read-modify-write and bypassed drivers
	 * with custom aneg configuration.
	 */
	err = phy_start_aneg(phydev);
	if (err < 0) {
		mutex_lock(&phydev->lock);
		phydev->autoneg = old_autoneg;
		phydev->speed = old_speed;
		phydev->duplex = old_duplex;
		phydev->advertising = old_advertising;
		phydev->lp_advertising = old_lp_advertising;
		phydev->supported = old_supported;
		mutex_unlock(&phydev->lock);
		return err;
	}
	return 0;
}

static u32 fe_get_link(struct net_device *dev)
{
	struct fe_priv *priv = netdev_priv(dev);
	struct phy_device *phydev = priv->phy_dev;
	u32 link;
	int err;

	if (!phydev)
		return ethtool_op_get_link(dev);

	/* Refresh for both attachment types. Only the bus-scanned
	 * (FE_PHY_FLAG_ATTACH) path called genphy_update_link(), so a
	 * DT phy-handle PHY returned a cached link value until its state
	 * machine next polled. fe_get_settings() already calls
	 * phy_read_status(), which made one ethtool report show a stale
	 * link alongside freshly read speed and duplex.
	 */
	mutex_lock(&phydev->lock);
	err = phy_read_status(phydev);
	link = phydev->link;
	mutex_unlock(&phydev->lock);
	if (err)
		return ethtool_op_get_link(dev);

	return link;
}

static int fe_set_ringparam(struct net_device *dev,
			    struct ethtool_ringparam *ring)
{
	/* The DMA descriptor rings are allocated once at probe time.
	 * Rebuilding them while the device is up would race with NAPI,
	 * interrupts and skb lifetimes, so this is not supported.
	 */
	return -EOPNOTSUPP;
}

static void fe_get_ringparam(struct net_device *dev,
			     struct ethtool_ringparam *ring)
{
	struct fe_priv *priv = netdev_priv(dev);

	/* set_ringparam is not supported, so there is no meaningful
	 * 'max' beyond the current fixed sizes; reporting MAX_DMA_DESC
	 * here while the MT7621 ring was larger contradicted itself
	 */
	ring->rx_max_pending = priv->rx_ring.rx_ring_size;
	ring->tx_max_pending = priv->tx_ring.tx_ring_size;
	ring->rx_pending = priv->rx_ring.rx_ring_size;
	ring->tx_pending = priv->tx_ring.tx_ring_size;
}

static void fe_get_strings(struct net_device *dev, u32 stringset, u8 *data)
{
	switch (stringset) {
	case ETH_SS_STATS:
		memcpy(data, *fe_gdma_str, sizeof(fe_gdma_str));
		break;
	}
}

static int fe_get_sset_count(struct net_device *dev, int sset)
{
	switch (sset) {
	case ETH_SS_STATS:
		return ARRAY_SIZE(fe_gdma_str);
	default:
		return -EOPNOTSUPP;
	}
}

static void fe_get_ethtool_stats(struct net_device *dev,
				 struct ethtool_stats *stats, u64 *data)
{
	struct fe_priv *priv = netdev_priv(dev);
	struct fe_hw_stats *hwstats = priv->hw_stats;
	u64 *data_src, *data_dst;
	unsigned int start;
	unsigned long flags;
	int i;

	/* the copy below relies on the FE_STAT_REG_DECLARE expansion
	 * filling the tail of struct fe_hw_stats in the same order the
	 * string table lists them, starting at tx_bytes
	 */
	BUILD_BUG_ON(offsetof(struct fe_hw_stats, tx_bytes) +
		     ARRAY_SIZE(fe_gdma_str) * sizeof(u64) >
		     sizeof(struct fe_hw_stats));

	/* fe_get_stats64() and fe_poll() both guard this pointer, and the
	 * stats ops table is only installed when hw_stats was allocated.
	 * Keep the same guard here: the register table used to decide
	 * that installation is module-wide state, not this device's.
	 * ethtool still copies n_stats u64 values back to userspace, so
	 * do not leave the caller's buffer uninitialised on that path.
	 */
	if (!hwstats) {
		memset(data, 0, ARRAY_SIZE(fe_gdma_str) * sizeof(u64));
		return;
	}

	if (netif_running(dev) && netif_device_present(dev)) {
		/* Take the lock unconditionally, like fe_get_stats64():
		 * a failed trylock skips the clear-on-read hardware
		 * counters, and 32-bit increments can wrap away before
		 * the next successful update. Use the IRQ-safe form used
		 * by fe_poll() as well: netpoll can run that poll with
		 * hard IRQs disabled, so a _bh/plain spin_lock() mix on
		 * this lock deadlocks the same CPU.
		 */
		spin_lock_irqsave(&hwstats->stats_lock, flags);
		fe_stats_update(priv);
		spin_unlock_irqrestore(&hwstats->stats_lock, flags);
	}

	do {
		data_src = &hwstats->tx_bytes;
		data_dst = data;
		start = u64_stats_fetch_begin_irq(&hwstats->syncp);

		for (i = 0; i < ARRAY_SIZE(fe_gdma_str); i++)
			*data_dst++ = *data_src++;

	} while (u64_stats_fetch_retry_irq(&hwstats->syncp, start));
}

static const struct ethtool_ops fe_ethtool_ops = {
	.get_settings		= fe_get_settings,
	.set_settings		= fe_set_settings,
	.get_drvinfo		= fe_get_drvinfo,
	.get_msglevel		= fe_get_msglevel,
	.set_msglevel		= fe_set_msglevel,
	.nway_reset		= fe_nway_reset,
	.get_link		= fe_get_link,
	.set_ringparam		= fe_set_ringparam,
	.get_ringparam		= fe_get_ringparam,
};

static const struct ethtool_ops fe_ethtool_ops_stats = {
	.get_settings		= fe_get_settings,
	.set_settings		= fe_set_settings,
	.get_drvinfo		= fe_get_drvinfo,
	.get_msglevel		= fe_get_msglevel,
	.set_msglevel		= fe_set_msglevel,
	.nway_reset		= fe_nway_reset,
	.get_link		= fe_get_link,
	.set_ringparam		= fe_set_ringparam,
	.get_ringparam		= fe_get_ringparam,
	.get_strings		= fe_get_strings,
	.get_sset_count		= fe_get_sset_count,
	.get_ethtool_stats	= fe_get_ethtool_stats,
};

void fe_set_ethtool_ops(struct net_device *netdev)
{
	struct fe_priv *priv = netdev_priv(netdev);

	/* Install the stats-capable table only when this device owns the
	 * counter object those callbacks dereference. fe_probe() allocates
	 * hw_stats from the same per-device decision, so ops, n_stats,
	 * fe_get_stats64() and fe_get_ethtool_stats() can no longer
	 * disagree after the module-wide register table is replaced.
	 */
	if (priv->hw_stats)
		netdev->ethtool_ops = &fe_ethtool_ops_stats;
	else
		netdev->ethtool_ops = &fe_ethtool_ops;
}
