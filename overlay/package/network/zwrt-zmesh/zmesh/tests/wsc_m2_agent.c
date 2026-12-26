/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * wsc_m2_agent.c - zmesh-agent's side of test_wsc_m2_max. Built with the
 * headers and sources of zmesh-agent into a library that shows only the two
 * functions of wsc_m2_agent.h.
 */
#include <string.h>

#include "zmesh_1905.h"
#include "wsc_m2_agent.h"

#define SHOWN __attribute__((visibility("default")))

static struct zmesh_wsc_session g_sess;

SHOWN int agent_m1(const uint8_t mac[6], uint8_t *buf, size_t cap, size_t *len)
{
	return zmesh_wsc_build_m1_cmdu(&g_sess, mac, mac, NULL, 1U, NULL, buf, cap, len) ==
	       ZMESH_OK ? 0 : -1;
}

SHOWN int agent_parse_m2(const uint8_t *cmdu, size_t len, unsigned int nth, struct agent_m2 *out)
{
	static struct zmesh_wsc_session s;
	struct zmesh_tlv_index tlvs;
	struct zmesh_intent_ir in;
	struct zmesh_cmdu_hdr hdr;
	size_t i;

	if (zmesh_cmdu_parse(cmdu, len, &hdr, &tlvs) != ZMESH_OK)
		return -1;
	for (i = 0U; i < tlvs.count; ++i)
		if (tlvs.items[i].type == ZMESH_TLV_WSC && nth-- == 0U)
			break;
	if (i == tlvs.count)
		return -2;
	s = g_sess;
	if (zmesh_wsc_parse_m2_tlv(&s, tlvs.items[i].val, tlvs.items[i].len, &in) != ZMESH_OK)
		return -3;

	memset(out, 0, sizeof(*out));
	memcpy(out->ssid, in.ssid, sizeof(out->ssid));
	memcpy(out->key, in.passphrase, sizeof(out->key));
	out->rf_bands = in.band_mask;

	out->bh_present = s.bh.present;
	out->bh_mode    = s.bh.mode;
	out->bh_channel = s.bh.channel;
	memcpy(out->bh_id, s.bh.mesh_id, sizeof(out->bh_id));
	memcpy(out->bh_key, s.bh.key, sizeof(out->bh_key));

	out->rcfg_present = s.rcfg.present;
	out->policy = s.rcfg.policy;
	out->mdid   = s.rcfg.mdid;
	out->radios = s.rcfg.count;
	for (i = 0U; i < s.rcfg.count; ++i) {
		const struct zmesh_radio_cfg_ir *c = &s.rcfg.r[i];

		out->r[i].band     = c->band;
		out->r[i].subband  = c->subband;
		out->r[i].set      = c->set;
		out->r[i].channel  = c->channel;
		out->r[i].gen      = c->gen;
		out->r[i].width    = c->width;
		out->r[i].txpower  = c->txpower_dbm;
		out->r[i].level    = c->power_level;
		out->r[i].disabled = c->disabled;
	}

	out->acl_present = s.acl.present;
	out->acl_policy  = s.acl.policy;
	out->acl_count   = s.acl.count;
	memcpy(out->acl, s.acl.macs, sizeof(out->acl));
	return 0;
}
