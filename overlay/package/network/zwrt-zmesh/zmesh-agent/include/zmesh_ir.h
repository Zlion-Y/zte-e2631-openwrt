/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zmesh_ir.h — Canonical Intermediate Representation (zmesh-ir)
 * Shared contract between zmeshd, zmeshd-ir translator modules, and zmesh-agent.
 */
#ifndef ZMESH_IR_H
#define ZMESH_IR_H

#include "zmesh_common.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Unified AKM bitmask shared across zmeshd, WSC M2, ZMesh-Ext v1, and backends */
#define ZMESH_AKM_PSK2          0x01U  /* WPA2-PSK (CCMP) */
#define ZMESH_AKM_SAE           0x02U  /* WPA3-SAE */
#define ZMESH_AKM_PSK2_SAE      0x03U  /* WPA2-PSK + WPA3-SAE Mixed (sae-mixed) */
#define ZMESH_AKM_OPEN          0x04U  /* Open / None */
#define ZMESH_AKM_OWE           0x08U  /* Opportunistic Wireless Encryption */

/* Physical radio operable subband capability flags (FG-QWRT-006 tri-band safety) */
#define ZMESH_SUBBAND_2G        0x01U  /* 2.4 GHz ch 1..14 */
#define ZMESH_SUBBAND_5GL       0x02U  /* 5 GHz Low UNII-1/2A ch 36..64 */
#define ZMESH_SUBBAND_5GH       0x04U  /* 5 GHz High UNII-2C/3 ch 100..177 */
#define ZMESH_SUBBAND_6G        0x08U  /* 6 GHz UNII-5..8 ch 1..233 */

#define ZMESH_MAX_AGENT_STAS    64U	/* as many as zmeshd keeps per node */

typedef enum {
	ZMESH_ROLE_CONTROLLER   = 0,
	ZMESH_ROLE_AGENT        = 1,
	ZMESH_ROLE_AUTO         = 2
} zmesh_role_t;

typedef enum {
	ZMESH_LINK_WIRED        = 0,
	ZMESH_LINK_WIFI_4ADDR   = 1,
	ZMESH_LINK_WIFI_MTK_IE  = 2,
	ZMESH_LINK_L2TUN        = 3,
	ZMESH_LINK_80211S       = 4
} zmesh_backhaul_tier_t;

typedef enum {
	ZMESH_DIALECT_NONE      = 0,
	ZMESH_DIALECT_NL80211,
	ZMESH_DIALECT_MTWIFI_JEDI,
	ZMESH_DIALECT_MTWIFI_LOGAN,
	ZMESH_DIALECT_QCAWIFI_CFG80211,
	ZMESH_DIALECT_QCAWIFI_WEXT,
	ZMESH_DIALECT_BRCM_WL,
	ZMESH_DIALECT_RTK_8192CD
} zmesh_dialect_t;

typedef enum {
	ZMESH_IR_EV_NONE        = 0,
	ZMESH_IR_EV_NODE_SEEN,
	ZMESH_IR_EV_TOPO_UPDATE,
	ZMESH_IR_EV_AP_AUTOCFG,
	ZMESH_IR_EV_STA_ROAM,
	ZMESH_IR_EV_OEM_TELEMETRY
} zmesh_ir_event_kind_t;

#define ZMESH_MAX_PORTS          12U
#define ZMESH_MAX_NR_ENTRIES     12U
#define ZMESH_MAX_BTM_CANDS      3U

#define ZMESH_STEER_F_SOFT       (1U << 0)
#define ZMESH_STEER_F_HARD       (1U << 1)

struct zmesh_nr_entry_ir {
	uint8_t  bssid[6];
	char     ssid[33];
	uint8_t  op_class;
	uint8_t  channel;
	uint8_t  band;
	uint16_t bw_mhz;
	char     nr_hex26[28];
	char     btm_hex32[34];
};

struct zmesh_port_ir {
	uint8_t  slot;           /* 1-based physical port slot */
	char     ifname[16];     /* e.g. "fttr0", "lan1" */
	char     label[16];      /* e.g. "FTTR0", "LAN1" */
	char     role[12];       /* "wan", "lan", "uplink" */
	bool     up;
	bool     is_uplink;
	uint32_t speed_mbps;
	uint32_t max_speed_mbps;
	char     duplex[8];      /* "full", "half", "" */
};

/* Which live values of a radio were measured (zmesh_radio_ir.valid) */
#define ZMESH_RV_CHANNEL         (1U << 0)
#define ZMESH_RV_BW              (1U << 1)	/* bw_mhz and gen */
#define ZMESH_RV_TXPOWER         (1U << 2)
#define ZMESH_RV_UTIL            (1U << 3)
#define ZMESH_RV_STA             (1U << 4)
#define ZMESH_RV_STATE           (1U << 5)	/* up, disabled and starting */

#define ZMESH_RCFG_OK            0U
#define ZMESH_RCFG_ERR_CHANNEL   1U	/* channel not possible on this radio */
#define ZMESH_RCFG_ERR_MODE      2U	/* mode or width not possible on it */
#define ZMESH_RCFG_ERR_BACKHAUL  3U	/* the radio carries the wireless backhaul */
#define ZMESH_RCFG_ERR_WRITE     4U	/* the configuration could not be written */
#define ZMESH_RCFG_ERR_NORADIO   5U	/* no such radio */
#define ZMESH_RCFG_WAIT          6U	/* not applied yet: what the radio can do is not known */

/* PHY generation as in "HT20", "VHT80", "HE160", "EHT320" */
#define ZMESH_GEN_HT             0U
#define ZMESH_GEN_VHT            1U
#define ZMESH_GEN_HE             2U
#define ZMESH_GEN_EHT            3U
#define ZMESH_GEN_NONE           0xFFU
/* w: 0 = 20, 1 = 40, 2 = 80, 3 = 160, 4 = 320 MHz */
#define ZMESH_MODE_BIT(gen, w)   (1UL << ((gen) * 5U + (w)))

/* Bit of a channel in zmesh_radio_ir.chans, -1 when there is none */
static inline int zmesh_chan_bit(uint8_t band, uint8_t ch)
{
	if (band == 0U)
		return (ch >= 1U && ch <= 14U) ? (int)ch - 1 : -1;
	if (band == 1U) {
		if (ch >= 36U && ch <= 64U && (ch - 36U) % 4U == 0U)
			return (int)(ch - 36U) / 4;
		if (ch >= 100U && ch <= 144U && (ch - 100U) % 4U == 0U)
			return 8 + (int)(ch - 100U) / 4;
		if (ch >= 149U && ch <= 177U && (ch - 149U) % 4U == 0U)
			return 20 + (int)(ch - 149U) / 4;
		return -1;
	}
	return (ch >= 1U && ch <= 233U && (ch - 1U) % 4U == 0U) ? (int)(ch - 1U) / 4 : -1;
}

/* A further AP on the same radio (the main one is in zmesh_radio_ir) */
struct zmesh_bss_ir {
	uint8_t bssid[6];
	char    ifname[16];
	char    ssid[33];
};

#define ZMESH_MAX_EXTRA_BSS      3U

struct zmesh_radio_ir {
	uint8_t         ruid[6];
	uint8_t         bssid[6];
	uint8_t         band;          /* 0=2.4G, 1=5G, 2=6G */
	uint8_t         subband_mask;  /* ZMESH_SUBBAND_* */
	uint8_t         channel;
	uint16_t        bw_mhz;
	uint8_t         max_nss;
	int8_t          txpower_dbm;
	bool            aux_iot;
	zmesh_dialect_t dialect;
	char            phy_name[16];  /* e.g. wifi0 / phy0 */
	char            ifname[16];    /* primary AP VAP e.g. ath0 */
	char            ctrl_dir[64];  /* e.g. /var/run/hostapd-wifi0 */
	char            ssid[33];
	/*
	 * Live state. A backend that measures it sets ZMESH_RV_STATE in valid;
	 * then a value without its bit is unknown. valid 0: only the above.
	 */
	uint8_t         valid;         /* ZMESH_RV_* */
	uint8_t         subband;       /* 0 = first radio of the band, 1 = second 5G */
	bool            up;
	bool            disabled;
	bool            starting;      /* coming up or in a CAC */
	uint8_t         gen;           /* ZMESH_GEN_* */
	uint8_t         util;          /* channel load, 0..255 */
	uint16_t        sta_count;
	int8_t          max_txpower;   /* dBm, 0 = unknown */
	uint32_t        modes;         /* ZMESH_MODE_BIT(), 0 = unknown */
	uint64_t        chans;         /* zmesh_chan_bit(), 0 = unknown */
	uint8_t         cfg_channel;   /* 0 = auto */
	uint8_t         cfg_gen;       /* ZMESH_GEN_NONE: none or legacy */
	uint16_t        cfg_width;
	int8_t          cfg_txpower;   /* dBm, 0 = driver default */
	uint8_t         cfg_err;       /* ZMESH_RCFG_* */
	uint8_t         extra_count;
	struct zmesh_bss_ir extra[ZMESH_MAX_EXTRA_BSS];
};

struct zmesh_sta_metric_ir {
	uint8_t  mac[6];
	uint8_t  bssid[6];
	char     ifname[16];
	uint8_t  band;
	int8_t   rssi_dbm;
	uint8_t  rcpi;        /* IEEE 802.11k 0..220 */
	uint16_t tx_mbps;
	uint16_t rx_mbps;
	uint32_t online_sec;
};

struct zmesh_node_ir {
	uint8_t               al_mac[6];
	char                  name[48];
	char                  vendor[32];
	char                  model[48];
	char                  proto_id[32];
	char                  profile_id[48];
	char                  mgmt_ip[46];
	zmesh_role_t          role;
	zmesh_backhaul_tier_t backhaul;
	bool                  ssh_managed;
	bool                  online;
	uint64_t              last_seen_ms;
	uint8_t               radio_count;
	struct zmesh_radio_ir radios[ZMESH_MAX_RADIOS];
};

/* Fields present in struct zmesh_radio_cfg_ir */
#define ZMESH_SET_CHANNEL       (1U << 0)
#define ZMESH_SET_HTMODE        (1U << 1)
#define ZMESH_SET_TXPOWER       (1U << 2)
#define ZMESH_SET_POWER_LEVEL   (1U << 3)
#define ZMESH_SET_DISABLED      (1U << 4)

#define ZMESH_MAX_RADIO_CFG     4U

/* Radio settings of the controller for one radio. Not in set: not managed */
struct zmesh_radio_cfg_ir {
	uint8_t  band;                /* 0=2.4G, 1=5G, 2=6G */
	uint8_t  subband;             /* 1 = second 5G */
	uint8_t  set;                 /* ZMESH_SET_* */
	uint8_t  channel;             /* 0 = auto */
	uint8_t  gen;                 /* ZMESH_GEN_* */
	uint16_t width;               /* MHz */
	int8_t   txpower_dbm;
	uint8_t  power_level;         /* 1 high, 2 middle, 3 low */
	bool     disabled;
};

/* zmesh_intent_ir.band_mask: the radio settings only, no network */
#define ZMESH_BAND_NONE         0x80U

/* Settings of all radios as the M2 has them; not present: touch nothing */
struct zmesh_radio_cfg_set {
	bool     present;
	uint8_t  policy;              /* ZMESH_ROAM_* */
	uint16_t mdid;
	uint8_t  count;
	struct zmesh_radio_cfg_ir r[ZMESH_MAX_RADIO_CFG];
};

#define ZMESH_ROAM_11K          0x01U
#define ZMESH_ROAM_11V          0x02U
#define ZMESH_ROAM_11R          0x04U
#define ZMESH_ROAM_VALID        0x80U

/*
 * MAC list in an M2 (ZMESH_EXT_CAP_ACL), at most as many as the page takes.
 * Not present: keep what is there. An empty one: no list any more.
 */
#define ZMESH_WSC_MAX_ACL      32U
#define ZMESH_WSC_ACL_OFF      0U
#define ZMESH_WSC_ACL_ALLOW    1U
#define ZMESH_WSC_ACL_DENY     2U

struct zmesh_wsc_acl {
	bool    present;
	uint8_t policy;
	uint8_t count;
	uint8_t macs[ZMESH_WSC_MAX_ACL][6];
};

struct zmesh_intent_ir {
	uint32_t tx_id;
	char     ssid[33];
	char     passphrase[65];
	uint8_t  akm_mask;
	uint8_t  channel_2g;
	uint8_t  channel_5g;
	bool     band_steering;
	bool     roam_11k;
	bool     roam_11v;
	bool     roam_11r;
	uint16_t mdid;
	uint8_t  band_mask;   /* 0=all bands, bit0=2.4G, bit1=5G, bit2=6G */
	struct zmesh_radio_cfg_set radio_cfg; /* from the M2 */
	struct zmesh_wsc_acl acl; /* the same */
};

struct zmesh_roam_req_ir {
	uint8_t  sta_mac[6];
	uint8_t  src_bssid[6];
	uint8_t  dst_bssid[6];
	uint8_t  dst_channel;
	uint8_t  dst_op_class;
	uint16_t disassoc_timer;
	uint8_t  steer_flags;
	uint8_t  cand_count;
	char     cand_nr_hex[ZMESH_MAX_BTM_CANDS][34];
	char     ifname[16];
};

struct zmesh_ir_event {
	zmesh_ir_event_kind_t kind;
	char                  source_proto[32];
	uint8_t               src_mac[6];
	struct zmesh_node_ir  node;
	struct zmesh_roam_req_ir roam;
	char                  summary[96];
};

const char *zmesh_dialect_name(zmesh_dialect_t d);
zmesh_dialect_t zmesh_dialect_from_name(const char *name);
const char *zmesh_role_name(zmesh_role_t r);

#ifdef __cplusplus
}
#endif

#endif /* ZMESH_IR_H */
