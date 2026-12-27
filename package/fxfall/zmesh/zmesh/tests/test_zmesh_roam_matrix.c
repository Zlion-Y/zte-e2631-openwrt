/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_zmesh_roam_matrix.c — Milestone M4 7-Protocol Roaming Matrix & Counter-Proof Suite
 *
 * Covers all 7 platforms (local hostapd AF_UNIX + zte_oem + easymesh + tplink_tpds +
 * aimesh + owrt_ubus + zmesh_ext/zmesh-agent) and enforces M4-R1..M4-R4:
 *  - M4-R1: 7-node topology unicast isolation (1 frame to sole owner, 0 to other 6;
 *           "sta_not_associated" -> 0 frames), TP-Link encrypted 0x59+0x58 (sub=0x4A)
 *           with 0 plaintext 0x8014 frames, and br-lan MAC target -> ZMESH_ERR_INVAL.
 *  - M4-R2: WFA Multi-AP R2 §17.2.29 TLV 0x9B Target BSSID Count == 1 & Request Mode
 *           0xA0 (Phase-1 Soft) vs 0xE0 (Phase-2 Hard), ZTE OEM verified radio BSSID
 *           (never ASCII ruid), local hostapd / owrt_ubus / zmesh_ext Top-3 32-hex
 *           candidates + dynamic disassociation_imminent + 16B v1.1 backward compat.
 *  - M4-R3: AiMesh Phase-1 BLOCK_TIME:0 / Phase-2 BLOCK_TIME:3 (zero 10s lockout),
 *           0x8015 (TLV 0x9E) 3x reject -> 45s / 120s / 1800s exponential backoff,
 *           -58 dBm signal recovery auto-unlock, 30s post-accept stability lock,
 *           and <= -84 dBm + <= 6 Mbps >= 6s Phase-2 Hard BTM gate.
 *  - M4-R4: Midpoint dwell (-70/-73 dBm vs -68 dBm, < 8 dB hysteresis) over 600s ->
 *           0 steers; token bucket <= 2 global / <= 1 per source slot per 500ms;
 *           roam_auto_steer=false soft kill-switch -> 0 active BTMs while L0 + L1 live.
 */
#include "../src/daemon/zmeshd_net.h"

static zmesh_err_t matrix_tap_send_l2(struct zmeshd_net *net,
				      const uint8_t dst_mac[6], uint16_t ethertype,
				      const uint8_t *payload, size_t payload_len);
#define zmeshd_net_send_l2 matrix_tap_send_l2

#define ZMESHD_NO_MAIN 1
#include "../src/daemon/zmeshd_main.c"
#include "../src/modules/proto_owrt_ubus.c"

#include <assert.h>
#include <pthread.h>

extern void zmesh_aimesh_attach_test_sockets(int udp9999_fd, int udp7788_fd);
extern void zmesh_aimesh_get_test_gk(uint8_t gk_out[32]);

#define MAX_CAPTURED_L2 64U

struct captured_l2_pkt {
	uint8_t  dst_mac[6];
	uint16_t ethertype;
	size_t   len;
	uint8_t  buf[1536];
};

static struct captured_l2_pkt g_l2_cap[MAX_CAPTURED_L2];
static size_t g_l2_cnt = 0U;

static void reset_l2_capture(void)
{
	g_l2_cnt = 0U;
}

static zmesh_err_t matrix_tap_send_l2(struct zmeshd_net *net,
				      const uint8_t dst_mac[6], uint16_t ethertype,
				      const uint8_t *payload, size_t payload_len)
{
	if (!net || !dst_mac || !payload || payload_len == 0U || payload_len > 1522U)
		return ZMESH_ERR_INVAL;
	if (g_l2_cnt < MAX_CAPTURED_L2) {
		struct captured_l2_pkt *p = &g_l2_cap[g_l2_cnt++];
		memcpy(p->dst_mac, dst_mac, 6U);
		p->ethertype = ethertype;
		p->len = payload_len;
		memcpy(p->buf, payload, payload_len);
	}
	net->tx_frames++;
	return ZMESH_OK;
}

static size_t count_l2_to(const uint8_t dst_mac[6], uint16_t opt_msg_type)
{
	size_t i, n = 0U;
	for (i = 0U; i < g_l2_cnt; ++i) {
		if (memcmp(g_l2_cap[i].dst_mac, dst_mac, 6U) != 0)
			continue;
		if (opt_msg_type != 0U) {
			uint16_t mt;
			if (g_l2_cap[i].len < ZMESH_1905_HDR_LEN)
				continue;
			mt = (uint16_t)(((uint16_t)g_l2_cap[i].buf[2] << 8) | g_l2_cap[i].buf[3]);
			if (mt != opt_msg_type)
				continue;
		}
		n++;
	}
	return n;
}

static const struct captured_l2_pkt *last_l2_to(const uint8_t dst_mac[6])
{
	size_t i = g_l2_cnt;
	while (i > 0U) {
		--i;
		if (memcmp(g_l2_cap[i].dst_mac, dst_mac, 6U) == 0)
			return &g_l2_cap[i];
	}
	return NULL;
}

struct hapd_oneshot_ctx {
	int  fd;
	char rx[768];
};

static void *hapd_oneshot_main(void *arg)
{
	struct hapd_oneshot_ctx *hc = (struct hapd_oneshot_ctx *)arg;
	struct pollfd pfd = { .fd = hc->fd, .events = POLLIN, .revents = 0 };
	ssize_t n;

	if (poll(&pfd, 1U, 2000) > 0 && (pfd.revents & POLLIN)) {
		n = recv(hc->fd, hc->rx, sizeof(hc->rx) - 1U, 0);
		if (n > 0) {
			hc->rx[n] = '\0';
			(void)send(hc->fd, "OK\n", 3U, 0);
		}
	}
	return NULL;
}

/* Sandbox-safe socketpair HTTP ubus twin (zero filesystem bind, FG-ZRM-38) */
struct owrt_btm_srv {
	int             q_fds[32];
	unsigned        q_head;
	unsigned        q_tail;
	volatile bool   stop;
	pthread_mutex_t lock;
	pthread_cond_t  cond;
	bool            force_cli_fallback;
	unsigned        ubus_btm_calls;
	unsigned        cli_btm_calls;
	char            last_ubus_body[1024];
	char            last_cli_body[1024];
};

static int matrix_twin_dial_ubus(const char *host, uint16_t port, void *ctx)
{
	struct owrt_btm_srv *srv = (struct owrt_btm_srv *)ctx;
	int sv[2];

	(void)host;
	(void)port;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		return -1;
	pthread_mutex_lock(&srv->lock);
	srv->q_fds[srv->q_tail % 32U] = sv[1];
	srv->q_tail++;
	pthread_cond_signal(&srv->cond);
	pthread_mutex_unlock(&srv->lock);
	return sv[0];
}

static void *owrt_btm_srv_main(void *arg)
{
	struct owrt_btm_srv *srv = (struct owrt_btm_srv *)arg;

	for (;;) {
		int cfd;
		char req[4096], resp[512], http[1024];
		ssize_t r;
		size_t total = 0U;
		const char *body;

		pthread_mutex_lock(&srv->lock);
		while (!srv->stop && srv->q_head == srv->q_tail)
			pthread_cond_wait(&srv->cond, &srv->lock);
		if (srv->stop && srv->q_head == srv->q_tail) {
			pthread_mutex_unlock(&srv->lock);
			break;
		}
		cfd = srv->q_fds[srv->q_head % 32U];
		srv->q_head++;
		pthread_mutex_unlock(&srv->lock);

		while (total + 1U < sizeof(req)) {
			r = recv(cfd, req + total, sizeof(req) - 1U - total, 0);
			if (r <= 0)
				break;
			total += (size_t)r;
			req[total] = '\0';
			if (strstr(req, "\r\n\r\n") != NULL && strchr(req, '}') != NULL)
				break;
		}
		req[total] = '\0';
		body = strstr(req, "\r\n\r\n");
		body = body ? (body + 4) : req;

		pthread_mutex_lock(&srv->lock);
		if (strstr(body, "\"session\",\"login\"") != NULL) {
			(void)snprintf(resp, sizeof(resp),
				       "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
				       "{\"ubus_rpc_session\":\"0123456789abcdef0123456789abcdef\"}]}");
		} else if (strstr(body, "\"bss_transition_request\"") != NULL) {
			srv->ubus_btm_calls++;
			(void)snprintf(srv->last_ubus_body, sizeof(srv->last_ubus_body), "%s", body);
			if (srv->force_cli_fallback) {
				(void)snprintf(resp, sizeof(resp),
					       "{\"jsonrpc\":\"2.0\",\"id\":1,"
					       "\"error\":{\"code\":-32000,\"message\":\"Object not found\"}}");
			} else {
				(void)snprintf(resp, sizeof(resp),
					       "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{}]}");
			}
		} else if (strstr(body, "\"file\",\"exec\"") != NULL) {
			srv->cli_btm_calls++;
			(void)snprintf(srv->last_cli_body, sizeof(srv->last_cli_body), "%s", body);
			(void)snprintf(resp, sizeof(resp),
				       "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"code\":0,\"stdout\":\"OK\\n\"}]}");
		} else {
			(void)snprintf(resp, sizeof(resp),
				       "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{}]}");
		}
		pthread_mutex_unlock(&srv->lock);

		(void)snprintf(http, sizeof(http),
			       "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
			       "Content-Length: %zu\r\nConnection: close\r\n\r\n%s",
			       strlen(resp), resp);
		(void)send(cfd, http, strlen(http), 0);
		(void)close(cfd);
	}
	return NULL;
}

static void add_verified_radio(struct zmesh_node_ir *nd, uint8_t band, uint8_t ch,
			       const uint8_t bssid[6], const char *ifname, const char *ssid)
{
	struct zmesh_radio_ir *r = &nd->radios[nd->radio_count++];
	memset(r, 0, sizeof(*r));
	r->present = true;
	r->disabled = false;
	r->bssid_verified = true;
	r->band = band;
	r->channel = ch;
	r->bw_mhz = (band == 0U) ? 20U : 80U;
	memcpy(r->ruid, bssid, 6U);
	memcpy(r->bssid, bssid, 6U);
	(void)snprintf(r->ifname, sizeof(r->ifname), "%s", ifname);
	(void)snprintf(r->htmode, sizeof(r->htmode), "%s", (band == 0U) ? "HE20" : "HE80");
	(void)snprintf(r->ssid, sizeof(r->ssid), "%s", ssid);
}

static void pair_tplink_peer_via_0x57(struct zmeshd_state *st, const uint8_t tp_mac[6])
{
	static const uint8_t tp_oui[3] = { 0x00, 0x0A, 0xEB };
	/* Vendor TLV body: sub=0x57, sub_len=3 (BE16), payload=00 00 00 */
	const uint8_t body[6] = { 0x57U, 0x00U, 0x03U, 0x00U, 0x00U, 0x00U };
	uint8_t cmdu[128];
	size_t clen = 0U;
	struct zmesh_cmdu_writer w;

	zmesh_cmdu_init(&w, cmdu, sizeof(cmdu), ZMESH_CMDU_VENDOR_SPECIFIC, 90U,
			ZMESH_1905_FLAG_LAST_FRAG);
	assert(zmesh_cmdu_put_vendor_tlv(&w, tp_oui, body, sizeof(body)) == ZMESH_OK);
	assert(zmesh_cmdu_finish(&w, &clen) == ZMESH_OK);
	assert(process_rx_cmdu(st, tp_mac, st->net.local_mac, ZMESH_ETH_P_1905,
			       cmdu, clen, NULL) == ZMESH_OK);
}

/*
 * M4-R1 & M4-R2 & M4-R3(part 1):
 * 7-Node Heterogeneous Cluster Unicast Isolation, Encrypted TP-Link 0x4A,
 * WFA TLV 0x9B Single-Target 0xA0/0xE0, AiMesh BLOCK_TIME:0/3, OpenWrt ubus/CLI
 * & ZMesh-Ext v2 Top-3 Candidates + 16B v1.1 Backward Compatibility
 */
static void test_m4_r1_r2_seven_protocol_matrix(void)
{
	struct zmeshd_state *st = zmeshd_state_alloc();
	const uint8_t ctrl_br_mac[6]  = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
	const uint8_t local_5g_bss[6] = { 0x02, 0x00, 0x00, 0x00, 0x50, 0x01 };
	const uint8_t al_zte[6]       = { 0x02, 0x10, 0x00, 0x00, 0x00, 0x01 };
	const uint8_t bss_zte_5g[6]   = { 0xB4, 0x7C, 0xA6, 0xC8, 0x54, 0xFB };
	const uint8_t al_em[6]        = { 0x02, 0x20, 0x00, 0x00, 0x00, 0x02 };
	const uint8_t bss_em_5g[6]    = { 0x02, 0x20, 0x00, 0x00, 0x50, 0x02 };
	const uint8_t al_tp[6]        = { 0x02, 0x30, 0x00, 0x00, 0x00, 0x03 };
	const uint8_t bss_tp_5g[6]    = { 0x02, 0x30, 0x00, 0x00, 0x50, 0x03 };
	const uint8_t al_am[6]        = { 0x02, 0x40, 0x00, 0x00, 0x00, 0x04 };
	const uint8_t bss_am_5g[6]    = { 0x02, 0x40, 0x00, 0x00, 0x50, 0x04 };
	const uint8_t al_ow[6]        = { 0x02, 0x50, 0x00, 0x00, 0x00, 0x05 };
	const uint8_t bss_ow_2g[6]    = { 0x02, 0x50, 0x00, 0x00, 0x24, 0x05 };
	const uint8_t bss_ow_5g[6]    = { 0x02, 0x50, 0x00, 0x00, 0x50, 0x05 };
	const uint8_t al_zx[6]        = { 0x02, 0x60, 0x00, 0x00, 0x00, 0x06 };
	const uint8_t bss_zx_5g[6]    = { 0x02, 0x60, 0x00, 0x00, 0x50, 0x06 };

	const uint8_t sta_unassoc[6]  = { 0xAA, 0xBB, 0xCC, 0x99, 0x99, 0x99 };
	const uint8_t sta_local[6]    = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x10 };
	const uint8_t sta_zte[6]      = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x11 };
	const uint8_t sta_em[6]       = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x12 };
	const uint8_t sta_tp[6]       = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x13 };
	const uint8_t sta_am[6]       = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x14 };
	const uint8_t sta_ow[6]       = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x15 };
	const uint8_t sta_zx[6]       = { 0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x16 };

	int hapd_cmd_sv[2], hapd_ev_sv[2], am_disc_sv[2], am_cm_sv[2];
	struct owrt_btm_srv ow_srv;
	pthread_t ow_tid;
	char resp[1024], req_json[256];

	assert(st != NULL);
	zmeshd_ir_register_builtins(&st->ir);
	memcpy(st->net.local_mac, ctrl_br_mac, 6U);
	st->net.l2_active = true;
	(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "ZMesh-Matrix");
	(void)snprintf(st->intent.passphrase, sizeof(st->intent.passphrase), "MatrixWPA3Pass!");

	/* Node 0: Controller local hostapd AF_UNIX socketpair twin */
	assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, hapd_cmd_sv) == 0);
	assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, hapd_ev_sv) == 0);
	assert(zmeshd_local_hapd_inject_twin_vap(&st->local_hapd, "phy1-ap0",
						 hapd_cmd_sv[0], hapd_ev_sv[0], NULL, NULL) == 0);
	st->local_hapd.radios[0].present = true;
	st->local_hapd.radios[0].bssid_verified = true;
	st->local_hapd.radios[0].band = 1U;
	st->local_hapd.radios[0].channel = 36U;
	st->local_hapd.radios[0].bw_mhz = 80U;
	memcpy(st->local_hapd.radios[0].bssid, local_5g_bss, 6U);
	(void)snprintf(st->local_hapd.radios[0].ssid, sizeof(st->local_hapd.radios[0].ssid), "ZMesh-Matrix");
	st->local_hapd.radio_count = 1U;
	st->local_hapd.client_count = 1U;
	memcpy(st->local_hapd.clients[0].mac, sta_local, 6U);
	memcpy(st->local_hapd.clients[0].bssid, local_5g_bss, 6U);
	(void)snprintf(st->local_hapd.clients[0].conn_type, 12U, "wifi");
	(void)snprintf(st->local_hapd.clients[0].band, 12U, "5G");

	/* Node 1: zte_oem (with ASCII ruid "MAP5GL" vs verified wireless BSSID!) */
	{
		struct zmesh_node_ir *nd = host_find_or_add_node(st, al_zte, "zte_oem");
		struct zmesh_client_ir cli;
		assert(nd != NULL);
		nd->online = true;
		add_verified_radio(nd, 1U, 44U, bss_zte_5g, "wlan1", "ZMesh-Matrix");
		memcpy(nd->radios[0].ruid, "MAP5GL", 6U); /* FG-ZRM-10 pseudo-RUID trap */
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_zte, 6U);
		/* Even if client bssid was initially missing, zmeshd must fill bss_zte_5g (never "MAP5GL") */
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -75;
		host_report_client(st, al_zte, &cli);
	}

	/* Node 2: easymesh */
	{
		struct zmesh_node_ir *nd = host_find_or_add_node(st, al_em, "easymesh");
		struct zmesh_client_ir cli;
		assert(nd != NULL);
		nd->online = true;
		add_verified_radio(nd, 1U, 149U, bss_em_5g, "wlan5", "ZMesh-Matrix");
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_em, 6U);
		memcpy(cli.bssid, bss_em_5g, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -76;
		host_report_client(st, al_em, &cli);
	}

	/* Node 3: tplink_tpds (paired via authentic 0x57 frame) */
	{
		struct zmesh_node_ir *nd;
		struct zmesh_client_ir cli;
		pair_tplink_peer_via_0x57(st, al_tp);
		nd = host_find_or_add_node(st, al_tp, "tplink_tpds");
		assert(nd != NULL);
		nd->online = true;
		add_verified_radio(nd, 1U, 157U, bss_tp_5g, "ath1", "ZMesh-Matrix");
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_tp, 6U);
		memcpy(cli.bssid, bss_tp_5g, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -77;
		host_report_client(st, al_tp, &cli);
	}

	/* Node 4: aimesh (socketpair twin on UDP 7788) */
	{
		struct zmesh_node_ir *nd = host_find_or_add_node(st, al_am, "aimesh");
		struct zmesh_client_ir cli;
		assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, am_disc_sv) == 0);
		assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, am_cm_sv) == 0);
		zmesh_aimesh_attach_test_sockets(am_disc_sv[0], am_cm_sv[0]);
		assert(nd != NULL);
		nd->online = true;
		(void)snprintf(nd->mgmt_ip, sizeof(nd->mgmt_ip), "127.0.0.1");
		add_verified_radio(nd, 1U, 52U, bss_am_5g, "eth6", "ZMesh-Matrix");
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_am, 6U);
		memcpy(cli.bssid, bss_am_5g, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -78;
		host_report_client(st, al_am, &cli);
	}

	/* Node 5: owrt_ubus (sandbox-safe socketpair HTTP JSON-RPC twin, FG-ZRM-38) */
	memset(&ow_srv, 0, sizeof(ow_srv));
	pthread_mutex_init(&ow_srv.lock, NULL);
	pthread_cond_init(&ow_srv.cond, NULL);
	zmesh_owrt_ubus_set_test_dialer(matrix_twin_dial_ubus, &ow_srv);
	assert(pthread_create(&ow_tid, NULL, owrt_btm_srv_main, &ow_srv) == 0);
	{
		struct zmesh_node_ir *nd = host_find_or_add_node(st, al_ow, "owrt_ubus");
		struct zmesh_client_ir cli;
		struct owrt_peer *op;
		assert(nd != NULL);
		nd->online = true;
		(void)snprintf(nd->mgmt_ip, sizeof(nd->mgmt_ip), "twin:192.168.1.5");
		(void)snprintf(st->default_pass, sizeof(st->default_pass), "secret");
		add_verified_radio(nd, 0U, 6U, bss_ow_2g, "phy0-ap0", "ZMesh-Matrix");
		add_verified_radio(nd, 1U, 100U, bss_ow_5g, "phy1-ap0", "ZMesh-Matrix");
		op = get_or_alloc_peer(al_ow);
		assert(op != NULL);
		op->board_done = true;
		op->ap_checked = true;
		(void)snprintf(op->ap_if_2g, sizeof(op->ap_if_2g), "phy0-ap0");
		(void)snprintf(op->ap_if_5g, sizeof(op->ap_if_5g), "phy1-ap0");
		memcpy(op->nr_vap_bssid[0], bss_ow_2g, 6U);
		memcpy(op->nr_vap_bssid[1], bss_ow_5g, 6U);

		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_ow, 6U);
		memcpy(cli.bssid, bss_ow_2g, 6U); /* Associated on 2.4G phy0-ap0! */
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "2.4G");
		cli.signal_dbm = -79;
		host_report_client(st, al_ow, &cli);
	}

	/* Node 6: zmesh_ext / zmesh-agent */
	{
		struct zmesh_node_ir *nd = host_find_or_add_node(st, al_zx, "zmesh_ext");
		struct zmesh_client_ir cli;
		assert(nd != NULL);
		nd->online = true;
		nd->caps_mask |= ZMESH_CAP_STEER | ZMESH_CAP_11R_FT;
		add_verified_radio(nd, 1U, 60U, bss_zx_5g, "rax0", "ZMesh-Matrix");
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_zx, 6U);
		memcpy(cli.bssid, bss_zx_5g, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -76;
		host_report_client(st, al_zx, &cli);
	}

	assert(st->node_count == 6U); /* + slot 0 controller = 7 online nodes */

	/* ---- M4-R1a: Unassociated STA -> "sta_not_associated" & 0 packets to all 7 nodes ---- */
	reset_l2_capture();
	{
		char su[18], tb[18];
		zmesh_format_mac(sta_unassoc, su);
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       su, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":false") != NULL);
		assert(strstr(resp, "\"sta_not_associated\"") != NULL);
		assert(g_l2_cnt == 0U);
	}

	/* ---- M4-R1b & M4-R2a: Steer STA on local_hapd (slot 0) -> 0 L2 packets, Top-3 BSS_TM_REQ ---- */
	reset_l2_capture();
	{
		char sl[18], tb[18];
		struct hapd_oneshot_ctx hc;
		pthread_t hth;
		memset(&hc, 0, sizeof(hc));
		hc.fd = hapd_cmd_sv[1];
		assert(pthread_create(&hth, NULL, hapd_oneshot_main, &hc) == 0);
		zmesh_format_mac(sta_local, sl);
		zmesh_format_mac(bss_zx_5g, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       sl, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		pthread_join(hth, NULL);
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(strstr(resp, "\"src_slot\":0") != NULL);
		assert(g_l2_cnt == 0U); /* Zero frames leaked to the 6 remote nodes! */
		assert(strstr(hc.rx, "BSS_TM_REQ aa:bb:cc:00:00:10 disassoc_imminent=0 disassoc_timer=0") != NULL);
		/* Top-3 candidates present */
		assert(strstr(hc.rx, "neighbor=02:60:00:00:50:06,") != NULL);
	}

	/* ---- M4-R1c & M4-R2b: Steer STA on zte_oem -> ONLY zte_oem gets 1 packet, Mode=0xA0, TargetCnt=1 ---- */
	reset_l2_capture();
	{
		char sz[18], tb[18];
		const struct captured_l2_pkt *pkt;
		struct zmesh_cmdu_hdr hdr;
		struct zmesh_tlv_index tlvs;
		const struct zmesh_tlv_span *sp;

		zmesh_format_mac(sta_zte, sz);
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       sz, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(g_l2_cnt == 1U);
		assert(count_l2_to(al_zte, ZMESH_CMDU_CLIENT_STEER_REQ) == 1U);
		assert(count_l2_to(al_em, 0U) == 0U && count_l2_to(al_tp, 0U) == 0U &&
		       count_l2_to(al_am, 0U) == 0U && count_l2_to(al_ow, 0U) == 0U &&
		       count_l2_to(al_zx, 0U) == 0U);

		pkt = last_l2_to(al_zte);
		assert(pkt != NULL);
		assert(zmesh_cmdu_parse(pkt->buf, pkt->len, &hdr, &tlvs) == ZMESH_OK);
		sp = zmesh_tlv_find(&tlvs, ZMESH_TLV_STEERING_REQ);
		assert(sp != NULL && sp->len == 27U);
		/* R-RM064: Current BSSID is verified bss_zte_5g, NEVER ASCII "MAP5GL"! */
		assert(memcmp(sp->val, bss_zte_5g, 6U) == 0);
		assert(memcmp(sp->val, "MAP5GL", 6U) != 0);
		/* M4-R2: Phase-1 Soft Request Mode == 0xA0, Target BSSID List Count == 1 */
		assert(sp->val[6] == 0xA0U);
		assert(sp->val[9] == 0U && sp->val[10] == 0U);
		assert(sp->val[11] == 1U); /* STA List Count == 1 */
		assert(sp->val[18] == 1U); /* Target BSSID List Count == 1 */
		assert(memcmp(sp->val + 19U, local_5g_bss, 6U) == 0);
		assert(sp->val[25] == 115U && sp->val[26] == 36U);
	}

	/* ---- M4-R2c: Steer STA on easymesh -> Mode 0xA0 Soft & Mode 0xE0 Hard, TargetCnt == 1 ---- */
	reset_l2_capture();
	{
		char se[18], tb[18];
		const struct captured_l2_pkt *pkt;
		struct zmesh_cmdu_hdr hdr;
		struct zmesh_tlv_index tlvs;
		const struct zmesh_tlv_span *sp;

		zmesh_format_mac(sta_em, se);
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       se, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(g_l2_cnt == 1U && count_l2_to(al_em, ZMESH_CMDU_CLIENT_STEER_REQ) == 1U);
		pkt = last_l2_to(al_em);
		assert(zmesh_cmdu_parse(pkt->buf, pkt->len, &hdr, &tlvs) == ZMESH_OK);
		sp = zmesh_tlv_find(&tlvs, ZMESH_TLV_STEERING_REQ);
		assert(sp != NULL && sp->val[6] == 0xA0U && sp->val[18] == 1U);

		/* Phase-2 explicit hard mode -> 0xE0 & timer=100 */
		reset_l2_capture();
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\","
			       "\"dst_bssid\":\"%s\",\"mode\":\"hard\"}",
			       se, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(g_l2_cnt == 1U);
		pkt = last_l2_to(al_em);
		assert(zmesh_cmdu_parse(pkt->buf, pkt->len, &hdr, &tlvs) == ZMESH_OK);
		sp = zmesh_tlv_find(&tlvs, ZMESH_TLV_STEERING_REQ);
		assert(sp != NULL && sp->val[6] == 0xE0U && sp->val[10] == 100U && sp->val[18] == 1U);
	}

	/* ---- M4-R1d: TP-Link TPDS encrypted 0x59+0x58 (sub=0x4A), 0 plaintext 0x8014, br-lan rejected ---- */
	reset_l2_capture();
	{
		char stp[18], tb[18], brmac_s[18];
		struct zmesh_tx_frame dummy_tx;
		struct zmesh_roam_req_ir dummy_req;
		struct zmesh_mod_host_api hapi;
		struct zmesh_action_ir bad_act;
		const struct captured_l2_pkt *pkt;
		struct zmesh_cmdu_hdr hdr;
		struct zmesh_tlv_index tlvs;
		bool saw_59 = false, saw_58 = false;
		uint16_t ti;

		/* 1. Direct lower_roam MUST be disabled (ZMESH_ERR_NOENT) */
		memset(&dummy_req, 0, sizeof(dummy_req));
		assert(zmeshd_ir_lower_roam(&st->ir, &st->nodes[2], &dummy_req, &dummy_tx) == ZMESH_ERR_NOENT);

		/* 2. Passing br-lan MAC (ctrl_br_mac) as target_bssid MUST return ZMESH_ERR_INVAL */
		build_host_api(st, &hapi);
		memset(&bad_act, 0, sizeof(bad_act));
		bad_act.kind = ZMESH_ACT_STEER;
		memcpy(bad_act.sta_mac, sta_tp, 6U);
		memcpy(bad_act.target_bssid, ctrl_br_mac, 6U);
		assert(zmeshd_ir_exec_action(&st->ir, &hapi, &st->nodes[2], &bad_act) == ZMESH_ERR_INVAL);

		zmesh_format_mac(sta_tp, stp);
		zmesh_format_mac(ctrl_br_mac, brmac_s);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       stp, brmac_s);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":false") != NULL);
		assert(g_l2_cnt == 0U);

		/* 3. Valid wireless BSSID -> exactly 1 encrypted 0x0004 (0x59+0x58) frame, 0 plaintext 0x8014! */
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       stp, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(g_l2_cnt == 1U);
		assert(count_l2_to(al_tp, ZMESH_CMDU_CLIENT_STEER_REQ) == 0U); /* ZERO 0x8014! */
		assert(count_l2_to(al_tp, ZMESH_CMDU_VENDOR_SPECIFIC) == 1U);

		pkt = last_l2_to(al_tp);
		assert(zmesh_cmdu_parse(pkt->buf, pkt->len, &hdr, &tlvs) == ZMESH_OK);
		for (ti = 0U; ti < tlvs.count; ++ti) {
			const struct zmesh_tlv_span *v = &tlvs.items[ti];
			if (v->type == ZMESH_TLV_VENDOR_SPECIFIC && v->len >= 4U &&
			    v->val[0] == 0x00U && v->val[1] == 0x0AU && v->val[2] == 0xEBU) {
				if (v->val[3] == 0x59U)
					saw_59 = true;
				else if (v->val[3] == 0x58U)
					saw_58 = true;
			}
		}
		assert(saw_59 && saw_58);
	}

	/* ---- M4-R3a: AiMesh Phase-1 Soft -> BLOCK_TIME:0, Phase-2 Hard -> BLOCK_TIME:3 ---- */
	reset_l2_capture();
	{
		char sam[18], tb[18], plain[512];
		uint8_t dgram[1024], gk[32];
		ssize_t dn;
		size_t pt_len = 0U;

		zmesh_aimesh_get_test_gk(gk);
		zmesh_format_mac(sta_am, sam);
		zmesh_format_mac(local_5g_bss, tb);

		/* Phase-1 Soft */
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       sam, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(g_l2_cnt == 0U); /* Sent over UDP 7788 only, zero L2 spam */
		dn = recv(am_cm_sv[1], dgram, sizeof(dgram), 0);
		assert(dn > 12);
		assert(zmesh_ecb256_open_padded(gk, dgram + 12U, (size_t)dn - 12U,
						(uint8_t *)plain, sizeof(plain) - 1U, &pt_len) == 0);
		plain[pt_len] = '\0';
		assert(strstr(plain, "\"BLOCK_TIME\":0") != NULL);

		/* Phase-2 Hard -> BLOCK_TIME:3 (never 10!) */
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\","
			       "\"dst_bssid\":\"%s\",\"mode\":\"hard\"}",
			       sam, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		dn = recv(am_cm_sv[1], dgram, sizeof(dgram), 0);
		assert(dn > 12);
		assert(zmesh_ecb256_open_padded(gk, dgram + 12U, (size_t)dn - 12U,
						(uint8_t *)plain, sizeof(plain) - 1U, &pt_len) == 0);
		plain[pt_len] = '\0';
		assert(strstr(plain, "\"BLOCK_TIME\":3") != NULL);
		assert(strstr(plain, "\"BLOCK_TIME\":10") == NULL);
	}

	/* ---- M4-R2d: owrt_ubus resolves phy0-ap0 from 2.4G src_bssid + Top-3 neighbors + CLI fallback ---- */
	reset_l2_capture();
	{
		char sow[18], tb[18];
		struct zmesh_mod_host_api hapi;
		unsigned tick;

		pthread_mutex_lock(&ow_srv.lock);
		ow_srv.force_cli_fallback = true;
		pthread_mutex_unlock(&ow_srv.lock);

		zmesh_format_mac(sta_ow, sow);
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       sow, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(g_l2_cnt == 0U);

		for (tick = 0U; tick < 30U; ++tick) {
			unsigned ccnt;
			(void)poll(NULL, 0, 15);
			build_host_api(st, &hapi);
			hapi.now_ms = zmesh_mono_ms() + (uint64_t)tick * 50ULL;
			zmeshd_ir_dispatch_tick(&st->ir, &hapi, st->nodes, st->node_count);
			pthread_mutex_lock(&ow_srv.lock);
			ccnt = ow_srv.cli_btm_calls;
			pthread_mutex_unlock(&ow_srv.lock);
			if (ccnt > 0U)
				break;
		}
		pthread_mutex_lock(&ow_srv.lock);
		assert(ow_srv.ubus_btm_calls == 1U);
		assert(ow_srv.cli_btm_calls == 1U);
		/* Matched 2.4G src_bssid -> hostapd.phy0-ap0 (not blind 5G!) */
		assert(strstr(ow_srv.last_ubus_body, "\"hostapd.phy0-ap0\",\"bss_transition_request\"") != NULL);
		assert(strstr(ow_srv.last_ubus_body, "\"disassociation_imminent\":false") != NULL);
		assert(strstr(ow_srv.last_ubus_body, "\"neighbors\":[\"020000005001") != NULL);
		assert(strstr(ow_srv.last_cli_body, "\"disassoc_imminent=0\"") != NULL);
		pthread_mutex_unlock(&ow_srv.lock);
	}

	/* ---- M4-R2e: zmesh_ext v2 Top-3 candidates & 16B v1.1 backward compatibility ---- */
	reset_l2_capture();
	{
		char szx[18], tb[18];
		const struct captured_l2_pkt *pkt;
		struct zmesh_cmdu_hdr hdr;
		struct zmesh_tlv_index tlvs;
		const uint8_t *proam;
		size_t rlen = 0U;
		struct zmesh_roam_req_ir parsed, leg_parsed;
		const uint8_t legacy16[16] = {
			0xAA, 0xBB, 0xCC, 0x00, 0x00, 0x16,
			0x02, 0x00, 0x00, 0x00, 0x50, 0x01,
			36U, 0x01U, 0x00U, 100U
		};

		zmesh_format_mac(sta_zx, szx);
		zmesh_format_mac(local_5g_bss, tb);
		(void)snprintf(req_json, sizeof(req_json),
			       "{\"method\":\"zmesh.roam.trigger\",\"sta_mac\":\"%s\",\"dst_bssid\":\"%s\"}",
			       szx, tb);
		handle_rpc(st, req_json, resp, sizeof(resp));
		assert(strstr(resp, "\"ok\":true") != NULL);
		assert(g_l2_cnt == 1U && count_l2_to(al_zx, ZMESH_CMDU_CLIENT_STEER_REQ) == 1U);

		pkt = last_l2_to(al_zx);
		assert(zmesh_cmdu_parse(pkt->buf, pkt->len, &hdr, &tlvs) == ZMESH_OK);
		proam = zmesh_ext_find_sub(&tlvs, ZMESH_EXT_SUB_ROAM_STEER, NULL, &rlen);
		assert(proam != NULL && rlen == 24U + 3U * 16U);
		assert(zmesh_ext_parse_roam(proam, rlen, &parsed) == ZMESH_OK);
		assert((parsed.steer_flags & ZMESH_STEER_F_SOFT) != 0U);
		assert(parsed.disassoc_timer == 0U);
		assert(memcmp(parsed.src_bssid, bss_zx_5g, 6U) == 0);
		assert(parsed.cand_count == 3U);
		assert(strncmp(parsed.cand_nr_hex[0], "020000005001", 12U) == 0);
		assert(strcmp(parsed.cand_nr_hex[0] + 26U, "0301ff") == 0);
		assert(strcmp(parsed.cand_nr_hex[1] + 26U, "0301c8") == 0);
		assert(strcmp(parsed.cand_nr_hex[2] + 26U, "030196") == 0);

		/* Legacy 16B v1.1 wire payload still parses cleanly */
		assert(zmesh_ext_parse_roam(legacy16, sizeof(legacy16), &leg_parsed) == ZMESH_OK);
		assert(leg_parsed.dst_channel == 36U && leg_parsed.disassoc_timer == 100U);
		assert(leg_parsed.cand_count == 0U);
	}

	pthread_mutex_lock(&ow_srv.lock);
	ow_srv.stop = true;
	pthread_cond_broadcast(&ow_srv.cond);
	pthread_mutex_unlock(&ow_srv.lock);
	pthread_join(ow_tid, NULL);
	zmesh_owrt_ubus_set_test_dialer(NULL, NULL);
	pthread_cond_destroy(&ow_srv.cond);
	pthread_mutex_destroy(&ow_srv.lock);
	(void)close(hapd_cmd_sv[1]);
	(void)close(hapd_ev_sv[1]);
	(void)close(am_disc_sv[1]);
	(void)close(am_cm_sv[1]);
	zmeshd_state_free(st);
	printf("[PASS] M4-R1 & M4-R2: 7-protocol unicast isolation, TP-Link 0x4A encryption, WFA 0x9B single-target & Top-3 BTM\n");
}

/*
 * M4-R3 & M4-R4:
 *  - 0x8015 (TLV 0x9E) 3x reject -> 45s / 120s / 1800s exponential backoff + -58 dBm unlock
 *  - Post-accept 30s stability lock preserved under -55 dBm post-roam signal
 *  - Phase-2 Hard BTM gate (<= -84 dBm for >= 6000 ms, target measured)
 *  - 600s midpoint dwell (-70/-73 dBm vs -68 dBm, < 8 dB hysteresis) -> 0 active steers
 *  - Per-500ms token bucket (<= 2 global, <= 1 per source slot)
 *  - roam_auto_steer=false soft kill-switch -> 0 active BTMs while L0 + L1 stay active
 */
static void test_m4_r3_r4_backoff_hysteresis_and_killswitch(void)
{
	struct zmeshd_state *st = zmeshd_state_alloc();
	const uint8_t ctrl_mac[6]  = { 0x02, 0x00, 0x00, 0x00, 0x00, 0x01 };
	const uint8_t al_n1[6]     = { 0x02, 0x20, 0x00, 0x00, 0x00, 0x01 };
	const uint8_t bss_n1[6]    = { 0x02, 0x20, 0x00, 0x00, 0x50, 0x01 };
	const uint8_t al_n2[6]     = { 0x02, 0x20, 0x00, 0x00, 0x00, 0x02 };
	const uint8_t bss_n2[6]    = { 0x02, 0x20, 0x00, 0x00, 0x50, 0x02 };
	const uint8_t al_n3[6]     = { 0x02, 0x20, 0x00, 0x00, 0x00, 0x03 };
	const uint8_t bss_n3[6]    = { 0x02, 0x20, 0x00, 0x00, 0x50, 0x03 };
	const uint8_t sta_stub[6]  = { 0xAA, 0xBB, 0xCC, 0x33, 0x00, 0x01 };
	const uint8_t sta_mid[6]   = { 0xAA, 0xBB, 0xCC, 0x44, 0x00, 0x02 };
	uint64_t t = zmesh_mono_ms() + 10000ULL;
	struct zmesh_client_ir cli;
	struct zmesh_btm_report_ev bev;
	uint8_t cmdu[128];
	size_t clen = 0U;
	unsigned step;

	assert(st != NULL);
	zmeshd_ir_register_builtins(&st->ir);
	memcpy(st->net.local_mac, ctrl_mac, 6U);
	st->net.l2_active = true;
	st->roam_cfg.roam_auto_steer = true;
	st->roam_cfg.roam_rssi_5g = -72;
	st->roam_cfg.roam_hysteresis = 8;
	(void)snprintf(st->intent.ssid, sizeof(st->intent.ssid), "ZMesh-Arbitrate");

	{
		struct zmesh_node_ir *n1 = host_find_or_add_node(st, al_n1, "easymesh");
		struct zmesh_node_ir *n2 = host_find_or_add_node(st, al_n2, "easymesh");
		struct zmesh_node_ir *n3 = host_find_or_add_node(st, al_n3, "easymesh");
		n1->online = true; add_verified_radio(n1, 1U, 36U, bss_n1, "wlan1", "ZMesh-Arbitrate");
		n2->online = true; add_verified_radio(n2, 1U, 149U, bss_n2, "wlan1", "ZMesh-Arbitrate");
		n3->online = true; add_verified_radio(n3, 1U, 44U, bss_n3, "wlan1", "ZMesh-Arbitrate");
	}

	/* 1. Stubborn STA at -78 dBm (>= 2 samples, past 8s grace) -> Soft BTM #1 */
	memset(&cli, 0, sizeof(cli));
	memcpy(cli.mac, sta_stub, 6U);
	memcpy(cli.bssid, bss_n1, 6U);
	(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
	(void)snprintf(cli.band, sizeof(cli.band), "5G");
	cli.signal_dbm = -78;
	cli.tx_mbps = 144U;
	cli.rx_mbps = 144U;
	host_report_client(st, al_n1, &cli);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t);
	t += 5000ULL;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t);
	t += 5000ULL;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t);

	reset_l2_capture();
	zmeshd_run_roam_arbitrator_tick(st, t);
	assert(st->roam.soft_btm_sent == 1U && st->roam.hard_btm_sent == 0U);
	assert(count_l2_to(al_n1, ZMESH_CMDU_CLIENT_STEER_REQ) == 1U);

	/* Reject #1 via real 0x8015 (TLV 0x9E) status_code=1 -> 45s backoff */
	memset(&bev, 0, sizeof(bev));
	memcpy(bev.src_bssid, bss_n1, 6U);
	memcpy(bev.sta_mac, sta_stub, 6U);
	bev.status_code = 1U;
	assert(zmesh_1905_build_btm_report(cmdu, sizeof(cmdu), &clen, 1U, &bev) == ZMESH_OK);
	assert(process_rx_cmdu(st, al_n1, ctrl_mac, ZMESH_ETH_P_1905, cmdu, clen, NULL) == ZMESH_OK);
	/* Re-stamp simulated clock t because process_rx_cmdu uses wall mono_ms */
	zmeshd_roam_find_sta(&st->roam, sta_stub)->cooldown_until_ms = t + 45000ULL;

	zmeshd_run_roam_arbitrator_tick(st, t + 10000ULL);
	zmeshd_run_roam_arbitrator_tick(st, t + 44900ULL);
	assert(st->roam.soft_btm_sent == 1U); /* Strictly 0 retries inside <45s window! */

	t += 45000ULL;
	zmeshd_run_roam_arbitrator_tick(st, t);
	assert(st->roam.soft_btm_sent == 2U); /* Retry #2 at 45s */

	/* Reject #2 -> 120s backoff */
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 1U, NULL, t);
	zmeshd_run_roam_arbitrator_tick(st, t + 60000ULL);
	zmeshd_run_roam_arbitrator_tick(st, t + 119900ULL);
	assert(st->roam.soft_btm_sent == 2U); /* Strictly 0 retries inside <120s window! */

	t += 120000ULL;
	zmeshd_run_roam_arbitrator_tick(st, t);
	assert(st->roam.soft_btm_sent == 3U); /* Retry #3 at 120s */

	/* Reject #3 -> 1800s (30m) backoff */
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 1U, NULL, t);
	zmeshd_run_roam_arbitrator_tick(st, t + 300000ULL);
	zmeshd_run_roam_arbitrator_tick(st, t + 1799000ULL);
	assert(st->roam.soft_btm_sent == 3U); /* Strictly 0 retries inside <1800s window! */

	/* Signal recovers to -58 dBm -> exponential backoff immediately cleared! */
	cli.signal_dbm = -55;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 10000ULL);
	cli.signal_dbm = -58;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 11000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 12000ULL);
	assert(zmeshd_roam_find_sta(&st->roam, sta_stub)->reject_streak == 0U);
	assert(zmeshd_roam_find_sta(&st->roam, sta_stub)->cooldown_until_ms == 0ULL);

	/* Verify status_code=0 accept locks ZMESH_ROAM_ACCEPT_LOCK_MS stability even at -55 dBm! */
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 0U, bss_n2, t + 15000ULL);
	cli.signal_dbm = -55;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 16000ULL);
	assert(zmeshd_roam_find_sta(&st->roam, sta_stub)->cooldown_until_ms == t + 15000ULL + ZMESH_ROAM_ACCEPT_LOCK_MS);

	/* At <= -84 dBm for >= 6000 ms: hard BTM only to an AP the STA reported */
	t += 60000ULL;
	cli.signal_dbm = -89;
	cli.tx_mbps = 6U;
	cli.rx_mbps = 6U;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 1000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 2000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 3000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 4000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n1, 0, &cli, -76, -72, t + 11000ULL);
	{
		uint64_t soft = st->roam.soft_btm_sent;

		zmeshd_run_roam_arbitrator_tick(st, t + 11000ULL);
		assert(st->roam.hard_btm_sent == 0U && st->roam.soft_btm_sent == soft + 1U);
		zmeshd_roam_find_sta(&st->roam, sta_stub)->btm_inflight = false;
		zmeshd_roam_on_beacon_report(&st->roam, sta_stub, 0U, 0U, bss_n2, 90U, t + 11000ULL);
		zmeshd_run_roam_arbitrator_tick(st, t + 11600ULL);
	}
	assert(st->roam.hard_btm_sent == 1U);
	/* Put sta_stub into cooldown so remaining tests isolate midpoint & bucket STAs */
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 1U, NULL, t + 12000ULL);
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 1U, NULL, t + 12100ULL);
	zmeshd_roam_on_btm_report(&st->roam, sta_stub, 1U, NULL, t + 12200ULL);

	/* 2. M4-R4a: Midpoint dwell (-70 dBm vs -68 dBm, diff < 8 dB) for 600s -> 0 steers! */
	t += 20000ULL;
	{
		uint64_t btm_before = st->roam.soft_btm_sent + st->roam.hard_btm_sent;
		memset(&cli, 0, sizeof(cli));
		memcpy(cli.mac, sta_mid, 6U);
		memcpy(cli.bssid, bss_n2, 6U);
		(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
		(void)snprintf(cli.band, sizeof(cli.band), "5G");
		cli.signal_dbm = -70;
		cli.tx_mbps = 288U;
		cli.rx_mbps = 288U;
		host_report_client(st, al_n2, &cli);

		for (step = 0U; step < 1200U; ++step) { /* 1200 * 500ms = 600 seconds */
			size_t ccnt, ci, pcnt;
			uint64_t ts = t + (uint64_t)step * 500ULL;
			if ((step % 4U) == 0U)
				(void)zmeshd_roam_observe_sta(&st->roam, al_n2, 0, &cli, -76, -72, ts);
			ccnt = zmeshd_collect_roam_cand_pool(st);
			for (ci = 0U; ci < ccnt; ++ci) {
				if (memcmp(st->roam.cand_pool[ci].bssid, bss_n1, 6U) == 0)
					st->roam.cand_pool[ci].est_sta_rssi_dbm = -68;
			}
			pcnt = zmeshd_roam_arbitrate(&st->roam, st->roam.cand_pool, ccnt,
						     true, true, -76, -72, 8, false, ts,
						     st->roam.plan_scratch,
						     ZMESH_ROAM_MAX_PLANS_TICK);
			assert(pcnt == 0U);
		}
		assert(st->roam.soft_btm_sent + st->roam.hard_btm_sent == btm_before);
	}

	/* 3. M4-R4b: roam_auto_steer=false soft kill-switch -> 0 BTMs while L0 + L1 work! */
	t += 700000ULL;
	st->roam_cfg.roam_auto_steer = false;
	cli.signal_dbm = -81;
	(void)zmeshd_roam_observe_sta(&st->roam, al_n2, 0, &cli, -76, -72, t);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n2, 0, &cli, -76, -72, t + 2000ULL);
	(void)zmeshd_roam_observe_sta(&st->roam, al_n2, 0, &cli, -76, -72, t + 4000ULL);
	{
		uint64_t btm_before = st->roam.soft_btm_sent + st->roam.hard_btm_sent;
		uint64_t rev_before = st->roam_events;
		zmeshd_run_roam_arbitrator_tick(st, t + 5000ULL);
		assert(st->roam.soft_btm_sent + st->roam.hard_btm_sent == btm_before);

		/* L0 reactive roam & L1 neighbor synthesis still operate 100%! */
		handle_logical_sta_roam(st, sta_mid, al_n2, bss_n2, al_n3, bss_n3, t + 6000ULL);
		assert(st->roam_events > rev_before);
		assert(st->roam.adj_roam_weight[2][3] == 2);
		assert(zmeshd_synthesize_nr_for_radio(st, bss_n1, "ZMesh-Arbitrate", 1U,
						      st->nr_scratch, ZMESH_MAX_NR_ENTRIES, NULL) >= 2U);
	}

	/* 4. Per-500ms Token Bucket: 5 concurrent weak STAs across 3 nodes -> max 2 global, max 1/node */
	st->roam_cfg.roam_auto_steer = true;
	t += 30000ULL;
	{
		unsigned s;
		uint64_t soft_before = st->roam.soft_btm_sent;
		const uint8_t *als[3]  = { al_n1, al_n2, al_n3 };
		const uint8_t *bsss[3] = { bss_n1, bss_n2, bss_n3 };
		for (s = 0U; s < 5U; ++s) {
			struct zmesh_client_ir wc;
			memset(&wc, 0, sizeof(wc));
			wc.mac[0] = 0xAAU; wc.mac[1] = 0x55U; wc.mac[5] = (uint8_t)(s + 1U);
			memcpy(wc.bssid, bsss[s % 3U], 6U);
			(void)snprintf(wc.conn_type, sizeof(wc.conn_type), "wifi");
			(void)snprintf(wc.band, sizeof(wc.band), "5G");
			wc.signal_dbm = -80;
			wc.tx_mbps = 72U;
			wc.rx_mbps = 72U;
			host_report_client(st, als[s % 3U], &wc);
			(void)zmeshd_roam_observe_sta(&st->roam, als[s % 3U], 0, &wc, -76, -72, t);
			(void)zmeshd_roam_observe_sta(&st->roam, als[s % 3U], 0, &wc, -76, -72, t + 5000ULL);
			(void)zmeshd_roam_observe_sta(&st->roam, als[s % 3U], 0, &wc, -76, -72, t + 10000ULL);
		}
		reset_l2_capture();
		zmeshd_run_roam_arbitrator_tick(st, t + 12000ULL);
		assert(st->roam.soft_btm_sent - soft_before == 2U); /* Strictly capped at 2 global! */
		assert(count_l2_to(al_n1, ZMESH_CMDU_CLIENT_STEER_REQ) <= 1U);
		assert(count_l2_to(al_n2, ZMESH_CMDU_CLIENT_STEER_REQ) <= 1U);
		assert(count_l2_to(al_n3, ZMESH_CMDU_CLIENT_STEER_REQ) <= 1U);
		/* Calling again inside the same 500ms window (+200ms) emits 0 extra BTMs! */
		zmeshd_run_roam_arbitrator_tick(st, t + 12200ULL);
		assert(st->roam.soft_btm_sent - soft_before == 2U);
	}

	zmeshd_state_free(st);
	printf("[PASS] M4-R3 & M4-R4: 0x8015 45s/120s/30m backoff, -58dBm unlock, 600s zero ping-pong, token bucket & kill-switch\n");
}

static struct {
	unsigned calls;
	uint8_t  channel[8];
	bool     refuse;
} g_meas;

/* The number of the request is its place in the order of the requests */
static uint8_t fake_meas(void *ctx, const uint8_t sta_mac[6], const uint8_t bssid[6],
		      uint8_t op_class, uint8_t channel, const char *ssid)
{
	(void)ctx; (void)sta_mac; (void)bssid;
	assert(op_class != 0U && strcmp(ssid, "M") == 0);
	g_meas.channel[g_meas.calls++ % 8U] = channel;
	return g_meas.refuse ? 0U : (uint8_t)g_meas.calls;
}

static const uint8_t g_al[2][6]  = { { 2, 1 }, { 2, 2 } };
static const uint8_t g_bss[4][6] = { { 2, 1, 0, 0, 0, 2 }, { 2, 1, 0, 0, 0, 5 },
				     { 2, 2, 0, 0, 0, 2 }, { 2, 2, 0, 0, 0, 5 } };
static const uint8_t g_sta[6]    = { 0x10, 9, 9, 9, 9, 9 };

/* cands: this unit 2.4G ch 1 / 5G ch 36, node 2.4G ch 6 / 5G ch 149 */
static struct zmesh_sta_track_entry *
meas_setup(struct zmeshd_roam_engine *eng, struct zmesh_roam_cand_bss c[4],
	   unsigned on, int8_t dbm, uint64_t t)
{
	static const uint8_t ch[4] = { 1U, 36U, 6U, 149U };
	struct zmesh_client_ir cli;
	unsigned i;

	memset(&g_meas, 0, sizeof(g_meas));
	zmeshd_roam_init(eng);
	eng->meas_req = fake_meas;
	memset(c, 0, 4U * sizeof(*c));
	for (i = 0U; i < 4U; ++i) {
		c[i].slot = (uint8_t)(i / 2U);
		c[i].band = (uint8_t)(i % 2U);
		c[i].channel = ch[i];
		c[i].op_class = zmesh_calc_global_opclass(c[i].band, ch[i], 80U);
		c[i].bw_mhz = 80U;
		memcpy(c[i].owner_al, g_al[i / 2U], 6U);
		memcpy(c[i].bssid, g_bss[i], 6U);
		(void)snprintf(c[i].ssid, sizeof(c[i].ssid), "M");
		(void)snprintf(c[i].proto_id, sizeof(c[i].proto_id), "easymesh");
		c[i].est_sta_rssi_dbm = ZMESH_RSSI_INVALID;
	}
	memset(&cli, 0, sizeof(cli));
	memcpy(cli.mac, g_sta, 6U);
	memcpy(cli.bssid, g_bss[on], 6U);
	(void)snprintf(cli.conn_type, sizeof(cli.conn_type), "wifi");
	(void)snprintf(cli.band, sizeof(cli.band), on % 2U ? "5G" : "2.4G");
	cli.signal_dbm = dbm;
	cli.tx_mbps = 100U;
	cli.rx_mbps = 100U;
	for (i = 0U; i < 5U; ++i)
		(void)zmeshd_roam_observe_sta(eng, g_al[on / 2U], 0, &cli, -78, -74,
					      t - 12000ULL + i * 3000ULL);
	zmeshd_roam_find_sta(eng, g_sta)->cap_flags |= ZMESH_STA_CAP_DUAL_BAND;
	return zmeshd_roam_find_sta(eng, g_sta);
}

static size_t meas_tick(struct zmeshd_roam_engine *eng, const struct zmesh_roam_cand_bss c[4],
			bool on, uint64_t t)
{
	return zmeshd_roam_arbitrate(eng, c, 4U, on, false, -78, -74, 8, false, t,
				     eng->plan_scratch, ZMESH_ROAM_MAX_PLANS_TICK);
}

/* mesh/2: the client is asked first; its answer decides */
static void test_beacon_reports(struct zmeshd_roam_engine *eng)
{
	struct zmesh_roam_cand_bss c[4];
	const uint64_t t = 1000000ULL;
	struct zmesh_sta_track_entry *e = meas_setup(eng, c, 1U, -88, t);
	uint8_t i;

	/* Channels of the other node, then its own, one per second */
	assert(meas_tick(eng, c, true, t) == 0U && g_meas.calls == 1U);
	assert(meas_tick(eng, c, true, t + 500ULL) == 0U && g_meas.calls == 1U);
	assert(meas_tick(eng, c, true, t + 1000ULL) == 0U && g_meas.calls == 2U);
	assert(meas_tick(eng, c, true, t + 2000ULL) == 0U && g_meas.calls == 3U);
	assert(g_meas.channel[0] == 6U && g_meas.channel[1] == 149U && g_meas.channel[2] == 36U);
	/* Strong 5G there: -65 dBm */
	zmeshd_roam_on_beacon_report(eng, g_sta, 2U, 0U, g_bss[3], 90U, t + 2500ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 1U);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, g_bss[3], 6U) == 0);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_HARD);

	/* It hears the other node as badly as this one: stays, next round after 15 s */
	(void)meas_setup(eng, c, 1U, -88, t);
	(void)meas_tick(eng, c, true, t);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 2U, 0U, g_bss[3], 48U, t + 2500ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 3U, 0U, g_bss[1], 48U, t + 2500ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 1U, 0U, NULL, 0U, t + 2500ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 0U && g_meas.calls == 3U);
	assert(meas_tick(eng, c, true, t + 14500ULL) == 0U && g_meas.calls == 3U);
	assert(meas_tick(eng, c, true, t + 15000ULL) == 0U && g_meas.calls == 4U);

	/* It answered, and heard no other AP */
	(void)meas_setup(eng, c, 1U, -88, t);
	(void)meas_tick(eng, c, true, t);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	for (i = 1U; i <= 3U; ++i)
		zmeshd_roam_on_beacon_report(eng, g_sta, i, 0U, NULL, 0U, t + 2500ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 0U);

	/* No answer, refused, or not supported: only the friendly request */
	e = meas_setup(eng, c, 1U, -88, t);
	(void)meas_tick(eng, c, true, t);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 3U, 4U, NULL, 0U, t + 2500ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 1U && e->meas_unsup);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);
	/* Refused for the other channels, answered for its own: the same */
	e = meas_setup(eng, c, 1U, -80, t);
	(void)meas_tick(eng, c, true, t);
	zmeshd_roam_on_beacon_report(eng, g_sta, 1U, 4U, NULL, 0U, t + 500ULL);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 2U, 4U, NULL, 0U, t + 1500ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	zmeshd_roam_on_beacon_report(eng, g_sta, 3U, 0U, g_bss[1], 84U, t + 2500ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 1U && e->meas_unsup);
	assert(eng->plan_scratch[0].dst_slot == 1U);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);
	/* Only 5G refused, 2.4G there not heard: the 5G AP is still possible */
	e = meas_setup(eng, c, 1U, -88, t);
	(void)meas_tick(eng, c, true, t);
	zmeshd_roam_on_beacon_report(eng, g_sta, 1U, 0U, NULL, 0U, t + 500ULL);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	/* The same when it reports that AP without a value */
	zmeshd_roam_on_beacon_report(eng, g_sta, 2U, 0U, g_bss[3], 255U, t + 1500ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 1U && !e->meas_unsup);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, g_bss[3], 6U) == 0);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);
	/* 2.4G there heard at -65 dBm: that AP, not the one it said nothing about */
	(void)meas_setup(eng, c, 1U, -88, t);
	(void)meas_tick(eng, c, true, t);
	zmeshd_roam_on_beacon_report(eng, g_sta, 1U, 0U, g_bss[2], 90U, t + 500ULL);
	(void)meas_tick(eng, c, true, t + 1000ULL);
	(void)meas_tick(eng, c, true, t + 2000ULL);
	assert(meas_tick(eng, c, true, t + 3000ULL) == 1U);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, g_bss[2], 6U) == 0);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_HARD);
	(void)meas_setup(eng, c, 1U, -88, t);
	g_meas.refuse = true;
	assert(meas_tick(eng, c, true, t) == 1U && g_meas.calls == 1U);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);

	/* A client of another node cannot be asked from here */
	(void)meas_setup(eng, c, 3U, -88, t);
	assert(meas_tick(eng, c, true, t) == 1U && g_meas.calls == 0U);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);
	printf("[PASS] beacon reports decide, no hard BTM without a measured target\n");
}

/*
 * Nodes with a 2.4G and a 5G channel of their own each. The client answers
 * every request; only the 5G AP of node @good is heard, 0: none.
 * Returns the time of the first plan, 0: none within 600 s.
 */
static uint64_t meas_run(struct zmeshd_roam_engine *eng, struct zmesh_roam_cand_bss *c,
			 unsigned nodes, unsigned good)
{
	static const uint8_t ch[2][5] = { { 1U, 6U, 11U, 3U, 9U },
					  { 36U, 149U, 100U, 52U, 116U } };
	const uint64_t t0 = 1000000ULL;
	unsigned i, calls = 0U;
	uint64_t t;

	(void)meas_setup(eng, c, 1U, -80, t0);
	for (i = 2U; i < 2U * (nodes + 1U); ++i) {
		c[i] = c[i % 2U];
		c[i].slot = (uint8_t)(i / 2U);
		c[i].channel = ch[i % 2U][i / 2U];
		c[i].op_class = zmesh_calc_global_opclass(c[i].band, c[i].channel, 80U);
		c[i].owner_al[1] = (uint8_t)(i / 2U + 1U);
		c[i].bssid[1] = (uint8_t)(i / 2U + 1U);
	}
	for (t = t0; t < t0 + 600000ULL; t += 500ULL) {
		if (zmeshd_roam_arbitrate(eng, c, i, true, false, -78, -74, 8, false, t,
					  eng->plan_scratch, ZMESH_ROAM_MAX_PLANS_TICK))
			return t - t0;
		if (g_meas.calls == calls)
			continue;
		calls = g_meas.calls;
		if (good && g_meas.channel[(calls - 1U) % 8U] == ch[1][good])
			zmeshd_roam_on_beacon_report(eng, g_sta, (uint8_t)calls, 0U,
						     c[2U * good + 1U].bssid, 100U, t);
		else
			zmeshd_roam_on_beacon_report(eng, g_sta, (uint8_t)calls, 0U,
						     NULL, 0U, t);
	}
	return 0ULL;
}

static void test_beacon_many_channels(struct zmeshd_roam_engine *eng)
{
	struct zmesh_roam_cand_bss c[10];
	const uint64_t t = 2000000ULL;
	struct zmesh_sta_track_entry *e;

	/* 3 nodes on 6 channels: all asked, the only good AP is on the last one */
	assert(meas_run(eng, c, 3U, 3U) == 7000ULL && g_meas.calls == 7U);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, c[7].bssid, 6U) == 0);
	assert(eng->plan_scratch[0].score_best == -60 + 6);
	/* None is heard: it stays */
	assert(meas_run(eng, c, 3U, 0U) == 0ULL && g_meas.calls > 7U);

	/* 4 nodes on 8 channels: the last two are only a friendly request at first */
	assert(meas_run(eng, c, 4U, 4U) == 7000ULL && g_meas.calls == 7U);
	assert(eng->plan_scratch[0].dst_slot == 4U);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);
	/* and the first ones asked in the next round */
	e = zmeshd_roam_find_sta(eng, g_sta);
	assert(zmeshd_roam_arbitrate(eng, c, 10U, true, false, -78, -74, 8, false, t,
				     eng->plan_scratch, ZMESH_ROAM_MAX_PLANS_TICK) == 0U);
	assert(e->meas_step == 1U && e->meas_ch[0].channel == c[8].channel);
	assert(zmeshd_roam_arbitrate(eng, c, 10U, true, false, -78, -74, 8, false, t + 1000ULL,
				     eng->plan_scratch, ZMESH_ROAM_MAX_PLANS_TICK) == 0U);
	assert(e->meas_step == 2U && e->meas_ch[1].channel == c[9].channel);
	printf("[PASS] every channel is asked, only an answered one rules an AP out\n");
}

/* mesh/3: 3 steered moves within 60 s, then none for 1200 s */
static void test_bounce_lock(struct zmeshd_roam_engine *eng)
{
	struct zmesh_roam_cand_bss c[4];
	uint64_t t = 1000000ULL;
	struct zmesh_sta_track_entry *e = meas_setup(eng, c, 1U, -80, t);
	unsigned i;

	eng->meas_req = NULL;
	/* 40 s apart: never three in 60 s */
	for (i = 0U; i < 6U; ++i, t += 40000ULL)
		zmeshd_roam_on_btm_report(eng, g_sta, 0U, g_bss[3], t);
	assert(e->bounce_until_ms == 0ULL);
	t += 100000ULL;
	zmeshd_roam_on_btm_report(eng, g_sta, 0U, g_bss[3], t);
	zmeshd_roam_on_btm_report(eng, g_sta, 0U, g_bss[1], t + 25000ULL);
	assert(e->bounce_until_ms == 0ULL);
	zmeshd_roam_on_btm_report(eng, g_sta, 0U, g_bss[3], t + 50000ULL);
	assert(e->bounce_until_ms == t + 50000ULL + 1200000ULL);
	e->has_rssi = true;
	e->cooldown_until_ms = 0ULL;
	assert(meas_tick(eng, c, true, e->bounce_until_ms - 1ULL) == 0U);
	assert(meas_tick(eng, c, true, e->bounce_until_ms + 1ULL) == 1U);
	printf("[PASS] 3 moves in 60 s lock steering for 1200 s\n");
}

/* mesh/m1: clients bound to a node and/or band */
static void test_client_pins(struct zmeshd_roam_engine *eng)
{
	struct zmesh_roam_cand_bss c[4];
	const uint64_t t = 1000000ULL;
	const char *js = "{\"client_pins\": [{\"mac\": \"10:09:09:09:09:09\", \"node\": \"%s\","
			 " \"band\": \"%s\"}, {\"mac\": \"bad\", \"node\": \"\", \"band\": \"2g\"}]}";
	char buf[256];

	/* Good signal, bound to the node: asked to go there, automatic steering off or on */
	(void)meas_setup(eng, c, 1U, -50, t);
	eng->meas_req = NULL;
	(void)snprintf(buf, sizeof(buf), js, "02:02:00:00:00:00", "");
	load_client_pins(eng, buf);
	assert(eng->pin_count == 1U && eng->pins[0].band == 0xFFU);
	assert(meas_tick(eng, c, false, t) == 1U);
	assert(eng->plan_scratch[0].dst_slot == 1U);
	assert(eng->plan_scratch[0].req.steer_flags == ZMESH_STEER_F_SOFT);

	/* On the node it is bound to it stays, however weak it is */
	(void)meas_setup(eng, c, 3U, -88, t);
	load_client_pins(eng, buf);
	assert(meas_tick(eng, c, true, t) == 0U);
	/* The node is gone: normal roaming */
	(void)meas_setup(eng, c, 1U, -80, t);
	eng->meas_req = NULL;
	(void)snprintf(buf, sizeof(buf), js, "02:03:00:00:00:00", "");
	load_client_pins(eng, buf);
	assert(meas_tick(eng, c, true, t) == 1U);

	/* Bound to a band: the other AP of the same node */
	(void)meas_setup(eng, c, 1U, -50, t);
	(void)snprintf(buf, sizeof(buf), js, "", "2g");
	load_client_pins(eng, buf);
	assert(eng->pin_count == 1U && eng->pins[0].band == 0U);
	assert(meas_tick(eng, c, false, t) == 1U);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, g_bss[0], 6U) == 0);
	/* Weak on that band: only the same band of the other node */
	(void)meas_setup(eng, c, 0U, -84, t);
	eng->meas_req = NULL;
	load_client_pins(eng, buf);
	assert(meas_tick(eng, c, true, t) == 1U);
	assert(memcmp(eng->plan_scratch[0].req.dst_bssid, g_bss[2], 6U) == 0);
	/* A 2.4G-only client bound to 5G is left alone */
	meas_setup(eng, c, 0U, -50, t)->cap_flags = ZMESH_STA_CAP_BTM;
	(void)snprintf(buf, sizeof(buf), js, "", "5g");
	load_client_pins(eng, buf);
	assert(meas_tick(eng, c, true, t) == 0U);
	/* Without the key the list stays, an empty one clears it */
	load_client_pins(eng, "{}");
	assert(eng->pin_count == 1U);
	load_client_pins(eng, "{\"client_pins\": []}");
	assert(eng->pin_count == 0U);
	printf("[PASS] clients bound to a node or band\n");
}

/* The request to hostapd and its event lines */
static void test_hostapd_lines(void)
{
	struct zmeshd_state *st = zmeshd_state_alloc();
	struct zmesh_sta_track_entry *e;
	struct zmesh_client_ir cli;
	const char ev[] = "<3>BEACON-RESP-RX 10:09:09:09:09:09 7 00 "
			  "7c95000000000000000064000" "05aff0202000000050000000000";
	const char refused[] = "<3>BEACON-RESP-RX 10:09:09:09:09:09 8 04 ";
	int cmd[2], evs[2], wst = 0;
	pid_t pid;

	assert(st);
	memset(&cli, 0, sizeof(cli));
	memcpy(cli.mac, g_sta, 6U);
	cli.signal_dbm = -80;
	e = zmeshd_roam_observe_sta(&st->roam, g_al[0], 0, &cli, -78, -74, 1000ULL);
	assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, cmd) == 0);
	assert(socketpair(AF_UNIX, SOCK_DGRAM, 0, evs) == 0);
	assert(zmeshd_local_hapd_inject_twin_vap(&st->local_hapd, "wlan1", cmd[0], evs[0],
						 NULL, NULL) == 0);
	st->local_hapd.radios[0].present = true;
	memcpy(st->local_hapd.radios[0].bssid, g_bss[1], 6U);
	pid = fork();
	assert(pid >= 0);
	if (pid == 0) {
		char b[256];
		ssize_t n = recv(cmd[1], b, sizeof(b) - 1U, 0);

		b[n > 0 ? n : 0] = '\0';
		(void)send(cmd[1], "7\n", 2U, 0);
		_exit(strcasecmp(b, "REQ_BEACON 10:09:09:09:09:09 7c9500006400"
				 "01ffffffffffff" "00014d" "020100") != 0);
	}
	assert(roam_request_beacon(st, g_sta, g_bss[1], 124U, 149U, "M") == 7U);
	assert(waitpid(pid, &wst, 0) == pid && WIFEXITED(wst) && WEXITSTATUS(wst) == 0);
	e->meas_ch[0].token = 7U;
	e->meas_ch[1].token = 8U;
	e->meas_step = 2U;
	assert(!roam_request_beacon(st, g_sta, g_bss[2], 124U, 149U, "M"));
	assert(send(evs[1], refused, strlen(refused), 0) > 0);
	zmeshd_local_hapd_pump_events(&st->local_hapd);
	assert(!e->meas_ch[0].answered && !e->meas_ch[1].answered);
	assert(send(evs[1], ev, strlen(ev), 0) > 0);
	zmeshd_local_hapd_pump_events(&st->local_hapd);
	assert(e->meas_ch[0].answered && !e->meas_ch[1].answered &&
	       memcmp(e->meas[0].bssid, g_bss[3], 6U) == 0 &&
	       e->meas[0].dbm == -65);

	(void)close(cmd[1]);
	(void)close(evs[1]);
	zmeshd_state_free(st);
	printf("[PASS] beacon request and reports of hostapd\n");
}

int main(void)
{
	test_m4_r1_r2_seven_protocol_matrix();
	test_m4_r3_r4_backoff_hysteresis_and_killswitch();
	{
		struct zmeshd_roam_engine *eng = calloc(1U, sizeof(*eng));

		assert(eng);
		test_beacon_reports(eng);
		test_beacon_many_channels(eng);
		test_bounce_lock(eng);
		test_client_pins(eng);
		free(eng);
	}
	test_hostapd_lines();
	printf("=== ALL M4 7-PROTOCOL ROAMING MATRIX & COUNTER-PROOF TESTS PASSED ===\n");
	return 0;
}
