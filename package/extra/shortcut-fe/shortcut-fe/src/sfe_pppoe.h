#ifndef SHORTCUT_FE_SFE_PPPOE_H
#define SHORTCUT_FE_SFE_PPPOE_H

/*
 * sfe_pppoe.h
 *	Shortcut forwarding engine PPPoE definitions.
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

#include <linux/if_arp.h>
#include <linux/if_ether.h>
#include <linux/if_pppox.h>
#include <linux/netdevice.h>
#include <linux/ppp_defs.h>
#include <linux/skbuff.h>

/*
 * PPPoE session header (6 bytes) plus PPP protocol field (2 bytes).
 */
#define SFE_PPPOE_SESSION_HDR_LEN sizeof(struct pppoe_hdr)
#define SFE_PPP_PROTOCOL_LEN 2
#define SFE_PPPOE_SES_HLEN (SFE_PPPOE_SESSION_HDR_LEN + SFE_PPP_PROTOCOL_LEN)

/*
 * PPPoE codes (RFC 2516).
 */
#define SFE_PPPOE_CODE_SESSION 0x00
#define SFE_PPPOE_CODE_PADS 0x65
#define SFE_PPPOE_CODE_PADT 0xa7

/*
 * PPP header encountered inside a PPPoE session frame.
 */
struct sfe_ppp_hdr {
	__be16 protocol;
} __attribute__((packed));

/*
 * Information extracted from an ingress PPPoE session frame.  Passed to the
 * IPv4/IPv6 receive functions so that rules can be validated against the
 * session ID and remote (server) MAC address.
 */
struct sfe_pppoe_info {
	u16 sid;				/* Host order */
	u16 l3_len;				/* Max L3 payload from PPPoE length */
	u8 server_mac[ETH_ALEN];		/* AC/BNG MAC */
	u8 client_mac[ETH_ALEN];		/* CPE MAC */
	struct net_device *eth_dev;		/* Underlying Ethernet device */
	__be16 l3_protocol;			/* htons(ETH_P_IP) or htons(ETH_P_IPV6) */
};

/*
 * Snapshot of an active PPPoE session used by the connection managers when
 * building an accelerated rule.  Both device pointers are referenced and must
 * be released with sfe_pppoe_put_session_info().
 */
struct sfe_pppoe_session_info {
	struct net_device *eth_dev;
	struct net_device *ppp_dev;		/* May be NULL */
	u16 sid;				/* Host order */
	u8 server_mac[ETH_ALEN];
	u8 client_mac[ETH_ALEN];
	u32 mtu;				/* Effective PPP MTU */
};

/*
 * PPPoE control and session API provided by shortcut-fe.ko.
 */
typedef int (*sfe_pppoe_ipv6_recv_t)(struct net_device *dev, struct sk_buff *skb,
				     struct sfe_pppoe_info *info);
typedef void (*sfe_pppoe_ipv6_flush_t)(struct net_device *eth_dev, u16 sid,
				       const u8 *server_mac);
typedef void (*sfe_pppoe_ipv6_dev_flush_t)(struct net_device *dev);

int sfe_pppoe_init(void);
void sfe_pppoe_exit(void);
bool sfe_pppoe_is_enabled(void);
void sfe_pppoe_set_enabled(bool enable);
int sfe_pppoe_recv(struct sk_buff *skb);
bool sfe_pppoe_session_active(struct net_device *eth_dev, u16 sid, const u8 *server_mac);
bool sfe_pppoe_find_for_rule(struct net_device *ppp_dev,
			     struct sfe_pppoe_session_info *info);
void sfe_pppoe_put_session_info(struct sfe_pppoe_session_info *info);
bool sfe_pppoe_add_header(struct sk_buff *skb, u16 sid, __be16 ppp_protocol,
			  unsigned int l3_len);
void sfe_pppoe_register_ipv6_cb(sfe_pppoe_ipv6_recv_t recv_cb,
				sfe_pppoe_ipv6_flush_t flush_cb);
void sfe_pppoe_register_ipv6_dev_flush_cb(sfe_pppoe_ipv6_dev_flush_t dev_flush_cb);

#endif /* SHORTCUT_FE_SFE_PPPOE_H */
