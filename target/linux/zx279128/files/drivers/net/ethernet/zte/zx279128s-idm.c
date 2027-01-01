// SPDX-License-Identifier: GPL-2.0-only
/*
 * ZX279128S IDM: hardware-NATed flows to and from Wi-Fi stations.
 *
 * The IDM is the NPP's second CPU port: bridge port 6 (IDM0) of the packet
 * processor, next to the five switch ports.  The stock firmware sends the
 * flows of Wi-Fi stations there once the PPE has NATed them, so that its
 * Wi-Fi driver takes the frames without the switch, the gmac DMA, routing
 * or netfilter touching them.  Same here:
 *
 *  - downstream: a flow whose egress is the LAN bridge itself (a Wi-Fi
 *    station: its port is not one of ours, so nf_flow_table hands us the
 *    bridge) gets bridge port 6 as its egress; the frame arrives here with
 *    MAC and NAT rewritten and goes straight to the bridge, whose FDB picks
 *    the Wi-Fi port.  RX buffers are page fragments the engine writes into
 *    and that become the skb: no copy.
 *  - upstream: the PPE takes frames from the IDM's TX ring as if they had
 *    been received on port 6, so the pure TCP ACKs (and UDP) of offloaded
 *    flows that arrive from a station are put on that ring from an ingress
 *    hook on the Wi-Fi netdevs, ahead of the bridge. With idm_up_data, mt76
 *    also queues eligible unmerged TCP data segments to the same hook.
 *
 * Register layout and init sequence from the stock plat-zxylzb_9128S.ko
 * (pon_npp_idm_init, idm_net_poll, idm_net_tx), which is not stripped:
 *
 *  +00 ctrl  +04 TX ring  +08 RX ring  +0c ring depths  +20 irq status
 *  +24 irq mask (b2 RX)  +40 TX: n << 16 kick, n done-ack  +44 TX done
 *  +48 RX: refilled << 16 | consumed  +4c RX: free << 16 | ready
 *  desc 8 bytes: w0 address; RX w1 b0-13 length, b31 port;
 *                TX w1 length | prio << 28 | port << 31
 *
 * The engine's DMA goes through the ACP window (see arch/arm/mach-zte), so
 * the device-tree node is dma-coherent and rings and buffers are plain
 * cacheable memory.  The length the engine writes into an RX descriptor is
 * only visible through a cacheable mapping (the ACP allocates the line in
 * the cache): a non-coherent setup reads 0 there, hence the requirement.
 *
 * The engine keeps its ring positions, prefetched descriptors and free count
 * across a re-init (no reset bit is known), so it is set up once per boot
 * and never torn down.
 */
#include <linux/bitmap.h>
#include <linux/debugfs.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/if_bridge.h>
#include <linux/if_vlan.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/ip.h>
#include <linux/jhash.h>
#include <linux/moduleparam.h>
#include <linux/netdevice.h>
#include <linux/netfilter.h>
#include <linux/of_reserved_mem.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_device.h>
#include <linux/of_irq.h>
#include <linux/of_platform.h>
#include <linux/platform_device.h>
#include <linux/seq_file.h>
#include <linux/tcp.h>
#include <linux/udp.h>
#include <net/gro.h>
#include <net/ip.h>
#include <net/page_pool/helpers.h>
#include "zx279128s-eth.h"

#define ZX_IDM_REGS		0x1c8000	/* NPP + 0x8000 */
#define ZX_IDM_CTRL		0x00
#define ZX_IDM_TX_RING		0x04
#define ZX_IDM_RX_RING		0x08
#define ZX_IDM_DEPTHS		0x0c
#define ZX_IDM_IRQ_STATUS	0x20
#define ZX_IDM_IRQ_MASK		0x24
#define ZX_IDM_TX		0x40
#define ZX_IDM_TX_DONE		0x44
#define ZX_IDM_RX		0x48
#define ZX_IDM_RX_STATE		0x4c

#define ZX_IDM_IRQ_ALL		0x1f
#define ZX_IDM_IRQ_RX		0x14	/* b2 RX and b4, as the stock ISR masks */

#define ZX_IDM_RX_N		2048
#define ZX_IDM_TX_N		1024
#define ZX_IDM_BUF_SZ		2048
#define ZX_IDM_BUF_OFF		64
#define ZX_IDM_RX_MAX		(SKB_WITH_OVERHEAD(ZX_IDM_BUF_SZ) - ZX_IDM_BUF_OFF)

#define ZX_IDM_POLL_US		250	/* without an interrupt */
#define ZX_IDM_BACKSTOP_US	2000	/* with one: lost-edge backstop */
#define ZX_IDM_MAX_COALESCE_US	250
#define ZX_IDM_MAX_HOOKS	8	/* Wi-Fi netdevs with an upstream hook */

/*
 * Runtime switches, also for A/B measurements: they only affect flows
 * offloaded after the change.
 */
static bool zx_idm_down = true;
module_param_named(idm, zx_idm_down, bool, 0644);
MODULE_PARM_DESC(idm, "offload flows to Wi-Fi stations through the IDM");
static bool zx_idm_up = true;
module_param_named(idm_up, zx_idm_up, bool, 0644);
MODULE_PARM_DESC(idm_up, "also offload their ACKs (and UDP) from the stations");

static bool zx_idm_up_data = true;
module_param_named(idm_up_data, zx_idm_up_data, bool, 0644);
MODULE_PARM_DESC(idm_up_data, "offload unmerged IPv4 TCP upload data from Wi-Fi stations");

#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
static bool zx_e2631_tcp_nogro = true;
module_param_named(e2631_tcp_nogro, zx_e2631_tcp_nogro, bool, 0644);
MODULE_PARM_DESC(e2631_tcp_nogro, "keep E2631 Wi-Fi IPv4 TCP upload data out of GRO");
#endif

static bool zx_idm_rx_page_pool;
module_param_named(idm_rx_page_pool, zx_idm_rx_page_pool, bool, 0644);
MODULE_PARM_DESC(idm_rx_page_pool, "use recycled DMA pages to refill the IDM RX ring");

static unsigned int zx_idm_coalesce_us;

static int zx_idm_set_coalesce(const char *val, const struct kernel_param *kp)
{
	return param_set_uint_minmax(val, kp, 0, ZX_IDM_MAX_COALESCE_US);
}

static const struct kernel_param_ops zx_idm_coalesce_ops = {
	.set = zx_idm_set_coalesce,
	.get = param_get_uint,
};
module_param_cb(idm_coalesce_us, &zx_idm_coalesce_ops, &zx_idm_coalesce_us, 0644);
MODULE_PARM_DESC(idm_coalesce_us, "IDM RX interrupt deferral in us (0-250, 0 disables)");
/*
 * The gmac interrupt and RPS live on CPU1 and the mt76 TX worker is moved to
 * CPU0 (e2631-netune); the IDM NAPI thread goes next to the gmac.
 */
static int zx_idm_napi_cpu = 1;
module_param_named(idm_napi_cpu, zx_idm_napi_cpu, int, 0444);
MODULE_PARM_DESC(idm_napi_cpu, "CPU of the threaded IDM NAPI and its interrupt (-1: softirq)");

struct zx_idm {
	struct zx_eth_adapter	*adapter;
	struct device		*dev;		/* the dma-coherent "idm" node */
	void __iomem		*regs;

	__le32			*rxr, *txr;
	dma_addr_t		rxr_dma, txr_dma;
	void			*rxbuf[ZX_IDM_RX_N];
	dma_addr_t		rxbuf_dma[ZX_IDM_RX_N];
	struct page_pool	*rx_pool;
	/* A runtime toggle takes effect on refill, so descriptor origins may mix. */
	DECLARE_BITMAP(rx_pooled, ZX_IDM_RX_N);
	unsigned int		rx_head;
	struct sk_buff		*txskb[ZX_IDM_TX_N];
	dma_addr_t		txskb_dma[ZX_IDM_TX_N];
	unsigned int		tx_head, tx_tail, tx_inflight;
	spinlock_t		tx_lock;

	struct net_device	*napi_dev;
	struct napi_struct	napi;
	struct hrtimer		timer;
	int			irq;
	bool			use_irq;
	bool			stopped;

	/* the bridge the downstream flows leave through; under ppe_lock */
	struct net_device __rcu	*br;
	struct notifier_block	nb;
	struct nf_hook_ops	hooks[ZX_IDM_MAX_HOOKS];

	u64	rx, rx_bytes, rx_bad_len, rx_nomem, rx_nobr;
	u32	rx_pool_packets, rx_pool_fallback;
	u64	tx, tx_done, tx_full, tx_err, up_diverted;
	u64	up_fast, up_fast_bytes;
	atomic64_t up_gro_bypass, up_fallback;
#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
	bool e2631;
	atomic64_t tcp_nogro;
#endif
	u64	irqs, irqs_last, storms;
	u32	polls, empty_polls, budget_polls;
};

#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
/* There is one PPE/IDM engine on the E2631. */
static struct zx_idm __rcu *zx_idm_fast;
#endif

static inline u32 zx_idm_rr(struct zx_idm *idm, u32 reg)
{
	return readl_relaxed(idm->regs + reg);
}

static inline void zx_idm_wr(struct zx_idm *idm, u32 reg, u32 val)
{
	writel_relaxed(val, idm->regs + reg);
}

/*
 * Rings and buffers are coherent, so a doorbell only needs the stores before
 * it ordered: dsb, not writel()'s outer_sync, which takes the global L2C
 * lock on this SoC.
 */
static inline void zx_idm_kick(struct zx_idm *idm, u32 reg, u32 val)
{
	dsb(st);
	writel_relaxed(val, idm->regs + reg);
}

static bool zx_idm_ready(struct zx_eth_adapter *adapter)
{
	return adapter->idm && !READ_ONCE(adapter->idm->stopped);
}

/* ---- downstream: IDM RX -> bridge ---------------------------------- */

static void zx_idm_to_bridge(struct zx_idm *idm, struct sk_buff *skb)
{
	const struct iphdr *iph = (const struct iphdr *)(skb->data + ETH_HLEN);
	struct net_device *br;

	rcu_read_lock();
	br = rcu_dereference(idm->br);
	if (unlikely(!br)) {
		rcu_read_unlock();
		idm->rx_nobr++;
		napi_consume_skb(skb, 1);
		return;
	}
	/*
	 * mac80211 queues per flow: give it the hash so that it does not run
	 * the flow dissector and siphash on every frame. The PPE only sends
	 * IPv4 TCP and UDP here.
	 */
	if (likely(skb->len >= ETH_HLEN + sizeof(*iph) + 4 && iph->version == 4 &&
		   iph->ihl == 5))
		skb_set_hash(skb, jhash_3words((__force u32)iph->saddr,
					       (__force u32)iph->daddr,
					       *(const u32 *)(iph + 1), iph->protocol),
			     PKT_HASH_TYPE_L4);
	skb->dev = br;
	skb_reset_mac_header(skb);
	skb->protocol = eth_hdr(skb)->h_proto;
	skb_set_network_header(skb, ETH_HLEN);
	dev_queue_xmit(skb);
	rcu_read_unlock();
}

static unsigned int zx_idm_frame_len(const u8 *d, u32 w1)
{
	unsigned int len = w1 & 0x3fff;

	if (len)
		return len;
	/* no length reported: take it from the IPv4 header */
	if (d[12] == 0x08 && d[13] == 0x00)
		return ETH_HLEN + ((d[16] << 8) | d[17]);
	return 0;
}

static int zx_idm_rx_buf(struct zx_idm *idm, unsigned int i, gfp_t gfp)
{
	bool pooled = false;
	dma_addr_t dma;
	void *buf;

	if (idm->rx_pool && READ_ONCE(zx_idm_rx_page_pool)) {
		unsigned int offset;
		struct page *page;

		page = page_pool_alloc_frag(idm->rx_pool, &offset, ZX_IDM_BUF_SZ, gfp);
		if (page) {
			buf = page_address(page) + offset;
			dma = page_pool_get_dma_addr(page) + offset + ZX_IDM_BUF_OFF;
			pooled = true;
		} else {
			idm->rx_pool_fallback++;
		}
	}
	if (!pooled) {
		buf = gfp == GFP_ATOMIC ? napi_alloc_frag(ZX_IDM_BUF_SZ) :
					 netdev_alloc_frag(ZX_IDM_BUF_SZ);
		if (!buf)
			return -ENOMEM;
		dma = dma_map_single(idm->dev, buf + ZX_IDM_BUF_OFF, ZX_IDM_RX_MAX,
				     DMA_FROM_DEVICE);
		if (dma_mapping_error(idm->dev, dma)) {
			skb_free_frag(buf);
			return -ENOMEM;
		}
	}
	__assign_bit(i, idm->rx_pooled, pooled);
	idm->rxbuf[i] = buf;
	idm->rxbuf_dma[i] = dma;
	idm->rxr[i * 2] = cpu_to_le32(dma);
	idm->rxr[i * 2 + 1] = 0;
	return 0;
}

static void zx_idm_rx_release(struct zx_idm *idm, void *buf, bool pooled)
{
	if (pooled)
		page_pool_free_va(idm->rx_pool, buf, false);
	else
		skb_free_frag(buf);
}

static int zx_idm_rx(struct zx_idm *idm, int budget)
{
	u32 ready = zx_idm_rr(idm, ZX_IDM_RX_STATE) & 0xffff;
	int n = 0;

	dma_rmb();
	while (n < ready && n < budget) {
		unsigned int i = idm->rx_head;
		u32 w1 = le32_to_cpu(idm->rxr[i * 2 + 1]);
		void *buf = idm->rxbuf[i];
		dma_addr_t dma = idm->rxbuf_dma[i];
		bool pooled = test_bit(i, idm->rx_pooled);
		unsigned int len = 0;
		struct sk_buff *skb = NULL;

		if (unlikely(zx_idm_rx_buf(idm, i, GFP_ATOMIC))) {
			/* drop the frame, hand the buffer back */
			idm->rx_nomem++;
			idm->rxr[i * 2 + 1] = 0;
		} else {
			if (pooled)
				page_pool_dma_sync_for_cpu(idm->rx_pool, virt_to_head_page(buf),
							   offset_in_page(buf) + ZX_IDM_BUF_OFF,
							   ZX_IDM_RX_MAX);
			else
				dma_unmap_single(idm->dev, dma, ZX_IDM_RX_MAX, DMA_FROM_DEVICE);
			len = zx_idm_frame_len(buf + ZX_IDM_BUF_OFF, w1);
			if (likely(len >= ETH_HLEN && len <= ZX_IDM_RX_MAX))
				skb = napi_build_skb(buf, ZX_IDM_BUF_SZ);
			if (likely(skb)) {
				if (pooled) {
					skb_mark_for_recycle(skb);
					idm->rx_pool_packets++;
				}
				skb_reserve(skb, ZX_IDM_BUF_OFF);
				skb_put(skb, len);
			} else {
				idm->rx_bad_len++;
				zx_idm_rx_release(idm, buf, pooled);
			}
		}
		idm->rx_head = (i + 1) % ZX_IDM_RX_N;
		n++;
		if (skb) {
			idm->rx++;
			idm->rx_bytes += len;
			zx_idm_to_bridge(idm, skb);
		}
	}
	if (n)
		zx_idm_kick(idm, ZX_IDM_RX, n << 16 | n);
	return n;
}

/* ---- upstream: IDM TX -> PPE ---------------------------------------- */

static void zx_idm_tx_reclaim(struct zx_idm *idm)
{
	u32 done = zx_idm_rr(idm, ZX_IDM_TX_DONE) & 0xffff;
	unsigned long flags;
	unsigned int n;

	if (!done)
		return;
	spin_lock_irqsave(&idm->tx_lock, flags);
	for (n = 0; n < done && idm->tx_inflight; n++) {
		unsigned int i = idm->tx_tail;

		dma_unmap_single(idm->dev, idm->txskb_dma[i], idm->txskb[i]->len,
				 DMA_TO_DEVICE);
		dev_consume_skb_any(idm->txskb[i]);
		idm->txskb[i] = NULL;
		idm->tx_tail = (i + 1) % ZX_IDM_TX_N;
		idm->tx_inflight--;
	}
	zx_idm_wr(idm, ZX_IDM_TX, n);
	idm->tx_done += n;
	spin_unlock_irqrestore(&idm->tx_lock, flags);
}

/* On success the ring owns the skb. On error it remains with the caller. */
static int zx_idm_tx_queue(struct zx_idm *idm, struct sk_buff *skb, bool data)
{
	unsigned long flags;
	unsigned int i;
	dma_addr_t dma;

	dma = dma_map_single(idm->dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(idm->dev, dma))
		return -EIO;

	spin_lock_irqsave(&idm->tx_lock, flags);
	/* Leave room for ACKs and UDP when TCP upload traffic backs up. */
	if (idm->tx_inflight >= (data ? ZX_IDM_TX_N / 2 : ZX_IDM_TX_N - 1)) {
		if (!data)
			idm->tx_full++;
		spin_unlock_irqrestore(&idm->tx_lock, flags);
		dma_unmap_single(idm->dev, dma, skb->len, DMA_TO_DEVICE);
		return -ENOSPC;
	}
	i = idm->tx_head;
	idm->txskb[i] = skb;
	idm->txskb_dma[i] = dma;
	idm->txr[i * 2] = cpu_to_le32(dma);
	/* IDM0, priority 0 */
	idm->txr[i * 2 + 1] = cpu_to_le32(skb->len);
	idm->tx_head = (i + 1) % ZX_IDM_TX_N;
	idm->tx_inflight++;
	idm->tx++;
	if (data) {
		idm->up_fast++;
		idm->up_fast_bytes += skb->len;
	}
	zx_idm_kick(idm, ZX_IDM_TX, 1 << 16);
	spin_unlock_irqrestore(&idm->tx_lock, flags);
	return 0;
}

/* Consumes the skb, including on error, for the existing ACK/UDP path. */
static int zx_idm_xmit(struct zx_idm *idm, struct sk_buff *skb)
{
	int ret = -EINVAL;

	if (!skb_linearize(skb) && skb->len <= ZX_IDM_BUF_SZ) {
		if (skb_put_padto(skb, ETH_ZLEN))
			return -ENOMEM;
		ret = zx_idm_tx_queue(idm, skb, false);
		if (!ret)
			return 0;
	}
	dev_kfree_skb_any(skb);
	return ret;
}

/* Both callers hold RCU. This predicate must leave the RX skb untouched. */
static bool zx_idm_up_data_flow(struct zx_idm *idm, const struct sk_buff *skb)
{
	const struct iphdr *iph = (const struct iphdr *)skb->data;
	const struct tcphdr *th = (const struct tcphdr *)(iph + 1);
	struct net_device *br;

	if (!READ_ONCE(idm->adapter->ppe_up_count) || READ_ONCE(idm->stopped) ||
	    !skb->dev || !skb->dev->ieee80211_ptr ||
	    skb->protocol != htons(ETH_P_IP) || skb_vlan_tag_present(skb) ||
	    skb_is_nonlinear(skb) || skb_is_gso(skb) || skb->encapsulation ||
	    skb->ip_summed != CHECKSUM_UNNECESSARY || skb->csum_level ||
	    skb->len <= sizeof(*iph) + sizeof(*th) || skb->len > ETH_DATA_LEN ||
	    skb->len + ETH_HLEN < ETH_ZLEN || !skb_mac_header_was_set(skb) ||
	    skb->data != skb_mac_header(skb) + ETH_HLEN)
		return false;
	if (iph->version != 4 || iph->ihl != 5 || iph->protocol != IPPROTO_TCP ||
	    iph->ttl <= 1 || ip_is_fragment(iph) || ntohs(iph->tot_len) != skb->len ||
	    th->doff < 5 || skb->len <= sizeof(*iph) + th->doff * 4 ||
	    !(tcp_flag_word(th) & TCP_FLAG_ACK) ||
	    (tcp_flag_word(th) & (TCP_FLAG_SYN | TCP_FLAG_FIN | TCP_FLAG_RST)) ||
	    ip_fast_csum((const u8 *)iph, 5))
		return false;
	br = rcu_dereference(idm->br);
	if (!br || br_vlan_enabled(br) || netdev_master_upper_dev_get_rcu(skb->dev) != br ||
	    !ether_addr_equal(eth_hdr(skb)->h_dest, br->dev_addr))
		return false;
	return zx_ppe_up_lookup(idm->adapter, IPPROTO_TCP, iph->saddr, iph->daddr,
				th->source, th->dest);
}

#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
/* Keep the verified software forwarding path independent of PPE tables. */
static bool zx_e2631_keep_tcp_segment(const struct sk_buff *skb)
{
	const struct iphdr *iph = (const struct iphdr *)skb->data;
	const struct tcphdr *th = (const struct tcphdr *)(iph + 1);
	struct net_device *br;
	unsigned int hlen;

	if (!skb->dev || !skb->dev->ieee80211_ptr ||
	    skb->protocol != htons(ETH_P_IP) || skb_is_gso(skb) ||
	    skb_headlen(skb) < sizeof(*iph) + sizeof(*th) ||
	    !skb_mac_header_was_set(skb) ||
	    skb->data != skb_mac_header(skb) + ETH_HLEN)
		return false;
	if (iph->version != 4 || iph->ihl != 5 || iph->protocol != IPPROTO_TCP ||
	    ip_is_fragment(iph) || th->doff < 5)
		return false;
	hlen = sizeof(*iph) + th->doff * 4;
	if (ntohs(iph->tot_len) <= hlen || ntohs(iph->tot_len) > skb->len)
		return false;

	br = netdev_master_upper_dev_get_rcu(skb->dev);
	return br && netif_is_bridge_master(br) &&
	       ether_addr_equal(eth_hdr(skb)->h_dest, br->dev_addr);
}

bool zx_idm_rx_pre_gro(struct napi_struct *napi, struct sk_buff *skb)
{
	struct zx_idm *idm;
	bool offload = READ_ONCE(zx_idm_up_data) && READ_ONCE(zx_idm_up);
	bool safe = READ_ONCE(zx_e2631_tcp_nogro);
	bool bypass = false;

	if (!offload && !safe)
		return false;
	rcu_read_lock();
	idm = rcu_dereference(zx_idm_fast);
	if (offload && idm && zx_idm_up_data_flow(idm, skb)) {
		atomic64_inc(&idm->up_gro_bypass);
		bypass = true;
	} else if (safe && idm && idm->e2631 && !READ_ONCE(idm->stopped) &&
		   zx_e2631_keep_tcp_segment(skb)) {
		atomic64_inc(&idm->tcp_nogro);
		bypass = true;
	}
	rcu_read_unlock();
	if (bypass) {
		/* Queue behind pending GRO frames, still through tc/netfilter. */
		gro_flush(&napi->gro, false);
		gro_normal_one(&napi->gro, skb, 1);
	}
	return bypass;
}
EXPORT_SYMBOL_GPL(zx_idm_rx_pre_gro);
#endif

/*
 * NF_NETDEV_INGRESS on the Wi-Fi netdevs, before the bridge: frames of a
 * flow the PPE has an upstream entry for go to the IDM TX ring instead.
 * With idm_up_data, only verified, unmerged TCP data can use the new path.
 * A full data budget or a DMA mapping failure leaves the packet with the CPU.
 */
static unsigned int zx_idm_up_hook(void *priv, struct sk_buff *skb,
				   const struct nf_hook_state *state)
{
	struct zx_idm *idm = priv;
	struct zx_eth_adapter *adapter = idm->adapter;
	const struct iphdr *iph;
	const __be16 *ports;
	struct net_device *br;

	if (!READ_ONCE(adapter->ppe_up_count) || !READ_ONCE(zx_idm_up))
		return NF_ACCEPT;
	if (READ_ONCE(zx_idm_up_data) && zx_idm_up_data_flow(idm, skb)) {
		__skb_push(skb, ETH_HLEN);
		if (!zx_idm_tx_queue(idm, skb, true))
			return NF_STOLEN;
		__skb_pull(skb, ETH_HLEN);
		atomic64_inc(&idm->up_fallback);
		return NF_ACCEPT;
	}
	if (skb->protocol != htons(ETH_P_IP) || skb_is_gso(skb) ||
	    skb->len > ETH_DATA_LEN ||
	    !pskb_may_pull(skb, sizeof(*iph) + sizeof(struct udphdr)))
		return NF_ACCEPT;
	iph = ip_hdr(skb);
	if (iph->version != 4 || iph->ihl != 5 || ip_is_fragment(iph) || iph->ttl <= 1 ||
	    (iph->protocol != IPPROTO_TCP && iph->protocol != IPPROTO_UDP))
		return NF_ACCEPT;
	/* routed by us: addressed to the bridge (pkt_type is OTHERHOST here) */
	br = rcu_dereference(idm->br);
	if (!br || !ether_addr_equal(eth_hdr(skb)->h_dest, br->dev_addr))
		return NF_ACCEPT;
	if (iph->protocol == IPPROTO_TCP) {
		const struct tcphdr *th;

		if (!pskb_may_pull(skb, sizeof(*iph) + sizeof(*th)))
			return NF_ACCEPT;
		iph = ip_hdr(skb);
		th = (const struct tcphdr *)(iph + 1);
		if (tcp_flag_word(th) & (TCP_FLAG_SYN | TCP_FLAG_FIN | TCP_FLAG_RST))
			return NF_ACCEPT;
		if (ntohs(iph->tot_len) != sizeof(*iph) + th->doff * 4)
			return NF_ACCEPT;
	} else {
		const struct udphdr *uh = (const struct udphdr *)(iph + 1);
		unsigned int len = ntohs(uh->len);

		if (len < sizeof(*uh) || sizeof(*iph) + len != ntohs(iph->tot_len) ||
		    sizeof(*iph) + len > skb->len)
			return NF_ACCEPT;
		/* Short UDP frames were not always pulled by the old TCP-sized gate. */
		if (len < sizeof(struct tcphdr) &&
		    (ip_fast_csum(iph, iph->ihl) ||
		     (uh->check && !skb_csum_unnecessary(skb) &&
		      csum_tcpudp_magic(iph->saddr, iph->daddr, len, IPPROTO_UDP,
				       skb_checksum(skb, sizeof(*iph), len, 0)))))
			return NF_ACCEPT;
	}
	ports = (const __be16 *)(iph + 1);
	if (!zx_ppe_up_lookup(adapter, iph->protocol, iph->saddr, iph->daddr,
			      ports[0], ports[1]))
		return NF_ACCEPT;
	__skb_push(skb, skb->data - skb_mac_header(skb));
	if (zx_idm_xmit(idm, skb))
		idm->tx_err++;
	else
		idm->up_diverted++;
	return NF_STOLEN;
}

static void zx_idm_hook_dev(struct zx_idm *idm, struct net_device *dev, bool on)
{
	int i;

	if (!IS_ENABLED(CONFIG_NETFILTER_INGRESS) || !dev->ieee80211_ptr ||
	    !net_eq(dev_net(dev), &init_net))
		return;
	for (i = 0; i < ZX_IDM_MAX_HOOKS; i++) {
		struct nf_hook_ops *ops = &idm->hooks[i];

		if (on && !ops->dev) {
			*ops = (struct nf_hook_ops){
				.hook = zx_idm_up_hook, .priv = idm,
				.pf = NFPROTO_NETDEV, .hooknum = NF_NETDEV_INGRESS,
				.priority = -10, .dev = dev,
			};
			if (nf_register_net_hook(&init_net, ops))
				ops->dev = NULL;
			return;
		}
		if (!on && ops->dev == dev) {
			nf_unregister_net_hook(&init_net, ops);
			ops->dev = NULL;
			return;
		}
	}
}

static int zx_idm_netdev_event(struct notifier_block *nb, unsigned long event, void *ptr)
{
	struct zx_idm *idm = container_of(nb, struct zx_idm, nb);
	struct net_device *dev = netdev_notifier_info_to_dev(ptr);
	struct zx_eth_adapter *adapter = idm->adapter;

	switch (event) {
	case NETDEV_REGISTER:
		zx_idm_hook_dev(idm, dev, true);
		break;
	case NETDEV_UNREGISTER:
		zx_idm_hook_dev(idm, dev, false);
		mutex_lock(&adapter->ppe_lock);
		if (rcu_access_pointer(idm->br) == dev) {
			RCU_INIT_POINTER(idm->br, NULL);
			synchronize_net();
			dev_put(dev);
		}
		mutex_unlock(&adapter->ppe_lock);
		break;
	}
	return NOTIFY_DONE;
}

/* ---- called by the PPE (ppe_lock held) ------------------------------- */

/*
 * IDM frames go to one bridge: the first one a flow of a station uses
 * (either half - nf_flow_table offers the station's own direction first).
 */
static bool zx_idm_bridge(struct zx_eth_adapter *adapter, struct net_device *dev)
{
	struct zx_idm *idm = adapter->idm;
	struct net_device *br;

	if (!dev || !netif_is_bridge_master(dev))
		return false;
	br = rcu_dereference_protected(idm->br, lockdep_is_held(&adapter->ppe_lock));
	if (br)
		return br == dev;
	dev_hold(dev);
	rcu_assign_pointer(idm->br, dev);
	dev_info(adapter->dev, "IDM: flows of Wi-Fi stations on %s offloaded\n", dev->name);
	return true;
}

/* the egress bridge port for a flow that leaves through @dev, or < 0 */
int zx_idm_flow_port(struct zx_eth_adapter *adapter, struct net_device *dev)
{
	if (!zx_idm_ready(adapter) || !READ_ONCE(zx_idm_down) ||
	    !zx_idm_bridge(adapter, dev))
		return -EOPNOTSUPP;
	return ZX_IDM_BRPORT;
}

/* whether the upstream half of a flow that came in on @dev can be offloaded */
bool zx_idm_up_ok(struct zx_eth_adapter *adapter, struct net_device *dev)
{
	return zx_idm_ready(adapter) && READ_ONCE(zx_idm_up) && zx_idm_bridge(adapter, dev);
}

/* ---- NAPI, interrupt, timer ----------------------------------------- */

static int zx_idm_poll(struct napi_struct *napi, int budget)
{
	struct zx_idm *idm = container_of(napi, struct zx_idm, napi);
	unsigned long timeout = 0;
	int done;

	zx_idm_tx_reclaim(idm);
	done = zx_idm_rx(idm, budget);
	idm->polls++;
	if (!done)
		idm->empty_polls++;
	if (done >= budget) {
		if (budget)
			idm->budget_polls++;
		return done;
	}

	if (READ_ONCE(idm->use_irq) && !READ_ONCE(idm->stopped))
		timeout = READ_ONCE(zx_idm_coalesce_us) * NSEC_PER_USEC;
	/* NAPI's timer repolls once after a batch while RX interrupts stay
	 * masked. An empty poll rearms the IRQ. No packets enter GRO here.
	 */
	if (unlikely(READ_ONCE(napi->gro_flush_timeout) != timeout)) {
		WRITE_ONCE(napi->gro_flush_timeout, timeout);
		WRITE_ONCE(napi->defer_hard_irqs, timeout ? 1 : 0);
	}
	if (napi_complete_done(napi, done) && READ_ONCE(idm->use_irq) &&
	    !READ_ONCE(idm->stopped))
		zx_idm_wr(idm, ZX_IDM_IRQ_MASK,
			  zx_idm_rr(idm, ZX_IDM_IRQ_MASK) & ~ZX_IDM_IRQ_RX);
	return done;
}

static irqreturn_t zx_idm_isr(int irq, void *data)
{
	struct zx_idm *idm = data;

	idm->irqs++;
	zx_idm_wr(idm, ZX_IDM_IRQ_MASK, zx_idm_rr(idm, ZX_IDM_IRQ_MASK) | ZX_IDM_IRQ_RX);
	napi_schedule(&idm->napi);
	return IRQ_HANDLED;
}

static enum hrtimer_restart zx_idm_timer(struct hrtimer *t)
{
	struct zx_idm *idm = container_of(t, struct zx_idm, timer);

	if (idm->use_irq) {
		/* more than one interrupt per microsecond: stuck, poll instead */
		if (idm->irqs - idm->irqs_last > ZX_IDM_BACKSTOP_US) {
			idm->storms++;
			WRITE_ONCE(idm->use_irq, false);
			zx_idm_wr(idm, ZX_IDM_IRQ_MASK, ZX_IDM_IRQ_ALL);
			disable_irq_nosync(idm->irq);
			dev_warn(idm->adapter->dev, "IDM: interrupt storm, polling\n");
		}
		idm->irqs_last = idm->irqs;
	}
	if ((zx_idm_rr(idm, ZX_IDM_RX_STATE) & 0xffff) || idm->tx_inflight)
		napi_schedule(&idm->napi);
	hrtimer_forward_now(t, us_to_ktime(idm->use_irq ? ZX_IDM_BACKSTOP_US :
							  ZX_IDM_POLL_US));
	return HRTIMER_RESTART;
}

static int zx_idm_show(struct seq_file *s, void *data)
{
	struct zx_eth_adapter *adapter = dev_get_drvdata(s->private);
	struct zx_idm *idm = adapter->idm;
	struct net_device *br;
	unsigned long flags;
	u64 up_fast, up_fast_bytes;

	seq_printf(s, "ctrl=%08x depths=%08x irq_status=%08x irq_mask=%08x tx_done=%08x rx_state=%08x %s\n",
		   zx_idm_rr(idm, ZX_IDM_CTRL), zx_idm_rr(idm, ZX_IDM_DEPTHS),
		   zx_idm_rr(idm, ZX_IDM_IRQ_STATUS), zx_idm_rr(idm, ZX_IDM_IRQ_MASK),
		   zx_idm_rr(idm, ZX_IDM_TX_DONE), zx_idm_rr(idm, ZX_IDM_RX_STATE),
		   idm->use_irq ? "irq" : "polling");
	rcu_read_lock();
	br = rcu_dereference(idm->br);
	seq_printf(s, "bridge=%s flows=%u up_entries=%u\n", br ? br->name : "-",
		   adapter->ppe_idm_flows, READ_ONCE(adapter->ppe_up_count));
	rcu_read_unlock();
	seq_printf(s, "rx=%llu rx_bytes=%llu rx_bad_len=%llu rx_nomem=%llu rx_nobr=%llu\n",
		   idm->rx, idm->rx_bytes, idm->rx_bad_len, idm->rx_nomem, idm->rx_nobr);
	seq_printf(s, "rx_pool_available=%u rx_pool_enabled=%u rx_pool_packets=%u rx_pool_fallback=%u\n",
		   !!idm->rx_pool, !!idm->rx_pool && READ_ONCE(zx_idm_rx_page_pool),
		   READ_ONCE(idm->rx_pool_packets), READ_ONCE(idm->rx_pool_fallback));
	seq_printf(s, "tx=%llu tx_done=%llu tx_full=%llu tx_err=%llu inflight=%u up_diverted=%llu\n",
		   idm->tx, idm->tx_done, idm->tx_full, idm->tx_err, idm->tx_inflight,
		   idm->up_diverted);
	spin_lock_irqsave(&idm->tx_lock, flags);
	up_fast = idm->up_fast;
	up_fast_bytes = idm->up_fast_bytes;
	spin_unlock_irqrestore(&idm->tx_lock, flags);
	seq_printf(s, "up_data=%u up_gro_bypass=%lld up_fast=%llu up_fast_bytes=%llu up_fallback=%lld\n",
		   READ_ONCE(zx_idm_up_data), atomic64_read(&idm->up_gro_bypass),
		   up_fast, up_fast_bytes, atomic64_read(&idm->up_fallback));
#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
	seq_printf(s, "e2631_tcp_nogro=%u tcp_nogro=%lld\n",
		   idm->e2631 && READ_ONCE(zx_e2631_tcp_nogro), atomic64_read(&idm->tcp_nogro));
#endif
	seq_printf(s, "irqs=%llu (linux irq %d) storms=%llu napi_thread=%s cpu %d\n",
		   idm->irqs, idm->irq, idm->storms,
		   idm->napi.thread ? idm->napi.thread->comm : "-",
		   idm->napi.thread ? task_cpu(idm->napi.thread) : -1);
	seq_printf(s, "coalesce_us=%lu polls=%u empty_polls=%u budget_polls=%u\n",
		   READ_ONCE(idm->napi.gro_flush_timeout) / NSEC_PER_USEC,
		   READ_ONCE(idm->polls), READ_ONCE(idm->empty_polls),
		   READ_ONCE(idm->budget_polls));
	return 0;
}

void zx_idm_debugfs_init(struct zx_eth_adapter *adapter, struct dentry *dir)
{
	if (adapter->idm)
		debugfs_create_devm_seqfile(adapter->dev, "idm", dir, zx_idm_show);
}

/* ---- setup ---------------------------------------------------------- */

static int zx_idm_hw_init(struct zx_idm *idm)
{
	unsigned int i;
	u32 v;

	/* a previous init left its state behind (see the top of the file) */
	if ((zx_idm_rr(idm, ZX_IDM_RX_STATE) >> 16) || zx_idm_rr(idm, ZX_IDM_RX_RING))
		return -EBUSY;

	idm->rxr = dma_alloc_coherent(idm->dev, (ZX_IDM_RX_N + ZX_IDM_TX_N) * 8,
				      &idm->rxr_dma, GFP_KERNEL);
	if (!idm->rxr)
		return -ENOMEM;
	idm->txr = idm->rxr + ZX_IDM_RX_N * 2;
	idm->txr_dma = idm->rxr_dma + ZX_IDM_RX_N * 8;
	for (i = 0; i < ZX_IDM_RX_N; i++)
		if (zx_idm_rx_buf(idm, i, GFP_KERNEL))
			goto err_bufs;

	/* the stock pon_npp_idm_init() order */
	zx_idm_wr(idm, ZX_IDM_IRQ_MASK, ZX_IDM_IRQ_ALL);
	zx_idm_wr(idm, 0x18, 64);
	zx_idm_wr(idm, 0x1c, 5000);
	zx_idm_wr(idm, 0x10, 64);
	zx_idm_wr(idm, ZX_IDM_CTRL, zx_idm_rr(idm, ZX_IDM_CTRL) | 0xf0000);
	v = (zx_idm_rr(idm, ZX_IDM_CTRL) & ~0x0ff00000) | 0x02000000;
	zx_idm_wr(idm, ZX_IDM_CTRL, v);
	zx_idm_wr(idm, 0xc0, 0);
	zx_idm_wr(idm, ZX_IDM_RX_RING, idm->rxr_dma);
	zx_idm_wr(idm, ZX_IDM_TX_RING, idm->txr_dma);
	dsb(st);
	for (i = 0; i < ZX_IDM_RX_N; i++)
		zx_idm_wr(idm, ZX_IDM_RX, 1 << 16);
	zx_idm_wr(idm, ZX_IDM_DEPTHS, ZX_IDM_TX_N << 16 | ZX_IDM_RX_N);
	return 0;

err_bufs:
	while (i--) {
		bool pooled = test_bit(i, idm->rx_pooled);

		if (!pooled)
			dma_unmap_single(idm->dev, idm->rxbuf_dma[i], ZX_IDM_RX_MAX,
					 DMA_FROM_DEVICE);
		zx_idm_rx_release(idm, idm->rxbuf[i], pooled);
	}
	dma_free_coherent(idm->dev, (ZX_IDM_RX_N + ZX_IDM_TX_N) * 8, idm->rxr, idm->rxr_dma);
	return -ENOMEM;
}

/*
 * Optional: without an "idm" child node, or if anything fails, the driver
 * runs without it and flows to Wi-Fi stations stay on the CPU.
 */
int zx_idm_init(struct zx_eth_adapter *adapter)
{
	struct device *dev = adapter->dev;
	struct page_pool_params pool_params = {
		.flags = PP_FLAG_DMA_MAP | PP_FLAG_DMA_SYNC_DEV,
		.pool_size = ZX_IDM_RX_N / 2,
		.nid = NUMA_NO_NODE,
		.dma_dir = DMA_FROM_DEVICE,
		.max_len = PAGE_SIZE,
	};
	struct platform_device *pdev;
	struct zx_idm *idm;
	int ret;

	struct device_node *np __free(device_node) = of_get_child_by_name(dev->of_node, "idm");
	if (!np || !of_device_is_available(np))
		return 0;
	if (!of_dma_is_coherent(np)) {
		dev_warn(dev, "IDM: the node is not dma-coherent (no ACP window), not used\n");
		return 0;
	}

	idm = devm_kzalloc(dev, sizeof(*idm), GFP_KERNEL);
	if (!idm)
		return -ENOMEM;
	idm->adapter = adapter;
	idm->regs = adapter->base + ZX_IDM_REGS;
	spin_lock_init(&idm->tx_lock);

	/* a device of its own: its DMA is coherent, the gmac's is not */
	pdev = of_platform_device_create(np, NULL, dev);
	if (!pdev)
		return -ENOMEM;
	idm->dev = &pdev->dev;
	ret = of_dma_configure(idm->dev, np, true);
	if (!ret)
		ret = dma_set_mask_and_coherent(idm->dev, DMA_BIT_MASK(32));
	if (!ret && of_property_present(np, "memory-region"))
		ret = devm_of_reserved_mem_device_init(idm->dev);
	if (ret) {
		dev_err_probe(dev, ret, "failed to configure IDM DMA\n");
		goto err_pdev;
	}

	idm->napi_dev = alloc_netdev_dummy(0);
	if (!idm->napi_dev) {
		ret = -ENOMEM;
		goto err_pdev;
	}
	netif_napi_add(idm->napi_dev, &idm->napi, zx_idm_poll);
	pool_params.dev = idm->dev;
	pool_params.napi = &idm->napi;
	idm->rx_pool = page_pool_create(&pool_params);
	if (IS_ERR(idm->rx_pool)) {
		dev_warn(dev, "IDM: no RX page pool (%ld)\n", PTR_ERR(idm->rx_pool));
		idm->rx_pool = NULL;
	}
	ret = zx_idm_hw_init(idm);
	if (ret) {
		dev_warn(dev, "IDM: engine init failed (%d), not used\n", ret);
		if (idm->rx_pool)
			page_pool_destroy(idm->rx_pool);
		netif_napi_del(&idm->napi);
		free_netdev(idm->napi_dev);
		goto err_pdev;
	}
	napi_enable(&idm->napi);
	if (zx_idm_napi_cpu >= 0 && zx_idm_napi_cpu < nr_cpu_ids &&
	    !dev_set_threaded(idm->napi_dev, NETDEV_NAPI_THREADED_ENABLED) &&
	    idm->napi.thread)
		set_cpus_allowed_ptr(idm->napi.thread, cpumask_of(zx_idm_napi_cpu));

	idm->irq = irq_of_parse_and_map(np, 0);
	if (idm->irq > 0 && !request_irq(idm->irq, zx_idm_isr, 0, "zx-idm", idm)) {
		idm->use_irq = true;
		if (zx_idm_napi_cpu >= 0 && zx_idm_napi_cpu < nr_cpu_ids)
			irq_set_affinity(idm->irq, cpumask_of(zx_idm_napi_cpu));
		zx_idm_wr(idm, ZX_IDM_IRQ_MASK,
			  zx_idm_rr(idm, ZX_IDM_IRQ_MASK) & ~ZX_IDM_IRQ_RX);
	} else {
		dev_warn(dev, "IDM: no interrupt, polling\n");
	}
	hrtimer_setup(&idm->timer, zx_idm_timer, CLOCK_MONOTONIC, HRTIMER_MODE_REL);
	hrtimer_start(&idm->timer, us_to_ktime(idm->use_irq ? ZX_IDM_BACKSTOP_US :
							      ZX_IDM_POLL_US),
		      HRTIMER_MODE_REL);

	/* replays NETDEV_REGISTER for the netdevs that exist already */
	idm->nb.notifier_call = zx_idm_netdev_event;
	ret = register_netdevice_notifier(&idm->nb);
	if (ret)
		dev_warn(dev, "IDM: no netdev notifier, upstream stays on the CPU\n");

	adapter->idm = idm;
#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
	idm->e2631 = of_machine_is_compatible("zte,zxhn-e2631");
	if (!ret || idm->e2631)
		rcu_assign_pointer(zx_idm_fast, idm);
#endif
	dev_info(dev, "IDM: up, %s, ring %pad\n", idm->use_irq ? "interrupt" : "polling",
		 &idm->rxr_dma);
	return 0;

err_pdev:
	of_platform_device_destroy(&pdev->dev, NULL);
	return ret;
}

/* reboot: nothing is steered to the IDM any more once the PPE is reset */
void zx_idm_stop(struct zx_eth_adapter *adapter)
{
	struct zx_idm *idm = adapter->idm;

	if (!idm)
		return;
	WRITE_ONCE(idm->stopped, true);
#if IS_BUILTIN(CONFIG_ZX279128S_ETH)
	if (rcu_access_pointer(zx_idm_fast) == idm) {
		RCU_INIT_POINTER(zx_idm_fast, NULL);
		synchronize_net();
	}
#endif
	hrtimer_cancel(&idm->timer);
	zx_idm_wr(idm, ZX_IDM_IRQ_MASK, ZX_IDM_IRQ_ALL);
	if (idm->use_irq)
		disable_irq(idm->irq);
	napi_disable(&idm->napi);
}
