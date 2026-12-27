/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_wsc_m2_max.c - the largest M2: names and keys of full length, backhaul,
 * four radios and 32 MAC addresses. Built by us, read by zmesh-agent's parser,
 * and the sizes at which it stops to fit, to the byte.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "zmesh_1905.h"
#include "wsc_m2_agent.h"

#define ID32  "12345678901234567890123456789012"
#define KEY63 "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijk"
#define KEY64 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

/*
 * Settings 136 + 106 + 57 + 203, KeyWrapAuth 12: 514 bytes, 528 with the
 * padding, 544 with the IV. The rest of the M2 is 412 bytes.
 */
#define MAX_M2   (412U + 544U)
/* CMDU header, radio id TLV, WSC TLV, end TLV */
#define MAX_CMDU (8U + 9U + 3U + MAX_M2 + 3U)

static const uint8_t g_mac[6] = { 0x02, 0, 0, 0, 0, 1 };
static struct zmesh_wsc_session g_sess;
static struct zmesh_intent_ir g_in[2];
static uint8_t g_buf[4096];

/* An M2 takes the extensions with it: set them before each */
static void fill_ext(void)
{
	static const char *const mode[4] = { "EHT40", "EHT160", "HE80", "EHT320" };
	struct zmesh_wsc_backhaul *bh = &g_sess.bh;
	struct zmesh_wsc_radio_cfg *rc = &g_sess.rcfg;
	struct zmesh_wsc_acl *acl = &g_sess.acl;
	uint8_t i;

	memset(bh, 0, sizeof(*bh));
	bh->present = true;
	bh->mode    = ZMESH_BH_MODE_WIRELESS;
	bh->channel = 161U;
	(void)snprintf(bh->mesh_id, sizeof(bh->mesh_id), "%s", ID32);
	(void)snprintf(bh->key, sizeof(bh->key), "%s", KEY63);

	memset(rc, 0, sizeof(*rc));
	rc->present = true;
	rc->policy  = ZMESH_WSC_POLICY_VALID | ZMESH_WSC_POLICY_11K | ZMESH_WSC_POLICY_11R;
	rc->mdid    = 0xABCDU;
	rc->count   = ZMESH_MAX_RADIO_CFG;
	for (i = 0U; i < rc->count; ++i) {
		rc->r[i].band        = i < 2U ? i : (uint8_t)(i - 1U);
		rc->r[i].subband     = i == 2U;
		rc->r[i].set         = 0x1FU;
		rc->r[i].channel     = (uint8_t)(11U + i);
		rc->r[i].txpower_dbm = (int8_t)(20 + i);
		rc->r[i].power_level = (uint8_t)(1U + i % 3U);
		rc->r[i].disabled    = i == 3U;
		(void)snprintf(rc->r[i].htmode, sizeof(rc->r[i].htmode), "%s", mode[i]);
	}

	memset(acl, 0, sizeof(*acl));
	acl->present = true;
	acl->policy  = ZMESH_WSC_ACL_DENY;
	acl->count   = ZMESH_WSC_MAX_ACL;
	for (i = 0U; i < acl->count; ++i) {
		memset(acl->macs[i], 0x10, 6U);
		acl->macs[i][5] = i;
	}
}

static zmesh_err_t build(size_t n, size_t cap, size_t *len)
{
	static const uint8_t rf[2] = { 0x01U, 0x06U };

	fill_ext();
	*len = 0U;
	if (n == 1U)
		return zmesh_wsc_build_m2_cmdu(&g_sess, g_mac, g_in, 7U, NULL, g_buf, cap, len);
	return zmesh_wsc_build_m2_multi_cmdu(&g_sess, g_mac, g_in, rf, n, 7U, NULL, g_buf, cap,
					     len);
}

/* What fill_ext() set is what the agent has */
static void check_ext(const struct agent_m2 *m)
{
	uint8_t i, gen;
	uint16_t width;

	fill_ext();
	assert(m->bh_present && m->bh_mode == g_sess.bh.mode && m->bh_channel == 161U);
	assert(strcmp(m->bh_id, ID32) == 0 && strcmp(m->bh_key, KEY63) == 0);
	assert(m->rcfg_present && m->policy == g_sess.rcfg.policy && m->mdid == 0xABCDU);
	assert(m->radios == 4U);
	for (i = 0U; i < 4U; ++i) {
		const struct zmesh_radio_cfg_ir *r = &g_sess.rcfg.r[i];

		assert(zmesh_htmode_parse(r->htmode, &gen, &width));
		assert(m->r[i].band == r->band && m->r[i].subband == r->subband &&
		       m->r[i].set == r->set && m->r[i].channel == r->channel &&
		       m->r[i].gen == gen && m->r[i].width == width &&
		       m->r[i].txpower == r->txpower_dbm && m->r[i].level == r->power_level &&
		       m->r[i].disabled == r->disabled);
	}
	assert(m->acl_present && m->acl_policy == ZMESH_WSC_ACL_DENY && m->acl_count == 32U);
	assert(memcmp(m->acl, g_sess.acl.macs, sizeof(m->acl)) == 0);
}

int main(void)
{
	struct zmesh_tlv_index tlvs;
	struct zmesh_cmdu_hdr hdr;
	struct agent_m2 m;
	const struct zmesh_tlv_span *wsc;
	uint8_t m1[1500];
	size_t len = 0U;

	assert(agent_m1(g_mac, m1, sizeof(m1), &len) == 0);
	assert(zmesh_cmdu_parse(m1, len, &hdr, &tlvs) == ZMESH_OK);
	wsc = zmesh_tlv_find(&tlvs, ZMESH_TLV_WSC);
	assert(wsc && zmesh_wsc_parse_m1_tlv(wsc->val, wsc->len, &g_sess) == ZMESH_OK);

	/* Everything at its maximum in one M2 */
	(void)snprintf(g_in[0].ssid, sizeof(g_in[0].ssid), "%s", ID32);
	(void)snprintf(g_in[0].passphrase, sizeof(g_in[0].passphrase), "%s", KEY64);
	g_in[0].akm_mask = ZMESH_AKM_PSK2_SAE;
	assert(build(1U, sizeof(g_buf), &len) == ZMESH_OK);
	assert(len == MAX_CMDU);
	assert(zmesh_cmdu_parse(g_buf, len, &hdr, &tlvs) == ZMESH_OK);
	wsc = zmesh_tlv_find(&tlvs, ZMESH_TLV_WSC);
	assert(wsc && wsc->len == MAX_M2);
	assert(agent_parse_m2(g_buf, len, 0U, &m) == 0);
	assert(strcmp(m.ssid, ID32) == 0 && strcmp(m.key, KEY64) == 0);
	check_ext(&m);
	printf("[PASS] Largest M2 (%u bytes, CMDU %zu) through the agent's parser\n",
	       (unsigned int)MAX_M2, len);

	/* A buffer of exactly this size, and one byte less */
	assert(build(1U, MAX_CMDU, &len) == ZMESH_OK && len == MAX_CMDU);
	assert(agent_parse_m2(g_buf, len, 0U, &m) == 0);
	check_ext(&m);
	assert(build(1U, MAX_CMDU - 1U, &len) == ZMESH_ERR_NOSPC);
	printf("[PASS] It fits its own size, not one byte less\n");

	/*
	 * Two of them go into one frame of 1500 bytes: next to the largest first
	 * one there is room for 27 bytes of name and key, 28 begin the next
	 * cipher block and are too many. Never a longer frame.
	 */
	g_in[1] = g_in[0];
	assert(build(2U, sizeof(g_buf), &len) == ZMESH_ERR_NOSPC);
	(void)snprintf(g_in[1].ssid, sizeof(g_in[1].ssid), "%s", "Home-5G-name");
	(void)snprintf(g_in[1].passphrase, sizeof(g_in[1].passphrase), "%s", "0123456789abcdef");
	assert(build(2U, sizeof(g_buf), &len) == ZMESH_ERR_NOSPC);
	g_in[1].passphrase[15] = '\0';
	assert(build(2U, sizeof(g_buf), &len) == ZMESH_OK);
	assert(len == MAX_CMDU + 3U + 412U + 96U && len <= 1500U);
	assert(agent_parse_m2(g_buf, len, 0U, &m) == 0);
	assert(strcmp(m.ssid, ID32) == 0 && m.rf_bands == 0x01U);
	check_ext(&m);
	assert(agent_parse_m2(g_buf, len, 1U, &m) == 0);
	assert(strcmp(m.ssid, "Home-5G-name") == 0 && strcmp(m.key, "0123456789abcde") == 0);
	assert(m.rf_bands == 0x06U && !m.bh_present && !m.rcfg_present && !m.acl_present);
	assert(agent_parse_m2(g_buf, len, 2U, &m) != 0);
	printf("[PASS] Two M2s: up to 1500 bytes, one byte more is refused\n");
	return 0;
}
