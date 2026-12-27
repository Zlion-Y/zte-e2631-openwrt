/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_radio_m2.c - radios of zmesh-agent nodes: the settings in the encrypted
 * part of their M2, the state they report, their clients.
 */
#define ZMESHD_NO_MAIN 1
#define zmeshd_net_send_l2 test_send_l2
#include "../src/daemon/zmeshd_main.c"

#include <assert.h>

static uint8_t g_m2[1600];
static size_t g_m2_len;
static int g_renews, g_renews_uc, g_intents;
static char g_dir[64], g_conf[96];

static bool contains(const void *buf, size_t len, const char *s)
{
	size_t n = strlen(s);

	for (size_t i = 0U; i + n <= len; ++i)
		if (memcmp((const uint8_t *)buf + i, s, n) == 0)
			return true;
	return false;
}

zmesh_err_t test_send_l2(struct zmeshd_net *net, const uint8_t dst[6], uint16_t type,
			 const uint8_t *p, size_t len)
{
	(void)net;
	(void)type;
	if (len > 4U && p[3] == ZMESH_CMDU_AP_AUTOCFG_RENEW) {
		g_renews++;
		g_renews_uc += !(dst[0] & 1U);
	}
	/* An intent has the key in clear text */
	g_intents += contains(p, len, "pass-2g-1234");
	if (len > 4U && p[3] == ZMESH_CMDU_AP_AUTOCFG_WSC) {
		assert(len <= 1500U);
		memcpy(g_m2, p, len);
		g_m2_len = len;
	}
	return ZMESH_OK;
}

static void load(struct zmeshd_state *st, const char *wifi)
{
	FILE *fp = fopen(g_conf, "w");

	assert(fp);
	fprintf(fp, "{ %s }\n", wifi);
	fclose(fp);
	assert(load_json_config(st, g_conf));
	renew_profile_loaded(st);
}

#define ID32  "12345678901234567890123456789012"
#define KEY63 "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghijk"
#define CAP_RADIO (ZMESH_EXT_CAP_WSC_M1M2 | ZMESH_EXT_CAP_RADIO_CFG)

struct rs {	/* one radio of a RADIO_STATE */
	uint8_t r, band, sub, flags, valid, ch, bw, gen, util, sta;
	uint8_t cfg_ch, cfg_gen, cfg_width, cfg_txp, cfg_err, nocaps;
};

/* Topology Response or metrics of node n; old: with the 0x85 and 0x94 of old agents */
static void radio_state(struct zmeshd_state *st, uint16_t msg, uint8_t n, uint32_t cap,
			const struct rs *rs, uint8_t cnt, bool old, const uint8_t *assoc,
			uint16_t alen)
{
	const uint8_t mac[6] = { 0x02, 0, 0, 0, 0, n };
	const uint8_t t85[14] = { 0x02, 0, 0, 0, 1, n, 1U, 1U, 128U, 30U, 0U };
	const uint8_t t94[13] = { 0x02, 0, 0, 0, 1, n, 255U, 0U, 99U, 0U };
	struct zmesh_ext_caps_msg caps = { .role = (uint8_t)ZMESH_ROLE_AGENT, .caps_bitmap = cap };
	uint8_t tlv[16U + 4U * 44U] = { 0x02, 0x5A, 0x4D, ZMESH_EXT_MAGIC, ZMESH_EXT_VERSION,
				       ZMESH_EXT_SUB_RADIO_STATE, 0U, 1U, cnt };
	uint8_t buf[1500], *body = tlv + ZMESH_EXT_HDR_LEN;
	struct zmesh_cmdu_writer w;
	size_t len = 0U, pos = 2U;
	uint8_t i;

	zmesh_cmdu_init(&w, buf, sizeof(buf), msg, 1U, ZMESH_1905_FLAG_LAST_FRAG);
	if (msg == ZMESH_CMDU_TOPO_RESPONSE)
		assert(zmesh_ext_put_caps(&w, &caps, 0U) == ZMESH_OK);
	for (i = 0U; i < cnt; ++i, pos += 44U) {
		uint8_t *p = body + pos + 1U;

		body[pos] = 43U;	/* one byte more than today */
		p[0] = p[6] = 0x02U;
		p[4] = p[10] = rs[i].r;
		p[5] = p[11] = n;
		p[12] = rs[i].band;
		p[13] = rs[i].sub;
		p[14] = rs[i].flags;
		p[15] = rs[i].valid;
		p[16] = rs[i].ch;
		p[18] = rs[i].bw;
		p[19] = rs[i].gen;
		p[21] = rs[i].util;
		p[23] = rs[i].sta;
		p[26] = rs[i].nocaps ? 0U : 0x10U;	/* HE80 */
		p[27] = rs[i].nocaps ? 0U : 0x03U;	/* HT20, HT40 */
		p[35] = rs[i].nocaps ? 0U : 0x0FU;	/* the first four channels */
		p[36] = rs[i].cfg_ch;
		p[37] = rs[i].cfg_gen;
		p[39] = rs[i].cfg_width;
		p[40] = rs[i].cfg_txp;
		p[41] = rs[i].cfg_err;
	}
	if (cnt)
		assert(zmesh_cmdu_put_tlv(&w, ZMESH_TLV_VENDOR_SPECIFIC, tlv,
					  (uint16_t)(ZMESH_EXT_HDR_LEN + pos)) == ZMESH_OK);
	if (old) {
		assert(zmesh_cmdu_put_tlv(&w, ZMESH_TLV_AP_RADIO_BASIC_CAPS, t85, 11U) == ZMESH_OK);
		assert(zmesh_cmdu_put_tlv(&w, ZMESH_TLV_AP_METRICS, t94, sizeof(t94)) == ZMESH_OK);
	}
	if (alen)
		assert(zmesh_cmdu_put_tlv(&w, ZMESH_TLV_ASSOC_CLIENTS, assoc, alen) == ZMESH_OK);
	assert(zmesh_cmdu_finish(&w, &len) == ZMESH_OK);
	(void)process_rx_cmdu(st, mac, st->net.local_mac, ZMESH_ETH_P_1905, buf, len, NULL);
}

static char g_js[65536];

static bool nodes_have(struct zmeshd_state *st, const char *s)
{
	assert(format_nodes_json(st, g_js, sizeof(g_js)) > 0U);
	return strstr(g_js, s) != NULL;
}

static const char *action(struct zmeshd_state *st, uint8_t n, const char *act, const char *extra)
{
	static char resp[512];
	char req[256];

	(void)snprintf(req, sizeof(req), "{\"al_mac\":\"02:00:00:00:00:%02x\",\"action\":\"%s\"%s}",
		       (unsigned)n, act, extra);
	rpc_handle_node_action(st, req, resp, sizeof(resp));
	return resp;
}

/* The settings part of an M2: 02 5A 4D 02 ver policy mdid count, then the radios */
static const uint8_t *m2_radio(struct zmeshd_state *st, uint8_t n, uint32_t cap)
{
	static uint8_t plain[sizeof(((struct zmesh_wsc_session *)0)->scratch)];
	const uint8_t mac[6] = { 0x02, 0, 0, 0, 0, n };
	struct zmesh_wsc_session *enr = calloc(1U, sizeof(*enr));
	struct zmesh_ext_caps_msg caps = { .role = (uint8_t)ZMESH_ROLE_AGENT, .caps_bitmap = cap };
	struct zmesh_tlv_index tlvs;
	struct zmesh_cmdu_hdr hdr;
	struct zmesh_intent_ir got;
	const uint8_t *hit = NULL;
	uint8_t buf[1500];
	size_t len = 0U, i, k;
	int cnt = 0;

	assert(enr);
	assert(zmesh_wsc_build_m1_cmdu(enr, mac, mac, 1U, &caps, buf, sizeof(buf), &len) == ZMESH_OK);
	g_m2_len = 0U;
	(void)process_rx_cmdu(st, mac, st->net.local_mac, ZMESH_ETH_P_1905, buf, len, NULL);
	assert(g_m2_len && zmesh_cmdu_parse(g_m2, g_m2_len, &hdr, &tlvs) == ZMESH_OK);
	for (i = 0U; i < tlvs.count; ++i) {
		if (tlvs.items[i].type != ZMESH_TLV_WSC)
			continue;
		assert(zmesh_wsc_parse_m2_tlv(enr, tlvs.items[i].val, tlvs.items[i].len, &got) == ZMESH_OK);
		for (k = 0U; k + 9U < sizeof(enr->scratch); ++k) {
			if (memcmp(enr->scratch + k, "\x02\x5A\x4D\x02\x01", 5U) != 0)
				continue;
			memcpy(plain, enr->scratch, sizeof(plain));
			hit = plain + k;
			cnt++;
		}
	}
	free(enr);
	assert(cnt <= 1);
	return hit;
}

static void test_node_radio(void)
{
	static const char one[] = "\"ssid\": \"Home\", \"passphrase\": \"pass-2g-1234\"";
	struct rs rs[2] = {
		{ 1U, 1U, 0U, 1U, 0x3FU, 36U, 80U, 2U, 0U, 0U, 36U, 2U, 80U, 0U, 0U, 0U },
		{ 2U, 0U, 0U, 2U, 0x20U, 0U, 0U, 0xFFU, 0U, 0U, 0U, 2U, 20U, 0U, 0U, 0U },
	};
	const uint8_t n1[6] = { 0x02, 0, 0, 0, 0, 1 }, n2[6] = { 0x02, 0, 0, 0, 0, 2 };
	const uint8_t sta[6] = { 0x02, 0, 0, 0, 9, 9 };
	uint8_t assoc[17] = { 1U, 0x02, 0, 0, 0, 1, 1U, 0U, 1U, 0x02, 0, 0, 0, 9, 9, 0U, 200U };
	struct zmeshd_state *st = zmeshd_state_alloc();
	struct zmesh_client_ir cli;
	char resp[512];
	const uint8_t *p;
	uint64_t now;
	FILE *fp;

	assert(st);
	zmeshd_ir_register_builtins(&st->ir);
	st->net.l2_active = true;
	st->net.local_mac[0] = 0x02U;
	st->net.local_mac[5] = 0xFFU;
	load(st, one);
	assert(st->intent.channel_2g == 0U && st->intent.channel_5g == 0U);
	enrolled_add(st, n1);
	enrolled_add(st, n2);

	/* The radios as the agent sees them, whatever the older TLVs say */
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 2U, true, NULL, 0U);
	/* A zmeshd on the same unit does not take the radio settings away */
	assert(nodes_have(st, "\"radio_cfg\":true"));
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, ZMESH_EXT_CAP_WSC_M1M2 |
		    ZMESH_EXT_CAP_CONTROLLER_READY, rs, 2U, false, NULL, 0U);
	assert(st->node_ext[0].caps == CAP_RADIO && nodes_have(st, "\"radio_cfg\":true"));
	assert(st->node_count == 1U && st->nodes[0].radio_count == 2U);
	assert(st->nodes[0].radios[0].txpower == 0 && st->nodes[0].radios[0].sta_count == 0U);
	assert(nodes_have(st, "\"radio_cfg\":true,\"radio_override\":true"));
	assert(nodes_have(st, "\"subband\":\"5g\",\"live\":true,\"up\":true,\"channel\":36,"
			      "\"bw_mhz\":80,\"htmode\":\"HE80\",\"txpower\":0,"));
	assert(nodes_have(st, "\"subband\":\"2g\",\"live\":true,\"up\":false,\"channel\":null,"
			      "\"bw_mhz\":null,\"htmode\":null,\"txpower\":null,"));
	assert(nodes_have(st, "\"disabled\":true"));
	assert(nodes_have(st, "\"cfg_state\":\"\",\"cfg_error\":\"\",\"supported_channels\":"
			      "[\"auto\",\"36\",\"40\",\"44\",\"48\"],"
			      "\"supported_htmodes\":[\"HT20\",\"HT40\",\"HE80\"]"));
	/* 0x800C with a RADIO_STATE counts, its other TLVs and those without one do not */
	rs[0].util = 255U;
	rs[0].sta = 3U;
	radio_state(st, ZMESH_CMDU_AP_METRICS_RESP, 1U, 0U, rs, 2U, true, NULL, 0U);
	assert(st->nodes[0].radios[0].chan_util_pct == 100U && st->nodes[0].radios[0].sta_count == 3U);
	radio_state(st, ZMESH_CMDU_AP_METRICS_RESP, 1U, 0U, rs, 0U, true, NULL, 0U);
	assert(st->nodes[0].radios[0].sta_count == 3U);
	/* 0 again, and a radio that is not listed any more is gone */
	rs[0].util = rs[0].sta = 0U;
	radio_state(st, ZMESH_CMDU_AP_METRICS_RESP, 1U, 0U, rs, 1U, false, NULL, 0U);
	assert(st->nodes[0].radio_count == 1U && st->nodes[0].radios[0].chan_util_pct == 0U &&
	       st->nodes[0].radios[0].sta_count == 0U);

	/* Policy in every M2 to such an agent, no settings yet; none for others */
	st->roam_cfg.roam_11k = true;
	st->roam_cfg.roam_11v = true;
	p = m2_radio(st, 1U, CAP_RADIO);
	assert(p && (p[5] & 0x83U) == 0x83U && p[8] == 0U);
	assert(!m2_radio(st, 1U, ZMESH_EXT_CAP_WSC_M1M2));
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"channel\":40"), "unsupported"));
	(void)m2_radio(st, 1U, CAP_RADIO);

	/* Settings: kept, fetched after a unicast Renew, compared with what it has */
	assert(strstr(action(st, 1U, "radio_cfg", ",\"channel\":40"), "unknown band"));
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"7g\",\"channel\":40"), "unknown band"));
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"channel\":6"), "invalid channel"));
	/* What the radio reports it cannot do is not even stored */
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"channel\":149"),
		      "\"ok\":false") && strstr(action(st, 1U, "radio_cfg",
		      ",\"band\":\"5g\",\"channel\":149"), "channel not supported"));
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"htmode\":\"HE160\""),
		      "mode not supported"));
	assert(st->node_rcfg_count == 0U);
	g_renews = g_renews_uc = 0;
	assert(strstr(action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"channel\":40,\"htmode\":\"HE80\","
			     "\"power_level\":\"high\",\"replace\":true"),
		      "\"ok\":true") &&
	       strstr(action(st, 1U, "txpower", ",\"band\":\"5gh\",\"txpower\":15"),
		      "\"queued\":true,\"online\":true"));
	assert(g_renews == 4 && g_renews_uc == 4 && st->node_renew[0].bands == 0U);
	assert(nodes_have(st, "\"cfg_state\":\"pending\",\"cfg_error\":\"\""));
	p = m2_radio(st, 1U, CAP_RADIO);
	assert(p && p[8] == 2U && memcmp(p + 9, "\x0A\x01\x00\x0B\x28\x02\x00\x50\x00\x01\x00", 11U) == 0);
	assert(memcmp(p + 20, "\x0A\x01\x01\x04\x00\x00\x00\x00\x0F\x00\x00", 11U) == 0);
	rs[0].cfg_err = ZMESH_RCFG_ERR_CHANNEL;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(nodes_have(st, "\"cfg_state\":\"rejected\",\"cfg_error\":\"channel\""));
	/* Held back by the node: not refused, and the page can say why */
	rs[0].cfg_err = ZMESH_RCFG_WAIT;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(nodes_have(st, "\"cfg_state\":\"pending\",\"cfg_error\":\"caps\""));
	rs[0].cfg_err = 0U;
	rs[0].cfg_ch = 40U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(nodes_have(st, "\"cfg_channel\":40,\"cfg_htmode\":\"HE80\",\"cfg_txpower\":0,"
			      "\"cfg_state\":\"applied\""));
	/* Without "replace" the other settings stay, with it an empty set ends them */
	(void)action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"disabled\":true");
	assert(rcfg_band(&st->node_rcfg[0], 1U, 0U)->set == 0x1BU);
	/* The same from the file, as the reload after a save reads it: nothing to fetch */
	fp = fopen(g_conf, "w");
	assert(fp);
	fprintf(fp, "{ %s, \"node_radio_cfg\": [{\"al_mac\": \"02:00:00:00:00:01\", \"band\": \"5g\", "
		"\"channel\": \"40\", \"htmode\": \"HE80\", \"power_level\": \"high\", "
		"\"disabled\": true}, {\"al_mac\": \"02:00:00:00:00:01\", \"band\": \"5gh\", "
		"\"txpower\": \"15\"}] }\n", one);
	fclose(fp);
	(void)m2_radio(st, 1U, CAP_RADIO);
	assert(st->node_renew[0].bands == ZMESH_RENEW_BANDS);
	assert(load_json_config(st, g_conf));
	renew_profile_loaded(st);
	assert(st->node_renew[0].bands == ZMESH_RENEW_BANDS && st->node_rcfg[0].count == 2U);
	(void)action(st, 1U, "radio_cfg", ",\"band\":\"5g\",\"replace\":true");
	assert(!rcfg_band(&st->node_rcfg[0], 1U, 0U) && st->node_rcfg[0].count == 1U);

	/* From the file: only a change asks the node again, a file without the key changes nothing */
	fp = fopen(g_conf, "w");
	assert(fp);
	fprintf(fp, "{ %s, \"node_radio_cfg\": [{\"al_mac\": \"02:00:00:00:00:01\", \"band\": \"2g\","
		"\"channel\": \"0\", \"htmode\": \"HE40\"}, {\"al_mac\": \"02:00:00:00:00:01\","
		"\"band\": \"5g\", \"channel\": 14}] }\n", one);
	fclose(fp);
	(void)m2_radio(st, 1U, CAP_RADIO);
	assert(load_json_config(st, g_conf) && st->node_renew[0].bands == 0U);
	assert(st->node_rcfg_count == 1U && st->node_rcfg[0].count == 1U &&
	       st->node_rcfg[0].r[0].set == 0x03U);
	(void)m2_radio(st, 1U, CAP_RADIO);
	assert(load_json_config(st, g_conf) && st->node_renew[0].bands == ZMESH_RENEW_BANDS);
	load(st, one);
	assert(st->node_rcfg_count == 1U && st->node_renew[0].bands == ZMESH_RENEW_BANDS);

	/* A band off on every node: asked again once, with the M2 on top of its own settings */
	(void)m2_radio(st, 1U, CAP_RADIO);
	fp = fopen(g_conf, "w");
	assert(fp);
	fprintf(fp, "{ %s, \"node_radio_cfg\": [{\"al_mac\": \"*\", \"band\": \"2g\", \"disabled\": true}, "
		"{\"al_mac\": \"*\", \"band\": \"5g\", \"channel\": 36}, "
		"{\"al_mac\": \"02:00:00:00:00:01\", \"band\": \"2g\", \"channel\": \"0\", \"htmode\": \"HE40\"}] }\n", one);
	fclose(fp);
	assert(load_json_config(st, g_conf) && st->node_renew[0].bands == 0U && st->bands_off == 1U);
	assert(st->node_rcfg_count == 1U && st->node_rcfg[0].r[0].set == 0x03U);
	p = m2_radio(st, 1U, CAP_RADIO);
	assert(p && p[8] == 1U && p[12] == (ZMESH_SET_DISABLED | 0x03U) && p[19] == 1U);
	p = m2_radio(st, 2U, CAP_RADIO);
	assert(p && p[8] == 1U && p[10] == 0U && p[12] == ZMESH_SET_DISABLED && p[19] == 1U);
	(void)m2_radio(st, 1U, CAP_RADIO);
	assert(load_json_config(st, g_conf) && st->node_renew[0].bands == ZMESH_RENEW_BANDS);
	fp = fopen(g_conf, "w");
	assert(fp);
	fprintf(fp, "{ %s, \"node_radio_cfg\": [{\"al_mac\": \"02:00:00:00:00:01\", \"band\": \"2g\", "
		"\"channel\": \"0\", \"htmode\": \"HE40\"}] }\n", one);
	fclose(fp);
	assert(load_json_config(st, g_conf) && st->node_renew[0].bands == 0U && st->bands_off == 0U);
	(void)m2_radio(st, 1U, CAP_RADIO);

	/* One node only, and no intent with the key to an agent that fetches its M2 */
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 2U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	g_renews = g_renews_uc = g_intents = 0;
	rpc_handle_sync(st, "{\"al_mac\":\"02:00:00:00:00:02\"}", resp, sizeof(resp));
	assert(strstr(resp, "\"ok\":true") && strstr(resp, "\"dispatched\":1"));
	assert(g_renews == 2 && g_renews_uc == 2);
	rpc_handle_sync(st, "{\"al_mac\":\"02:00:00:00:00:07\"}", resp, sizeof(resp));
	assert(strstr(resp, "\"ok\":false,\"error\":\"node not found\""));
	rpc_handle_sync(st, "{}", resp, sizeof(resp));
	assert(strstr(resp, "\"dispatched\":2") && g_renews == 4 && g_renews_uc == 2 && g_intents == 0);
	assert(st->node_renew[0].bands == 0U && st->node_renew[1].bands == 0U);
	/* Without RADIO_CFG an agent learns 11k/11v/11r from an intent: only when they changed */
	st->node_ext[1].caps = ZMESH_EXT_CAP_WSC_M1M2;
	rpc_handle_sync(st, "{}", resp, sizeof(resp));
	assert(g_intents == 1 && g_renews == 6);
	rpc_handle_sync(st, "{}", resp, sizeof(resp));
	rpc_handle_sync(st, "{\"al_mac\":\"02:00:00:00:00:02\"}", resp, sizeof(resp));
	assert(g_intents == 1);
	st->roam_cfg.roam_11k = st->intent.roam_11k = !st->intent.roam_11k;
	rpc_handle_sync(st, "{}", resp, sizeof(resp));
	rpc_handle_sync(st, "{}", resp, sizeof(resp));
	assert(g_intents == 2);

	/* A client that is on node 2 for 10 s; node 1 still has its old association */
	assoc[5] = 1U;
	assoc[6] = 2U;
	assoc[16] = 10U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 2U, CAP_RADIO, rs, 1U, false, assoc, sizeof(assoc));
	assoc[6] = 1U;
	assoc[16] = 200U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, assoc, sizeof(assoc));
	assert(st->node_client_cnt[0] == 0U && st->node_client_cnt[1] == 1U);
	/* A younger one there is a roam */
	assoc[16] = 1U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, assoc, sizeof(assoc));
	assert(st->node_client_cnt[0] == 1U && st->node_client_cnt[1] == 0U);

	/* update_client: refreshes, never moves */
	memset(&cli, 0, sizeof(cli));
	memcpy(cli.mac, sta, 6U);
	cli.signal_dbm = -50;
	cli.tx_mbps = 100U;
	cli.source_bit = ZMESH_CLI_SRC_1905_METRICS;
	host_update_client(st, n2, &cli);
	assert(st->node_client_cnt[1] == 0U && st->node_clients[0][0].info.signal_dbm == 0);
	host_update_client(st, n1, &cli);
	assert(st->node_clients[0][0].info.signal_dbm == -50);
	assert(nodes_have(st, "\"signal\":-50"));
	/* Another radio of the node, no signal from there yet; and an old signal */
	memcpy(cli.bssid, "\x02\x00\x00\x00\x02\x01", 6U);
	cli.signal_dbm = 0;
	cli.tx_mbps = 0U;
	host_update_client(st, n1, &cli);
	assert(st->node_clients[0][0].info.signal_dbm == 0 && st->node_clients[0][0].info.tx_mbps == 0U);
	cli.signal_dbm = -60;
	host_update_client(st, n1, &cli);
	now = zmesh_mono_ms();
	assert(append_node_clients_json(st->node_clients[0], 1U, now + 20000U, g_js, sizeof(g_js),
					&(size_t){ 0U }) && strstr(g_js, "\"signal\":0"));
	/* No room: said so, the node stays */
	for (now = 6500U; now > 2000U && !strstr(g_js, "\"clients_truncated\":true"); now -= 50U)
		assert(format_nodes_json(st, g_js, (size_t)now) > 0U &&
		       strstr(g_js, "\"node_id\":\"02:00:00:00:00:02\""));
	assert(now > 2000U);

	/*
	 * The last client has left: a zmesh-agent sends no list then. One with a
	 * recent metrics report may only have had no room in it.
	 */
	usleep(2000);
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(st->node_client_cnt[0] == 1U);
	st->node_clients[0][0].metrics_ms = 0U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 1U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(st->node_client_cnt[0] == 0U);

	/* Offline: nothing measured is left, settings wait for the node */
	st->roam.node_sched[0].policy_pushed = true;
	now = zmesh_mono_ms() + 10U * ZMESH_NODE_TIMEOUT_MS;
	st->nodes[1].last_seen_ms = now;
	age_nodes(st, now);
	assert(!st->nodes[0].online && st->nodes[1].online && nodes_have(st, "\"live\":false"));
	g_renews = 0;
	assert(strstr(action(st, 1U, "txpower", ",\"band\":\"5g\",\"txpower\":9"),
		      "\"ok\":true") && g_renews == 0);
	assert(strstr(action(st, 1U, "reboot", ""), "node offline"));
	(void)snprintf(st->nodes[0].proto_id, sizeof(st->nodes[0].proto_id), "tplink_tpds");
	assert(strstr(action(st, 1U, "txpower", ",\"band\":\"5g\",\"txpower\":9"), "node offline"));

	/* No tables yet: the wish is stored, the node holds it until it knows */
	rs[0].nocaps = 1U;
	st->nodes[1].radios[0].chans = 0U;
	st->nodes[1].radios[0].modes = 0U;
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 2U, CAP_RADIO, rs, 1U, false, NULL, 0U);
	assert(st->nodes[1].radios[0].chans == 0U);
	assert(strstr(action(st, 2U, "radio_cfg", ",\"band\":\"5g\",\"channel\":149,"
			     "\"htmode\":\"HE160\""), "\"queued\":true"));

	/* Unbind: node 2 keeps its own state in the slot it moves to */
	st->roam.node_sched[1].policy_pushed = true;
	st->roam.adj_roam_weight[2][0] = 5;
	st->roam.adj_roam_weight[0][2] = 6;
	(void)action(st, 1U, "unbind", "");
	assert(st->node_count == 1U && st->node_ext[0].caps == CAP_RADIO && !st->node_ext[0].down);
	assert(st->roam.node_sched[0].policy_pushed && !st->roam.node_sched[1].policy_pushed);
	assert(st->roam.adj_roam_weight[1][0] == 5 && st->roam.adj_roam_weight[2][0] == 0);
	assert(st->roam.adj_roam_weight[0][1] == 6 && st->roam.adj_roam_weight[0][2] == 0);
	assert(!rcfg_find(st->node_rcfg, st->node_rcfg_count, n1));
	/* An agent that no longer announces something has it no longer */
	radio_state(st, ZMESH_CMDU_TOPO_RESPONSE, 2U, 0U, rs, 0U, false, NULL, 0U);
	assert(nodes_have(st, "\"radio_cfg\":false"));
	zmeshd_state_free(st);
	printf("[PASS] Radios and radio settings of a zmesh-agent, its clients, sync of one node\n");
}

/* Channel, mode and width against what a radio reports */
static void test_radio_cfg_check(void)
{
	const uint8_t both = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE;
	/* 5G high: 100-144 without 120-128 (weather radar), 149-165; HE up to 160 */
	struct zmesh_radio_ir r = { .band = 1U,
		.modes = (uint32_t)(ZMESH_MODE_BIT(2U, 0U) | ZMESH_MODE_BIT(2U, 1U) |
				    ZMESH_MODE_BIT(2U, 2U) | ZMESH_MODE_BIT(2U, 3U)) };
	uint8_t c;

	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_CHANNEL, 100U, "") == ZMESH_ERR_NOT_READY);
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_CHANNEL, 0U, "HE80") == ZMESH_OK);
	for (c = 100U; c <= 165U; c = (uint8_t)(c + (c == 144U ? 5U : 4U))) {
		if (c < 120U || c > 128U)
			r.chans |= 1ULL << zmesh_chan_bit(1U, c);
	}
	assert(zmesh_radio_cfg_check(&r, both, 100U, "HE80") == ZMESH_OK);
	assert(zmesh_radio_cfg_check(&r, both, 100U, "HE160") == ZMESH_ERR_MODE);
	assert(zmesh_radio_cfg_check(&r, both, 116U, "HE80") == ZMESH_ERR_MODE);
	assert(zmesh_radio_cfg_check(&r, both, 116U, "HE40") == ZMESH_ERR_MODE);
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_CHANNEL, 116U, "HE40") == ZMESH_ERR_CHANNEL);
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_HTMODE, 165U, "HE40") == ZMESH_ERR_MODE);
	assert(zmesh_radio_cfg_check(&r, both, 165U, "HE20") == ZMESH_OK);
	assert(zmesh_radio_cfg_check(&r, both, 36U, "HE20") == ZMESH_ERR_CHANNEL);
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_HTMODE, 0U, "EHT80") == ZMESH_ERR_MODE);
	r.modes = 0U;
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_HTMODE, 0U, "HE80") == ZMESH_ERR_NOT_READY);
	/* Not about channel or width: no table needed */
	assert(zmesh_radio_cfg_check(&r, ZMESH_SET_DISABLED, 36U, "HE80") == ZMESH_OK);
	printf("[PASS] Radio settings checked against the reported channels and modes\n");
}

/* A stored power level and refused settings of nodes that fetch no M2 */
static void test_other_radio_state(void)
{
	struct zmesh_radio_cfg_ir rc = { .set = ZMESH_SET_POWER_LEVEL, .power_level = 2U };
	struct zmesh_radio_ir rd = { .cfg_known = true };
	struct zmesh_node_renew renew = { .bands = 0U };

	(void)snprintf(rd.power_level, sizeof(rd.power_level), "middle");
	assert(strcmp(radio_cfg_state(NULL, &rc, &rd), "applied") == 0);
	(void)snprintf(rd.power_level, sizeof(rd.power_level), "60");
	assert(strcmp(radio_cfg_state(NULL, &rc, &rd), "applied") == 0);
	(void)snprintf(rd.power_level, sizeof(rd.power_level), "100");
	assert(strcmp(radio_cfg_state(NULL, &rc, &rd), "pending") == 0);
	rd.cfg_err = ZMESH_RCFG_ERR_CHANNEL;
	assert(strcmp(radio_cfg_state(NULL, &rc, &rd), "rejected") == 0);
	assert(strcmp(radio_cfg_state(&renew, &rc, &rd), "pending") == 0);
}

/* The longest names and keys, one WSC TLV per band, four radio settings: it fits */
static void test_largest_m2(void)
{
	static const char two[] = "\"ssid\": \"" ID32 "\", \"passphrase\": \"" KEY63 "\","
				  "\"smart_connect\": 0, \"encryption\": \"sae-mixed\","
				  "\"ssid_5g\": \"" ID32 "\", \"passphrase_5g\": \"" KEY63 "\"";
	const uint8_t n1[6] = { 0x02, 0, 0, 0, 0, 1 };
	struct zmeshd_state *st = zmeshd_state_alloc();
	const uint8_t *p;
	int i;

	assert(st);
	zmeshd_ir_register_builtins(&st->ir);
	st->net.l2_active = true;
	st->net.local_mac[0] = 0x02U;
	st->net.local_mac[5] = 0xFFU;
	load(st, two);
	enrolled_add(st, n1);
	for (i = 0; i < 4; ++i) {
		const struct zmesh_radio_cfg_ir rc = {
			.band = (uint8_t)(i == 3 ? 2 : i > 0), .subband = i == 2, .set = 0x1FU,
			.htmode = "HE80", .txpower_dbm = 20, .power_level = 1U,
		};
		assert(rcfg_put(st->node_rcfg, &st->node_rcfg_count, n1, &rc));
	}
	p = m2_radio(st, 1U, CAP_RADIO);
	assert(p && p[8] == 4U);
	p = m2_radio(st, 1U, CAP_RADIO | ZMESH_EXT_CAP_WSC_PER_BAND);
	assert(p && p[8] == 4U);
	zmeshd_state_free(st);
	printf("[PASS] Radio settings next to the longest names and keys\n");
}

int main(void)
{
	(void)snprintf(g_dir, sizeof(g_dir), "/tmp/zmesh-radio-m2-%ld", (long)getpid());
	(void)snprintf(g_conf, sizeof(g_conf), "%s.json", g_dir);
	assert(setenv("ZMESH_STATE_DIR", g_dir, 1) == 0);
	test_largest_m2();
	test_radio_cfg_check();
	test_other_radio_state();
	test_node_radio();
	(void)unlink(g_conf);
	return 0;
}
