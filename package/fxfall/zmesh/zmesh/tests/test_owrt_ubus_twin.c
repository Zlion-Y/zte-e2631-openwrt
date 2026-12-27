/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_owrt_ubus_twin.c — Stage Z3 Real-Socket Digital-Twin & Counter-Proof Suite
 * Verifies proto_owrt_ubus.c against a multi-threaded non-blocking uhttpd-mod-ubus
 * digital twin over real kernel AF_UNIX socketpair streams under ASAN+UBSAN.
 */
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "zmesh_1905.h"
#include "zmeshd_ir.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

extern void zmesh_owrt_ubus_set_test_dialer(
	int (*fn)(const char *host, uint16_t port, void *ctx), void *ctx);

struct mock_ubus_srv {
	pthread_mutex_t lock;
	pthread_cond_t  cond;
	int             q_fds[64];
	size_t          q_head;
	size_t          q_tail;
	bool            stop;
	bool            expire_token_once;
	char            active_sid[36];
	unsigned        login_calls;
	unsigned        uci_set_calls;
	unsigned        uci_apply_calls;
	unsigned        uci_confirm_calls;
	unsigned        hostapd_ubus_calls;
	unsigned        hostapd_cli_calls;
	int             uci_mode;
	unsigned        denied_iwinfo_calls;
	int             fail_set;	/* ubus code of uci.set, 0 = works */
	int             apply_rc;
	bool            radio_off;	/* mode 3: 2.4G is switched off */
	bool            caps;		/* mode 3: iwinfo answers modes and channels */
	bool            shared_5g;	/* mode 3: a second 5G radio of the same phy */
	unsigned        chans_calls;
	char            radio_sets[2][512];
	bool            saw_bogus_iwinfo;
	char            last_uci_set_json[1024];
	char            first_uci_set_json[1024];
	char            last_uci_set_2g[512];
	char            last_uci_set_5g[512];
	char            last_cli_json[512];
};

static void sleep_ms(unsigned ms)
{
	struct timespec ts;
	ts.tv_sec = (time_t)(ms / 1000U);
	ts.tv_nsec = (long)((ms % 1000U) * 1000000UL);
	(void)nanosleep(&ts, NULL);
}

static int twin_dial_ubus(const char *host, uint16_t port, void *ctx)
{
	struct mock_ubus_srv *srv = (struct mock_ubus_srv *)ctx;
	int sv[2];

	(void)host;
	(void)port;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
		return -1;

	pthread_mutex_lock(&srv->lock);
	srv->q_fds[srv->q_tail % 64U] = sv[1];
	srv->q_tail++;
	pthread_cond_signal(&srv->cond);
	pthread_mutex_unlock(&srv->lock);
	return sv[0];
}

static void send_fragmented_http(int cfd, const char *json_body)
{
	char hdr[256];
	size_t blen = strlen(json_body);
	int hlen = snprintf(hdr, sizeof(hdr),
			    "HTTP/1.1 200 OK\r\n"
			    "Content-Type: application/json\r\n"
			    "Content-Length: %zu\r\n\r\n", blen);
	size_t split = blen / 2U;

	/* Deliberately fragment response into 4 separate stream writes (CP-Z3-03) */
	(void)send(cfd, hdr, (size_t)(hlen / 2), 0);
	sleep_ms(1U);
	(void)send(cfd, hdr + (hlen / 2), (size_t)(hlen - (hlen / 2)), 0);
	if (split > 0U)
		(void)send(cfd, json_body, split, 0);
	sleep_ms(1U);
	(void)send(cfd, json_body + split, blen - split, 0);
}

static void *mock_ubus_thread(void *arg)
{
	struct mock_ubus_srv *srv = (struct mock_ubus_srv *)arg;

	for (;;) {
		int cfd = -1;
		char req[4096];
		ssize_t n;
		size_t total = 0U;
		const char *body;
		char resp[4096];

		pthread_mutex_lock(&srv->lock);
		while (!srv->stop && srv->q_head == srv->q_tail)
			pthread_cond_wait(&srv->cond, &srv->lock);
		if (srv->stop && srv->q_head == srv->q_tail) {
			pthread_mutex_unlock(&srv->lock);
			break;
		}
		cfd = srv->q_fds[srv->q_head % 64U];
		srv->q_head++;
		pthread_mutex_unlock(&srv->lock);

		while (total + 1U < sizeof(req)) {
			n = recv(cfd, req + total, sizeof(req) - 1U - total, 0);
			if (n <= 0)
				break;
			total += (size_t)n;
			req[total] = '\0';
			if (strstr(req, "\r\n\r\n") != NULL && strchr(req, '}') != NULL)
				break;
		}
		req[total] = '\0';
		body = strstr(req, "\r\n\r\n");
		body = body ? (body + 4) : req;

		pthread_mutex_lock(&srv->lock);
		if (strstr(body, "\"session\",\"login\"") != NULL) {
			srv->login_calls++;
			if (strstr(body, "\"password\":\"QwrtRoot#2026\"") != NULL) {
				snprintf(srv->active_sid, sizeof(srv->active_sid),
					 "a1b2c3d4e5f60718293a4b5c6d7e8f%02u",
					 srv->login_calls & 0xFFU);
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
					 "{\"ubus_rpc_session\":\"%s\",\"timeout\":300}]}",
					 srv->active_sid);
			} else {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[6]}");
			}
		} else if (!srv->active_sid[0] || strstr(body, srv->active_sid) == NULL ||
			   srv->expire_token_once) {
			srv->expire_token_once = false;
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,"
				 "\"error\":{\"code\":-32002,\"message\":\"Access denied\"}}");
		} else if (strstr(body, "\"system\",\"board\"") != NULL) {
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
				 "{\"hostname\":\"JDCloud-AX1800\","
				 "\"model\":\"JDCloud AX1800 Pro\","
				 "\"board_name\":\"jdcloud,ax1800-pro\","
				 "\"release\":{\"distribution\":\"QWRT\","
				 "\"description\":\"QWRT 25.12.2 r26.12.05 @ QWRT\"}}]}");
		} else if (srv->uci_mode == 3 && strstr(body, "\"uci\",\"get\"") != NULL) {
			/* OpenWrt 19.07: hwmode, 5G first and on auto, guests after the main network */
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"values\":{"
				 "\"radio0\":{\".type\":\"wifi-device\",\"path\":\"pci0\",\"hwmode\":\"11a\",\"channel\":\"auto\",\"htmode\":\"VHT80\"},"
				 "\"radio1\":{\".type\":\"wifi-device\",\"hwmode\":\"11g\",\"channel\":\"auto\",\"htmode\":\"HT40\"},"
				 "\"main5\":{\".type\":\"wifi-iface\",\"device\":\"radio0\",\"mode\":\"ap\",\"ssid\":\"Main\"},"
				 "\"guest5\":{\".type\":\"wifi-iface\",\"device\":\"radio0\",\"mode\":\"ap\",\"ssid\":\"Guest\"},"
				 "%s"
				 "\"main2\":{\".type\":\"wifi-iface\",\"device\":\"radio1\",\"mode\":\"ap\",\"ssid\":\"Main\"}"
				 "}}]}", srv->shared_5g ?
				 "\"radio2\":{\".type\":\"wifi-device\",\"path\":\"pci0\",\"radio\":\"2\",\"band\":\"5g\"}," : "");
		} else if (srv->uci_mode == 3 && strstr(body, "\"network.wireless\",\"status\"") != NULL) {
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{"
				 "\"radio0\":{\"up\":true,\"disabled\":false,\"config\":{\"hwmode\":\"11a\",\"channel\":\"auto\",\"htmode\":\"VHT80\"},"
				 "\"interfaces\":[{\"section\":\"main5\",\"ifname\":\"wlan0\",\"config\":{\"mode\":\"ap\",\"ssid\":\"Main\"}},"
				 "{\"section\":\"guest5\",\"ifname\":\"wlan0-1\",\"config\":{\"mode\":\"ap\",\"ssid\":\"Guest\"}}]},"
				 "\"radio1\":{\"up\":%s,\"disabled\":%s,\"config\":{\"hwmode\":\"11g\",\"channel\":\"auto\",\"htmode\":\"HT40\"},"
				 "\"interfaces\":[{\"section\":\"main2\",%s\"config\":{\"mode\":\"ap\",\"ssid\":\"Main\"}}]}"
				 "}]}", srv->radio_off ? "false" : "true", srv->radio_off ? "true" : "false",
				 srv->radio_off ? "" : "\"ifname\":\"wlan1\",");
		} else if (srv->uci_mode == 3 && strstr(body, "\"iwinfo\",\"info\"") != NULL &&
			   strstr(body, "\"wlan1\"") != NULL) {
			srv->denied_iwinfo_calls++;
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,"
				 "\"error\":{\"code\":-32002,\"message\":\"Access denied\"}}");
		} else if (srv->uci_mode == 3 && strstr(body, "\"iwinfo\",\"freqlist\"") != NULL) {
			srv->chans_calls++;
			/* 100 is for clients only, 165 has no 80 MHz block */
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"results\":[%s]}]}",
				 !srv->caps ? "" : strstr(body, "\"wlan0\"") != NULL ?
				 "{\"channel\":1,\"mhz\":2412,\"restricted\":false},"
				 "{\"channel\":36,\"mhz\":5180,\"restricted\":false},"
				 "{\"channel\":40,\"mhz\":5200,\"restricted\":false},"
				 "{\"channel\":44,\"mhz\":5220,\"restricted\":false},"
				 "{\"channel\":48,\"mhz\":5240,\"restricted\":false},"
				 "{\"channel\":100,\"mhz\":5500,\"restricted\":true},"
				 "{\"channel\":165,\"mhz\":5825,\"restricted\":false}" :
				 "{\"channel\":6,\"mhz\":2437,\"restricted\":false}");
		} else if (srv->uci_mode == 3 && strstr(body, "\"iwinfo\",\"info\"") != NULL) {
			if (strstr(body, "\"wlan0\"") == NULL)
				srv->saw_bogus_iwinfo = true;
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
				 "{\"bssid\":\"68:DB:54:AA:11:35\",\"ssid\":\"Main\","
				 "\"channel\":100,\"txpower\":17,%s\"htmode\":\"EHT320\"}]}",
				 srv->caps ? "\"htmodes\":[\"HT20\",\"VHT20\",\"VHT40\",\"VHT80\",\"VHT160\"]," : "");
		} else if (strstr(body, "\"uci\",\"get\"") != NULL) {
			if (srv->uci_mode == 1) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"values\":{"
					 "\"wifi0\":{\".type\":\"wifi-device\",\"band\":\"2g\",\"channel\":\"6\",\"htmode\":\"HE40\"},"
					 "\"wifi1\":{\".type\":\"wifi-device\",\"band\":\"5g\",\"channel\":\"149\",\"htmode\":\"HE80\"},"
					 "\"ath0\":{\".type\":\"wifi-iface\",\"device\":\"wifi0\",\"mode\":\"ap\",\"ssid\":\"QWRT-2G\"},"
					 "\"ath1\":{\".type\":\"wifi-iface\",\"device\":\"wifi1\",\"mode\":\"ap\",\"ssid\":\"QWRT-5G\"}"
					 "}}]}");
			} else if (srv->uci_mode == 2) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"values\":{"
					 "\"radio0\":{\".type\":\"wifi-device\",\"band\":\"2g\",\"channel\":\"6\",\"htmode\":\"HE40\"},"
					 "\"radio1\":{\".type\":\"wifi-device\",\"band\":\"5g\",\"channel\":\"149\",\"htmode\":\"HE80\"},"
					 "\"default_radio0\":{\".type\":\"wifi-iface\",\"device\":\"radio0\",\"mode\":\"ap\",\"ssid\":\"OWRT-2G\"},"
					 "\"cfg033579\":{\".type\":\"wifi-iface\",\"device\":\"radio1\",\"mode\":\"ap\",\"ssid\":\"OWRT-5G\"}"
					 "}}]}");
			} else {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"values\":{"
					 "\"wifi0\":{\".type\":\"wifi-device\",\"band\":\"2g\",\"channel\":\"6\",\"htmode\":\"HE40\"},"
					 "\"wifi1\":{\".type\":\"wifi-device\",\"band\":\"5g\",\"channel\":\"149\",\"htmode\":\"HE80\"},"
					 "\"default_wifi0\":{\".type\":\"wifi-iface\",\"device\":\"wifi0\",\"mode\":\"ap\",\"ifname\":\"ath0\",\"ssid\":\"QWRT-2G\"},"
					 "\"default_wifi1\":{\".type\":\"wifi-iface\",\"device\":\"wifi1\",\"mode\":\"ap\",\"ifname\":\"ath1\",\"ssid\":\"QWRT-5G\"}"
					 "}}]}");
			}
		} else if (strstr(body, "\"network.wireless\",\"status\"") != NULL) {
			if (srv->uci_mode == 1) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{"
					 "\"wifi0\":{\"up\":true,\"config\":{\"band\":\"2g\",\"channel\":6,\"htmode\":\"HE40\"},"
					 "\"interfaces\":[{\"section\":\"ath0\",\"config\":{\"mode\":\"ap\",\"ssid\":\"QWRT-2G\"}}]},"
					 "\"wifi1\":{\"up\":true,\"config\":{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\"},"
					 "\"interfaces\":[{\"section\":\"ath1\",\"config\":{\"mode\":\"ap\",\"ssid\":\"QWRT-5G\"}}]}"
					 "}]}");
			} else if (srv->uci_mode == 2) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{"
					 "\"radio0\":{\"up\":true,\"config\":{\"band\":\"2g\",\"channel\":6,\"htmode\":\"HE40\"},"
					 "\"interfaces\":[{\"section\":\"default_radio0\",\"ifname\":\"phy0-ap0\",\"config\":{\"mode\":\"ap\",\"ssid\":\"OWRT-2G\"}}]},"
					 "\"radio1\":{\"up\":true,\"config\":{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\"},"
					 "\"interfaces\":[{\"section\":\"cfg033579\",\"ifname\":\"phy1-ap0\",\"config\":{\"mode\":\"ap\",\"ssid\":\"OWRT-5G\"}}]}"
					 "}]}");
			} else {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{"
					 "\"wifi0\":{\"up\":true,\"config\":{\"band\":\"2g\",\"channel\":6,\"htmode\":\"HE40\"},"
					 "\"interfaces\":[{\"section\":\"default_wifi0\",\"ifname\":\"ath0\",\"config\":{\"mode\":\"ap\",\"ssid\":\"QWRT-2G\"}}]},"
					 "\"wifi1\":{\"up\":true,\"config\":{\"band\":\"5g\",\"channel\":149,\"htmode\":\"HE80\"},"
					 "\"interfaces\":[{\"section\":\"default_wifi1\",\"ifname\":\"ath1\",\"config\":{\"mode\":\"ap\",\"ssid\":\"QWRT-5G\"}}]}"
					 "}]}");
			}
		} else if (strstr(body, "\"iwinfo\",\"info\"") != NULL) {
			if (strstr(body, "\"default_radio0\"") != NULL || strstr(body, "\"cfg033579\"") != NULL)
				srv->saw_bogus_iwinfo = true;
			if (strstr(body, "\"ath0\"") != NULL || strstr(body, "\"phy0-ap0\"") != NULL) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
					 "{\"bssid\":\"68:DB:54:AA:11:24\",\"ssid\":\"QWRT-2G\","
					 "\"channel\":6,\"txpower\":20,\"htmode\":\"HE40\"}]}");
			} else {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,"
					 "{\"bssid\":\"68:DB:54:AA:11:25\",\"ssid\":\"QWRT-5G\","
					 "\"channel\":149,\"txpower\":23,\"htmode\":\"HE80\"}]}");
			}
		} else if (strstr(body, "\"iwinfo\",\"assoclist\"") != NULL) {
			if (strstr(body, "\"ath1\"") != NULL) {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"results\":["
					 "{\"mac\":\"AA:BB:CC:00:11:22\",\"signal\":-51,"
					 "\"connected_time\":420,"
					 "\"tx\":{\"rate\":1200900},\"rx\":{\"rate\":866700}}"
					 "]}]}");
			} else {
				snprintf(resp, sizeof(resp),
					 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"results\":[]}]}");
			}
		} else if (strstr(body, "\"uci\",\"set\"") != NULL) {
			srv->uci_set_calls++;
			if (strstr(body, "\"section\":\"radio1\"") != NULL)
				snprintf(srv->radio_sets[0], sizeof(srv->radio_sets[0]), "%s", body);
			if (strstr(body, "\"section\":\"radio0\"") != NULL)
				snprintf(srv->radio_sets[1], sizeof(srv->radio_sets[1]), "%s", body);
			if (srv->uci_set_calls == 1U)
				snprintf(srv->first_uci_set_json,
					 sizeof(srv->first_uci_set_json), "%s", body);
			snprintf(srv->last_uci_set_json, sizeof(srv->last_uci_set_json), "%s", body);
			if (strstr(body, "\"ath0\"") != NULL)
				snprintf(srv->last_uci_set_2g, sizeof(srv->last_uci_set_2g), "%s", body);
			else if (strstr(body, "\"ath1\"") != NULL)
				snprintf(srv->last_uci_set_5g, sizeof(srv->last_uci_set_5g), "%s", body);
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[%d]}", srv->fail_set);
		} else if (strstr(body, "\"uci\",\"apply\"") != NULL) {
			assert(strstr(body, "\"rollback\":true") != NULL);
			srv->uci_apply_calls++;
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[%d]}", srv->apply_rc);
		} else if (strstr(body, "\"uci\",\"confirm\"") != NULL) {
			srv->uci_confirm_calls++;
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0]}");
		} else if (strstr(body, "\"hostapd.ath1\",\"bss_transition_request\"") != NULL) {
			srv->hostapd_ubus_calls++;
			/* Simulate QWRT qca-hostapd without libubus.so (-32000 Object not found) */
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,"
				 "\"error\":{\"code\":-32000,\"message\":\"Object not found\"}}");
		} else if (strstr(body, "\"file\",\"exec\"") != NULL) {
			srv->hostapd_cli_calls++;
			snprintf(srv->last_cli_json, sizeof(srv->last_cli_json), "%s", body);
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{\"code\":0}]}");
		} else {
			snprintf(resp, sizeof(resp),
				 "{\"jsonrpc\":\"2.0\",\"id\":1,\"result\":[0,{}]}");
		}
		pthread_mutex_unlock(&srv->lock);

		send_fragmented_http(cfd, resp);
		(void)close(cfd);
	}
	return NULL;
}

struct twin_host_env {
	struct zmesh_node_cred cred;
	bool                   unbound;
	unsigned               reported_clients;
	struct zmesh_client_ir last_cli;
};

static bool twin_get_cred(void *ctx, const uint8_t al_mac[6],
			  const char *mgmt_ip, struct zmesh_node_cred *out)
{
	struct twin_host_env *env = (struct twin_host_env *)ctx;
	(void)al_mac;
	(void)mgmt_ip;
	*out = env->cred;
	return true;
}

static bool twin_is_unbound(void *ctx, const uint8_t al_mac[6])
{
	struct twin_host_env *env = (struct twin_host_env *)ctx;
	(void)al_mac;
	return env->unbound;
}

static void twin_report_client(void *ctx, const uint8_t node_al[6],
			       const struct zmesh_client_ir *cli)
{
	struct twin_host_env *env = (struct twin_host_env *)ctx;
	(void)node_al;
	env->reported_clients++;
	env->last_cli = *cli;
}

int main(void)
{
	struct mock_ubus_srv srv;
	pthread_t tid;
	struct zmeshd_ir_ctx ir;
	struct twin_host_env henv;
	struct zmesh_mod_host_api hapi;
	struct zmesh_node_ir nd;
	struct zmesh_action_ir act;
	uint8_t lldp_buf[512];
	size_t lldp_len = 0U;
	struct zmesh_rx_frame rx;
	struct zmesh_ir_event ev;
	const uint8_t chassis_mac[6] = { 0x68, 0xDB, 0x54, 0xAA, 0x11, 0x22 };
	const uint8_t port_src_mac[6] = { 0x68, 0xDB, 0x54, 0xAA, 0x11, 0x23 };
	const uint8_t ipv4[4] = { 192, 168, 1, 2 };
	const uint8_t asus_oui[3] = { 0xF8, 0x32, 0xE4 };
	const uint8_t sta_mac[6] = { 0xAA, 0xBB, 0xCC, 0x00, 0x11, 0x22 };
	const uint8_t dst_bssid[6] = { 0x68, 0xDB, 0x54, 0xBB, 0x55, 0x66 };
	unsigned tick;

	/* A request that is dropped closes the socket while the twin answers */
	(void)signal(SIGPIPE, SIG_IGN);
	zmeshd_ir_init(&ir);
	zmeshd_ir_register_builtins(&ir);
	assert(zmeshd_ir_find_module(&ir, "owrt_ubus") != NULL);
	assert(zmeshd_ir_has_capability(&ir, ZMESH_MOD_CAP_AGENTLESS_L3));

	/* 1. Positive LLDP discovery + FG-ZIR-02 canonical Chassis MAC */
	assert(zmesh_lldp_build(lldp_buf, sizeof(lldp_buf), &lldp_len,
				chassis_mac, "eth0", 120U, "JDCloud-AX1800",
				"QWRT 25.12.2 r26.12.05 @ QWRT", ipv4,
				NULL, 0U, NULL, 0U) == ZMESH_OK);
	memset(&rx, 0, sizeof(rx));
	rx.ethertype = ZMESH_ETH_P_LLDP;
	memcpy(rx.src_mac, port_src_mac, 6U);
	rx.payload = lldp_buf;
	rx.payload_len = lldp_len;
	assert(zmeshd_ir_translate_rx(&ir, &rx, &ev) == ZMESH_OK);
	assert(strcmp(ev.source_proto, "owrt_ubus") == 0);
	assert(memcmp(ev.node.al_mac, chassis_mac, 6U) == 0);
	assert(strcmp(ev.node.vendor, "QWRT") == 0);
	assert(strcmp(ev.node.mgmt_ip, "192.168.1.2") == 0);

	/* 2. Counter-Proof CP-Z3-01 (FG-ZIR-03): F8:32:E4 LLDP yield & non-OpenWrt switch reject */
	assert(zmesh_lldp_build(lldp_buf, sizeof(lldp_buf), &lldp_len,
				chassis_mac, "eth0", 120U, "QWRT-QMesh",
				"QWRT 25.12.2 r26.12.20 @ QWRT", ipv4,
				asus_oui, 0x01U, (const uint8_t *)"RE", 2U) == ZMESH_OK);
	rx.payload_len = lldp_len;
	assert(zmeshd_ir_translate_rx(&ir, &rx, &ev) == ZMESH_ERR_UNSUPPORTED);

	assert(zmesh_lldp_build(lldp_buf, sizeof(lldp_buf), &lldp_len,
				chassis_mac, "Gi0/1", 120U, "CoreSwitch",
				"Cisco IOS Software, C2960", ipv4,
				NULL, 0U, NULL, 0U) == ZMESH_OK);
	rx.payload_len = lldp_len;
	assert(zmeshd_ir_translate_rx(&ir, &rx, &ev) == ZMESH_ERR_UNSUPPORTED);
	printf("[PASS] Stage Z3 LLDP Discovery + FG-ZIR-02 Chassis MAC + FG-ZIR-03 F8:32:E4 Yield\n");

	/* Start real kernel AF_UNIX socketpair digital-twin uhttpd-mod-ubus server */
	memset(&srv, 0, sizeof(srv));
	pthread_mutex_init(&srv.lock, NULL);
	pthread_cond_init(&srv.cond, NULL);
	zmesh_owrt_ubus_set_test_dialer(twin_dial_ubus, &srv);
	assert(pthread_create(&tid, NULL, mock_ubus_thread, &srv) == 0);

	memset(&nd, 0, sizeof(nd));
	memcpy(nd.al_mac, chassis_mac, 6U);
	snprintf(nd.proto_id, sizeof(nd.proto_id), "owrt_ubus");

	memset(&henv, 0, sizeof(henv));
	snprintf(henv.cred.host, sizeof(henv.cred.host), "twin:192.168.1.2");
	snprintf(henv.cred.username, sizeof(henv.cred.username), "root");
	snprintf(henv.cred.password, sizeof(henv.cred.password), "WrongPassword!");
	henv.cred.has_explicit = true;

	memset(&hapi, 0, sizeof(hapi));
	snprintf(hapi.ssid, sizeof(hapi.ssid), "ZMesh\"Lab;$(reboot)");
	snprintf(hapi.passphrase, sizeof(hapi.passphrase), "Key'With$Special!2026");
	hapi.akm_mask = ZMESH_AKM_PSK2_SAE;
	hapi.host_ctx = &henv;
	hapi.get_node_cred = twin_get_cred;
	hapi.is_node_unbound = twin_is_unbound;
	hapi.report_client = twin_report_client;

	/* 3. Counter-Proof CP-Z3-02 (FG-ZIR-08): Wrong password must lock after 1 attempt */
	for (tick = 0U; tick < 10U; ++tick) {
		hapi.now_ms = zmesh_mono_ms() + (uint64_t)tick * 1000ULL;
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
		sleep_ms(4U);
	}
	pthread_mutex_lock(&srv.lock);
	assert(srv.login_calls == 1U);
	pthread_mutex_unlock(&srv.lock);
	assert(nd.need_re_pair && !nd.encrypted_ready);
	assert(strcmp(nd.tx_status, "auth_failed") == 0);
	printf("[PASS] Stage Z3 CP-Z3-02 (FG-ZIR-08): Single-attempt auth_failed lockout verified\n");

	/* 4. Update password -> Adopt -> Fragmented HTTP multi-step probe & STA telemetry */
	snprintf(henv.cred.password, sizeof(henv.cred.password), "QwrtRoot#2026");
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_ADOPT;
	hapi.now_ms = zmesh_mono_ms();
	assert(zmeshd_ir_exec_action(&ir, &hapi, &nd, &act) == ZMESH_OK);
	for (tick = 0U; tick < 30U && henv.reported_clients == 0U; ++tick) {
		sleep_ms(5U);
		hapi.now_ms = zmesh_mono_ms();
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
	}
	assert(nd.encrypted_ready && !nd.need_re_pair);
	assert(strcmp(nd.model, "JDCloud AX1800 Pro") == 0);
	assert(nd.radio_count == 2U);
	assert(henv.reported_clients >= 1U);
	assert(henv.last_cli.signal_dbm == -51);
	assert(henv.last_cli.tx_mbps == 1201U && henv.last_cli.rx_mbps == 867U);
	printf("[PASS] Stage Z3 Fragmented HTTP ubus Probe: 2 Radios + STA RSSI/Rate Telemetry\n");

	/*
	 * 5. Positive + CP-Z3-04 (FG-ZIR-09/10): Shell-safe uci.set + 2PC uci.apply -> uci.confirm.
	 * Dual-band unification off: the 5G section gets the 5G SSID/key/AKM.
	 */
	hapi.split_band = true;
	snprintf(hapi.ssid_5g, sizeof(hapi.ssid_5g), "ZMesh-5G\"Lab");
	snprintf(hapi.passphrase_5g, sizeof(hapi.passphrase_5g), "Key5G-Only-2026");
	hapi.akm_mask_5g = ZMESH_AKM_PSK2;
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_WIRELESS_SYNC;
	hapi.now_ms = zmesh_mono_ms();
	assert(zmeshd_ir_exec_action(&ir, &hapi, &nd, &act) == ZMESH_OK);
	for (tick = 0U; tick < 100U; ++tick) {
		unsigned ap_cnt;
		sleep_ms(5U);
		hapi.now_ms = zmesh_mono_ms();
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
		pthread_mutex_lock(&srv.lock);
		ap_cnt = srv.uci_apply_calls;
		pthread_mutex_unlock(&srv.lock);
		if (ap_cnt > 0U && strcmp(nd.tx_status, "2pc_applied") == 0)
			break;
	}
	pthread_mutex_lock(&srv.lock);
	assert(srv.uci_set_calls == 2U);
	assert(srv.uci_apply_calls == 1U);
	assert(strstr(srv.first_uci_set_json, "ZMesh\\\"Lab;$(reboot)") != NULL);
	assert(strstr(srv.first_uci_set_json, "\"encryption\":\"sae-mixed\"") != NULL);
	assert(strstr(srv.first_uci_set_json, "Key5G-Only-2026") == NULL);
	assert(strstr(srv.last_uci_set_json, "\"ssid\":\"ZMesh-5G\\\"Lab\"") != NULL);
	assert(strstr(srv.last_uci_set_json, "\"key\":\"Key5G-Only-2026\"") != NULL);
	assert(strstr(srv.last_uci_set_json, "\"encryption\":\"psk2+ccmp\"") != NULL);
	pthread_mutex_unlock(&srv.lock);

	/* Next tick executes uci.confirm({}) to seal 2PC */
	for (tick = 0U; tick < 100U; ++tick) {
		unsigned cf_cnt;
		sleep_ms(5U);
		hapi.now_ms = zmesh_mono_ms();
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
		pthread_mutex_lock(&srv.lock);
		cf_cnt = srv.uci_confirm_calls;
		pthread_mutex_unlock(&srv.lock);
		if (cf_cnt > 0U && strcmp(nd.tx_status, "synced") == 0)
			break;
	}
	assert(strcmp(nd.tx_status, "synced") == 0);
	printf("[PASS] Stage Z3 2PC Wireless Sync: Escaped SSID + uci.apply(rollback) + uci.confirm\n");

	/* 6. CP-Z3-05: Token expiry (-32002) auto-renewal + qca-hostapd (-32000) CLI BTM fallback */
	pthread_mutex_lock(&srv.lock);
	srv.expire_token_once = true;
	pthread_mutex_unlock(&srv.lock);
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_STEER;
	act.band = 1U;
	memcpy(act.sta_mac, sta_mac, 6U);
	memcpy(act.target_bssid, dst_bssid, 6U);
	act.disassoc_timer = 120U;
	hapi.now_ms = zmesh_mono_ms();
	assert(zmeshd_ir_exec_action(&ir, &hapi, &nd, &act) == ZMESH_OK);
	for (tick = 0U; tick < 100U; ++tick) {
		unsigned cli_cnt;
		sleep_ms(5U);
		hapi.now_ms = zmesh_mono_ms();
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
		pthread_mutex_lock(&srv.lock);
		cli_cnt = srv.hostapd_cli_calls;
		pthread_mutex_unlock(&srv.lock);
		if (cli_cnt > 0U && strcmp(nd.tx_status, "steered") == 0)
			break;
	}
	pthread_mutex_lock(&srv.lock);
	assert(srv.login_calls == 3U); /* 1 failed + 1 adopt + 1 auto-renew */
	assert(srv.hostapd_ubus_calls == 1U);
	assert(srv.hostapd_cli_calls == 1U);
	assert(strstr(srv.last_cli_json, "\"/usr/sbin/hostapd_cli\"") != NULL);
	assert(strstr(srv.last_cli_json, "\"bss_tm_req\"") != NULL);
	pthread_mutex_unlock(&srv.lock);
	assert(strcmp(nd.tx_status, "steered") == 0);
	printf("[PASS] Stage Z3 CP-Z3-05: -32002 Token Renewal + -32000 hostapd_cli BTM Fallback\n");

	/* 7. CP-Z3-06 (FG-ZIR-05): Unbind wipes peer state & blocks passive polling */
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_UNBIND;
	assert(zmeshd_ir_exec_action(&ir, &hapi, &nd, &act) == ZMESH_OK);
	henv.unbound = true;
	{
		unsigned prev_logins;
		pthread_mutex_lock(&srv.lock);
		prev_logins = srv.login_calls;
		pthread_mutex_unlock(&srv.lock);
		hapi.now_ms = zmesh_mono_ms() + 60000ULL;
		zmeshd_ir_dispatch_tick(&ir, &hapi, &nd, 1U);
		sleep_ms(5U);
		pthread_mutex_lock(&srv.lock);
		assert(srv.login_calls == prev_logins);
		pthread_mutex_unlock(&srv.lock);
	}
	printf("[PASS] Stage Z3 CP-Z3-06 (FG-ZIR-05): Unbind session wipe & non-resurrection verified\n");

	/* 8. CP-Z3-07 (#391 + #386): QWRT node without UCI/status ifname (section=ath0/ath1)
	 *    + split-band 2.4G/5G WIRELESS_SYNC */
	{
		struct zmesh_node_ir qnd;
		const uint8_t qmac[6] = { 0x68, 0xDB, 0x54, 0xBB, 0x22, 0x01 };
		int k;

		memset(&qnd, 0, sizeof(qnd));
		memcpy(qnd.al_mac, qmac, 6U);
		snprintf(qnd.proto_id, sizeof(qnd.proto_id), "owrt_ubus");
		snprintf(qnd.mgmt_ip, sizeof(qnd.mgmt_ip), "192.168.1.89");
		qnd.online = true;
		henv.unbound = false;
		pthread_mutex_lock(&srv.lock);
		srv.uci_mode = 1;
		srv.saw_bogus_iwinfo = false;
		srv.last_uci_set_2g[0] = '\0';
		srv.last_uci_set_5g[0] = '\0';
		pthread_mutex_unlock(&srv.lock);
		for (k = 0; k < 40 && (qnd.radio_count < 2U || zmesh_mac_is_zero(qnd.radios[0].bssid) || zmesh_mac_is_zero(qnd.radios[1].bssid)); ++k) {
			sleep_ms(5U);
			hapi.now_ms = zmesh_mono_ms();
			zmeshd_ir_dispatch_tick(&ir, &hapi, &qnd, 1U);
		}
		assert(qnd.radio_count >= 2U);
		assert(strcmp(qnd.radios[0].ifname, "ath0") == 0);
		assert(strcmp(qnd.radios[1].ifname, "ath1") == 0);
		assert(!zmesh_mac_is_zero(qnd.radios[0].bssid));
		assert(!zmesh_mac_is_zero(qnd.radios[1].bssid));

		/* Split-band WIRELESS_SYNC writes Home-2G to ath0 and Home-5G to ath1 */
		hapi.split_band = true;
		snprintf(hapi.ssid, sizeof(hapi.ssid), "Home-2G");
		snprintf(hapi.ssid_5g, sizeof(hapi.ssid_5g), "Home-5G");
		snprintf(hapi.passphrase_5g, sizeof(hapi.passphrase_5g), "pass5g5g");
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_WIRELESS_SYNC;
		hapi.now_ms = zmesh_mono_ms();
		assert(zmeshd_ir_exec_action(&ir, &hapi, &qnd, &act) == ZMESH_OK);
		for (k = 0; k < 40 && strcmp(qnd.tx_status, "synced") != 0; ++k) {
			sleep_ms(5U);
			hapi.now_ms = zmesh_mono_ms();
			zmeshd_ir_dispatch_tick(&ir, &hapi, &qnd, 1U);
		}
		pthread_mutex_lock(&srv.lock);
		assert(strstr(srv.last_uci_set_2g, "\"Home-2G\"") != NULL);
		assert(strstr(srv.last_uci_set_5g, "\"Home-5G\"") != NULL);
		assert(strstr(srv.last_uci_set_5g, "\"pass5g5g\"") != NULL);
		pthread_mutex_unlock(&srv.lock);
		/* The twin serves one request after the other: leave none open */
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_UNBIND;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &qnd, &act) == ZMESH_OK);
		printf("[PASS] Stage Z3 CP-Z3-07 (#391/#386): QWRT section-name fallback (ath0/ath1) + split-band sync verified\n");
	}

	/* 9. CP-Z3-08 (#391 anti-regression): Standard OpenWrt default_radio0/cfg033579 never sent to iwinfo */
	{
		struct zmesh_node_ir ond;
		const uint8_t omac[6] = { 0x68, 0xDB, 0x54, 0xCC, 0x33, 0x01 };
		int k;

		memset(&ond, 0, sizeof(ond));
		memcpy(ond.al_mac, omac, 6U);
		snprintf(ond.proto_id, sizeof(ond.proto_id), "owrt_ubus");
		snprintf(ond.mgmt_ip, sizeof(ond.mgmt_ip), "192.168.1.90");
		ond.online = true;
		pthread_mutex_lock(&srv.lock);
		srv.uci_mode = 2;
		srv.saw_bogus_iwinfo = false;
		pthread_mutex_unlock(&srv.lock);
		for (k = 0; k < 40 && (ond.radio_count < 2U || zmesh_mac_is_zero(ond.radios[0].bssid) || zmesh_mac_is_zero(ond.radios[1].bssid)); ++k) {
			sleep_ms(5U);
			hapi.now_ms = zmesh_mono_ms();
			zmeshd_ir_dispatch_tick(&ir, &hapi, &ond, 1U);
		}
		pthread_mutex_lock(&srv.lock);
		assert(!srv.saw_bogus_iwinfo);
		pthread_mutex_unlock(&srv.lock);
		assert(ond.radio_count >= 2U);
		assert(strcmp(ond.radios[0].ifname, "phy0-ap0") == 0);
		assert(strcmp(ond.radios[1].ifname, "phy1-ap0") == 0);
		/* The twin serves one request after the other: leave none open */
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_UNBIND;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &ond, &act) == ZMESH_OK);
		printf("[PASS] Stage Z3 CP-Z3-08 (#391): Standard OpenWrt default_radio0/cfg033579 isolation & phy0-ap0 verified\n");
	}

	/* 10. hwmode instead of band, guest network, refused iwinfo; radio settings; failed writes */
	{
		struct zmesh_node_ir hnd;
		const uint8_t hmac[6] = { 0x68, 0xDB, 0x54, 0xDD, 0x44, 0x01 };
		struct zmesh_radio_ir *r2 = NULL, *r5 = NULL;
		unsigned logins, denied, sets, k;
		uint64_t skew = 0ULL;

#define RUN_UNTIL(cond, step) do { \
		for (k = 0U; k < 200U && !(cond); ++k) { \
			sleep_ms(3U); \
			skew += (step); \
			hapi.now_ms = zmesh_mono_ms() + skew; \
			zmeshd_ir_dispatch_tick(&ir, &hapi, &hnd, 1U); \
		} \
		assert(cond); \
	} while (0)
#define SRV(x) ({ __typeof__(srv.x) v_; pthread_mutex_lock(&srv.lock); v_ = srv.x; \
		  pthread_mutex_unlock(&srv.lock); v_; })

		memset(&hnd, 0, sizeof(hnd));
		memcpy(hnd.al_mac, hmac, 6U);
		snprintf(hnd.proto_id, sizeof(hnd.proto_id), "owrt_ubus");
		snprintf(hapi.ssid, sizeof(hapi.ssid), "Main");
		hapi.split_band = false;
		pthread_mutex_lock(&srv.lock);
		srv.uci_mode = 3;
		srv.saw_bogus_iwinfo = false;
		logins = srv.login_calls;
		pthread_mutex_unlock(&srv.lock);

		/* A refused step costs one login and does not stop the others */
		RUN_UNTIL(hnd.port_count == 0U && strcmp(hnd.tx_status, "synced") == 0, 0U);
		assert(hnd.radio_count == 2U);
		r5 = &hnd.radios[hnd.radios[0].band == 1U ? 0 : 1];
		r2 = &hnd.radios[hnd.radios[0].band == 1U ? 1 : 0];
		assert(r5->band == 1U && r2->band == 0U);
		assert(strcmp(r5->ifname, "wlan0") == 0 && strcmp(r5->ssid, "Main") == 0);
		assert(!SRV(saw_bogus_iwinfo));
		assert(SRV(login_calls) == logins + 2U && !hnd.need_re_pair);
		/* Measured values are measured, the others unknown; the settings are apart */
		assert(r5->channel == 100U && r5->bw_mhz == 320U && r5->txpower == 17);
		assert((r5->valid & (ZMESH_RV_CHANNEL | ZMESH_RV_BW | ZMESH_RV_TXPOWER)) ==
		       (ZMESH_RV_CHANNEL | ZMESH_RV_BW | ZMESH_RV_TXPOWER));
		assert(r5->cfg_known && r5->cfg_channel == 0U && strcmp(r5->cfg_htmode, "VHT80") == 0);
		assert(r2->channel == 0U && r2->bw_mhz == 0U && r2->htmode[0] == '\0');
		assert((r2->valid & ZMESH_RV_CHANNEL) == 0U && strcmp(r2->cfg_htmode, "HT40") == 0);

		/* Next round: refused again, but no new login */
		denied = SRV(denied_iwinfo_calls);
		RUN_UNTIL(SRV(denied_iwinfo_calls) > denied, 100U);
		assert(SRV(login_calls) == logins + 2U);

		/* Only given fields are written, and only what is possible is taken */
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_RADIO_CFG;
		act.band = 1U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_INVAL);
		act.set = ZMESH_SET_HTMODE | ZMESH_SET_POWER_LEVEL;
		snprintf(act.htmode, sizeof(act.htmode), "VHT40");
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_UNSUPPORTED);
		act.set = ZMESH_SET_TXPOWER;	/* 0 dBm: the default */
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_UNSUPPORTED);
		act.set = ZMESH_SET_HTMODE;
		act.subband = 1U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_UNSUPPORTED);
		act.subband = 0U;
		act.set |= ZMESH_SET_CHANNEL;
		act.channel = 6U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_INVAL);
		/* Nothing is written while the node has not said what the radio can do */
		act.set = ZMESH_SET_HTMODE;
		sets = SRV(uci_set_calls);
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_NOT_READY);
		act.set = ZMESH_SET_CHANNEL;
		act.channel = 36U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_NOT_READY);
		pthread_mutex_lock(&srv.lock);
		srv.caps = true;
		denied = srv.chans_calls;
		pthread_mutex_unlock(&srv.lock);
		RUN_UNTIL(r5->modes != 0U && r5->chans != 0U && r2->chans != 0U, 1000U);
		/* Not again and again: 30 s without an answer, 5 minutes with one */
		assert(SRV(chans_calls) <= denied + 3U);
		assert(r5->chans == (0xFULL | (1ULL << 24)));
		/* Channel, mode and width of this radio, also with what it has (VHT80) */
		act.channel = 52U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_CHANNEL);
		act.channel = 100U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_CHANNEL);
		act.channel = 165U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_CHANNEL);
		act.set = ZMESH_SET_HTMODE;
		snprintf(act.htmode, sizeof(act.htmode), "HE40");
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_MODE);
		act.set |= ZMESH_SET_CHANNEL;
		act.channel = 36U;
		snprintf(act.htmode, sizeof(act.htmode), "VHT160");
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_MODE);
		assert(SRV(uci_set_calls) == sets && !SRV(radio_sets[1][0]));

		act.set = ZMESH_SET_HTMODE;
		snprintf(act.htmode, sizeof(act.htmode), "VHT40");
		sets = SRV(uci_confirm_calls);
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);
		RUN_UNTIL(SRV(radio_sets[1][0]) && SRV(uci_confirm_calls) > sets &&
			  strcmp(hnd.tx_status, "synced") == 0, 50U);
		act.band = 0U;
		act.set = ZMESH_SET_CHANNEL | ZMESH_SET_DISABLED;
		act.channel = 0U;
		act.disabled = true;
		sets = SRV(uci_confirm_calls);
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);
		RUN_UNTIL(SRV(radio_sets[0][0]) &&
			  strcmp(hnd.tx_status, "2pc_applied") == 0, 0U);
		/* The confirm waits for the radio, the rollback guards the change */
		for (k = 0U; k < 20U; ++k) {
			sleep_ms(3U);
			hapi.now_ms = zmesh_mono_ms() + skew;
			zmeshd_ir_dispatch_tick(&ir, &hapi, &hnd, 1U);
		}
		assert(SRV(uci_confirm_calls) == sets);
		RUN_UNTIL(SRV(uci_confirm_calls) > sets, 50U);
		pthread_mutex_lock(&srv.lock);
		assert(strstr(srv.radio_sets[1], "\"values\":{\"htmode\":\"VHT40\"}") != NULL);
		assert(strstr(srv.radio_sets[0], "\"values\":{\"channel\":\"auto\",\"disabled\":\"1\"}") != NULL);
		srv.radio_off = true;
		pthread_mutex_unlock(&srv.lock);

		/* Switched off: shown so, the interface that is gone is not asked for */
		RUN_UNTIL(r2->disabled, 100U);
		assert(!r2->up && (r2->valid & ZMESH_RV_STATE) != 0U);
		denied = SRV(denied_iwinfo_calls);
		RUN_UNTIL((r5->valid & ZMESH_RV_STA) != 0U && k > 100U, 100U);
		assert(SRV(denied_iwinfo_calls) == denied);

		/* No changes: in sync. Refused: given up after three tries, telemetry goes on */
		RUN_UNTIL(strcmp(hnd.tx_status, "synced") == 0, 0U);
		snprintf(hnd.tx_status, sizeof(hnd.tx_status), "test");
		pthread_mutex_lock(&srv.lock);
		srv.apply_rc = 5;
		pthread_mutex_unlock(&srv.lock);
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);
		RUN_UNTIL(strcmp(hnd.tx_status, "synced") == 0, 0U);
		pthread_mutex_lock(&srv.lock);
		srv.fail_set = 4;
		sets = srv.uci_set_calls;
		pthread_mutex_unlock(&srv.lock);
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);
		RUN_UNTIL(strcmp(hnd.tx_status, "apply_failed") == 0, 200U);
		assert(SRV(uci_set_calls) == sets + 3U);
		r5->valid = 0U;
		RUN_UNTIL((r5->valid & ZMESH_RV_CHANNEL) != 0U, 100U);
		assert(SRV(uci_set_calls) == sets + 3U);
		/* The twin serves one request after the other: leave none open */
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_UNBIND;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);

		/* Two 5G radios of one phy: whose channels these are is not known */
		pthread_mutex_lock(&srv.lock);
		srv.fail_set = 0;
		srv.apply_rc = 0;
		srv.shared_5g = true;
		pthread_mutex_unlock(&srv.lock);
		memset(&hnd, 0, sizeof(hnd));
		memcpy(hnd.al_mac, hmac, 6U);
		snprintf(hnd.proto_id, sizeof(hnd.proto_id), "owrt_ubus");
		RUN_UNTIL(hnd.radio_count == 2U && hnd.radios[hnd.radios[0].band == 1U ? 0 : 1].modes != 0U &&
			  hnd.radios[hnd.radios[0].band == 1U ? 1 : 0].chans != 0U, 100U);
		assert(hnd.radios[hnd.radios[0].band == 1U ? 0 : 1].chans == 0U);
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_RADIO_CFG;
		act.band = 1U;
		act.set = ZMESH_SET_CHANNEL;
		act.channel = 36U;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_ERR_UNSUPPORTED);
		memset(&act, 0, sizeof(act));
		act.kind = ZMESH_ACT_UNBIND;
		assert(zmeshd_ir_exec_action(&ir, &hapi, &hnd, &act) == ZMESH_OK);
		printf("[PASS] Stage Z3 CP-Z3-09: hwmode, guest network, refused steps, radio settings, failed writes\n");
	}

	pthread_mutex_lock(&srv.lock);
	srv.stop = true;
	pthread_cond_signal(&srv.cond);
	pthread_mutex_unlock(&srv.lock);
	(void)pthread_join(tid, NULL);
	pthread_mutex_destroy(&srv.lock);
	pthread_cond_destroy(&srv.cond);
	zmesh_owrt_ubus_set_test_dialer(NULL, NULL);
	zmeshd_ir_destroy(&ir);
	printf("[PASS] All Stage Z3 (proto_owrt_ubus) Digital-Twin & Counter-Proof Tests Passed!\n");
	return 0;
}
