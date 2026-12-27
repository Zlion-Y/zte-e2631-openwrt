// SPDX-License-Identifier: GPL-2.0-only
/*
 * RoomPON in the zte_oem module, driven as zmeshd drives it (host API,
 * pollfd hooks, zmesh.mod.call): config gating, slave registration over
 * TCP, zmesh node bridging, the exec_action table and the call tickets.
 *   make -f Makefile.standalone ZMESH_ZTE_ROOMPON=1 test
 * Needs 127.0.0.2 on lo (any Linux). All MAC/SN values are fake.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <json-c/json.h>

#include "rp_proto.h"
#include "zmesh_mod_abi.h"
#include "zte_roompon.h"

static int fails, passes;

static char resp[65536];

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s (last answer %.300s)\n", \
	__FILE__, __LINE__, #c, resp); fails++; } else passes++; } while (0)

#define PORT 33103	/* not 23003: runs beside other tests */

static char run_dir[128];
static struct zmesh_mod_host_api host;
static struct zmesh_node_ir nodes[8];
static size_t n_nodes;
static bool admit = true;
static int n_clients, n_reports, n_drops, n_prunes;

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000U + (uint64_t)ts.tv_nsec / 1000000U;
}

static struct zmesh_node_ir *h_find(void *ctx, const uint8_t al[6])
{
	size_t i;

	(void)ctx;
	for (i = 0; i < n_nodes; i++)
		if (!memcmp(nodes[i].al_mac, al, 6))
			return &nodes[i];
	return NULL;
}

static struct zmesh_node_ir *h_add(void *ctx, const uint8_t al[6], const char *proto)
{
	struct zmesh_node_ir *n = h_find(ctx, al);

	if (n || n_nodes >= 8)
		return n;
	n = &nodes[n_nodes++];
	memset(n, 0, sizeof(*n));
	memcpy(n->al_mac, al, 6);
	snprintf(n->proto_id, sizeof(n->proto_id), "%s", proto);
	return n;
}

static bool h_admitted(void *ctx, const uint8_t mac[6])
{
	(void)ctx; (void)mac;
	return admit;
}

static void h_client(void *ctx, const uint8_t al[6], const struct zmesh_client_ir *c)
{
	(void)ctx; (void)al;
	n_reports++;
	if (c->source_bit == ZMESH_CLI_SRC_OEM_WIFI && c->signal_dbm == -55)
		n_clients++;
}

static void h_drop(void *ctx, const uint8_t al[6], const uint8_t sta[6], uint8_t mask)
{
	(void)ctx; (void)al;
	if ((mask & ZMESH_CLI_SRC_OEM_WIFI) && sta[0] == 0xa1)
		n_drops++;
}

/* what update_client was last given for a station of the 5G / 2.4G list below */
static struct zmesh_client_ir upd5, upd2;
static int n_updates;

static void h_update(void *ctx, const uint8_t al[6], const struct zmesh_client_ir *c)
{
	(void)ctx; (void)al;
	n_updates++;
	if (c->mac[5] == 0xd5)
		upd5 = *c;
	else if (c->mac[5] == 0xd2)
		upd2 = *c;
}

static void h_prune(void *ctx, const uint8_t al[6], uint8_t mask, uint64_t min_seen)
{
	(void)ctx; (void)al;
	if ((mask & ZMESH_CLI_SRC_OEM_WIFI) && min_seen == UINT64_MAX)
		n_prunes++;
}

/* one zmeshd loop round: module fds polled, then dispatched */
static void pump(int ms)
{
	uint64_t end = now_ms() + (uint64_t)ms;

	do {
		struct pollfd p[64];
		int tmo = 50;
		size_t n = zte_roompon_fill_pollfds(p, 64, &tmo);

		if (tmo > 50 || tmo < 0)
			tmo = 50;
		if (poll(p, n, tmo) <= 0)
			for (size_t i = 0; i < n; i++)
				p[i].revents = 0;
		host.now_ms = now_ms();
		zte_roompon_on_pollfds(&host, p, n);
	} while (now_ms() < end);
}

static void write_conf(const char *js)
{
	char path[200];
	FILE *f;

	snprintf(path, sizeof(path), "%s/roompon-conf.json", run_dir);
	f = fopen(path, "w");
	if (f) {
		fputs(js, f);
		fclose(f);
	}
	host.conf_gen++;
}

static int call(const char *params)
{
	char req[4096];

	snprintf(req, sizeof(req),
		 "{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"zmesh.mod.call\","
		 "\"module\":\"zte_oem\",\"params\":%s}", params);
	return zte_roompon_ipc(&host, req, strlen(req), resp, sizeof(resp));
}

/* the number after "key": in resp, -1 when absent */
static long num(const char *key)
{
	char k[64];
	const char *p;

	snprintf(k, sizeof(k), "\"%s\":", key);
	p = strstr(resp, k);
	return p ? strtol(p + strlen(k), NULL, 10) : -1;
}

/*
 * A JSON Post as the G1615 sends it (type 1), answer read while pumping for
 * up to ms. Returns the bytes in ans once the whole frame is in, else 0; -1
 * when it was not sent.
 */
static int post_read(const char *js, char *ans, size_t cap, int ms)
{
	struct sockaddr_in src = { .sin_family = AF_INET }, dst = { .sin_family = AF_INET };
	const uint8_t *u = (const uint8_t *)ans;
	uint8_t hdr[5];
	size_t len = strlen(js), got = 0, want = 5;
	uint64_t end;
	int fd = socket(AF_INET, SOCK_STREAM, 0);

	inet_pton(AF_INET, "127.0.0.2", &src.sin_addr);
	inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
	dst.sin_port = htons(PORT);
	if (fd < 0 || bind(fd, (struct sockaddr *)&src, sizeof(src)) ||
	    connect(fd, (struct sockaddr *)&dst, sizeof(dst))) {
		if (fd >= 0)
			close(fd);
		return -1;
	}
	hdr[0] = (uint8_t)((len + 1) >> 24);
	hdr[1] = (uint8_t)((len + 1) >> 16);
	hdr[2] = (uint8_t)((len + 1) >> 8);
	hdr[3] = (uint8_t)(len + 1);
	hdr[4] = 1;
	if (write(fd, hdr, 5) != 5 || write(fd, js, len) != (ssize_t)len) {
		close(fd);
		return -1;
	}
	fcntl(fd, F_SETFL, O_NONBLOCK);
	end = now_ms() + (uint64_t)ms;
	while (now_ms() < end && got < want && got < cap) {
		ssize_t n;

		pump(20);
		n = read(fd, ans + got, cap - got);
		if (n > 0)
			got += (size_t)n;
		if (got >= 4)
			want = 4 + ((size_t)u[0] << 24 | (size_t)u[1] << 16 |
				    (size_t)u[2] << 8 | u[3]);
	}
	close(fd);
	return got >= 5 && got == want ? (int)got : 0;
}

static int post(const char *js)
{
	char ans[8192];

	return post_read(js, ans, sizeof(ans), 3000) > 0 ? 0 : -1;
}

static const char CAP[] =
	"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\","
	"\"MAC\":\"00:11:22:33:44:aa\",\"SlaveApiCapInStr\":[\"ID_FTTR_WANLEDSTATUS_MASTER_TO_SLAVE\","
	"\"ID_FTTR_MF_CMDREQ_M_TO_S\"],\"BinaryCmptlist\":[]}}";
static const char BR0[] =
	"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\","
	"\"SN\":\"ZTEGFAKE0001\",\"BR0_Address\":\"127.0.0.2\",\"MAC\":\"0011223344AA\","
	"\"DeviceType\":\"G1615\",\"Manufacturer\":\"ZTE\",\"SoftwareVersion\":\"V3.0.6P2N3\"}}";
static const char STA[] =
	"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_STA_INFO\","
	"\"MAC\":\"a1a2a3a4a5a6\",\"Ifoffline\":\"false\",\"ParentMac\":\"0011223344aa\","
	"\"Interface\":\"wlan0\",\"PowerLevel\":\"-55\"}}";

static const char STA_OFF[] =
	"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_STA_INFO\","
	"\"MAC\":\"a1a2a3a4a5a6\",\"Ifoffline\":\"true\",\"ParentMac\":\"0011223344aa\"}}";

static const uint8_t SLAVE[6] = { 0x00, 0x11, 0x22, 0x33, 0x44, 0xaa };

#define CONF(extra) "{\"enabled\":\"1\",\"listen_device\":\"\",\"listen_port\":\"33103\"," \
	"\"slave_port\":\"33102\",\"poll_interval\":\"0\",\"upgrade_port\":\"33180\"," \
	"\"mf_timeout\":\"2\"" extra "}"

static void t_gating(void)
{
	/* no file: off */
	host.fttr_master = true;
	pump(50);
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":false") && num("status") == 0);
	call("{\"op\":\"list\"}");
	CHECK(num("status") == 4);
	/* a config that does not say enabled: off */
	write_conf("{\"listen_device\":\"\",\"listen_port\":\"33103\"}");
	pump(50);
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":false") != NULL);
	/* on, but this unit is no FTTR master */
	host.fttr_master = false;
	write_conf(CONF(""));
	pump(50);
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":false") != NULL);
	/* require_fttr 0 */
	write_conf(CONF(",\"require_fttr\":\"0\""));
	pump(50);
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":true") && strstr(resp, "\"listening\":true"));
	host.fttr_master = true;
	write_conf(CONF(""));
	pump(50);
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":true") && num("port") == PORT);
	call("{\"op\":\"nosuch\"}");
	CHECK(num("status") == 3);
	call("{\"nop\":1}");
	CHECK(num("status") == 2);
}

/* one zmeshd loop round, nothing more */
static void round_once(void)
{
	struct pollfd p[64];
	int tmo = 50;
	size_t n = zte_roompon_fill_pollfds(p, 64, &tmo);

	if (poll(p, n, 50) <= 0)
		for (size_t i = 0; i < n; i++)
			p[i].revents = 0;
	host.now_ms = now_ms();
	zte_roompon_on_pollfds(&host, p, n);
}

/*
 * A LAN peer that keeps sending on 23003 gets a bounded share of each
 * zmeshd loop round; what it sent is still read in the rounds after.
 */
static void t_flood(void)
{
	struct sockaddr_in dst = { .sin_family = AF_INET };
	static char frame[1005];
	long before, after1, after;
	size_t flen = sizeof(frame) - 5, sent = 0;
	int fd = socket(AF_INET, SOCK_STREAM, 0), extra_rounds = 0;

	/* {"rpcMethod":"Get","pad":"xx..."}: a frame with nothing to answer */
	frame[0] = 0;
	frame[1] = 0;
	frame[2] = (char)((flen + 1) >> 8);
	frame[3] = (char)((flen + 1) & 0xff);
	frame[4] = 1;
	memset(frame + 5, 'x', flen);
	memcpy(frame + 5, "{\"rpcMethod\":\"Get\",\"pad\":\"", 26);
	memcpy(frame + 5 + flen - 2, "\"}", 2);
	inet_pton(AF_INET, "127.0.0.1", &dst.sin_addr);
	dst.sin_port = htons(PORT);
	CHECK(fd >= 0 && !connect(fd, (struct sockaddr *)&dst, sizeof(dst)));
	if (fd < 0)
		return;
	pump(50);	/* accepted */
	call("{\"op\":\"status\"}");
	before = num("frames_in");
	fcntl(fd, F_SETFL, O_NONBLOCK);
	while (sent < 300) {
		ssize_t n = write(fd, frame, sizeof(frame));

		if (n != (ssize_t)sizeof(frame)) {
			/* a part went out: finish it once the module reads */
			size_t off = n > 0 ? (size_t)n : 0;

			if (n < 0 && errno != EAGAIN)
				break;
			while (off < sizeof(frame)) {
				round_once();
				extra_rounds++;
				n = write(fd, frame + off, sizeof(frame) - off);
				if (n > 0)
					off += (size_t)n;
			}
			sent++;
			break;
		}
		sent++;
	}
	round_once();
	call("{\"op\":\"status\"}");
	after1 = num("frames_in");
	pump(500);
	call("{\"op\":\"status\"}");
	after = num("frames_in");
	if (sent * sizeof(frame) > 80U * 1024U && !extra_rounds)
		CHECK(after1 - before < (long)sent);
	else
		printf("note: %zu frames queued, %d extra rounds: per-round bound not checked\n",
		       sent, extra_rounds);
	CHECK(after - before == (long)sent);
	close(fd);
	pump(50);
}

static void t_register_and_nodes(void)
{
	struct zmesh_action_ir act;
	struct zmesh_node_ir other;
	struct zmesh_node_ir *nd;

	CHECK(post(CAP) == 0);
	CHECK(post(BR0) == 0);
	CHECK(post(STA) == 0);
	call("{\"op\":\"list\"}");
	CHECK(num("status") == 0 && strstr(resp, "00:11:22:33:44:aa") &&
	      strstr(resp, "\"registered\":true"));

	/* management only: no node is made */
	host.mgmt_only = true;
	host.is_controller = false;
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 0);
	/* controller, MAC not admitted: no node either */
	host.mgmt_only = false;
	host.is_controller = true;
	admit = false;
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 0);
	/* not admitted: an existing zte_oem node of that MAC stays as it is */
	h_add(NULL, SLAVE, "zte_oem");
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 1 && nodes[0].serial_number[0] == 0 && !nodes[0].online);
	admit = true;
	/* a node of another module with the slave's MAC or address: untouched */
	snprintf(nodes[0].proto_id, sizeof(nodes[0].proto_id), "easymesh");
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 1 && nodes[0].serial_number[0] == 0 && !nodes[0].caps_mask &&
	      !nodes[0].online);
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_UNBIND;
	CHECK(zte_roompon_exec_action(&host, &nodes[0], &act) == ZMESH_ERR_UNSUPPORTED);
	memcpy(nodes[0].al_mac, "\x02\x00\x00\x00\x00\x02", 6);
	snprintf(nodes[0].mgmt_ip, sizeof(nodes[0].mgmt_ip), "127.0.0.2");
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 1 && nodes[0].serial_number[0] == 0 && !nodes[0].online);
	n_nodes = 0;
	n_clients = 0;
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 1);
	nd = h_find(NULL, SLAVE);
	CHECK(nd && !strcmp(nd->proto_id, "zte_oem") && !strcmp(nd->serial_number, "ZTEGFAKE0001") &&
	      !strcmp(nd->model, "G1615") && !strcmp(nd->mgmt_ip, "127.0.0.2") &&
	      !(nd->caps_mask & (ZMESH_CAP_REBOOT | ZMESH_CAP_UPGRADE |
				 ZMESH_CAP_RADIO_OVERRIDE)) && nd->online);
	CHECK(n_clients == 1);
	if (!nd)
		return;

	/* exec_action table */
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_REBOOT;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_AUTH);
	act.kind = ZMESH_ACT_LED_ON;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_UNSUPPORTED);
	act.kind = ZMESH_ACT_WIRELESS_SYNC;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_UNSUPPORTED);
	act.kind = ZMESH_ACT_STEER;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_UNSUPPORTED);
	act.kind = ZMESH_ACT_RADIO_CFG;
	act.band = 1;
	act.channel = 36;
	act.set = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_UNSUPPORTED);
	memset(&other, 0, sizeof(other));
	memcpy(other.al_mac, "\x02\x00\x00\x00\x00\x01", 6);
	act.kind = ZMESH_ACT_REBOOT;
	CHECK(zte_roompon_exec_action(&host, &other, &act) == ZMESH_ERR_UNSUPPORTED);

	/* allow_mf_set: RADIO_CFG becomes an MF set, caps show it */
	write_conf(CONF(",\"allow_mf_set\":\"1\""));
	pump(50);
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	nd = h_find(NULL, SLAVE);
	CHECK(nd && (nd->caps_mask & ZMESH_CAP_RADIO_OVERRIDE));
	if (!nd)
		return;
	act.kind = ZMESH_ACT_RADIO_CFG;
	snprintf(act.htmode, sizeof(act.htmode), "HE80");
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_OK);
	snprintf(act.htmode, sizeof(act.htmode), "HE33");
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_INVAL);
	act.kind = ZMESH_ACT_TXPOWER;
	act.htmode[0] = 0;
	act.set = ZMESH_SET_POWER_LEVEL;
	snprintf(act.power_level, sizeof(act.power_level), "middle");
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_OK);
	pump(200);
}

/*
 * A station is reported to its node once per STA_INFO, not every tick: a
 * repeated report takes it from the AP it moved to (zmeshd deauthenticates
 * it there). It is dropped when it leaves or the slave goes silent.
 */
static void t_station_edges(void)
{
	int i;

	admit = true;
	n_clients = n_drops = n_prunes = 0;
	CHECK(post(STA) == 0);
	for (i = 0; i < 5; i++)
		zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_clients == 1 && n_drops == 0);
	CHECK(post(STA) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_clients == 2);
	CHECK(post(STA_OFF) == 0);
	for (i = 0; i < 3; i++)
		zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_clients == 2 && n_drops == 1);
	/* the node is new to zmeshd: its stations are reported again, once */
	CHECK(post(STA) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	n_nodes = 0;
	n_clients = 0;
	for (i = 0; i < 3; i++)
		zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_nodes == 1 && n_clients == 1);

	/* silent slave: its clients go, and do not come back by themselves */
	write_conf(CONF(",\"offline_timeout\":\"10\""));
	pump(50);
	CHECK(post(STA) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	pump(11500);	/* 10 s is the shortest it takes */
	n_clients = n_prunes = 0;
	for (i = 0; i < 3; i++)
		zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_prunes == 1 && n_clients == 0);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 0);
	write_conf(CONF(""));
	pump(50);
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_clients == 0);
}

/* Event 15 takes the place of STA_INFO after our link info (event 14) */
static int post_event(uint32_t ev, const char *js)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(PORT) }, b = a;
	size_t len = strlen(js);
	static uint8_t f[4096];
	uint32_t v = htonl((uint32_t)(len + 11));
	int fd = socket(AF_INET, SOCK_STREAM, 0), ok;

	inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
	inet_pton(AF_INET, "127.0.0.2", &b.sin_addr);
	b.sin_port = 0;
	memcpy(f, &v, 4);
	f[4] = 2;
	memcpy(f + 5, SLAVE, 6);
	v = htonl(ev);
	memcpy(f + 11, &v, 4);
	memcpy(f + 15, js, len);
	ok = fd >= 0 && !bind(fd, (struct sockaddr *)&b, sizeof(b)) &&
	     !connect(fd, (struct sockaddr *)&a, sizeof(a)) &&
	     write(fd, f, len + 15) == (ssize_t)(len + 15);
	pump(ev == 15 ? 200 : 50);
	if (fd >= 0)
		close(fd);
	return ok ? 0 : -1;
}

static int post_sta_event(const char *js)
{
	return post_event(15, js);
}

static void t_station_event(void)
{
	n_reports = n_drops = 0;
	/* the list after event 14: a wired and a Wi-Fi station, both long there */
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c1\",\"UpNegRate\":\"1000\","
			     "\"DownNegRate\":\"1000\",\"DT\":\"900\",\"IF\":\"eth1\",\"Active\":\"1\"},"
			     "{\"Mac\":\"a1:a2:a3:a4:a5:c2\",\"DT\":\"900\",\"IF\":\"wlan4\","
			     "\"Active\":\"1\"}],\"PMac\":\"00:11:22:33:44:aa\",\"Ver\":\"1\"}") == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 2);
	CHECK(n_reports == 1 && n_drops == 0);
	/* a join, then a leave */
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c3\",\"DT\":\"0\","
			     "\"IF\":\"wlan4\",\"Active\":\"1\"}],\"PMac\":\"00:11:22:33:44:aa\","
			     "\"Ver\":\"1\"}") == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_reports == 2 && n_drops == 0);
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c3\",\"IF\":\"\","
			     "\"Active\":\"0\"}],\"PMac\":\"00:11:22:33:44:aa\",\"Ver\":\"1\"}") == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(n_reports == 2 && n_drops == 1);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 2);
	/* malformed ones change nothing */
	CHECK(post_sta_event("{\"StaList\":[1,{\"Mac\":5},{\"Mac\":\"x\",\"Active\":\"1\"}]}") == 0);
	CHECK(post_sta_event("{\"StaList\":{}}") == 0);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 2);
	/* leave no station behind for the next tests */
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c1\",\"Active\":\"0\"},"
			     "{\"Mac\":\"a1:a2:a3:a4:a5:c2\",\"Active\":\"0\"}]}") == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 0 && n_drops == 3);
}

/*
 * The slave's side of the management channels: answers MF (event 31) and
 * ZSCP (17) as the G1615 does (fake values). set_st: Status of an MF radio
 * setting, "" = it does not answer.
 */
static const char *radio_js, *sta_js, *set_st, *zset_st = "0";
static char sent_mf[1024], sent_zscp[1024];	/* the last radio setting */
static int n_mf_set, n_zscp_set, n_radio_get;

/* the string after "key":" in js */
static const char *field(const char *js, const char *key, char *out, size_t len)
{
	char k[64];
	const char *p;

	snprintf(k, sizeof(k), "\"%s\":\"", key);
	p = strstr(js, k);
	snprintf(out, len, "%.*s", p ? (int)strcspn(p + strlen(k), "\"") : 0,
		 p ? p + strlen(k) : "");
	return out;
}

static void slave_answer(uint32_t ev, const char *js)
{
	static char a[3000], b[2000];
	char cmd[48], seq[16], id[24];
	const char *st = "0", *extra = "";
	bool set;

	field(js, "CmdType", cmd, sizeof(cmd));
	field(js, "SequenceId", seq, sizeof(seq));
	set = !strncmp(cmd, "SET_", 4);
	if (strstr(cmd, "RADIO_INFO") && !set)
		n_radio_get++;
	if (ev == 17) {
		if (set) {
			n_zscp_set++;
			snprintf(sent_zscp, sizeof(sent_zscp), "%.1000s", js);
		}
		snprintf(a, sizeof(a), "{\"id\":\"%s\",\"errCode\":\"0\",\"result\":{\"FSUList\":"
			 "{\"radioinfo\":%s},\"Status\":\"%s\",\"CmdType\":\"%s\",\"SequenceId\":\"%s\"}}",
			 field(js, "id", id, sizeof(id)), set ? "[]" : radio_js,
			 set ? zset_st : "0", cmd, seq);
		post_event(16, a);
		return;
	}
	if (set) {
		n_mf_set++;
		snprintf(sent_mf, sizeof(sent_mf), "%.1000s", js);
		if (!*set_st)
			return;
		st = set_st;
	} else if (!strcmp(cmd, "GET_STA_INFO")) {
		extra = sta_js;
	} else if (!strcmp(cmd, "GET_FU_RADIO_INFO")) {
		snprintf(b, sizeof(b), "\"radioInfo\":%s,", radio_js);
		extra = b;
	}
	snprintf(a, sizeof(a), "{\"Result\":\"%s\",\"return_Parameter\":{%s\"Status\":\"%s\","
		 "\"CmdType\":\"%s\",\"SequenceId\":\"%s\"}}", st, extra, st, cmd, seq);
	post_event(32, a);
}

/* Pumps for up to ms, answering on the slave's port; stops when *n is up */
static void serve(int sfd, int ms, const int *n)
{
	uint64_t end = now_ms() + (uint64_t)ms;
	int n0 = n ? *n : 0;

	fcntl(sfd, F_SETFL, O_NONBLOCK);
	while (now_ms() < end && (!n || *n == n0)) {
		static char f[4096];
		uint64_t stop = now_ms() + 1000;
		size_t len = 0;
		int fd = accept(sfd, NULL, NULL);

		if (fd < 0) {
			pump(20);
			zte_roompon_tick(&host, nodes, n_nodes);
			continue;
		}
		fcntl(fd, F_SETFL, O_NONBLOCK);
		while (now_ms() < stop && len < sizeof(f) - 1) {
			ssize_t r = read(fd, f + len, sizeof(f) - 1 - len);

			if (r > 0)
				len += (size_t)r;
			else if (!r || errno != EAGAIN)
				break;
			if (len >= 5 && len >= 4U + (((size_t)(uint8_t)f[2] << 8) | (uint8_t)f[3]))
				break;
			if (r < 0)
				pump(10);
		}
		close(fd);
		if (len > 11 && (f[8] == 31 || f[8] == 17)) {
			f[len - 2] = '\0';	/* sequence number */
			slave_answer((uint8_t)f[8], f + 9);
		}
	}
	pump(100);
	zte_roompon_tick(&host, nodes, n_nodes);
}

#define RADIO(en, ch, aut, wid, code, idle) "{\"RadioType\":\"5G\",\"Enable\":\"" en "\"," \
	"\"TransmitPower\":\"60\",\"Standard\":\"11ax\",\"Channel\":\"" ch "\"," \
	"\"AutoChannelEnable\":\"" aut "\",\"FrequencyWidth\":\"" wid "\"," \
	"\"CurrentChannelWidth\":\"" code "\",\"IdlePercent\":\"" idle "\"}]"
#define RADIO24 "[{\"RadioType\":\"2.4G\",\"Enable\":\"1\",\"TransmitPower\":\"80\"," \
	"\"Standard\":\"11ax\",\"Channel\":\"9\",\"AutoChannelEnable\":\"false\"," \
	"\"FrequencyWidth\":\"20M\",\"CurrentChannelWidth\":\"1\",\"IdlePercent\":\"82\"},"

static struct zmesh_radio_ir *radio_of(uint8_t band)
{
	uint8_t i;

	for (i = 0; i < nodes[0].radio_count; i++)
		if (nodes[0].radios[i].band == band)
			return &nodes[0].radios[i];
	return &nodes[0].radios[ZMESH_MAX_RADIOS - 1];
}

/* a radio setting of the 5G radio; the caller sets the fields */
static zmesh_err_t radio_set(uint8_t set, uint8_t channel, const char *htmode)
{
	struct zmesh_action_ir act;

	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_RADIO_CFG;
	act.band = 1;
	act.set = set;
	act.channel = channel;
	snprintf(act.htmode, sizeof(act.htmode), "%s", htmode);
	snprintf(act.power_level, sizeof(act.power_level), "80");
	return zte_roompon_exec_action(&host, &nodes[0], &act);
}

static bool sent_has(const char *js, const char *key, const char *val)
{
	char b[64];

	return !strcmp(field(js, key, b, sizeof(b)), val);
}

static void t_radio(int sfd)
{
	static const char capz[] =
		"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\","
		"\"MAC\":\"00:11:22:33:44:aa\",\"SlaveApiCapInStr\":[\"ID_FTTR_ZSCP_OPEREQ_M_TO_S\","
		"\"ID_FTTR_MF_CMDREQ_M_TO_S\"],\"BinaryCmptlist\":[]}}";
	/* as a G1612-C: ZSCP, no MF */
	static const char capzo[] =
		"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\","
		"\"MAC\":\"00:11:22:33:44:aa\",\"SlaveApiCapInStr\":[\"ID_FTTR_ZSCP_OPEREQ_M_TO_S\"],"
		"\"BinaryCmptlist\":[]}}";
	struct zmesh_action_ir act;
	struct zmesh_radio_ir *r;
	int n, z;

	host.update_client = h_update;
	radio_js = RADIO24 RADIO("1", "48", "true", "Auto20M40M80M160M", "4", "60");
	/* the slave itself (wireless backhaul) and two Wi-Fi stations, no wired one */
	sta_js = "\"STAInfoList\":[{\"MAC\":\"0011223344AA\",\"PowerLevel\":\"-60\"},"
		 "{\"MAC\":\"A1A2A3A4A5D5\",\"ConnectInterface\":\"SSID5\",\"PowerLevel\":\"-47\","
		 "\"RadioType\":\"5G\",\"upLinkNegotiationRate\":\"866\"},"
		 "{\"MAC\":\"A1A2A3A4A5D2\",\"ConnectInterface\":\"SSID1\",\"PowerLevel\":\"60\"}],";
	set_st = "0";
	write_conf(CONF(",\"allow_mf_set\":\"1\",\"poll_interval\":\"3\""));
	pump(50);
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c1\",\"DT\":\"0\","
			     "\"IF\":\"eth1\",\"Active\":\"1\"}]}") == 0);
	CHECK(n_nodes == 1);
	memset(nodes[0].radios, 0, sizeof(nodes[0].radios));
	nodes[0].radio_count = 0;
	n_reports = n_drops = n_updates = 0;
	serve(sfd, 9000, &n_radio_get);
	serve(sfd, 300, NULL);

	/* stations: the wired one stays, the others are refreshed, not claimed */
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 3);
	CHECK(n_drops == 0 && n_reports <= 1 && n_updates >= 2);
	CHECK(upd5.signal_dbm == -47 && !strcmp(upd5.band, "5G") && upd5.rx_mbps == 866);
	/* band from the SSID number; 60 is no dBm value */
	CHECK(!strcmp(upd2.band, "2.4G") && upd2.signal_dbm == 0);

	/* the radios as the slave runs them */
	CHECK(nodes[0].radio_count == 2);
	r = radio_of(1);
	CHECK(r->channel == 48 && r->bw_mhz == 160 && !strcmp(r->htmode, "HE160") &&
	      r->chan_util_pct == 40 && r->sta_count == 1 && r->up && !r->disabled && r->txpower == 0);
	CHECK(r->valid == (ZMESH_RV_CHANNEL | ZMESH_RV_BW | ZMESH_RV_UTIL | ZMESH_RV_STA |
			   ZMESH_RV_STATE));
	CHECK(!strcmp(r->txpower_label, "60%") && !strcmp(r->power_level, "60"));
	CHECK(r->cfg_known && r->cfg_channel == 0 && !strcmp(r->cfg_htmode, "HE160"));
	CHECK(r->modes == (ZMESH_MODE_BIT(2, 0) | ZMESH_MODE_BIT(2, 1) | ZMESH_MODE_BIT(2, 2) |
			   ZMESH_MODE_BIT(2, 3)));
	r = radio_of(0);
	CHECK(r->channel == 9 && r->bw_mhz == 20 && r->cfg_channel == 9 &&
	      !strcmp(r->power_level, "80") && r->sta_count == 1);

	/* 1905 brings the radio with its RUID: the added one goes, the values stay real */
	r = &nodes[0].radios[nodes[0].radio_count++];
	r->band = 1;
	memcpy(r->ruid, "MAP5GL", 6);
	r->bw_mhz = 80;
	r->channel = 36;
	zte_roompon_tick(&host, nodes, n_nodes);
	r = radio_of(1);
	CHECK(nodes[0].radio_count == 2 && !memcmp(r->ruid, "MAP5GL", 6) && r->bw_mhz == 160 &&
	      r->channel == 48);
	CHECK(radio_of(0)->channel == 9);

	/* the polls from here on would mix with the settings */
	write_conf(CONF(",\"allow_mf_set\":\"1\""));
	pump(50);
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	call("{\"op\":\"radio\",\"mac\":\"00:11:22:33:44:aa\"}");
	serve(sfd, 3000, &n_radio_get);

	/* what cannot be done is refused, not dropped */
	n = n_mf_set;
	CHECK(radio_set(0, 0, "") == ZMESH_ERR_INVAL);
	CHECK(radio_set(ZMESH_SET_TXPOWER, 0, "") == ZMESH_ERR_UNSUPPORTED);
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "EHT320") == ZMESH_ERR_INVAL);
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "VHT80") == ZMESH_ERR_INVAL);
	CHECK(radio_set(ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE, 149, "HE160") == ZMESH_ERR_INVAL);
	CHECK(radio_set(ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE, 165, "HE40") == ZMESH_ERR_INVAL);
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_RADIO_CFG;
	act.band = 1;
	act.subband = 1;
	act.set = ZMESH_SET_CHANNEL;
	CHECK(zte_roompon_exec_action(&host, &nodes[0], &act) == ZMESH_ERR_INVAL);

	/* the width alone: no Channel, no Enable, the name MF knows; refused */
	set_st = "-3";
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "HE80") == ZMESH_OK);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(!strcmp(nodes[0].tx_status, "radio_pending"));
	serve(sfd, 3000, &n_mf_set);
	CHECK(n_mf_set == n + 1 && sent_has(sent_mf, "FrequencyWidth", "Auto20M40M80M") &&
	      !strstr(sent_mf, "Channel\"") && !strstr(sent_mf, "Enable"));
	CHECK(!strcmp(nodes[0].tx_status, "radio_failed") &&
	      radio_of(1)->cfg_err == ZMESH_RCFG_ERR_MODE && !strcmp(radio_of(1)->cfg_htmode, "HE160"));
	call("{\"op\":\"list\"}");
	CHECK(strstr(resp, "\"radio_set\":\"failed\"") && strstr(resp, "Status -3"));
	/* another field taken: the width is still not */
	set_st = "0";
	CHECK(radio_set(ZMESH_SET_POWER_LEVEL, 0, "") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(sent_has(sent_mf, "TransmitPower", "80") && !strstr(sent_mf, "FrequencyWidth"));
	CHECK(!strcmp(nodes[0].tx_status, "radio_failed"));
	/* the same field taken; the radios are read back after a setting */
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "HE80") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(!nodes[0].tx_status[0] && radio_of(1)->cfg_err == ZMESH_RCFG_OK);
	radio_js = RADIO24 RADIO("1", "149", "false", "Auto20M40M80M", "3", "10");
	serve(sfd, 6000, &n_radio_get);
	r = radio_of(1);
	CHECK(r->channel == 149 && r->cfg_channel == 149 && r->bw_mhz == 80 && r->chan_util_pct == 90);
	/* the width must fit the fixed channel it runs on */
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "HE160") == ZMESH_ERR_INVAL);
	/* auto on it: 80 MHz, though it can do 160 */
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "auto") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(sent_has(sent_mf, "FrequencyWidth", "Auto20M40M80M"));
	CHECK(radio_set(ZMESH_SET_HTMODE | ZMESH_SET_CHANNEL, 0, "auto") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(sent_has(sent_mf, "FrequencyWidth", "Auto20M40M80M160M") &&
	      sent_has(sent_mf, "Channel", "0"));
	radio_js = RADIO24 RADIO("1", "48", "true", "Auto20M40M80M160M", "4", "60");
	serve(sfd, 6000, &n_radio_get);
	/* a high channel alone while it runs at 160 MHz: with a width it takes */
	CHECK(radio_set(ZMESH_SET_CHANNEL, 149, "") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(sent_has(sent_mf, "Channel", "149") && sent_has(sent_mf, "FrequencyWidth", "Auto20M40M80M"));
	CHECK(radio_set(ZMESH_SET_CHANNEL, 165, "") == ZMESH_OK);
	serve(sfd, 3000, &n_mf_set);
	CHECK(sent_has(sent_mf, "FrequencyWidth", "20M"));

	/* a width that is not in the list of the radio */
	radio_js = RADIO24 RADIO("1", "48", "true", "80M\",\"FrequencyWidthList\":\"20M,40M,80M", "3", "60");
	serve(sfd, 6000, &n_radio_get);
	CHECK(radio_of(1)->modes == (7U << 10));
	n = n_mf_set;
	CHECK(radio_set(ZMESH_SET_HTMODE, 0, "HE160") == ZMESH_ERR_MODE && n_mf_set == n);

	/* no answer in time: failed, until the slave turns out to have it */
	set_st = "";
	radio_js = RADIO24 RADIO("0", "0", "false", "Auto20M40M80M", "0", "0");
	serve(sfd, 6000, &n_radio_get);
	act.subband = 0;
	act.set = ZMESH_SET_DISABLED;
	act.disabled = true;
	CHECK(zte_roompon_exec_action(&host, &nodes[0], &act) == ZMESH_OK);
	radio_js = RADIO24 RADIO("1", "48", "true", "Auto20M40M80M", "3", "60");
	serve(sfd, 2600, NULL);
	CHECK(sent_has(sent_mf, "Enable", "0") && !strstr(sent_mf, "Channel\""));
	CHECK(!strcmp(nodes[0].tx_status, "radio_failed") && radio_of(1)->cfg_err == ZMESH_RCFG_ERR_WRITE);
	radio_js = RADIO24 RADIO("0", "0", "false", "Auto20M40M80M", "0", "0");
	serve(sfd, 6000, &n_radio_get);
	r = radio_of(1);
	CHECK(!nodes[0].tx_status[0] && r->cfg_err == ZMESH_RCFG_OK);
	/* off: no live values, IdlePercent 0 is not 100 % load */
	CHECK(r->disabled && !r->up && r->channel == 0 && r->chan_util_pct == 0 && !r->htmode[0] &&
	      (r->valid & ~ZMESH_RV_STA) == ZMESH_RV_STATE);

	/* MF refuses: over ZSCP with the width name ZSCP knows */
	set_st = "-3";
	CHECK(post(capz) == 0 && post(BR0) == 0);
	n = n_zscp_set;
	CHECK(radio_set(ZMESH_SET_HTMODE | ZMESH_SET_CHANNEL, 36, "HE160") == ZMESH_OK);
	serve(sfd, 5000, &n_zscp_set);
	CHECK(n_zscp_set == n + 1 && sent_has(sent_mf, "FrequencyWidth", "Auto20M40M80M160M") &&
	      sent_has(sent_zscp, "FrequencyWidth", "160M") && sent_has(sent_zscp, "Channel", "36"));
	CHECK(!nodes[0].tx_status[0]);

	/* no MF: the node page offers the radios too, straight over ZSCP */
	set_st = "0";
	CHECK(post(capzo) == 0 && post(BR0) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(nodes[0].caps_mask & ZMESH_CAP_RADIO_OVERRIDE);
	n = n_mf_set;
	z = n_zscp_set;
	sent_zscp[0] = '\0';
	CHECK(radio_set(ZMESH_SET_HTMODE | ZMESH_SET_CHANNEL, 36, "HE80") == ZMESH_OK);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(!strcmp(nodes[0].tx_status, "radio_pending"));
	serve(sfd, 5000, &n_zscp_set);
	CHECK(n_mf_set == n && n_zscp_set == z + 1 && sent_has(sent_zscp, "Channel", "36") &&
	      sent_has(sent_zscp, "FrequencyWidth", "80M") && !strstr(sent_zscp, "Enable"));
	CHECK(!nodes[0].tx_status[0]);
	/* refused by the slave: shown as failed */
	zset_st = "-3";
	CHECK(radio_set(ZMESH_SET_POWER_LEVEL, 0, "") == ZMESH_OK);
	serve(sfd, 5000, &n_zscp_set);
	CHECK(n_zscp_set == z + 2 && sent_has(sent_zscp, "TransmitPower", "80") &&
	      !strcmp(nodes[0].tx_status, "radio_failed"));
	zset_st = "0";
	/* what ZSCP does not take is refused here */
	CHECK(radio_set(ZMESH_SET_CHANNEL, 100, "") == ZMESH_ERR_INVAL);
	serve(sfd, 300, NULL);
	CHECK(n_mf_set == n && n_zscp_set == z + 2);
	/* and nothing without allow_mf_set */
	write_conf(CONF(""));
	pump(50);
	CHECK(post(capzo) == 0 && post(BR0) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
	CHECK(!(nodes[0].caps_mask & ZMESH_CAP_RADIO_OVERRIDE));
	CHECK(radio_set(ZMESH_SET_CHANNEL, 36, "") == ZMESH_ERR_UNSUPPORTED);
	host.update_client = NULL;
	set_st = "0";
	CHECK(post_sta_event("{\"StaList\":[{\"Mac\":\"a1:a2:a3:a4:a5:c1\",\"Active\":\"0\"},"
			     "{\"Mac\":\"a1:a2:a3:a4:a5:d5\",\"Active\":\"0\"},"
			     "{\"Mac\":\"a1:a2:a3:a4:a5:d2\",\"Active\":\"0\"}]}") == 0);
	serve(sfd, 4000, NULL);
	write_conf(CONF(""));
	pump(50);
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	zte_roompon_tick(&host, nodes, n_nodes);
}

/* No image is streamed to a slave that does not tell its model */
static void t_upgrade_model(void)
{
	static const char up[] = "{\"op\":\"upgrade\",\"mac\":\"00:11:22:33:44:aa\","
				 "\"path\":\"/nonexistent\",\"confirm\":\"upgrade\"}";

	CHECK(post("{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":"
		   "\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\",\"SN\":\"ZTEGFAKE0001\","
		   "\"BR0_Address\":\"127.0.0.2\",\"MAC\":\"0011223344AA\"}}") == 0);
	call(up);
	CHECK(num("status") != 0 && strstr(resp, "did not tell its model"));
	CHECK(post(BR0) == 0);
	call(up);
	CHECK(num("status") != 0 && !strstr(resp, "did not tell its model"));
}

/* 23003 has no authentication: reports far past the stock size are not kept */
static void t_oversized(void)
{
	char *js = malloc(200000), *p = js;
	int i;

	if (!js)
		return;
	p += sprintf(p, "{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":"
		     "\"ROOMPON_SLAVE_REPORT_STA_INFO\",\"MAC\":\"a1a2a3a4a5b0\","
		     "\"ParentMac\":\"0011223344aa\",\"x\":[");
	for (i = 0; i < 40; i++)
		p += sprintf(p, "[],");
	sprintf(p, "[]]}}");
	CHECK(post(js) == 0);
	call("{\"op\":\"list\"}");
	CHECK(num("clients") == 0);
	p = js + sprintf(js, "{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":"
			 "\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\",\"MAC\":\"001122334499\",\"x\":[");
	for (i = 0; i < 2000; i++)
		p += sprintf(p, "{},");
	sprintf(p, "{}]}}");
	(void)post(js);
	call("{\"op\":\"list\"}");
	CHECK(num("status") == 0 && !strstr(resp, "00:11:22:33:44:99"));
	free(js);
}

/* The report of a G1612-C, all values fake */
#define BR0_S(ids) "{\"CmdType\":\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\"," ids \
	"\"DhcpName\":\"atadevice\",\"BR0_Address\":\"127.0.0.2\"," \
	"\"ManuFacture\":\"ZTE\",\"ModelName\":\"G1612-C\",\"SubOUI\":\"001122\"," \
	"\"UpLinkType\":1,\"SoftwareVersion\":\"V1.0.5P1T1\"}"
#define MAC_S "\"Mac\":\"00:11:22:33:44:c1\","
#define SN_S "\"SN\":\"ZTEGFAKE00C1\","

/* A Post_S with param as its Parameter: text, or as it is with raw set. */
static int post_s(const char *method, const char *id, const char *param, bool raw,
		  char *ans, size_t cap, int ms)
{
	json_object *root = json_object_new_object();
	int n;

	json_object_object_add(root, "RPCMethod", json_object_new_string(method));
	if (id)
		json_object_object_add(root, "ID", json_tokener_parse(id));
	json_object_object_add(root, "Version", json_object_new_string("V4.0"));
	json_object_object_add(root, "Parameter", raw ? json_tokener_parse(param) :
						  json_object_new_string(param));
	n = post_read(json_object_to_json_string_ext(root, JSON_C_TO_STRING_PLAIN), ans, cap, ms);
	json_object_put(root);
	return n;
}

/* The same with text sent in base64 */
static int post_s64(const char *text, char *ans, size_t cap, int ms)
{
	char *b = rp_b64_encode(text, strlen(text));
	int n = post_s("Post_S", "4", b, false, ans, cap, ms);

	free(b);
	return n;
}

#define S_OK "{\"CmdType\":\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\",\"Status\":0,\"STATUS\":\"1\"}"
#define S_FAIL "{\"CmdType\":\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\",\"Status\":0," \
	"\"FailReason\":\"OTHER_REQUEST\"}"

/*
 * Is ans (n bytes) the stock frame (length and text, no type byte) with the
 * three stock keys, this ID and inner as return_Parameter?
 */
static bool is_s_answer(const char *ans, int n, const char *id, const char *inner, bool b64)
{
	json_object *in = json_object_new_string(inner), *o = json_object_new_object();
	char *b = rp_b64_encode(inner, strlen(inner));
	const char *want;
	bool ok;

	if (b64) {
		json_object_put(in);
		in = json_object_new_string(b);
	}
	json_object_object_add(o, "Result", json_object_new_int(0));
	json_object_object_add(o, "ID", json_tokener_parse(id));
	json_object_object_add(o, "return_Parameter", in);
	want = json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN |
						 JSON_C_TO_STRING_NOSLASHESCAPE);
	ok = n == 4 + (int)strlen(want) && !ans[0] && !ans[1] && !ans[2] &&
	     (uint8_t)ans[3] == strlen(want) && !memcmp(ans + 4, want, strlen(want));
	json_object_put(o);
	free(b);
	return ok;
}

static bool c1_listed(void)
{
	call("{\"op\":\"list\"}");
	return strstr(resp, "00:11:22:33:44:c1") != NULL;
}

static void c1_forget(void)
{
	call("{\"op\":\"forget\",\"mac\":\"00:11:22:33:44:c1\"}");
	CHECK(num("status") == 0);
}

/* REPORT_CAP_NEW and Post_S of newer slaves; the older answers stay as they are */
static void t_new_reports(void)
{
	static const char cap_new[] =
		"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP_NEW\","
		"\"MAC\":\"00:11:22:33:44:c1\",\"SlaveApiCapInStr\":["
		"\"ID_FTTR_ZSCP_OPEREQ_M_TO_S\"]}}";
	/* length, type 1, text */
	static const char br0_ans[] = "\0\0\0\x4a\1{\"parameter\":{\"CmdType\":"
		"\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\",\"Status\":\"0\"}}";
	static const char cap_ans[] = "{\"rpcMethod\":\"Response\",\"parameter\":{"
		"\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\",\"Status\":\"0\",\"MasterCapInStr\":[\"0";
	/* neither JSON objects nor base64 of one */
	static const char *const bad[] = {
		"", "{", "[]", "4", "12345678", "null", "ewo", "ewoJ", "e30*", "W10=", "bm8ganNvbg==",
	};
	static char a[8192], a2[8192], big[70000];
	json_object *o, *p;
	char *b;
	size_t i;
	int n, n2;

	/* the answers to a plain Post, byte for byte */
	n = post_read(BR0, a, sizeof(a), 3000);
	CHECK(n == (int)sizeof(br0_ans) - 1 && !memcmp(a, br0_ans, sizeof(br0_ans) - 1));
	n = post_read(CAP, a, sizeof(a), 3000);
	CHECK(n > 5 && a[4] == 1 && !memcmp(a + 5, cap_ans, sizeof(cap_ans) - 1));

	/* CAP_NEW: kept and answered as CAP */
	CHECK(!c1_listed());
	n2 = post_read(cap_new, a2, sizeof(a2), 3000);
	CHECK(n2 == n && !memcmp(a, a2, (size_t)n));
	CHECK(c1_listed());
	call("{\"op\":\"info\",\"mac\":\"00:11:22:33:44:c1\"}");
	CHECK(strstr(resp, "\"mf\":false") && strstr(resp, "\"zscp\":true") &&
	      strstr(resp, "\"registered\":false"));

	/* BR0_ADDRESS in base64 */
	n = post_s64(BR0_S(SN_S MAC_S), a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_OK, true));
	call("{\"op\":\"info\",\"mac\":\"00:11:22:33:44:c1\"}");
	CHECK(strstr(resp, "\"registered\":true") && strstr(resp, "\"DeviceType\":\"G1612-C\"") &&
	      strstr(resp, "\"Manufacturer\":\"ZTE\"") && strstr(resp, "\"SN\":\"ZTEGFAKE00C1\"") &&
	      strstr(resp, "\"ManufacturerOUI\":\"001122\"") && num("UpLinkType") == 1 &&
	      strstr(resp, "\"ip\":\"127.0.0.2\""));
	c1_forget();

	/* as plain text, method in lower case; a big and a missing ID */
	n = post_s("post_s", "5000000000", BR0_S(SN_S MAC_S), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "5000000000", S_OK, false));
	CHECK(c1_listed());
	c1_forget();
	n = post_s("Post_S", NULL, BR0_S(SN_S MAC_S), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "0", S_OK, false));
	n = post_s("Post_S", "{\"a\":[1]}", BR0_S(SN_S MAC_S), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "0", S_OK, false));
	c1_forget();

	/* the usual key wins over the other spelling */
	n = post_s64(BR0_S(SN_S MAC_S "\"DeviceType\":\"G1615\","), a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_OK, true));
	call("{\"op\":\"list\"}");
	CHECK(strstr(resp, "\"DeviceType\":\"G1615\"") && !strstr(resp, "G1612-C"));
	c1_forget();

	/* no SN, an empty one, no MAC, a bad one: refused, not registered */
	n = post_s64(BR0_S(MAC_S), a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, true) && !c1_listed());
	n = post_s64(BR0_S("\"SN\":\"\"," MAC_S), a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, true) && !c1_listed());
	n = post_s64(BR0_S("\"SN\":7," MAC_S), a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, true) && !c1_listed());
	call("{\"op\":\"status\"}");
	n2 = (int)num("slaves");
	n = post_s("Post_S", "4", BR0_S(SN_S), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, false));
	n = post_s("Post_S", "4", BR0_S(SN_S "\"Mac\":\"00:11:22\","), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, false));
	n = post_s("Post_S", "4", BR0_S(SN_S "\"Mac\":[1],"), false, a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_FAIL, false));
	call("{\"op\":\"status\"}");
	CHECK(num("slaves") == n2);

	/* only BR0_ADDRESS comes this way; Post_M is what a master sends */
	CHECK(!post_s64("{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\"," MAC_S "\"x\":1}",
			a, sizeof(a), 200));
	CHECK(!post_s64("{\"CmdType\":\"nosuch\"," MAC_S "\"x\":1}", a, sizeof(a), 200));
	CHECK(!post_s64("{" SN_S MAC_S "\"x\":1}", a, sizeof(a), 200));
	CHECK(!post_s("Post_M", "4", BR0_S(SN_S MAC_S), false, a, sizeof(a), 200));
	/* no report in it */
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		CHECK(!post_s("Post_S", "4", bad[i], false, a, sizeof(a), 60));
	CHECK(!post_s("Post_S", "4", BR0_S(SN_S MAC_S), true, a, sizeof(a), 200));
	CHECK(!post_s("Post_S", "4", "[1]", true, a, sizeof(a), 60));
	CHECK(!post_s("Post_S", "4", "null", true, a, sizeof(a), 60));
	CHECK(!post_read("{\"RPCMethod\":\"Post_S\",\"ID\":4}", a, sizeof(a), 60));
	CHECK(!post_read("{\"RPCMethod\":[4],\"Parameter\":\"e30=\"}", a, sizeof(a), 60));
	/* a NUL in the text */
	CHECK(!post_read("{\"RPCMethod\":\"Post_S\",\"Parameter\":\"{\\\"CmdType\\\":"
			 "\\\"ROOMPON_SLAVE_REPORT_BR0_ADDRESS\\\"}\\u0000x\"}", a, sizeof(a), 60));
	CHECK(!c1_listed());

	/* 16 KiB of text is the most that is read, in both forms */
	for (i = 0; i < 2; i++) {
		size_t len = (size_t)snprintf(big, sizeof(big), "%s", BR0_S(SN_S MAC_S));

		memset(big + len, ' ', 16384 - len + i);
		big[16384 + i] = '\0';
		n = post_s64(big, a, sizeof(a), i ? 200 : 3000);
		CHECK(i ? !n : is_s_answer(a, n, "4", S_OK, true));
		CHECK(c1_listed() == !i);
		if (!i)
			c1_forget();
		n = post_s("Post_S", "4", big, false, a, sizeof(a), i ? 200 : 3000);
		CHECK(i ? !n : is_s_answer(a, n, "4", S_OK, false));
		CHECK(c1_listed() == !i);
		if (!i)
			c1_forget();
	}
	/* small as text, big in memory: not kept */
	o = json_tokener_parse(BR0_S(SN_S MAC_S));
	p = json_object_new_array();
	for (i = 0; i < 2000; i++)
		json_object_array_add(p, json_object_new_object());
	json_object_object_add(o, "x", p);
	b = strdup(json_object_to_json_string_ext(o, JSON_C_TO_STRING_PLAIN));
	json_object_put(o);
	CHECK(b && strlen(b) < 16384 && !post_s64(b, a, sizeof(a), 200) && !c1_listed());
	free(b);

	/* nested as deep as a frame may be: a restart still finds all slaves */
	n = post_s64(BR0_S(SN_S MAC_S "\"x\":[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]]]]]]]]]]]]]]]],"),
		     a, sizeof(a), 3000);
	CHECK(is_s_answer(a, n, "4", S_OK, true));
	zte_roompon_shutdown();
	pump(50);
	CHECK(c1_listed() && strstr(resp, "00:11:22:33:44:aa"));
	c1_forget();

	/* the slave of the other tests is as before */
	CHECK(post(CAP) == 0 && post(BR0) == 0);
}

static void t_tickets(void)
{
	long tk[20];
	int i, done = 0;
	uint64_t end;

	/* a call that waits for the slave returns a ticket at once */
	call("{\"op\":\"sfu_info\",\"mac\":\"00:11:22:33:44:aa\"}");
	tk[0] = num("ticket");
	CHECK(num("status") == 0 && tk[0] > 0);
	call("{\"op\":\"result\",\"ticket\":0}");
	CHECK(num("status") == 4);
	/* the mock slave port takes the frame and never answers: MF times out */
	end = now_ms() + 20000;
	while (now_ms() < end) {
		char p[64];

		pump(100);
		snprintf(p, sizeof(p), "{\"op\":\"result\",\"ticket\":%ld}", tk[0]);
		call(p);
		if (!strstr(resp, "\"pending\":true")) {
			done = 1;
			break;
		}
	}
	CHECK(done && num("status") == 0 && strstr(resp, "\"data\":{") &&
	      strstr(resp, "\"ok\":false"));
	{
		char p[64];

		snprintf(p, sizeof(p), "{\"op\":\"result\",\"ticket\":%ld}", tk[0]);
		call(p);
		CHECK(num("status") == 4);	/* fetched once */
	}
	/* at most 16 calls wait at once */
	for (i = 0; i < 17; i++) {
		call("{\"op\":\"sfu_info\",\"mac\":\"00:11:22:33:44:aa\"}");
		tk[i] = num("ticket");
	}
	CHECK(tk[15] > 0 && tk[16] == -1 && num("status") == 9);
	/* reboot needs its confirm */
	call("{\"op\":\"reboot\",\"mac\":\"00:11:22:33:44:aa\"}");
	CHECK(num("status") != 0 && num("ticket") == -1);
	/* stopping answers the waiting calls */
	write_conf("{\"enabled\":\"0\"}");
	pump(50);
	{
		char p[64];

		snprintf(p, sizeof(p), "{\"op\":\"result\",\"ticket\":%ld}", tk[3]);
		call(p);
		CHECK(num("status") == 0 && strstr(resp, "\"ok\":false"));
	}
	call("{\"op\":\"status\"}");
	CHECK(strstr(resp, "\"running\":false") && strstr(resp, "\"listening\":false"));
}

static void t_unbind(void)
{
	struct zmesh_action_ir act;
	struct zmesh_node_ir *nd;

	write_conf(CONF(""));
	pump(50);
	nd = h_find(NULL, SLAVE);
	zte_roompon_tick(&host, nodes, n_nodes);
	call("{\"op\":\"list\"}");
	CHECK(nd && strstr(resp, "00:11:22:33:44:aa"));	/* state file kept it */
	if (!nd)
		return;
	memset(&act, 0, sizeof(act));
	act.kind = ZMESH_ACT_UNBIND;
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_OK);
	call("{\"op\":\"list\"}");
	CHECK(!strstr(resp, "00:11:22:33:44:aa"));
	CHECK(zte_roompon_exec_action(&host, nd, &act) == ZMESH_ERR_UNSUPPORTED);
}

static void t_state_mode(void)
{
	char path[200];
	struct stat sb;

	snprintf(path, sizeof(path), "%s/roompon.json", run_dir);
	CHECK(!stat(path, &sb) && (sb.st_mode & 0777) == 0600);
}

/*
 * Reads what the module sends to the slave's 23002 for up to ms (0 = only
 * what waits there) and counts the Mesh settings (event 11); *last is the
 * last one. Stops 7 s (more than a health round) after the first.
 */
static int mesh_rx(int sfd, int ms, int *last)
{
	uint64_t end = now_ms() + (uint64_t)ms;
	int got = 0;

	fcntl(sfd, F_SETFL, O_NONBLOCK);
	for (;;) {
		static uint8_t f[4096];
		uint64_t stop = now_ms() + 2000;
		size_t len = 0;
		int fd = accept(sfd, NULL, NULL);

		if (fd < 0) {
			if (now_ms() >= end)
				return got;
			pump(20);
			continue;
		}
		fcntl(fd, F_SETFL, O_NONBLOCK);
		while (now_ms() < stop && len < sizeof(f)) {
			ssize_t n = read(fd, f + len, sizeof(f) - len);

			if (n > 0)
				len += (size_t)n;
			else if (!n || errno != EAGAIN)
				break;
			if (len >= 5 && len >= 4U + (((size_t)f[2] << 8) | f[3]))
				break;
			if (n < 0)
				pump(10);
		}
		close(fd);
		/* 5 B frame header, 4 B event, 672 B body: name@28, enable@124 */
		if (len == 5 + 4 + 672 + 2 && f[8] == 11 && !memcmp(f + 9 + 28, "OBJ_MESHCFG_ID", 15)) {
			*last = f[9 + 124];
			if (!got++ && now_ms() + 7000 < end)
				end = now_ms() + 7000;
		}
	}
}

/* zmeshd restarts with Mesh on or off */
static void restart_mesh(int sfd, bool on)
{
	int v;

	zte_roompon_shutdown();
	(void)mesh_rx(sfd, 0, &v);
	host.mesh_enabled = on;
	host.mgmt_only = !on;
	pump(50);
}

/* "mesh_given" in the state file, -1 = none; drop: rewrite it without */
static int state_mesh(bool drop)
{
	static char js[8192];
	char path[200], *p;
	int v = -1;
	size_t n;
	FILE *f;

	snprintf(path, sizeof(path), "%s/roompon.json", run_dir);
	f = fopen(path, "r");
	if (!f)
		return -2;
	n = fread(js, 1, sizeof(js) - 1, f);
	fclose(f);
	js[n] = '\0';
	p = strstr(js, "\"mesh_given\":");
	if (!p)
		return -1;
	v = atoi(p + 13);
	if (drop) {
		memmove(p, p + 15, strlen(p + 15) + 1);	/* with value and comma */
		f = fopen(path, "w");
		if (f) {
			fputs(js, f);
			fclose(f);
		}
	}
	return v;
}

static int slave_port(void);

/*
 * The Mesh switch restarts zmeshd and the slave does not register again: it
 * is sent the changed setting once, on as well as off, and nothing when it
 * already has it.
 */
static void t_mesh_switch(int *sfd)
{
	static const char cap[] =
		"{\"rpcMethod\":\"Post\",\"parameter\":{\"CmdType\":\"ROOMPON_SLAVE_REPORT_CAP\","
		"\"MAC\":\"00:11:22:33:44:aa\",\"SlaveApiCapInStr\":["
		"\"ID_FTTR_WEB_MASTER_SYNCHRONIZE_SLAVE\"],\"BinaryCmptlist\":[]}}";
	int v = -1;

	restart_mesh(*sfd, false);
	/* not registered (REPORT_CAP only): nothing */
	CHECK(post(cap) == 0);
	CHECK(mesh_rx(*sfd, 16000, &v) == 0);
	/* registration with Mesh off */
	CHECK(post(BR0) == 0);
	CHECK(mesh_rx(*sfd, 8000, &v) == 1 && v == 0);
	CHECK(state_mesh(false) == 0);
	/* on: sent once, not in the first seconds */
	restart_mesh(*sfd, true);
	CHECK(mesh_rx(*sfd, 7000, &v) == 0);
	CHECK(mesh_rx(*sfd, 12000, &v) == 1 && v == 1);
	CHECK(state_mesh(false) == 1);
	/* a restart that changes nothing */
	restart_mesh(*sfd, true);
	CHECK(mesh_rx(*sfd, 16000, &v) == 0);
	/* state file of an older version: unknown, sent once */
	zte_roompon_shutdown();
	CHECK(state_mesh(true) == 1 && state_mesh(false) == -1);
	restart_mesh(*sfd, true);
	CHECK(mesh_rx(*sfd, 18000, &v) == 1 && v == 1);
	CHECK(state_mesh(false) == 1);
	/* off while the slave is away: not taken as given, sent when it talks */
	close(*sfd);
	zte_roompon_shutdown();
	host.mesh_enabled = false;
	host.mgmt_only = true;
	pump(17000);
	CHECK(state_mesh(false) == 1);
	*sfd = slave_port();
	CHECK(*sfd >= 0);
	CHECK(mesh_rx(*sfd, 7000, &v) == 0);
	CHECK(post(STA) == 0);
	CHECK(mesh_rx(*sfd, 12000, &v) == 1 && v == 0);
	CHECK(state_mesh(false) == 0);
	/* on while it is away, back without a word (poll off): within a minute */
	close(*sfd);
	zte_roompon_shutdown();
	host.mesh_enabled = true;
	host.mgmt_only = false;
	pump(17000);
	CHECK(state_mesh(false) == 0);
	*sfd = slave_port();
	CHECK(*sfd >= 0);
	CHECK(mesh_rx(*sfd, 75000, &v) == 1 && v == 1);
	CHECK(state_mesh(false) == 1);
	/* the slave does not take Mesh settings: not sent, not remembered */
	CHECK(post(CAP) == 0 && post(BR0) == 0);
	restart_mesh(*sfd, true);
	CHECK(mesh_rx(*sfd, 16000, &v) == 0);
	CHECK(state_mesh(false) == -1);
}

/* the slave's 23002: the kernel completes the connections, nobody reads */
static int slave_port(void)
{
	struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(33102) };
	int one = 1, fd = socket(AF_INET, SOCK_STREAM, 0);

	inet_pton(AF_INET, "127.0.0.2", &a.sin_addr);
	setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (fd < 0 || bind(fd, (struct sockaddr *)&a, sizeof(a)) || listen(fd, 128))
		return -1;
	return fd;
}

int main(void)
{
	char tmpl[] = "/tmp/rp-mod-XXXXXX";
	int sfd = slave_port();

	if (sfd < 0 || !mkdtemp(tmpl))
		return 1;
	snprintf(run_dir, sizeof(run_dir), "%s", tmpl);
	host.run_dir = run_dir;
	host.find_node = h_find;
	host.find_or_add_node = h_add;
	host.peer_admitted = h_admitted;
	host.report_client = h_client;
	host.drop_client = h_drop;
	host.prune_node_clients = h_prune;
	host.mgmt_only = true;
	host.now_ms = now_ms();

	t_gating();
	t_flood();
	t_register_and_nodes();
	t_state_mode();
	t_station_edges();
	t_station_event();
	t_radio(sfd);
	t_upgrade_model();
	t_oversized();
	t_new_reports();
	t_tickets();
	t_unbind();
	t_mesh_switch(&sfd);
	zte_roompon_shutdown();
	printf("test_zte_roompon_mod: %d passed, %d failed\n", passes, fails);
	if (!fails)
		printf("PASS test_zte_roompon_mod\n");
	return fails ? 1 : 0;
}
