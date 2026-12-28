/*
 * sfe_pppoe.c
 *	Shortcut forwarding engine - PPPoE session tracking and header handling.
 *
 * Copyright (c) 2013-2017 The Linux Foundation. All rights reserved.
 * Permission to use, copy, modify, and/or distribute this software for
 * any purpose with or without fee is hereby granted, provided that the
 * above copyright notice and this permission notice appear in all copies.
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT
 * OF OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/if_pppox.h>
#include <linux/inetdevice.h>
#include <linux/ip.h>
#include <linux/ipv6.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/skbuff.h>
#include <linux/jiffies.h>
#include <linux/version.h>
#include <net/addrconf.h>

#include "sfe.h"
#include "sfe_cm.h"
#include "sfe_pppoe.h"

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(3, 11, 0))
#define SFE_PPPOE_DEV_EVENT_PTR(PTR) netdev_notifier_info_to_dev(PTR)
#else
#define SFE_PPPOE_DEV_EVENT_PTR(PTR) (struct net_device *)(PTR)
#endif

#define SFE_PPPOE_MAX_SESSIONS 32
#define SFE_PPPOE_BIND_RETRY (HZ / 10)

/*
 * One learned PPPoE session.  The session is identified by the tuple
 * (underlying Ethernet device, session ID, server MAC address), matching the
 * key used by the Linux PPPoE driver.
 */
struct sfe_pppoe_session {
	bool in_use;
	u16 sid;				/* Host order */
	u8 server_mac[ETH_ALEN];
	u8 client_mac[ETH_ALEN];
	struct net_device *eth_dev;		/* Held while in_use */
	struct net_device *ppp_dev;		/* Held while in_use, may be NULL */
	__be32 last_ip4;			/* Last address looked up */
	struct in6_addr last_ip6;
	bool last_ip4_valid;
	bool last_ip6_valid;
	unsigned long last_lookup4;		/* Last IPv4 binding lookup attempt */
	unsigned long last_lookup6;		/* Last IPv6 binding lookup attempt */
	unsigned long last_seen;
};

static struct sfe_pppoe_session sfe_pppoe_sessions[SFE_PPPOE_MAX_SESSIONS];
static DEFINE_SPINLOCK(sfe_pppoe_lock);
static DEFINE_MUTEX(sfe_pppoe_enable_lock);
static bool sfe_pppoe_enabled = true;

/*
 * Snapshot of a removed session used to tear down rules and release device
 * references after dropping the session lock.
 */
struct sfe_pppoe_removed_session {
	struct net_device *eth_dev;
	struct net_device *ppp_dev;
	u16 sid;
	u8 server_mac[ETH_ALEN];
};

/*
 * shortcut-fe-ipv6.ko depends on shortcut-fe.ko, so IPv6 operations are
 * invoked through callbacks registered by sfe_ipv6_init() to avoid a circular
 * module dependency.
 */
static sfe_pppoe_ipv6_recv_t sfe_pppoe_ipv6_recv_cb;
static sfe_pppoe_ipv6_flush_t sfe_pppoe_ipv6_flush_cb;
static sfe_pppoe_ipv6_dev_flush_t sfe_pppoe_ipv6_dev_flush_cb;

/*
 * sfe_pppoe_register_ipv6_cb()
 *	Register or unregister the IPv6 receive/flush callbacks.
 */
void sfe_pppoe_register_ipv6_cb(sfe_pppoe_ipv6_recv_t recv_cb,
				sfe_pppoe_ipv6_flush_t flush_cb)
{
	rcu_assign_pointer(sfe_pppoe_ipv6_recv_cb, recv_cb);
	rcu_assign_pointer(sfe_pppoe_ipv6_flush_cb, flush_cb);
	synchronize_rcu();
}
EXPORT_SYMBOL_GPL(sfe_pppoe_register_ipv6_cb);

/*
 * sfe_pppoe_register_ipv6_dev_flush_cb()
 *	Register or unregister the IPv6 device rule flush callback.
 */
void sfe_pppoe_register_ipv6_dev_flush_cb(sfe_pppoe_ipv6_dev_flush_t dev_flush_cb)
{
	rcu_assign_pointer(sfe_pppoe_ipv6_dev_flush_cb, dev_flush_cb);
	synchronize_rcu();
}
EXPORT_SYMBOL_GPL(sfe_pppoe_register_ipv6_dev_flush_cb);

#ifdef SFE_SUPPORT_IPV6
/*
 * sfe_pppoe_recv_ipv6()
 *	Invoke the registered IPv6 receive handler, if any.
 */
static int sfe_pppoe_recv_ipv6(struct net_device *dev, struct sk_buff *skb,
			       struct sfe_pppoe_info *info)
{
	sfe_pppoe_ipv6_recv_t cb;
	int ret = 0;

	rcu_read_lock();
	cb = rcu_dereference(sfe_pppoe_ipv6_recv_cb);
	if (cb)
		ret = cb(dev, skb, info);
	rcu_read_unlock();

	return ret;
}
#endif

/*
 * sfe_pppoe_flush_ipv6()
 *	Invoke the registered IPv6 flush handler, if any.
 */
static void sfe_pppoe_flush_ipv6(struct net_device *eth_dev, u16 sid,
				 const u8 *server_mac)
{
	sfe_pppoe_ipv6_flush_t cb;

	rcu_read_lock();
	cb = rcu_dereference(sfe_pppoe_ipv6_flush_cb);
	if (cb)
		cb(eth_dev, sid, server_mac);
	rcu_read_unlock();
}

/*
 * sfe_pppoe_flush_ipv6_dev()
 *	Invoke the registered IPv6 device rule flush handler, if any.
 */
static void sfe_pppoe_flush_ipv6_dev(struct net_device *dev)
{
	sfe_pppoe_ipv6_dev_flush_t cb;

	rcu_read_lock();
	cb = rcu_dereference(sfe_pppoe_ipv6_dev_flush_cb);
	if (cb)
		cb(dev);
	rcu_read_unlock();
}

/*
 * sfe_pppoe_is_enabled()
 *	Return whether PPPoE acceleration is enabled.
 */
bool sfe_pppoe_is_enabled(void)
{
	return READ_ONCE(sfe_pppoe_enabled);
}
EXPORT_SYMBOL_GPL(sfe_pppoe_is_enabled);

/*
 * sfe_pppoe_set_enabled()
 *	Enable or disable PPPoE acceleration at runtime.  Disabling flushes all
 *	learned sessions and every accelerated rule that depends on them.
 */
void sfe_pppoe_set_enabled(bool enable)
{
	struct sfe_pppoe_removed_session removed[SFE_PPPOE_MAX_SESSIONS];
	int count = 0;
	int i;

	mutex_lock(&sfe_pppoe_enable_lock);

	if (enable) {
		spin_lock_bh(&sfe_pppoe_lock);
		WRITE_ONCE(sfe_pppoe_enabled, true);
		spin_unlock_bh(&sfe_pppoe_lock);
		mutex_unlock(&sfe_pppoe_enable_lock);
		return;
	}

	spin_lock_bh(&sfe_pppoe_lock);
	WRITE_ONCE(sfe_pppoe_enabled, false);
	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *s = &sfe_pppoe_sessions[i];
		struct sfe_pppoe_removed_session *r;

		if (!s->in_use)
			continue;

		r = &removed[count++];
		r->eth_dev = s->eth_dev;
		r->ppp_dev = s->ppp_dev;
		r->sid = s->sid;
		memcpy(r->server_mac, s->server_mac, ETH_ALEN);
		memset(s, 0, sizeof(*s));
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	for (i = 0; i < count; i++) {
		sfe_ipv4_destroy_all_rules_for_pppoe(removed[i].eth_dev, removed[i].sid,
						     removed[i].server_mac);
		sfe_pppoe_flush_ipv6(removed[i].eth_dev, removed[i].sid,
				     removed[i].server_mac);
		dev_put(removed[i].eth_dev);
		if (removed[i].ppp_dev)
			dev_put(removed[i].ppp_dev);
	}

	mutex_unlock(&sfe_pppoe_enable_lock);
}
EXPORT_SYMBOL_GPL(sfe_pppoe_set_enabled);

/*
 * sfe_pppoe_session_find()
 *	Find a session by its wire key.  Must be called with sfe_pppoe_lock held.
 */
static struct sfe_pppoe_session *sfe_pppoe_session_find(struct net_device *eth_dev,
							 u16 sid, const u8 *server_mac)
{
	int i;

	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *s = &sfe_pppoe_sessions[i];

		if (s->in_use && s->eth_dev == eth_dev && s->sid == sid &&
		    (!server_mac || !memcmp(s->server_mac, server_mac, ETH_ALEN)))
			return s;
	}

	return NULL;
}

/*
 * sfe_pppoe_session_active()
 *	Check whether a PPPoE session used by an accelerated rule is still alive.
 */
bool sfe_pppoe_session_active(struct net_device *eth_dev, u16 sid, const u8 *server_mac)
{
	struct sfe_pppoe_session *s;
	bool active;

	spin_lock_bh(&sfe_pppoe_lock);
	s = sfe_pppoe_session_find(eth_dev, sid, server_mac);
	if (s) {
		s->last_seen = jiffies;
		active = true;
	} else {
		active = false;
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	return active;
}
EXPORT_SYMBOL_GPL(sfe_pppoe_session_active);

/*
 * sfe_pppoe_session_flush()
 *	Remove one session and flush all accelerated rules associated with it.
 */
static void sfe_pppoe_session_flush(struct net_device *eth_dev, u16 sid,
				    const u8 *source_mac, const u8 *dest_mac)
{
	struct net_device *ppp_devs[SFE_PPPOE_MAX_SESSIONS];
	u8 server_macs[SFE_PPPOE_MAX_SESSIONS][ETH_ALEN];
	int count = 0;
	int i;

	spin_lock_bh(&sfe_pppoe_lock);
	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *s = &sfe_pppoe_sessions[i];

		if (!s->in_use || s->eth_dev != eth_dev || s->sid != sid)
			continue;
		if (source_mac) {
			bool server_src = !memcmp(s->server_mac, source_mac, ETH_ALEN);
			bool client_src = !memcmp(s->client_mac, source_mac, ETH_ALEN);
			bool dest_match = dest_mac &&
					  (is_broadcast_ether_addr(dest_mac) ||
					   !memcmp(s->server_mac, dest_mac, ETH_ALEN));

			if (!server_src && !(client_src && dest_match))
				continue;
		}
		ppp_devs[count] = s->ppp_dev;
		memcpy(server_macs[count], s->server_mac, ETH_ALEN);
		count++;
		memset(s, 0, sizeof(*s));
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	if (!count)
		return;

	/*
	 * Statistics must be synced back to conntrack before the rules vanish,
	 * so that the slow path can take over seamlessly.
	 */
	for (i = 0; i < count; i++) {
		sfe_ipv4_destroy_all_rules_for_pppoe(eth_dev, sid, server_macs[i]);
		sfe_pppoe_flush_ipv6(eth_dev, sid, server_macs[i]);
		dev_put(eth_dev);
		if (ppp_devs[i])
			dev_put(ppp_devs[i]);
	}
}

/*
 * sfe_pppoe_session_flush_dev()
 *	Flush all sessions bound to a network device (either Ethernet or PPP).
 */
static void sfe_pppoe_session_flush_dev(struct net_device *dev)
{
	struct sfe_pppoe_removed_session removed[SFE_PPPOE_MAX_SESSIONS];
	int count = 0;
	int i;

	spin_lock_bh(&sfe_pppoe_lock);
	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *s = &sfe_pppoe_sessions[i];
		struct sfe_pppoe_removed_session *r;

		if (!s->in_use || (s->eth_dev != dev && s->ppp_dev != dev))
			continue;

		r = &removed[count++];
		r->eth_dev = s->eth_dev;
		r->ppp_dev = s->ppp_dev;
		r->sid = s->sid;
		memcpy(r->server_mac, s->server_mac, ETH_ALEN);
		memset(s, 0, sizeof(*s));
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	for (i = 0; i < count; i++) {
		sfe_ipv4_destroy_all_rules_for_pppoe(removed[i].eth_dev, removed[i].sid,
						     removed[i].server_mac);
		sfe_pppoe_flush_ipv6(removed[i].eth_dev, removed[i].sid,
				     removed[i].server_mac);
		dev_put(removed[i].eth_dev);
		if (removed[i].ppp_dev)
			dev_put(removed[i].ppp_dev);
	}
}

/*
 * sfe_pppoe_session_flush_unbound()
 *	Drop sessions that are not bound to a ppp device.  Called when a PPP
 *	interface disappears (for example after authentication failure or LCP
 *	timeout), since such sessions can no longer be matched to a usable link
 *	and will be relearned from the next PPPoE frame if they are still alive.
 */
static void sfe_pppoe_session_flush_unbound(void)
{
	struct net_device *eth_devs[SFE_PPPOE_MAX_SESSIONS];
	u16 sids[SFE_PPPOE_MAX_SESSIONS];
	u8 server_macs[SFE_PPPOE_MAX_SESSIONS][ETH_ALEN];
	int count = 0;
	int i;

	spin_lock_bh(&sfe_pppoe_lock);
	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *s = &sfe_pppoe_sessions[i];

		if (!s->in_use || s->ppp_dev)
			continue;
		eth_devs[count] = s->eth_dev;
		sids[count] = s->sid;
		memcpy(server_macs[count], s->server_mac, ETH_ALEN);
		count++;
		memset(s, 0, sizeof(*s));
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	for (i = 0; i < count; i++) {
		sfe_ipv4_destroy_all_rules_for_pppoe(eth_devs[i], sids[i], server_macs[i]);
		sfe_pppoe_flush_ipv6(eth_devs[i], sids[i], server_macs[i]);
		dev_put(eth_devs[i]);
	}
}

/*
 * sfe_pppoe_session_learn()
 *	Learn or refresh a PPPoE session from discovery/session frames.
 */
static bool sfe_pppoe_session_learn(struct net_device *eth_dev, u16 sid,
				    const u8 *server_mac, const u8 *client_mac,
				    bool *needs_bind)
{
	struct sfe_pppoe_session *s;
	struct net_device *old_eth_dev = NULL;
	struct net_device *old_ppp_dev = NULL;
	u8 old_server_mac[ETH_ALEN];
	u16 old_sid = 0;
	int i, j;

	spin_lock_bh(&sfe_pppoe_lock);
	if (!READ_ONCE(sfe_pppoe_enabled)) {
		spin_unlock_bh(&sfe_pppoe_lock);
		return false;
	}

	s = sfe_pppoe_session_find(eth_dev, sid, server_mac);
	if (s) {
		memcpy(s->client_mac, client_mac, ETH_ALEN);
		s->last_seen = jiffies;
		if (needs_bind)
			*needs_bind = !s->ppp_dev;
		spin_unlock_bh(&sfe_pppoe_lock);
		return true;
	}

	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		if (!sfe_pppoe_sessions[i].in_use)
			break;
	}
	if (i == SFE_PPPOE_MAX_SESSIONS) {
		int oldest = 0;
		int oldest_unbound = -1;

		/*
		 * Reclaim a session instead of failing.  Prefer unbound (stale)
		 * sessions over bound active ones used by concurrent dials.
		 */
		for (j = 0; j < SFE_PPPOE_MAX_SESSIONS; j++) {
			if (!sfe_pppoe_sessions[j].ppp_dev &&
			    (oldest_unbound < 0 ||
			     time_before(sfe_pppoe_sessions[j].last_seen,
					 sfe_pppoe_sessions[oldest_unbound].last_seen)))
				oldest_unbound = j;
			if (time_before(sfe_pppoe_sessions[j].last_seen,
					sfe_pppoe_sessions[oldest].last_seen))
				oldest = j;
		}
		i = oldest_unbound >= 0 ? oldest_unbound : oldest;
		old_eth_dev = sfe_pppoe_sessions[i].eth_dev;
		old_ppp_dev = sfe_pppoe_sessions[i].ppp_dev;
		old_sid = sfe_pppoe_sessions[i].sid;
		memcpy(old_server_mac, sfe_pppoe_sessions[i].server_mac, ETH_ALEN);
	}

	s = &sfe_pppoe_sessions[i];
	memset(s, 0, sizeof(*s));
	s->in_use = true;
	s->sid = sid;
	memcpy(s->server_mac, server_mac, ETH_ALEN);
	memcpy(s->client_mac, client_mac, ETH_ALEN);
	s->eth_dev = eth_dev;
	dev_hold(eth_dev);
	s->last_seen = jiffies;
	if (needs_bind)
		*needs_bind = true;
	spin_unlock_bh(&sfe_pppoe_lock);

	if (old_eth_dev) {
		DEBUG_INFO("evicting PPPoE session %u on %s\n", old_sid, old_eth_dev->name);
		sfe_ipv4_destroy_all_rules_for_pppoe(old_eth_dev, old_sid, old_server_mac);
		sfe_pppoe_flush_ipv6(old_eth_dev, old_sid, old_server_mac);
		dev_put(old_eth_dev);
		if (old_ppp_dev)
			dev_put(old_ppp_dev);
	}

	DEBUG_INFO("learned PPPoE session %u on %s: server %pM client %pM\n",
		   sid, eth_dev->name, server_mac, client_mac);
	return true;
}

/*
 * sfe_pppoe_ppp_dev_usable()
 *	Return whether a device can currently be bound to a PPPoE session.
 */
static inline bool sfe_pppoe_ppp_dev_usable(const struct net_device *dev)
{
	return (dev->flags & IFF_POINTOPOINT) &&
	       dev->type == ARPHRD_PPP &&
	       (dev->flags & IFF_UP) &&
	       dev->reg_state == NETREG_REGISTERED;
}

/*
 * sfe_pppoe_find_ppp_dev_for_addr()
 *	Find the PPP network device owning a local IP address.  Only called once
 *	per session while binding the wire session to its pppX interface.
 */
static struct net_device *sfe_pppoe_find_ppp_dev_for_addr(bool is_v4, const void *addr)
{
	struct net_device *dev, *found = NULL;
	bool ambiguous = false;

	rcu_read_lock();
	for_each_netdev_rcu(&init_net, dev) {
		bool match = false;

		if (!sfe_pppoe_ppp_dev_usable(dev))
			continue;

		if (is_v4) {
			struct in_device *in_dev = rcu_dereference(dev->ip_ptr);
			struct in_ifaddr *ifa;

			if (!in_dev)
				continue;
			for (ifa = in_dev->ifa_list; ifa; ifa = ifa->ifa_next) {
				if (ifa->ifa_local == *(const __be32 *)addr) {
					match = true;
					break;
				}
			}
		} else {
			struct inet6_dev *in6_dev = rcu_dereference(dev->ip6_ptr);
			struct inet6_ifaddr *ifa;

			if (!in6_dev)
				continue;
			read_lock_bh(&in6_dev->lock);
			list_for_each_entry(ifa, &in6_dev->addr_list, if_list) {
				if (ipv6_addr_equal(&ifa->addr, (const struct in6_addr *)addr)) {
					match = true;
					break;
				}
			}
			read_unlock_bh(&in6_dev->lock);
		}

		if (!match)
			continue;
		if (found) {
			ambiguous = true;
			break;
		}
		found = dev;
	}

	if (found && !ambiguous)
		dev_hold(found);
	rcu_read_unlock();

	return ambiguous ? NULL : found;
}
/*
 * sfe_pppoe_session_learn_addr()
 *	Associate a wire session with its pppX device using the local IP address
 *	seen in decapsulated traffic.
 */
static void sfe_pppoe_session_learn_addr(struct net_device *eth_dev, u16 sid,
					 const u8 *server_mac, bool is_v4, const void *addr)
{
	struct sfe_pppoe_session *s;
	struct net_device *ppp_dev = NULL;
	struct net_device *old_eth_devs[SFE_PPPOE_MAX_SESSIONS];
	u16 old_sids[SFE_PPPOE_MAX_SESSIONS];
	u8 old_server_macs[SFE_PPPOE_MAX_SESSIONS][ETH_ALEN];
	struct net_device *bound_dev = NULL;
	struct net_device *flush_dev = NULL;
	int old_count = 0;
	bool need_lookup = false;
	int i;

	spin_lock_bh(&sfe_pppoe_lock);
	s = sfe_pppoe_session_find(eth_dev, sid, server_mac);
	if (s && !s->ppp_dev) {
		if (is_v4) {
			if (!s->last_ip4_valid ||
			    s->last_ip4 != *(const __be32 *)addr ||
			    time_after_eq(jiffies,
					  s->last_lookup4 + SFE_PPPOE_BIND_RETRY)) {
				s->last_ip4 = *(const __be32 *)addr;
				s->last_ip4_valid = true;
				s->last_lookup4 = jiffies;
				need_lookup = true;
			}
		} else {
			if (!s->last_ip6_valid ||
			    !ipv6_addr_equal(&s->last_ip6,
					     (const struct in6_addr *)addr) ||
			    time_after_eq(jiffies,
					  s->last_lookup6 + SFE_PPPOE_BIND_RETRY)) {
				s->last_ip6 = *(const struct in6_addr *)addr;
				s->last_ip6_valid = true;
				s->last_lookup6 = jiffies;
				need_lookup = true;
			}
		}
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	if (!need_lookup)
		return;

	ppp_dev = sfe_pppoe_find_ppp_dev_for_addr(is_v4, addr);
	if (!ppp_dev)
		return;

	spin_lock_bh(&sfe_pppoe_lock);
	s = sfe_pppoe_session_find(eth_dev, sid, server_mac);
	if (s && !s->ppp_dev && sfe_pppoe_ppp_dev_usable(ppp_dev)) {
		/*
		 * A ppp device must map to a single PPPoE session.  Drop any
		 * stale session still bound to this device (for example after
		 * a re-dial that reused the ppp interface).
		 */
		for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
			struct sfe_pppoe_session *o = &sfe_pppoe_sessions[i];

			if (!o->in_use || o == s || o->ppp_dev != ppp_dev)
				continue;
			old_eth_devs[old_count] = o->eth_dev;
			old_sids[old_count] = o->sid;
			memcpy(old_server_macs[old_count], o->server_mac, ETH_ALEN);
			old_count++;
			memset(o, 0, sizeof(*o));
		}

		bound_dev = ppp_dev;
		dev_hold(ppp_dev);
		flush_dev = ppp_dev;
		s->ppp_dev = ppp_dev;
		ppp_dev = NULL;		/* Ownership transferred to the session */
		DEBUG_INFO("PPPoE session %u bound to %s\n", sid, s->ppp_dev->name);
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	for (i = 0; i < old_count; i++) {
		sfe_ipv4_destroy_all_rules_for_pppoe(old_eth_devs[i], old_sids[i], old_server_macs[i]);
		sfe_pppoe_flush_ipv6(old_eth_devs[i], old_sids[i], old_server_macs[i]);
		dev_put(old_eth_devs[i]);
		dev_put(bound_dev);
	}

	if (flush_dev) {
		sfe_ipv4_destroy_all_rules_for_dev(flush_dev);
		sfe_pppoe_flush_ipv6_dev(flush_dev);
		dev_put(flush_dev);
	}

	if (ppp_dev)
		dev_put(ppp_dev);
}

/*
 * sfe_pppoe_recv()
 *	Handle an ingress PPPoE EtherType frame from the receive hook.
 *
 * Returns 1 if the packet was decapsulated and fast-forwarded, 0 otherwise.
 * On 0 the skb is guaranteed to be restored to its original state so that the
 * Linux PPPoE driver can process it through the non-accelerated path.
 */
int sfe_pppoe_recv(struct sk_buff *skb)
{
	struct net_device *dev = skb->dev;
	struct ethhdr *eth;
	struct pppoe_hdr *ph;
	struct sfe_ppp_hdr *ppp;
	struct sfe_pppoe_info info;
	__be16 saved_proto = skb->protocol;
	u16 saved_network_header = skb->network_header;
	__be16 l3_proto;
	u16 sid;
	u16 pppoe_len;
	u8 server_mac[ETH_ALEN];
	u8 client_mac[ETH_ALEN];
	bool needs_bind = false;
	int ret;

	if (!sfe_pppoe_is_enabled() || !dev || !skb_mac_header_was_set(skb))
		return 0;

	/*
	 * PPPoE frames must be addressed to this station.  Drop frames
	 * addressed elsewhere (e.g. seen while the interface is promiscuous)
	 * before learning sessions or touching the skb.  Broadcast discovery
	 * frames are parsed further below; only PADT may be broadcast.
	 */
	if (unlikely(skb->pkt_type != PACKET_HOST &&
		     skb->pkt_type != PACKET_BROADCAST))
		return 0;

	/*
	 * Traffic arriving on a bridge port must remain under the bridge's
	 * control, otherwise offloading would bypass bridge filtering.
	 */
	if (unlikely(dev->priv_flags & IFF_BRIDGE_PORT))
		return 0;

	if (unlikely(!pskb_may_pull(skb, sizeof(struct pppoe_hdr))))
		return 0;

	eth = eth_hdr(skb);
	ph = (struct pppoe_hdr *)skb->data;
	if (unlikely(ph->ver != 1 || ph->type != 1)) {
		DEBUG_TRACE("invalid PPPoE header version %u type %u\n", ph->ver, ph->type);
		return 0;
	}

	sid = ntohs(ph->sid);
	if (unlikely(sid == 0)) {
		DEBUG_TRACE("PPPoE frame without session id (code %#x)\n", ph->code);
		return 0;
	}

	if (skb->protocol == htons(ETH_P_PPP_DISC)) {
		if (ph->code == SFE_PPPOE_CODE_PADT) {
			/* PADT may be sent by either the server or the client. */
			sfe_pppoe_session_flush(dev, sid, eth->h_source, eth->h_dest);
			return 0;
		}
		if (ph->code == SFE_PPPOE_CODE_PADS) {
			if (unlikely(skb->pkt_type != PACKET_HOST))
				return 0;
			sfe_pppoe_session_learn(dev, sid, eth->h_source, eth->h_dest, NULL);
			return 0;
		}
		DEBUG_TRACE("unsupported PPPoE discovery code %#x\n", ph->code);
		return 0;
	}

	if (unlikely(skb->protocol != htons(ETH_P_PPP_SES)))
		return 0;

	if (unlikely(ph->code != SFE_PPPOE_CODE_SESSION)) {
		DEBUG_TRACE("unsupported PPPoE session code %#x\n", ph->code);
		return 0;
	}
	if (unlikely(skb->pkt_type != PACKET_HOST))
		return 0;

	/*
	 * The PPPoE length field covers the 2-byte PPP protocol plus the
	 * encapsulated payload.  Reject truncated frames and let Linux drop them.
	 */
	pppoe_len = ntohs(ph->length);
	if (unlikely(pppoe_len < SFE_PPP_PROTOCOL_LEN ||
		     skb->len < (sizeof(struct pppoe_hdr) + pppoe_len))) {
		DEBUG_TRACE("truncated PPPoE frame: skb len %u, PPPoE length %u\n",
			    skb->len, pppoe_len);
		return 0;
	}

	if (unlikely(!pskb_may_pull(skb, SFE_PPPOE_SES_HLEN)))
		return 0;

	/* pskb_may_pull() may have reallocated the skb head. */
	eth = eth_hdr(skb);

	/*
	 * Learn and refresh the session for every PPPoE session frame,
	 * including control protocols that take the slow path below.
	 */
	memcpy(server_mac, eth->h_source, ETH_ALEN);
	memcpy(client_mac, eth->h_dest, ETH_ALEN);
	if (unlikely(!sfe_pppoe_session_learn(dev, sid, server_mac, client_mac,
					      &needs_bind))) {
		DEBUG_TRACE("PPPoE session %u on %s is not tracked\n", sid, dev->name);
		return 0;
	}

	ppp = (struct sfe_ppp_hdr *)(skb->data + sizeof(struct pppoe_hdr));
	switch (ntohs(ppp->protocol)) {
	case PPP_IP:
		l3_proto = htons(ETH_P_IP);
		break;
	case PPP_IPV6:
		l3_proto = htons(ETH_P_IPV6);
		break;
	default:
		/* LCP, IPCP, MPLS, etc. always take the slow path. */
		DEBUG_TRACE("unsupported PPP protocol %#x in PPPoE frame\n",
			    ntohs(ppp->protocol));
		return 0;
	}

	/*
	 * Strip the PPPoE + PPP headers before handing the packet to the L3
	 * fast path; remember the session so that decap rules can be validated.
	 */
	__skb_pull(skb, SFE_PPPOE_SES_HLEN);
	skb_reset_network_header(skb);
	skb->protocol = l3_proto;

	memset(&info, 0, sizeof(info));
	info.sid = sid;
	info.l3_len = pppoe_len - SFE_PPP_PROTOCOL_LEN;
	memcpy(info.server_mac, server_mac, ETH_ALEN);
	memcpy(info.client_mac, client_mac, ETH_ALEN);
	info.eth_dev = dev;
	info.l3_protocol = l3_proto;

	if (l3_proto == htons(ETH_P_IP)) {
		if (needs_bind &&
		    likely(pskb_may_pull(skb, sizeof(struct iphdr))) &&
		    likely((skb->data[0] >> 4) == 4) &&
		    likely((skb->data[0] & 0xf) >= 5)) {
			__be32 addr4;

			memcpy(&addr4, skb->data + offsetof(struct iphdr, daddr),
			       sizeof(addr4));
			sfe_pppoe_session_learn_addr(dev, sid, server_mac,
						     true, &addr4);
		}
		ret = sfe_ipv4_recv(dev, skb, &info);
	} else {
#ifdef SFE_SUPPORT_IPV6
		if (needs_bind &&
		    likely(pskb_may_pull(skb, sizeof(struct ipv6hdr))) &&
		    likely((skb->data[0] >> 4) == 6)) {
			struct in6_addr addr6;

			memcpy(&addr6, skb->data + offsetof(struct ipv6hdr, daddr),
			       sizeof(addr6));
			sfe_pppoe_session_learn_addr(dev, sid, server_mac,
						     false, &addr6);
		}
		ret = sfe_pppoe_recv_ipv6(dev, skb, &info);
#else
		ret = 0;
#endif
	}

	if (!ret) {
		__skb_push(skb, SFE_PPPOE_SES_HLEN);
		skb->network_header = saved_network_header;
		skb->protocol = saved_proto;
	}

	return ret;
}
EXPORT_SYMBOL_GPL(sfe_pppoe_recv);

/*
 * sfe_pppoe_add_header()
 *	Push an 8-byte PPPoE session + PPP header in front of an L3 packet.
 *	skb->data must point to the L3 header and sufficient headroom for the
 *	PPPoE header plus the Ethernet header must already be guaranteed.
 */
bool sfe_pppoe_add_header(struct sk_buff *skb, u16 sid, __be16 ppp_protocol,
			  unsigned int l3_len)
{
	struct pppoe_hdr *ph;
	struct sfe_ppp_hdr *ppp;

	/*
	 * The PPPoE length must cover only the PPP protocol field and the L3
	 * packet, not any trailing Ethernet padding present in skb->len.
	 */
	if (unlikely(l3_len > (0xffff - SFE_PPP_PROTOCOL_LEN)))
		return false;

	if (unlikely(skb_headroom(skb) < (ETH_HLEN + SFE_PPPOE_SES_HLEN)))
		return false;

	ph = (struct pppoe_hdr *)__skb_push(skb, SFE_PPPOE_SES_HLEN);
	ph->ver = 1;
	ph->type = 1;
	ph->code = SFE_PPPOE_CODE_SESSION;
	ph->sid = htons(sid);
	ph->length = htons(l3_len + SFE_PPP_PROTOCOL_LEN);

	ppp = (struct sfe_ppp_hdr *)(ph + 1);
	ppp->protocol = ppp_protocol;
	skb->protocol = htons(ETH_P_PPP_SES);

	return true;
}
EXPORT_SYMBOL_GPL(sfe_pppoe_add_header);

/*
 * sfe_pppoe_find_for_rule()
 *	Resolve an active PPPoE session that is bound to a PPP network device so
 *	that the connection manager can construct PPPoE encap/decap rules.
 *
 * Sessions are only bound to a ppp device after a local address observed in
 * PPPoE traffic matched that device, which avoids confusing the PPPoE underlay
 * with unrelated PPP interfaces (PPTP, L2TP, serial, etc.).  Returns false
 * when no binding exists and the caller should use the standard pppX path.
 */
bool sfe_pppoe_find_for_rule(struct net_device *ppp_dev,
			     struct sfe_pppoe_session_info *info)
{
	struct sfe_pppoe_session *s = NULL;
	struct net_device *eth_dev = NULL;
	struct net_device *bound_ppp_dev = NULL;
	int i;

	if (!sfe_pppoe_is_enabled() || !ppp_dev ||
	    !sfe_pppoe_ppp_dev_usable(ppp_dev))
		return false;

	spin_lock_bh(&sfe_pppoe_lock);
	if (!READ_ONCE(sfe_pppoe_enabled)) {
		spin_unlock_bh(&sfe_pppoe_lock);
		return false;
	}

	for (i = 0; i < SFE_PPPOE_MAX_SESSIONS; i++) {
		struct sfe_pppoe_session *candidate = &sfe_pppoe_sessions[i];

		if (!candidate->in_use || candidate->ppp_dev != ppp_dev)
			continue;
		if (candidate->eth_dev->priv_flags & IFF_BRIDGE_PORT)
			continue;
		s = candidate;
		break;
	}

	if (s) {
		eth_dev = s->eth_dev;
		dev_hold(eth_dev);
		bound_ppp_dev = s->ppp_dev;
		dev_hold(bound_ppp_dev);
		info->sid = s->sid;
		memcpy(info->server_mac, s->server_mac, ETH_ALEN);
		memcpy(info->client_mac, s->client_mac, ETH_ALEN);
	}
	spin_unlock_bh(&sfe_pppoe_lock);

	if (!s)
		return false;

	info->eth_dev = eth_dev;
	info->ppp_dev = bound_ppp_dev;
	info->mtu = bound_ppp_dev->mtu;

	return true;
}
EXPORT_SYMBOL_GPL(sfe_pppoe_find_for_rule);

/*
 * sfe_pppoe_put_session_info()
 *	Release device references held by a session snapshot.
 */
void sfe_pppoe_put_session_info(struct sfe_pppoe_session_info *info)
{
	if (info->ppp_dev)
		dev_put(info->ppp_dev);
	if (info->eth_dev)
		dev_put(info->eth_dev);
	memset(info, 0, sizeof(*info));
}
EXPORT_SYMBOL_GPL(sfe_pppoe_put_session_info);

/*
 * sfe_pppoe_other_ppp_dev()
 *	Check whether another PPP interface is still registered.  Used to avoid
 *	flushing unbound sessions that may belong to a concurrent PPPoE dial when
 *	one unrelated PPP link disappears.  A concurrent dial can have a
 *	registered interface that is not up yet, so do not require IFF_UP.
 */
static bool sfe_pppoe_other_ppp_dev(const struct net_device *self)
{
	struct net_device *dev;
	bool found = false;

	rcu_read_lock();
	for_each_netdev_rcu(&init_net, dev) {
		if (dev == self || dev->type != ARPHRD_PPP)
			continue;
		if (dev->reg_state == NETREG_REGISTERED) {
			found = true;
			break;
		}
	}
	rcu_read_unlock();

	return found;
}

/*
 * sfe_pppoe_device_event()
 *	Synchronize learned sessions with network device state changes.  A PPPoE
 *	session dies when the underlying Ethernet link or its pppX interface goes
 *	down/away, or when its MTU/MAC changes.
 */
static int sfe_pppoe_device_event(struct notifier_block *this, unsigned long event, void *ptr)
{
	struct net_device *dev = SFE_PPPOE_DEV_EVENT_PTR(ptr);

	if (dev && (event == NETDEV_GOING_DOWN || event == NETDEV_DOWN ||
		    event == NETDEV_UNREGISTER || event == NETDEV_CHANGEMTU ||
		    event == NETDEV_CHANGEADDR || event == NETDEV_CHANGEUPPER)) {
		sfe_pppoe_session_flush_dev(dev);
		if (dev->type == ARPHRD_PPP &&
		    (event == NETDEV_GOING_DOWN || event == NETDEV_DOWN ||
		     event == NETDEV_UNREGISTER) &&
		    !sfe_pppoe_other_ppp_dev(dev))
			sfe_pppoe_session_flush_unbound();
	}

	return NOTIFY_DONE;
}

static struct notifier_block sfe_pppoe_netdev_notifier = {
	.notifier_call = sfe_pppoe_device_event,
};

/*
 * sfe_pppoe_init()
 */
int sfe_pppoe_init(void)
{
	return register_netdevice_notifier(&sfe_pppoe_netdev_notifier);
}

/*
 * sfe_pppoe_exit()
 */
void sfe_pppoe_exit(void)
{
	unregister_netdevice_notifier(&sfe_pppoe_netdev_notifier);
	sfe_pppoe_set_enabled(false);
}
