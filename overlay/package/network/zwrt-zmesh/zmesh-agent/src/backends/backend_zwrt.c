/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * backend_zwrt.c — Native ZWRT OpenWrt 25.12 (mac80211 / mt76 / UCI / ubus) backend.
 *
 * Strictly POSIX C11, -Wall -Wextra -Werror, -Wframe-larger-than=1536,
 * zero external libraries, zero floating-point math, zero shell injection.
 */
#define _GNU_SOURCE
#include "zmesh_backend_zwrt.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/ioctl.h>
#endif

#define ZWRT_MAX_IFACES 16U
#define ZWRT_MAX_BSS    (1U + ZMESH_MAX_EXTRA_BSS)
#define ZWRT_MAX_RANGES 4U

#ifndef ZWRT_WIFI_CMD
#define ZWRT_WIFI_CMD "/sbin/wifi"
#endif

/* Options of a wifi-device that the controller can set */
enum { OPT_CHANNEL, OPT_HTMODE, OPT_TXPOWER, OPT_DISABLED, OPT_MAX };

struct zwrt_radio_cfg {
	char    uci_name[24];
	uint8_t band;        /* 0=2.4G, 1=5G, 2=6G */
	uint8_t channel;     /* 0 = auto */
	bool    disabled;
	bool    has_sub;     /* "option radio": one of several radios of one wiphy */
	uint8_t sub;
	char    phy[16];
	char    path[96];
	/* Raw values, "" when absent; orig, wrote: our zmesh_orig_*, zmesh_set_* */
	char    opt[OPT_MAX][16];
	char    orig[OPT_MAX][16];
	char    wrote[OPT_MAX][16];
};

/* What runs on a radio, see live_update() */
struct zwrt_live {
	char     uci_name[24];
	char     phy[16];
	uint8_t  ruid[6];
	bool     has_ruid;
	/* netifd */
	bool     pending;
	bool     has_sta;    /* a client interface */
	uint8_t  gen;
	uint8_t  n_ap;
	struct zmesh_bss_ir ap[ZWRT_MAX_BSS]; /* the main one first */
	/* iw dev, hostapd; channel 0: no AP is running */
	uint8_t  channel;
	uint16_t bw_mhz;
	uint16_t freq;
	int8_t   txpower;
	bool     has_txpower;
	bool     cac;
	/* survey */
	uint64_t active_ms;
	uint64_t busy_ms;
	uint8_t  util;
	bool     has_util;
	/* what it can do, 0 = not known (yet) */
	uint32_t modes;
	uint64_t chans;
	int8_t   chan_power[64]; /* dBm by zmesh_chan_bit() */
	uint32_t range[ZWRT_MAX_RANGES][2]; /* kHz: its part of a shared wiphy */
	uint8_t  n_range;
	/* the last settings */
	uint8_t  cfg_err;
	bool     cfg_planned;
	uint8_t  cfg_wait;       /* RW_* */
	uint8_t  cfg_sub;        /* radio_subband() they were taken for */
};

/* Settings that wait: for the tables above, for which 5 GHz radio is which */
#define RW_TABLES  0x01U
#define RW_SUBBAND 0x02U

struct zwrt_iface_cfg {
	char uci_name[32];
	char device[24];
	char network[24];
	char mode[16];
	char ssid[36];
	char encryption[24];
	char key[68];
	char mobility_domain[8];
	char ft_psk_gen[4];
	char r0kh[64];
	bool ieee80211r;
	char ieee80211k[4];     /* "" when absent, as the next one */
	char bss_transition[4];
	char acl[20];           /* our zmesh_acl, see acl_mark() */
	bool disabled;
};

static char     g_work_dir[96]    = "/tmp/zmesh-agent";
static char     g_root_prefix[96] = "";
static char     g_bridge[16]      = "br-lan";
static bool     g_dry_run         = false;
static uint16_t g_deadman_override = 0U;
static bool     g_root_commands;   /* host test: run commands in a root prefix */

/* Off-stack scratch buffers to stay far below -Wframe-larger-than=1536 */
static struct zwrt_radio_cfg g_radios[ZMESH_MAX_RADIOS];
static struct zwrt_iface_cfg g_ifaces[ZWRT_MAX_IFACES];
static char g_file_buf[16384];
static char g_out_buf[16384];
static char g_cmd_buf[65536];
static struct zwrt_live g_live[ZMESH_MAX_RADIOS];

static void live_reset(void);

void zmesh_zwrt_set_work_dir(const char *work_dir)
{
	if (work_dir && work_dir[0])
		(void)snprintf(g_work_dir, sizeof(g_work_dir), "%.95s", work_dir);
}

void zmesh_zwrt_set_options(bool dry_run, uint16_t deadman_sec_override, const char *bridge)
{
	g_dry_run = dry_run;
	g_deadman_override = deadman_sec_override;
	if (bridge && bridge[0])
		(void)snprintf(g_bridge, sizeof(g_bridge), "%.15s", bridge);
}

void zmesh_zwrt_set_root_prefix(const char *root_prefix)
{
	if (root_prefix)
		(void)snprintf(g_root_prefix, sizeof(g_root_prefix), "%.95s", root_prefix);
	else
		g_root_prefix[0] = '\0';
	live_reset();
}

static bool no_commands(void)
{
	return g_dry_run || (g_root_prefix[0] != '\0' && !g_root_commands);
}

static void build_path(char *dst, size_t cap, const char *rel)
{
	if (g_root_prefix[0])
		(void)snprintf(dst, cap, "%.95s%.127s", g_root_prefix, rel);
	else
		(void)snprintf(dst, cap, "%.220s", rel);
}

static bool read_small_file(const char *path, char *buf, size_t cap)
{
	FILE *fp;
	size_t n;

	if (!path || !buf || cap < 2U)
		return false;
	fp = fopen(path, "r");
	if (!fp)
		return false;
	n = fread(buf, 1U, cap - 1U, fp);
	fclose(fp);
	buf[n] = '\0';
	while (n > 0U && (buf[n - 1U] == '\n' || buf[n - 1U] == '\r' || buf[n - 1U] == ' '))
		buf[--n] = '\0';
	return n > 0U;
}

static bool copy_file_raw(const char *src, const char *dst)
{
	FILE *in, *out;
	size_t n;

	in = fopen(src, "rb");
	if (!in)
		return false;
	out = fopen(dst, "wb");
	if (!out) {
		fclose(in);
		return false;
	}
	while ((n = fread(g_file_buf, 1U, sizeof(g_file_buf), in)) > 0U) {
		if (fwrite(g_file_buf, 1U, n, out) != n) {
			fclose(in);
			fclose(out);
			return false;
		}
	}
	fclose(in);
	if (fclose(out) != 0)
		return false;
	return true;
}

static void strip_quotes(char *s)
{
	size_t len;

	if (!s)
		return;
	while (*s == ' ' || *s == '\t')
		memmove(s, s + 1, strlen(s));
	len = strlen(s);
	while (len > 0U && (s[len - 1U] == ' ' || s[len - 1U] == '\t' ||
			    s[len - 1U] == '\r' || s[len - 1U] == '\n'))
		s[--len] = '\0';
	if (len >= 2U && ((s[0] == '\'' && s[len - 1U] == '\'') ||
			  (s[0] == '"' && s[len - 1U] == '"'))) {
		s[len - 1U] = '\0';
		memmove(s, s + 1, len - 1U);
	}
	/* uci writes a ' in a value as '\'' */
	while ((s = strstr(s, "'\\''")) != NULL) {
		memmove(s + 1, s + 4, strlen(s + 4) + 1U);
		s++;
	}
}

/* Raw values of the options the controller can set, and our markers of them */
static void parse_radio_opt(struct zwrt_radio_cfg *r, const char *name, const char *val)
{
	static const char *const names[OPT_MAX] = { "channel", "htmode", "txpower", "disabled" };
	char (*to)[16] = r->opt;
	unsigned int o;

	if (strncmp(name, "zmesh_orig_", 11U) == 0) {
		to = r->orig;
		name += 11;
	} else if (strncmp(name, "zmesh_set_", 10U) == 0) {
		to = r->wrote;
		name += 10;
	}
	for (o = 0U; o < OPT_MAX; ++o) {
		if (strcmp(name, names[o]) == 0)
			(void)snprintf(to[o], sizeof(to[o]), "%.15s", val);
	}
}

static void parse_wireless_uci(size_t *n_radios, size_t *n_ifaces)
{
	char path[256];
	FILE *fp;
	char line[256];
	int cur_kind = 0; /* 1=wifi-device, 2=wifi-iface */
	size_t rc = 0U, ic = 0U;

	*n_radios = 0U;
	*n_ifaces = 0U;
	memset(g_radios, 0, sizeof(g_radios));
	memset(g_ifaces, 0, sizeof(g_ifaces));

	build_path(path, sizeof(path), "/etc/config/wireless");
	fp = fopen(path, "r");
	if (!fp)
		return;

	while (fgets(line, sizeof(line), fp)) {
		char *p = line;
		char tok1[32], tok2[32], rest[160];

		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '#' || *p == '\0' || *p == '\n')
			continue;

		tok1[0] = tok2[0] = rest[0] = '\0';
		if (sscanf(p, "%31s %31s %159[^\n]", tok1, tok2, rest) < 2)
			continue;
		strip_quotes(tok2);
		strip_quotes(rest);

		if (strcmp(tok1, "config") == 0) {
			if (strcmp(tok2, "wifi-device") == 0 && rc < ZMESH_MAX_RADIOS) {
				cur_kind = 1;
				rc++;
				(void)snprintf(g_radios[rc - 1U].uci_name,
					       sizeof(g_radios[rc - 1U].uci_name),
					       "%.23s", rest[0] ? rest : "radio0");
			} else if (strcmp(tok2, "wifi-iface") == 0 && ic < ZWRT_MAX_IFACES) {
				cur_kind = 2;
				ic++;
				(void)snprintf(g_ifaces[ic - 1U].uci_name,
					       sizeof(g_ifaces[ic - 1U].uci_name),
					       "%.31s", rest);
			} else {
				cur_kind = 0;
			}
			continue;
		}
		if (strcmp(tok1, "list") == 0) {
			if (cur_kind == 2 && ic > 0U && strcmp(tok2, "r0kh") == 0) {
				(void)snprintf(g_ifaces[ic - 1U].r0kh,
					       sizeof(g_ifaces[ic - 1U].r0kh), "%.63s", rest);
			}
			continue;
		}
		if (strcmp(tok1, "option") != 0)
			continue;

		if (cur_kind == 1 && rc > 0U) {
			struct zwrt_radio_cfg *r = &g_radios[rc - 1U];

			parse_radio_opt(r, tok2, rest);
			if (strcmp(tok2, "band") == 0) {
				if (strcmp(rest, "5g") == 0)
					r->band = 1U;
				else if (strcmp(rest, "6g") == 0)
					r->band = 2U;
				else
					r->band = 0U;
			} else if (strcmp(tok2, "channel") == 0) {
				if (isdigit((unsigned char)rest[0]))
					r->channel = (uint8_t)atoi(rest);
			} else if (strcmp(tok2, "phy") == 0) {
				(void)snprintf(r->phy, sizeof(r->phy), "%.15s", rest);
			} else if (strcmp(tok2, "path") == 0) {
				(void)snprintf(r->path, sizeof(r->path), "%.95s", rest);
			} else if (strcmp(tok2, "disabled") == 0) {
				r->disabled = (strcmp(rest, "1") == 0);
			} else if (strcmp(tok2, "radio") == 0) {
				/* "-1" is the whole wiphy, as without the option */
				r->has_sub = (rest[0] >= '0' && rest[0] <= '9' && rest[1] == '\0');
				r->sub = r->has_sub ? (uint8_t)(rest[0] - '0') : 0U;
			}
		} else if (cur_kind == 2 && ic > 0U) {
			struct zwrt_iface_cfg *vi = &g_ifaces[ic - 1U];
			if (strcmp(tok2, "device") == 0)
				(void)snprintf(vi->device, sizeof(vi->device), "%.23s", rest);
			else if (strcmp(tok2, "network") == 0)
				(void)snprintf(vi->network, sizeof(vi->network), "%.23s", rest);
			else if (strcmp(tok2, "mode") == 0)
				(void)snprintf(vi->mode, sizeof(vi->mode), "%.15s", rest);
			else if (strcmp(tok2, "ssid") == 0)
				(void)snprintf(vi->ssid, sizeof(vi->ssid), "%.35s", rest);
			else if (strcmp(tok2, "encryption") == 0)
				(void)snprintf(vi->encryption, sizeof(vi->encryption), "%.23s", rest);
			else if (strcmp(tok2, "key") == 0)
				(void)snprintf(vi->key, sizeof(vi->key), "%.67s", rest);
			else if (strcmp(tok2, "ieee80211r") == 0)
				vi->ieee80211r = (strcmp(rest, "1") == 0);
			else if (strcmp(tok2, "ieee80211k") == 0)
				(void)snprintf(vi->ieee80211k, sizeof(vi->ieee80211k), "%.3s", rest);
			else if (strcmp(tok2, "bss_transition") == 0)
				(void)snprintf(vi->bss_transition, sizeof(vi->bss_transition), "%.3s", rest);
			else if (strcmp(tok2, "mobility_domain") == 0)
				(void)snprintf(vi->mobility_domain, sizeof(vi->mobility_domain), "%.7s", rest);
			else if (strcmp(tok2, "ft_psk_generate_local") == 0)
				(void)snprintf(vi->ft_psk_gen, sizeof(vi->ft_psk_gen), "%.3s", rest);
			else if (strcmp(tok2, "zmesh_acl") == 0)
				(void)snprintf(vi->acl, sizeof(vi->acl), "%.19s", rest);
			else if (strcmp(tok2, "disabled") == 0)
				vi->disabled = (strcmp(rest, "1") == 0);
		}
	}
	fclose(fp);
	*n_radios = rc;
	*n_ifaces = ic;
}

static void spawn_exec_detached(char *const argv[])
{
	pid_t pid;

	if (no_commands())
		return;
	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		pid_t grand;
		int fd;

		(void)setsid();
		grand = fork();
		if (grand < 0)
			_exit(127);
		if (grand > 0)
			_exit(0);

		fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			(void)dup2(fd, STDIN_FILENO);
			(void)dup2(fd, STDOUT_FILENO);
			(void)dup2(fd, STDERR_FILENO);
			if (fd > 2)
				close(fd);
		}
		execvp(argv[0], argv);
		_exit(127);
	}
	{
		int st = 0;
		while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
			;
	}
}

static int run_exec_sync(char *const argv[])
{
	pid_t pid;
	int st = 0;

	if (no_commands())
		return 0;
	pid = fork();
	if (pid < 0)
		return -1;
	if (pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		if (fd >= 0) {
			(void)dup2(fd, STDIN_FILENO);
			(void)dup2(fd, STDOUT_FILENO);
			(void)dup2(fd, STDERR_FILENO);
			if (fd > 2)
				close(fd);
		}
		execvp(argv[0], argv);
		_exit(127);
	}
	{
		pid_t wr;
		do {
			wr = waitpid(pid, &st, 0);
		} while (wr < 0 && errno == EINTR);
		if (wr < 0)
			return -1;
	}
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* Start argv with its output on a pipe; the read end, or -1 */
static int spawn_reader(char *const argv[], pid_t *pid)
{
	int pfd[2];

	if (pipe(pfd) < 0)
		return -1;
	*pid = fork();
	if (*pid < 0) {
		close(pfd[0]);
		close(pfd[1]);
		return -1;
	}
	if (*pid == 0) {
		int fd = open("/dev/null", O_RDWR);
		close(pfd[0]);
		(void)dup2(pfd[1], STDOUT_FILENO);
		if (fd >= 0) {
			(void)dup2(fd, STDIN_FILENO);
			(void)dup2(fd, STDERR_FILENO);
			if (fd > 2)
				close(fd);
		}
		if (pfd[1] > 2)
			close(pfd[1]);
		execvp(argv[0], argv);
		_exit(127);
	}
	close(pfd[1]);
	return pfd[0];
}

static int reap_exit(pid_t pid)
{
	int st = 0;
	pid_t wr;

	do {
		wr = waitpid(pid, &st, 0);
	} while (wr < 0 && errno == EINTR);
	return (wr >= 0 && WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
}

/* Exit code of argv, its output in out; -1 also when it does not fit */
static int run_exec_capture(char *const argv[], char *out, size_t out_cap)
{
	char rest[256];
	size_t used = 0U;
	bool cut_off = false;
	pid_t pid;
	int fd, rc;

	if (!out || out_cap == 0U)
		return -1;
	out[0] = '\0';
	if (no_commands())
		return 0;
	fd = spawn_reader(argv, &pid);
	if (fd < 0)
		return -1;
	for (;;) {
		bool full = used + 1U >= out_cap;
		ssize_t nr = full ? read(fd, rest, sizeof(rest)) :
				    read(fd, out + used, out_cap - 1U - used);

		if (nr < 0 && errno == EINTR)
			continue;
		if (nr <= 0)
			break;
		if (full)
			cut_off = true;
		else
			used += (size_t)nr;
	}
	out[used] = '\0';
	close(fd);
	rc = reap_exit(pid);
	return cut_off ? -1 : rc;
}

/* The same with every line of the output given to fn, however long it all is */
static int run_exec_lines(char *const argv[], void (*fn)(char *line, void *arg), void *arg)
{
	char line[256];
	FILE *fp;
	pid_t pid;
	int fd;

	if (no_commands())
		return 0;
	fd = spawn_reader(argv, &pid);
	if (fd < 0)
		return -1;
	fp = fdopen(fd, "r");
	if (!fp) {
		close(fd);
		(void)reap_exit(pid);
		return -1;
	}
	while (fgets(line, sizeof(line), fp)) {
		line[strcspn(line, "\n")] = '\0';
		fn(line, arg);
	}
	fclose(fp);
	return reap_exit(pid);
}

/* ---------------- JSON of ubus and board.json ---------------- */

static const char *js_ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

/* Behind the value at @p, NULL when the text ends in it */
static const char *js_skip(const char *p)
{
	int depth = 0;

	p = js_ws(p);
	do {
		if (*p == '\0')
			return NULL;
		if (*p == '"') {
			for (p++; *p != '"'; p++) {
				if (*p == '\\')
					p++;
				if (*p == '\0')
					return NULL;
			}
			p++;
		} else if (*p == '{' || *p == '[') {
			depth++;
			p++;
		} else if (*p == '}' || *p == ']') {
			depth--;
			p++;
		} else if (*p == ',' || *p == ':' || isspace((unsigned char)*p)) {
			p++;
		} else {
			while (*p && !strchr(",:]}\"", *p) && !isspace((unsigned char)*p))
				p++;
		}
	} while (depth > 0);
	return p;
}

/* A string without its escapes, or a number or bool as it is */
static bool js_str(const char *v, char *out, size_t cap)
{
	size_t n = 0U;

	out[0] = '\0';
	if (!v)
		return false;
	v = js_ws(v);
	if (*v != '"') {
		while (*v && !strchr(",]}[{", *v) && !isspace((unsigned char)*v) && n + 1U < cap)
			out[n++] = *v++;
		out[n] = '\0';
		return n > 0U;
	}
	for (v++; *v && *v != '"' && n + 1U < cap; v++) {
		if (*v == '\\') {
			v++;
			if (!*v)
				break;
			out[n++] = (*v == 'n') ? '\n' : (*v == 't') ? '\t' : *v;
		} else {
			out[n++] = *v;
		}
	}
	out[n] = '\0';
	return true;
}

/*
 * Next member of an object or array: *it starts at the value itself. Returns
 * the member's value; key (may be NULL) gets its name in an object.
 */
static const char *js_next(const char **it, bool first, char *key, size_t cap)
{
	const char *p = *it, *v;
	bool obj = key != NULL;

	if (!p)
		return NULL;
	p = js_ws(p);
	if (first) {
		if (*p != (obj ? '{' : '['))
			return NULL;
		p++;
	} else if (*p == ',') {
		p++;
	} else {
		return NULL;
	}
	p = js_ws(p);
	if (*p == '\0' || *p == '}' || *p == ']')
		return NULL;
	if (obj) {
		if (*p != '"' || !js_str(p, key, cap))
			return NULL;
		p = js_skip(p);
		if (!p)
			return NULL;
		p = js_ws(p);
		if (*p != ':')
			return NULL;
		p++;
	}
	v = js_ws(p);
	*it = js_skip(v);
	return *it ? v : NULL;
}

static const char *js_get(const char *obj, const char *key)
{
	const char *it = obj, *v;
	char name[48];
	bool first = true;

	while ((v = js_next(&it, first, name, sizeof(name))) != NULL) {
		if (strcmp(name, key) == 0)
			return v;
		first = false;
	}
	return NULL;
}

static bool js_true(const char *v)
{
	return v && strncmp(v, "true", 4U) == 0;
}

/* ---------------- Live state of the radios ---------------- */

/*
 * What the running system says, never what is wished for. The daemon asks
 * every second or more often, so each source has its own pace:
 *   netifd (which interface is on which radio)       10 s, 3 s while not settled
 *   iw dev (channel, width, power; one call for all)  3 s
 *   iw survey (channel load between two calls)        5 s
 *   board.json, iw phy channels (what it can do)     60 s, 10 s while settings wait
 */
#define LIVE_STATUS_MS   10000ULL
#define LIVE_IW_MS       3000ULL
#define LIVE_SURVEY_MS   5000ULL
#define LIVE_CAPS_MS     60000ULL
#define LIVE_CAPS_WAIT_MS 10000ULL
#define LIVE_STA_MS      800ULL
#define LIVE_SETTLE_MS   60000ULL

static struct {
	uint64_t status, iw, survey, caps, sta; /* when to ask again */
	uint64_t settle;                        /* a reload is going on until here */
} g_due;

static struct zmesh_sta_metric_ir g_sta_cache[ZMESH_MAX_AGENT_STAS];
static size_t g_sta_cached;
static char g_uplink_if[16]; /* bridge port the controller was last seen on */

/* Mesh and client interfaces on the air: each may be the way to the controller */
static struct { char phy[16]; uint8_t band, channel; } g_uplinks[4];
static size_t g_uplink_n;
static uint8_t g_uplink_reserved; /* 5 GHz channel of a backhaul to come, 0: none */

void zmesh_zwrt_reserve_uplink(uint8_t channel)
{
	g_uplink_reserved = channel;
}

static void live_reset(void)
{
	memset(g_live, 0, sizeof(g_live));
	memset(&g_due, 0, sizeof(g_due));
	g_sta_cached = 0U;
	g_uplink_if[0] = '\0';
	g_uplink_n = 0U;
}

/* "HE80" -> generation and width; false: none, legacy or unknown */
static bool parse_htmode(const char *s, uint8_t *gen, uint16_t *width)
{
	static const char *const names[4] = { "HT", "VHT", "HE", "EHT" };
	unsigned int i;

	for (i = 0U; i < 4U; ++i) {
		size_t n = strlen(names[i]);

		if (strncmp(s, names[i], n) != 0 || !isdigit((unsigned char)s[n]))
			continue;
		*gen = (uint8_t)i;
		*width = (uint16_t)strtoul(s + n, NULL, 10);
		return true;
	}
	return false;
}

static int width_idx(uint16_t width)
{
	static const uint16_t w[5] = { 20U, 40U, 80U, 160U, 320U };
	int i;

	for (i = 0; i < 5; ++i) {
		if (w[i] == width)
			return i;
	}
	return -1;
}

static bool netdev_mac(const char *ifname, uint8_t mac[6])
{
	char path[160], s[32];

	(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/address",
		       g_root_prefix, ifname);
	return read_small_file(path, s, sizeof(s)) && zmesh_parse_mac(s, mac) &&
	       !zmesh_mac_is_zero(mac);
}

static bool netdev_phy(const char *ifname, char *phy, size_t cap)
{
	char path[160];

	(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/phy80211/name",
		       g_root_prefix, ifname);
	return read_small_file(path, phy, cap);
}

static bool net_is_lan(const char *v)
{
	const char *it = v, *e;
	char s[24];
	bool first = true;

	if (!v)
		return false;
	if (*v != '[')
		return js_str(v, s, sizeof(s)) && strcmp(s, "lan") == 0;
	while ((e = js_next(&it, first, NULL, 0U)) != NULL) {
		if (js_str(e, s, sizeof(s)) && strcmp(s, "lan") == 0)
			return true;
		first = false;
	}
	return false;
}

/* Interfaces of a radio; the first AP on the lan network is the main one */
static void live_parse_status(struct zwrt_live *l, const char *obj)
{
	const char *it = js_get(obj, "interfaces"), *v;
	bool first = true, have_main = false;
	char s[48];

	l->pending = js_true(js_get(obj, "pending"));
	l->gen = ZMESH_GEN_NONE;
	if (js_str(js_get(js_get(obj, "config"), "htmode"), s, sizeof(s))) {
		uint16_t w;

		(void)parse_htmode(s, &l->gen, &w);
	}
	l->n_ap = 0U;
	l->has_sta = false;
	for (; (v = js_next(&it, first, NULL, 0U)) != NULL; first = false) {
		const char *cfg = js_get(v, "config");
		struct zmesh_bss_ir b;

		memset(&b, 0, sizeof(b));
		if (!js_str(js_get(v, "ifname"), b.ifname, sizeof(b.ifname)) || !b.ifname[0])
			continue;
		(void)js_str(js_get(cfg, "mode"), s, sizeof(s));
		if (strcmp(s, "sta") == 0)
			l->has_sta = true;
		if (strcmp(s, "ap") != 0 || !netdev_mac(b.ifname, b.bssid))
			continue;
		(void)js_str(js_get(cfg, "ssid"), b.ssid, sizeof(b.ssid));
		if (l->n_ap >= ZWRT_MAX_BSS)
			continue;
		if (!have_main && net_is_lan(js_get(cfg, "network"))) {
			have_main = true;
			memmove(&l->ap[1], &l->ap[0], l->n_ap * sizeof(l->ap[0]));
			l->ap[0] = b;
			l->n_ap++;
		} else {
			l->ap[l->n_ap++] = b;
		}
	}
}

static void live_status(size_t n_rad)
{
	char *av[] = { "ubus", "-t", "2", "call", "network.wireless", "status", NULL };
	size_t i;

	if (run_exec_capture(av, g_cmd_buf, sizeof(g_cmd_buf)) != 0)
		return;
	for (i = 0U; i < n_rad; ++i) {
		const char *o = js_get(g_cmd_buf, g_radios[i].uci_name);

		if (o)
			live_parse_status(&g_live[i], o);
	}
}

static struct zwrt_live *live_by_ifname(size_t n_rad, const char *ifname)
{
	size_t i;

	for (i = 0U; i < n_rad; ++i) {
		if (g_live[i].n_ap > 0U && strcmp(g_live[i].ap[0].ifname, ifname) == 0)
			return &g_live[i];
	}
	return NULL;
}

/* "28.00 dBm" -> 28 */
static int dbm_round(const char *s)
{
	char *end;
	long v = strtol(s, &end, 10);

	if (*end == '.' && end[1] >= '5')
		v += (v < 0) ? -1 : 1;
	return (int)v;
}

static uint8_t freq_band(unsigned long mhz)
{
	return (mhz < 3000UL) ? 0U : (mhz < 5925UL) ? 1U : 2U;
}

static void live_iw_dev(size_t n_rad)
{
	char *av[] = { "iw", "dev", NULL };
	struct zwrt_live *l = NULL;
	char *line, *save = NULL, *p, ifname[16] = "";
	bool uplink = false;
	size_t i;

	if (run_exec_capture(av, g_cmd_buf, sizeof(g_cmd_buf)) != 0)
		return;
	for (i = 0U; i < n_rad; ++i) {
		g_live[i].channel = 0U;
		g_live[i].has_txpower = false;
	}
	g_uplink_n = 0U;
	for (line = strtok_r(g_cmd_buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		unsigned int ch, freq, bw;

		p = line + strspn(line, " \t");
		if (strncmp(p, "phy#", 4U) == 0) {
			l = NULL;
		} else if (strncmp(p, "Interface ", 10U) == 0) {
			l = live_by_ifname(n_rad, p + 10);
			(void)snprintf(ifname, sizeof(ifname), "%.15s", p + 10);
			uplink = false;
		} else if (strncmp(p, "type ", 5U) == 0) {
			uplink = strncmp(p + 5, "mesh", 4U) == 0 ||
				 strncmp(p + 5, "managed", 7U) == 0;
		} else if (uplink && sscanf(p, "channel %u (%u MHz)", &ch, &freq) == 2) {
			/* A client without a connection has no channel */
			if (ch == 0U || ch > 255U ||
			    g_uplink_n >= sizeof(g_uplinks) / sizeof(g_uplinks[0]))
				continue;
			g_uplinks[g_uplink_n].band = freq_band(freq);
			g_uplinks[g_uplink_n].channel = (uint8_t)ch;
			if (!netdev_phy(ifname, g_uplinks[g_uplink_n].phy,
					sizeof(g_uplinks[0].phy)))
				g_uplinks[g_uplink_n].phy[0] = '\0';
			g_uplink_n++;
		} else if (l && sscanf(p, "channel %u (%u MHz), width: %u", &ch, &freq, &bw) == 3 &&
			   ch > 0U && ch < 256U) {
			l->channel = (uint8_t)ch;
			if (l->freq != freq) {
				l->freq = (uint16_t)freq;
				l->has_util = false;
				l->active_ms = 0ULL;
			}
			l->bw_mhz = (uint16_t)bw;
		} else if (l && strncmp(p, "txpower ", 8U) == 0) {
			l->txpower = (int8_t)dbm_round(p + 8);
			l->has_txpower = true;
		}
	}
}

/*
 * With radar channels only: hostapd knows whether it still listens before
 * sending. 160 MHz on 36-48 reach up to 64.
 */
static void live_cac(struct zwrt_live *l)
{
	char obj[32];
	char *av[] = { "ubus", "-t", "2", "call", obj, "get_status", NULL };

	l->cac = false;
	if (l->channel < ((l->bw_mhz >= 160U) ? 36U : 52U) || l->channel > 144U ||
	    l->freq < 5000U || l->freq > 5900U)
		return;
	(void)snprintf(obj, sizeof(obj), "hostapd.%.15s", l->ap[0].ifname);
	if (run_exec_capture(av, g_cmd_buf, sizeof(g_cmd_buf)) == 0)
		l->cac = js_true(js_get(js_get(g_cmd_buf, "dfs"), "cac_active"));
}

static void live_survey(struct zwrt_live *l)
{
	char *av[] = { "iw", "dev", l->ap[0].ifname, "survey", "dump", NULL };
	unsigned long long active = 0ULL, busy = 0ULL;
	bool in_use = false, has_busy = false;
	char *line, *save = NULL, *p;

	if (run_exec_capture(av, g_cmd_buf, sizeof(g_cmd_buf)) != 0) {
		l->has_util = false;
		return;
	}
	for (line = strtok_r(g_cmd_buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		p = line + strspn(line, " \t");
		if (strncmp(p, "frequency:", 10U) == 0) {
			in_use = strstr(p, "[in use]") != NULL &&
				 strtoul(p + 10, NULL, 10) == l->freq;
		} else if (in_use && strncmp(p, "channel active time:", 20U) == 0) {
			active = strtoull(p + 20, NULL, 10);
		} else if (in_use && strncmp(p, "channel busy time:", 18U) == 0) {
			busy = strtoull(p + 18, NULL, 10);
			has_busy = true;
		}
	}
	if (!has_busy || active == 0ULL) {
		l->has_util = false;
		return;
	}
	if (l->active_ms > 0ULL && active > l->active_ms && busy >= l->busy_ms) {
		unsigned long long da = active - l->active_ms, db = busy - l->busy_ms;

		l->util = (uint8_t)((db >= da) ? 255ULL : db * 255ULL / da);
		l->has_util = true;
	} else if (active < l->active_ms || busy < l->busy_ms) {
		l->has_util = false; /* counters restarted */
	}
	l->active_ms = active;
	l->busy_ms = busy;
}

/* Of the radios of one wiphy each has its part of the band */
static bool in_range(const struct zwrt_live *l, unsigned long mhz)
{
	uint8_t i;

	for (i = 0U; i < l->n_range; ++i) {
		if (mhz * 1000UL >= l->range[i][0] && mhz * 1000UL <= l->range[i][1])
			return true;
	}
	return l->n_range == 0U;
}

/* "Band 2:\n * 5180 MHz [36]\n Maximum TX power: 23.0 dBm ..." of this radio */
static void live_channels(struct zwrt_live *l, uint8_t band)
{
	char *av[] = { "iw", "phy", l->phy, "channels", NULL };
	char *line, *save = NULL, *p;
	uint64_t chans = 0ULL;
	int bit = -1;

	if (!l->phy[0] || run_exec_capture(av, g_cmd_buf, sizeof(g_cmd_buf)) != 0)
		return;
	memset(l->chan_power, 0, sizeof(l->chan_power));
	for (line = strtok_r(g_cmd_buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
		p = line + strspn(line, " \t");
		if (p[0] == '*' && p[1] == ' ') {
			unsigned long freq = strtoul(p + 2, NULL, 10);
			const char *b = strchr(p, '[');

			bit = -1;
			if (!b || freq_band(freq) != band || !in_range(l, freq) || strstr(p, "(disabled)"))
				continue;
			bit = zmesh_chan_bit(band, (uint8_t)strtoul(b + 1, NULL, 10));
			if (bit >= 0)
				chans |= 1ULL << bit;
		} else if (bit >= 0 && strncmp(p, "Maximum TX power:", 17U) == 0) {
			l->chan_power[bit] = (int8_t)dbm_round(p + 17);
		}
	}
	l->chans = chans;
}

/* "radios": [ { "index": 0, "freq_ranges": [ [ 2401000, 2495000 ] ] }, ... ] */
static void live_ranges(struct zwrt_live *l, uint8_t sub, const char *radios)
{
	const char *v, *r, *e;
	bool first = true, f2;
	char s[16];

	l->n_range = 0U;
	for (; (v = js_next(&radios, first, NULL, 0U)) != NULL; first = false) {
		if (!js_str(js_get(v, "index"), s, sizeof(s)) || strtoul(s, NULL, 10) != sub)
			continue;
		r = js_get(v, "freq_ranges");
		for (f2 = true; l->n_range < ZWRT_MAX_RANGES &&
				(v = js_next(&r, f2, NULL, 0U)) != NULL; f2 = false) {
			uint32_t *to = l->range[l->n_range];

			e = js_next(&v, true, NULL, 0U);
			if (!js_str(e, s, sizeof(s)))
				continue;
			to[0] = (uint32_t)strtoul(s, NULL, 10);
			e = js_next(&v, false, NULL, 0U);
			if (!js_str(e, s, sizeof(s)))
				continue;
			to[1] = (uint32_t)strtoul(s, NULL, 10);
			l->n_range++;
		}
		return;
	}
}

/* Another radio on the same band of the same wiphy: the band says too little */
static bool shares_band(size_t idx, size_t n_rad)
{
	size_t i;

	for (i = 0U; i < n_rad; ++i) {
		if (i != idx && g_radios[i].has_sub && g_radios[i].band == g_radios[idx].band &&
		    strcmp(g_live[i].phy, g_live[idx].phy) == 0)
			return true;
	}
	return false;
}

static void live_caps(size_t n_rad)
{
	static const char *const bands[3] = { "2G", "5G", "6G" };
	char path[160], key[24], s[16];
	const char *wlan, *it, *v;
	size_t i;

	build_path(path, sizeof(path), "/etc/board.json");
	if (!read_small_file(path, g_cmd_buf, sizeof(g_cmd_buf)))
		g_cmd_buf[0] = '\0';
	wlan = js_get(g_cmd_buf, "wlan");
	for (i = 0U; i < n_rad; ++i) {
		struct zwrt_live *l = &g_live[i];
		uint32_t modes = 0U;
		bool first = true;
		char phy[16];

		(void)snprintf(phy, sizeof(phy), "%s", l->phy);

		/* The phy: from the netdev, else as the config names it */
		if (l->n_ap == 0U || !netdev_phy(l->ap[0].ifname, l->phy, sizeof(l->phy))) {
			(void)snprintf(l->phy, sizeof(l->phy), "%s",
				       g_radios[i].phy[0] ? g_radios[i].phy : phy);
			for (it = wlan; g_radios[i].path[0] &&
			     (v = js_next(&it, first, key, sizeof(key))) != NULL; first = false) {
				char bp[96];

				if (js_str(js_get(v, "path"), bp, sizeof(bp)) &&
				    strcmp(bp, g_radios[i].path) == 0) {
					(void)snprintf(l->phy, sizeof(l->phy), "%.15s", key);
					break;
				}
			}
		}
		if (strcmp(phy, l->phy) != 0) {
			l->modes = 0U;
			l->chans = 0ULL;
			memset(l->chan_power, 0, sizeof(l->chan_power));
		}
		v = js_get(js_get(wlan, l->phy), "info");
		if (g_radios[i].has_sub && v)
			live_ranges(l, g_radios[i].sub, js_get(v, "radios"));
		it = js_get(js_get(js_get(v, "bands"), bands[g_radios[i].band]), "modes");
		for (first = true; (v = js_next(&it, first, NULL, 0U)) != NULL; first = false) {
			uint16_t w;
			uint8_t gen;

			if (js_str(v, s, sizeof(s)) && parse_htmode(s, &gen, &w) &&
			    width_idx(w) >= 0)
				modes |= (uint32_t)ZMESH_MODE_BIT(gen, (unsigned int)width_idx(w));
		}
		if (modes)
			l->modes = modes;
	}
	for (i = 0U; i < n_rad; ++i) {
		if (g_radios[i].has_sub && g_live[i].n_range == 0U && shares_band(i, n_rad))
			g_live[i].chans = 0ULL;
		else
			live_channels(&g_live[i], g_radios[i].band);
	}
}

/* The radio was configured to run but does not (yet) */
static bool live_settled(size_t n_rad)
{
	size_t i;

	for (i = 0U; i < n_rad; ++i) {
		if (!g_radios[i].disabled && (g_live[i].channel == 0U || g_live[i].cac))
			return false;
	}
	return true;
}

static void live_update(size_t n_rad)
{
	uint64_t now = zmesh_mono_ms();
	bool status = false;
	size_t i;

	for (i = 0U; i < n_rad; ++i) {
		if (strcmp(g_live[i].uci_name, g_radios[i].uci_name) == 0)
			continue;
		memset(&g_live[i], 0, sizeof(g_live[i]));
		(void)snprintf(g_live[i].uci_name, sizeof(g_live[i].uci_name), "%.23s",
			       g_radios[i].uci_name);
		g_live[i].gen = ZMESH_GEN_NONE;
		g_due.status = g_due.caps = 0ULL;
	}
	for (; i < ZMESH_MAX_RADIOS; ++i)
		memset(&g_live[i], 0, sizeof(g_live[i]));
	if (no_commands())
		return;
	if (now >= g_due.status) {
		live_status(n_rad);
		status = true;
	}
	if (status || now >= g_due.iw) {
		live_iw_dev(n_rad);
		for (i = 0U; i < n_rad; ++i)
			live_cac(&g_live[i]);
		g_due.iw = now + LIVE_IW_MS;
	}
	if (status)
		g_due.status = now + ((now < g_due.settle || !live_settled(n_rad)) ?
				      LIVE_IW_MS : LIVE_STATUS_MS);
	if (now >= g_due.survey) {
		for (i = 0U; i < n_rad; ++i) {
			if (g_live[i].channel)
				live_survey(&g_live[i]);
		}
		g_due.survey = now + LIVE_SURVEY_MS;
	}
	if (now >= g_due.caps) {
		live_caps(n_rad);
		g_due.caps = now + LIVE_CAPS_MS;
		for (i = 0U; i < n_rad; ++i) {
			if (g_live[i].cfg_wait)
				g_due.caps = now + LIVE_CAPS_WAIT_MS;
		}
	}
}

/* Ask everything again soon: the Wi-Fi was reloaded */
static void live_expire(void)
{
	uint64_t now = zmesh_mono_ms();

	memset(&g_due, 0, sizeof(g_due));
	g_due.settle = now + LIVE_SETTLE_MS;
}

static bool lookup_phy_mac(size_t idx, const char *phy, uint8_t sub, uint8_t mac_out[6])
{
	char path[256], mac_s[32];
	struct zwrt_live *l = &g_live[idx];

	if (l->has_ruid) {
		memcpy(mac_out, l->ruid, 6U);
		return true;
	}
	(void)snprintf(path, sizeof(path), "%.95s/sys/class/ieee80211/%.15s/macaddress",
		       g_root_prefix, phy);
	if (read_small_file(path, mac_s, sizeof(mac_s)) &&
	    zmesh_parse_mac(mac_s, mac_out)) {
		/* Radios of one wiphy share its address */
		mac_out[5] = (uint8_t)(mac_out[5] + sub);
	} else if (netdev_mac(g_bridge, mac_out)) {
		mac_out[5] = (uint8_t)(mac_out[5] + (uint8_t)(idx + 1U));
	} else {
		return false;
	}
	/* Kept: another ID later would be another radio for the controller */
	memcpy(l->ruid, mac_out, 6U);
	l->has_ruid = true;
	return true;
}

static bool is_lan_ap(const struct zwrt_iface_cfg *vi)
{
	return vi->uci_name[0] && strcmp(vi->mode, "ap") == 0 &&
	       (!vi->network[0] || strcmp(vi->network, "lan") == 0);
}

#define CHANS_5GL 0xFFULL	/* zmesh_chan_bit() of channels 36-64 */

/* The two 5 GHz radios of the unit, in the order of the config */
static bool pair_5g(size_t *a, size_t *b)
{
	size_t i, n = 0U;

	for (i = 0U; i < ZMESH_MAX_RADIOS && n < 2U; ++i) {
		if (!g_radios[i].uci_name[0] || g_radios[i].band != 1U)
			continue;
		*(n ? b : a) = i;
		n++;
	}
	return n == 2U;
}

/*
 * 1: the high one of two 5 GHz radios ("5gh"), by its channels. While these
 * are not known, and with the same channels on both, the second one in the
 * config.
 */
static uint8_t radio_subband(size_t idx)
{
	size_t a = 0U, b = 0U;
	uint64_t ca, cb;
	bool swap;

	if (!pair_5g(&a, &b) || g_radios[idx].band != 1U)
		return 0U;
	if (idx != a && idx != b)
		return 1U;
	ca = g_live[a].chans;
	cb = g_live[b].chans;
	if (ca && cb && (ca & -ca) != (cb & -cb))	/* the lowest channel */
		swap = (ca & -ca) > (cb & -cb);
	else if (ca && cb)
		swap = ca > cb;
	else
		swap = (ca && (ca & CHANS_5GL) == 0ULL) || (cb && (cb & ~CHANS_5GL) == 0ULL);
	return ((idx == a) == swap) ? 1U : 0U;
}

/* Nothing says yet which of two 5 GHz radios is which */
static bool subband_open(size_t idx)
{
	size_t a = 0U, b = 0U;

	return g_radios[idx].band == 1U && pair_5g(&a, &b) &&
	       !g_live[a].chans && !g_live[b].chans;
}

static void fill_radio(struct zmesh_radio_ir *dst, size_t i, size_t n_if)
{
	const struct zwrt_radio_cfg *rc = &g_radios[i];
	const struct zwrt_live *l = &g_live[i];
	size_t j, aps = 0U, off = 0U, main_if = n_if;
	uint16_t w = 0U;
	int bit;

	memset(dst, 0, sizeof(*dst));
	dst->band = rc->band;
	dst->subband = radio_subband(i);
	dst->subband_mask = (dst->band == 0U) ? ZMESH_SUBBAND_2G :
			    (dst->band == 1U) ? (ZMESH_SUBBAND_5GL | ZMESH_SUBBAND_5GH) :
			    ZMESH_SUBBAND_6G;
	dst->dialect = ZMESH_DIALECT_NL80211;
	(void)snprintf(dst->ctrl_dir, sizeof(dst->ctrl_dir), "/var/run/hostapd");

	for (j = 0U; j < n_if; ++j) {
		if (strcmp(g_ifaces[j].device, rc->uci_name) != 0 ||
		    strcmp(g_ifaces[j].mode, "ap") != 0)
			continue;
		aps++;
		off += g_ifaces[j].disabled ? 1U : 0U;
		if (main_if == n_if || (!is_lan_ap(&g_ifaces[main_if]) && is_lan_ap(&g_ifaces[j])))
			main_if = j;
	}
	dst->disabled = rc->disabled || (aps > 0U && off == aps);

	if (l->phy[0])
		(void)snprintf(dst->phy_name, sizeof(dst->phy_name), "%s", l->phy);
	else
		(void)snprintf(dst->phy_name, sizeof(dst->phy_name), "phy%zu",
			       rc->has_sub ? (size_t)0U : i);
	if (l->n_ap > 0U) {
		(void)snprintf(dst->ifname, sizeof(dst->ifname), "%s", l->ap[0].ifname);
		(void)snprintf(dst->ssid, sizeof(dst->ssid), "%s", l->ap[0].ssid);
	} else {
		/* As mac80211.sh names them; MT7993: phy0.0-ap0, phy0.1-ap0 */
		if (rc->has_sub)
			(void)snprintf(dst->ifname, sizeof(dst->ifname), "%.8s.%u-ap0",
				       dst->phy_name, (unsigned)rc->sub % 10U);
		else
			(void)snprintf(dst->ifname, sizeof(dst->ifname), "%.11s-ap0",
				       dst->phy_name);
		if (main_if < n_if)
			(void)snprintf(dst->ssid, sizeof(dst->ssid), "%.32s",
				       g_ifaces[main_if].ssid);
	}
	(void)lookup_phy_mac(i, dst->phy_name, rc->has_sub ? rc->sub : 0U, dst->ruid);
	/*
	 * The AP's own address, the one its client reports carry: zmeshd drops
	 * a BSSID that no radio of the node has. No netdev, no BSSID.
	 */
	(void)netdev_mac(dst->ifname, dst->bssid);

	/* Settings */
	dst->cfg_channel = rc->channel;
	dst->cfg_gen = ZMESH_GEN_NONE;
	if (parse_htmode(rc->opt[OPT_HTMODE], &dst->cfg_gen, &w))
		dst->cfg_width = w;
	dst->cfg_txpower = (int8_t)atoi(rc->opt[OPT_TXPOWER]);
	dst->cfg_err = l->cfg_err;

	/* Live values */
	dst->valid = ZMESH_RV_STATE;
	dst->gen = ZMESH_GEN_NONE;
	dst->modes = l->modes;
	dst->chans = l->chans;
	for (bit = 0; bit < 60; ++bit) {
		if (l->chan_power[bit] > dst->max_txpower)
			dst->max_txpower = l->chan_power[bit];
	}
	dst->up = !rc->disabled && l->n_ap > 0U && l->channel > 0U && !l->cac &&
		  !zmesh_mac_is_zero(dst->bssid);
	dst->starting = !dst->up && !dst->disabled && (l->pending || l->cac);
	if (!dst->up)
		return;
	dst->channel = l->channel;
	dst->bw_mhz = l->bw_mhz;
	dst->gen = l->gen;
	dst->valid |= ZMESH_RV_CHANNEL | ZMESH_RV_BW;
	if (l->has_txpower) {
		dst->txpower_dbm = l->txpower;
		dst->valid |= ZMESH_RV_TXPOWER;
	}
	if (l->has_util) {
		dst->util = l->util;
		dst->valid |= ZMESH_RV_UTIL;
	}
	for (j = 1U; j < l->n_ap && dst->extra_count < ZMESH_MAX_EXTRA_BSS; ++j)
		dst->extra[dst->extra_count++] = l->ap[j];
}

static zmesh_err_t zwrt_probe_radios(struct zmesh_radio_ir *radios, size_t max_radios,
				     size_t *count_out, char *vendor_out, size_t vendor_sz,
				     char *model_out, size_t model_sz)
{
	size_t n_rad = 0U, n_if = 0U, i, out_n = 0U;
	char path[256], model_buf[64];

	if (!radios || !count_out || max_radios == 0U)
		return ZMESH_ERR_INVAL;

	parse_wireless_uci(&n_rad, &n_if);
	live_update(n_rad);
	for (i = 0U; i < n_rad && out_n < max_radios; ++i)
		fill_radio(&radios[out_n++], i, n_if);
	*count_out = out_n;

	if (vendor_out && vendor_sz > 0U)
		(void)snprintf(vendor_out, vendor_sz, "ZWRT");
	if (model_out && model_sz > 0U) {
		build_path(path, sizeof(path), "/tmp/sysinfo/model");
		if (read_small_file(path, model_buf, sizeof(model_buf)))
			(void)snprintf(model_out, model_sz, "%.47s", model_buf);
		else
			(void)snprintf(model_out, model_sz, "ZWRT-Router");
	}
	return (out_n > 0U) ? ZMESH_OK : ZMESH_ERR_NOENT;
}

static zmesh_err_t zwrt_probe_radio(struct zmesh_radio_ir *out)
{
	size_t n = 0U;

	if (!out)
		return ZMESH_ERR_INVAL;
	return zwrt_probe_radios(out, 1U, &n, NULL, 0U, NULL, 0U);
}

static const char *akm_to_uci_enc(const struct zmesh_intent_ir *intent)
{
	if (!intent || !intent->passphrase[0] || intent->akm_mask == ZMESH_AKM_OPEN)
		return "none";
	if (intent->akm_mask == ZMESH_AKM_SAE)
		return "sae";
	if (intent->akm_mask == ZMESH_AKM_PSK2)
		return "psk2+ccmp";
	return "sae-mixed";
}

static bool radio_matches_band_mask(const char *dev_name, size_t n_rad, uint8_t band_mask)
{
	size_t i;

	if (band_mask == 0U)
		return true;
	if (band_mask == ZMESH_BAND_NONE)
		return false;
	for (i = 0U; i < n_rad; ++i) {
		if (strcmp(g_radios[i].uci_name, dev_name) == 0) {
			uint8_t bit = (uint8_t)(1U << g_radios[i].band);
			return (band_mask & bit) != 0U;
		}
	}
	return true;
}

static uint8_t zwrt_dbm_to_rcpi(int8_t dbm)
{
	int v = ((int)dbm + 110) * 2;
	if (v < 0)
		return 0U;
	if (v > 220)
		return 220U;
	return (uint8_t)v;
}

/* "iw station dump", fed line by line */
struct sta_parse {
	const struct zmesh_bss_ir *bss;
	uint8_t band;
	struct zmesh_sta_metric_ir *out;
	size_t  max, count;
	struct zmesh_sta_metric_ir cur;
	bool    have, auth, assoc, avg;
};

static void sta_flush(struct sta_parse *sp)
{
	if (sp->have && sp->auth && sp->assoc && sp->count < sp->max)
		sp->out[sp->count++] = sp->cur;
	memset(&sp->cur, 0, sizeof(sp->cur));
	sp->have = sp->avg = false;
	sp->auth = sp->assoc = true;
}

static void sta_line(char *line, void *arg)
{
	struct sta_parse *sp = arg;
	struct zmesh_sta_metric_ir *cur = &sp->cur;
	const char *p = line + strspn(line, " \t");
	long v;

	if (strncmp(p, "Station ", 8U) == 0) {
		char mac_s[18];

		sta_flush(sp);
		/* "Station aa:bb:cc:dd:ee:ff (on phy0-ap0)" */
		(void)snprintf(mac_s, sizeof(mac_s), "%.17s", p + 8U);
		if (zmesh_parse_mac(mac_s, cur->mac)) {
			memcpy(cur->bssid, sp->bss->bssid, 6U);
			(void)snprintf(cur->ifname, sizeof(cur->ifname), "%s", sp->bss->ifname);
			cur->band = sp->band;
			sp->have = true;
		}
		return;
	}
	if (!sp->have)
		return;
	if (strncmp(p, "authorized:", 11U) == 0) {
		sp->auth = (strstr(p + 11U, "yes") != NULL);
	} else if (strncmp(p, "associated:", 11U) == 0) {
		sp->assoc = (strstr(p + 11U, "yes") != NULL);
	} else if (strncmp(p, "signal avg:", 11U) == 0 ||
		   (strncmp(p, "signal:", 7U) == 0 && !sp->avg)) {
		v = strtol(strchr(p, ':') + 1, NULL, 10);
		if (v < 0L && v >= -120L) {
			cur->rssi_dbm = (int8_t)v;
			cur->rcpi = zwrt_dbm_to_rcpi(cur->rssi_dbm);
			sp->avg = (p[6] == ' ');
		}
	} else if (strncmp(p, "tx bitrate:", 11U) == 0) {
		v = strtol(p + 11U, NULL, 10);
		if (v > 0L && v <= 65535L)
			cur->tx_mbps = (uint16_t)v;
	} else if (strncmp(p, "rx bitrate:", 11U) == 0) {
		v = strtol(p + 11U, NULL, 10);
		if (v > 0L && v <= 65535L)
			cur->rx_mbps = (uint16_t)v;
	} else if (strncmp(p, "connected time:", 15U) == 0) {
		v = strtol(p + 15U, NULL, 10);
		if (v > 0L)
			cur->online_sec = (uint32_t)v;
	}
}

static zmesh_err_t dump_stations(const struct zmesh_bss_ir *bss, uint8_t band,
				 struct zmesh_sta_metric_ir *out, size_t max, size_t *count)
{
	char ifn[16];
	char *av[] = { "iw", "dev", ifn, "station", "dump", NULL };
	struct sta_parse sp;

	memset(&sp, 0, sizeof(sp));
	sp.bss = bss;
	sp.band = band;
	sp.out = out + *count;
	sp.max = max - *count;
	sta_flush(&sp);
	(void)snprintf(ifn, sizeof(ifn), "%s", bss->ifname);
	if (run_exec_lines(av, sta_line, &sp) != 0)
		return ZMESH_ERR_IO;
	sta_flush(&sp);
	*count += sp.count;
	return ZMESH_OK;
}

/* Clients of every running AP. An error means "ask again", not "nobody is here" */
static zmesh_err_t zwrt_collect_stas(struct zmesh_sta_metric_ir *stas,
				     size_t max_stas, size_t *count_out)
{
	uint64_t now = zmesh_mono_ms();
	size_t n = 0U, i;
	uint8_t k;

	if (count_out)
		*count_out = 0U;
	if (!stas || max_stas == 0U)
		return ZMESH_ERR_INVAL;
	if (now >= g_due.sta) {
		for (i = 0U; i < ZMESH_MAX_RADIOS; ++i) {
			const struct zwrt_live *l = &g_live[i];

			for (k = 0U; k < l->n_ap && l->channel; ++k) {
				uint8_t mac[6];

				if (dump_stations(&l->ap[k], g_radios[i].band, g_sta_cache,
						  ZMESH_MAX_AGENT_STAS, &n) == ZMESH_OK)
					continue;
				/* Gone since the last look (a reload): so are its clients */
				g_due.status = 0ULL;
				if (netdev_mac(l->ap[k].ifname, mac))
					return ZMESH_ERR_IO;
			}
		}
		g_sta_cached = n;
		g_due.sta = now + LIVE_STA_MS;
	}
	n = (g_sta_cached < max_stas) ? g_sta_cached : max_stas;
	memcpy(stas, g_sta_cache, n * sizeof(stas[0]));
	if (count_out)
		*count_out = n;
	return ZMESH_OK;
}

static bool is_safe_uci_val(const char *s)
{
	if (!s)
		return false;
	for (; *s; ++s) {
		unsigned char c = (unsigned char)*s;
		if (c < 0x20U || c == 0x7FU)
			return false;
	}
	return true;
}

static bool g_uci_failed; /* a uci write since the last commit went wrong */

/* No shell here: uci gets the value as it is, also with a quote in it */
static void uci_run(char *const argv[])
{
	if (run_exec_sync(argv) != 0)
		g_uci_failed = true;
}

static void uci_set_kv(const char *key, const char *val)
{
	char expr[176];
	char *argv[4] = { "uci", "set", expr, NULL };

	if (!is_safe_uci_val(val))
		return;
	(void)snprintf(expr, sizeof(expr), "%.79s=%.90s", key, val);
	uci_run(argv);
}

static void uci_del_k(const char *key)
{
	char *av[5] = { "uci", "-q", "delete", (char *)key, NULL };
	(void)run_exec_sync(av); /* not there: fine */
}

static void uci_add_list_kv(const char *key, const char *val)
{
	char expr[176];
	char *argv[4] = { "uci", "add_list", expr, NULL };

	if (!is_safe_uci_val(val))
		return;
	(void)snprintf(expr, sizeof(expr), "%.79s=%.90s", key, val);
	uci_run(argv);
}

/* One commit for everything written above, or nothing of it */
static bool uci_commit_wireless(void)
{
	char *commit[] = { "uci", "commit", "wireless", NULL };
	char *revert[] = { "uci", "-q", "revert", "wireless", NULL };

	if (!g_uci_failed)
		uci_run(commit);
	if (!g_uci_failed)
		return true;
	(void)run_exec_sync(revert);
	return false;
}

/* ---------------- Radio settings from the controller ---------------- */

#define UCI_UNSET "__unset__"

static const char *const g_opt_names[OPT_MAX] = { "channel", "htmode", "txpower", "disabled" };

/* What becomes of one option of a wifi-device */
enum { RP_KEEP, RP_SET, RP_RESTORE, RP_FORGET };
struct radio_plan {
	uint8_t act[OPT_MAX];
	char    val[OPT_MAX][16]; /* RP_SET: new value, "" removes the option */
};
static struct radio_plan g_plan[ZMESH_MAX_RADIOS];

/* All 20 MHz channels that @width needs around @ch exist on the radio, l->chans is known */
static bool chan_width_ok(const struct zwrt_live *l, uint8_t band, uint8_t ch, uint16_t width)
{
	int bit = zmesh_chan_bit(band, ch), base = 0, end, n, i;

	if (bit < 0 || (l->chans & (1ULL << bit)) == 0U)
		return false;
	if (band == 0U)
		return width <= 40U;
	n = width / 20;
	if (band == 1U) {
		/* 36-64, 100-144, 149-177: a block does not cross them */
		base = (bit < 8) ? 0 : (bit < 20) ? 8 : 20;
		end  = (bit < 8) ? 8 : (bit < 20) ? 20 : 28;
	} else {
		end = 59;
	}
	base += (bit - base) / n * n;
	if (base + n > end)
		return false;
	for (i = base; i < base + n; ++i) {
		if ((l->chans & (1ULL << i)) == 0U)
			return false;
	}
	return true;
}

/* Can @phy ("" = not known) on this channel be this radio? Unknown counts as yes */
static bool radio_on_channel(size_t i, const char *phy, uint8_t band, uint8_t ch)
{
	const struct zwrt_live *l = &g_live[i];
	int bit = zmesh_chan_bit(band, ch);

	return g_radios[i].band == band &&
	       (!phy[0] || !l->phy[0] || strcmp(phy, l->phy) == 0) &&
	       (!l->chans || bit < 0 || (l->chans & (1ULL << bit)) != 0U);
}

/* Is the way to the controller perhaps a mesh or client interface of this radio? */
static bool radio_has_uplink(size_t i)
{
	const struct zwrt_live *l = &g_live[i];
	size_t j;

	/* As configured: also while a reload has taken the interface away */
	for (j = 0U; j < ZWRT_MAX_IFACES && !g_radios[i].disabled; ++j) {
		if (strcmp(g_ifaces[j].device, g_radios[i].uci_name) == 0 &&
		    !g_ifaces[j].disabled && (strcmp(g_ifaces[j].mode, "sta") == 0 ||
					      strcmp(g_ifaces[j].mode, "mesh") == 0))
			return true;
	}
	if (l->has_sta)
		return true;
	/* As it runs: one made at run time is in no config */
	for (j = 0U; j < g_uplink_n; ++j) {
		if (radio_on_channel(i, g_uplinks[j].phy, g_uplinks[j].band,
				     g_uplinks[j].channel))
			return true;
	}
	return g_uplink_reserved && radio_on_channel(i, "", 1U, g_uplink_reserved);
}

/*
 * Power limit in dBm of channel @ch, 0 = not known. With channel auto the
 * lowest (or @highest) of all usable channels, not the one of the running
 * channel: that changes, and without an AP there is none.
 */
static int power_limit(const struct zwrt_live *l, uint8_t band, uint8_t ch, bool highest)
{
	int bit = zmesh_chan_bit(band, ch), max = 0, i;

	if (ch != 0U)
		return (bit >= 0) ? l->chan_power[bit] : 0;
	for (i = 0; i < 64; ++i) {
		int p = l->chan_power[i];

		if (p > 0 && (max == 0 || (highest ? p > max : p < max)))
			max = p;
	}
	return max;
}

/* What option txpower @val gives on a radio with limit @max (0 = not known) */
static int power_of(const char *val, int max)
{
	int v = (val[0] && strcmp(val, UCI_UNSET) != 0) ? atoi(val) : INT8_MAX;

	return (max > 0 && v > max) ? max : v;
}

static void plan_set(struct radio_plan *p, unsigned int o, const char *val)
{
	p->act[o] = RP_SET;
	(void)snprintf(p->val[o], sizeof(p->val[o]), "%s", val);
}

/*
 * One radio: @c what the controller manages (NULL: nothing). Anything not
 * managed goes back to the value it had before, unless the user has changed
 * it here meanwhile. What the radio cannot do is refused and stays as it is.
 * What cannot be checked yet stays as it is too, with *wait set: it is planned
 * again once it can, see zwrt_radio_cfg_due().
 */
static uint8_t plan_radio(size_t i, const struct zmesh_radio_cfg_ir *c, struct radio_plan *p,
			  uint8_t *wait)
{
	static const char *const gens[4] = { "HT", "VHT", "HE", "EHT" };
	const struct zwrt_radio_cfg *r = &g_radios[i];
	const struct zwrt_live *l = &g_live[i];
	const bool known = l->chans && l->modes;
	uint8_t set = c ? c->set : 0U, err = ZMESH_RCFG_OK, gen = ZMESH_GEN_NONE, ch;
	bool uplink = radio_has_uplink(i);
	uint16_t width = 0U;
	char val[16];
	unsigned int o;
	int w;

	memset(p, 0, sizeof(*p));
	*wait = 0U;
	if ((set || r->orig[0][0] || r->orig[1][0] || r->orig[2][0] || r->orig[3][0]) &&
	    subband_open(i)) {
		*wait = RW_SUBBAND;
		return ZMESH_RCFG_WAIT;
	}
	for (o = 0U; o < OPT_MAX; ++o) {
		if (!r->orig[o][0])
			continue;
		p->act[o] = (r->wrote[o][0] &&
			     strcmp(r->wrote[o], r->opt[o][0] ? r->opt[o] : UCI_UNSET) != 0) ?
			    RP_FORGET : RP_RESTORE;
	}

	if (set & ZMESH_SET_HTMODE) {
		p->act[OPT_HTMODE] = RP_KEEP;
		w = width_idx(c->width);
		if (c->gen > ZMESH_GEN_EHT || w < 0) {
			err = ZMESH_RCFG_ERR_MODE;
		} else if (!known) {
			*wait = RW_TABLES;
		} else if ((l->modes & ZMESH_MODE_BIT(c->gen, (unsigned int)w)) == 0U) {
			err = ZMESH_RCFG_ERR_MODE;
		} else {
			(void)snprintf(val, sizeof(val), "%s%u", gens[c->gen], (unsigned)c->width);
			plan_set(p, OPT_HTMODE, val);
		}
	}
	if (set & ZMESH_SET_CHANNEL) {
		p->act[OPT_CHANNEL] = RP_KEEP;
		if (c->channel != 0U && zmesh_chan_bit(r->band, c->channel) < 0) {
			err = ZMESH_RCFG_ERR_CHANNEL;
		} else if (c->channel != 0U && !known) {
			*wait = RW_TABLES;
		} else if (c->channel != 0U && !chan_width_ok(l, r->band, c->channel, 20U)) {
			err = ZMESH_RCFG_ERR_CHANNEL;
		} else {
			(void)snprintf(val, sizeof(val), "%u", (unsigned)c->channel);
			plan_set(p, OPT_CHANNEL, c->channel ? val : "auto");
		}
	}
	if (*wait) /* for both, they belong together */
		p->act[OPT_CHANNEL] = p->act[OPT_HTMODE] = RP_KEEP;
	/* Both together, one of them may be the unit's own */
	ch = (p->act[OPT_CHANNEL] == RP_SET) ? c->channel :
	     (uint8_t)strtoul((p->act[OPT_CHANNEL] == RP_RESTORE) ? r->orig[OPT_CHANNEL] :
			      r->opt[OPT_CHANNEL], NULL, 10);
	(void)parse_htmode((p->act[OPT_HTMODE] == RP_SET) ? p->val[OPT_HTMODE] :
			   (p->act[OPT_HTMODE] == RP_RESTORE) ? r->orig[OPT_HTMODE] :
			   r->opt[OPT_HTMODE], &gen, &width);
	if (ch != 0U && width != 0U &&
	    (p->act[OPT_CHANNEL] == RP_SET || p->act[OPT_HTMODE] == RP_SET) &&
	    !chan_width_ok(l, r->band, ch, width)) {
		err = (p->act[OPT_HTMODE] == RP_SET) ? ZMESH_RCFG_ERR_MODE : ZMESH_RCFG_ERR_CHANNEL;
		p->act[OPT_CHANNEL] = p->act[OPT_HTMODE] = RP_KEEP;
		ch = r->channel;
	}
	if (uplink)
		ch = r->channel; /* stays, see below */

	if (set & ZMESH_SET_TXPOWER) {
		p->act[OPT_TXPOWER] = RP_KEEP;
		if (c->txpower_dbm < 1 || c->txpower_dbm > 36) {
			err = err ? err : ZMESH_RCFG_ERR_WRITE;
		} else {
			(void)snprintf(val, sizeof(val), "%d", (int)c->txpower_dbm);
			plan_set(p, OPT_TXPOWER, val);
		}
	} else if (set & ZMESH_SET_POWER_LEVEL) {
		int max = power_limit(l, r->band, ch, false);

		p->act[OPT_TXPOWER] = RP_KEEP;
		if (c->power_level == 1U) {
			plan_set(p, OPT_TXPOWER, "");
		} else if (!l->chans) {
			*wait = RW_TABLES;
		} else if (max <= 0 || (c->power_level != 2U && c->power_level != 3U)) {
			/* The limit of the channel is not known: 6 dB less than what? */
			err = err ? err : ZMESH_RCFG_ERR_WRITE;
		} else {
			max -= (c->power_level == 2U) ? 6 : 12;
			(void)snprintf(val, sizeof(val), "%d", max < 1 ? 1 : max);
			plan_set(p, OPT_TXPOWER, val);
		}
	}
	if (set & ZMESH_SET_DISABLED)
		plan_set(p, OPT_DISABLED, c->disabled ? "1" : "0");

	/* No option is written twice, and none that is not there needs a "0" */
	for (o = 0U; o < OPT_MAX; ++o) {
		if (p->act[o] == RP_SET &&
		    (strcmp(p->val[o], r->opt[o]) == 0 ||
		     (o == OPT_DISABLED && p->val[o][0] == '0' && !r->disabled) ||
		     (o == OPT_CHANNEL && r->channel == 0U && strcmp(p->val[o], "auto") == 0)))
			p->act[o] = RP_KEEP;
	}
	/* Moving or stopping this radio, or less power, would cut the unit off */
	if (uplink) {
		int max = power_limit(l, r->band, ch, true);

		for (o = 0U; o < OPT_MAX; ++o) {
			if (p->act[o] == RP_KEEP || p->act[o] == RP_FORGET)
				continue;
			if (o == OPT_TXPOWER &&
			    power_of((p->act[o] == RP_SET) ? p->val[o] : r->orig[o], max) >=
			    power_of(r->opt[o], max))
				continue;
			p->act[o] = RP_KEEP;
			err = ZMESH_RCFG_ERR_BACKHAUL;
		}
	}
	return (err == ZMESH_RCFG_OK && *wait) ? ZMESH_RCFG_WAIT : err;
}

/* Plan for all radios; returns how many get another setting */
static size_t plan_radios(const struct zmesh_radio_cfg_set *rs, size_t n_rad, bool *write)
{
	size_t i, changed = 0U;
	unsigned int k, o;

	*write = false;
	memset(g_plan, 0, sizeof(g_plan));
	if (!rs->present)
		return 0U;
	for (i = 0U; i < n_rad; ++i) {
		const struct zmesh_radio_cfg_ir *c = NULL;
		bool diff = false;

		for (k = 0U; k < rs->count && k < ZMESH_MAX_RADIO_CFG; ++k) {
			if (rs->r[k].band == g_radios[i].band &&
			    rs->r[k].subband == radio_subband(i))
				c = &rs->r[k];
		}
		g_live[i].cfg_err = plan_radio(i, c, &g_plan[i], &g_live[i].cfg_wait);
		g_live[i].cfg_sub = radio_subband(i);
		g_live[i].cfg_planned = true;
		if (g_live[i].cfg_wait)
			g_due.caps = 0ULL;
		for (o = 0U; o < OPT_MAX; ++o) {
			if (g_plan[i].act[o] != RP_KEEP)
				*write = true;
			diff = diff || g_plan[i].act[o] == RP_SET || g_plan[i].act[o] == RP_RESTORE;
		}
		changed += diff ? 1U : 0U;
	}
	return changed;
}

/*
 * Would another plan of the same settings give more than the last one: what a
 * radio waited for is there, it is new, or the 5 GHz radios have swapped. No
 * loop, each plan sets all of this anew.
 */
static bool zwrt_radio_cfg_due(void)
{
	size_t i;

	for (i = 0U; i < ZMESH_MAX_RADIOS && g_radios[i].uci_name[0]; ++i) {
		const struct zwrt_live *l = &g_live[i];

		if (strcmp(l->uci_name, g_radios[i].uci_name) != 0)
			continue;
		if (!l->cfg_planned || l->cfg_sub != radio_subband(i) ||
		    ((l->cfg_wait & RW_TABLES) && l->chans && l->modes) ||
		    ((l->cfg_wait & RW_SUBBAND) && !subband_open(i)))
			return true;
	}
	return false;
}

static void uci_dev_opt(const char *dev, const char *prefix, const char *opt, const char *val)
{
	char key[80];

	(void)snprintf(key, sizeof(key), "wireless.%.23s.%s%s", dev, prefix, opt);
	if (val && val[0])
		uci_set_kv(key, val);
	else
		uci_del_k(key);
}

/* zmesh_orig_<opt>: the value before us, zmesh_set_<opt>: what we wrote */
static void write_radio_plan(size_t n_rad)
{
	unsigned int o;
	size_t i;

	for (i = 0U; i < n_rad; ++i) {
		const struct zwrt_radio_cfg *r = &g_radios[i];
		const struct radio_plan *p = &g_plan[i];

		for (o = 0U; o < OPT_MAX; ++o) {
			const char *name = g_opt_names[o];

			if (p->act[o] == RP_KEEP)
				continue;
			if (p->act[o] == RP_SET) {
				if (!r->orig[o][0])
					uci_dev_opt(r->uci_name, "zmesh_orig_", name,
						    r->opt[o][0] ? r->opt[o] : UCI_UNSET);
				uci_dev_opt(r->uci_name, "", name, p->val[o]);
				uci_dev_opt(r->uci_name, "zmesh_set_", name,
					    p->val[o][0] ? p->val[o] : UCI_UNSET);
				continue;
			}
			if (p->act[o] == RP_RESTORE)
				uci_dev_opt(r->uci_name, "", name,
					    strcmp(r->orig[o], UCI_UNSET) ? r->orig[o] : "");
			uci_dev_opt(r->uci_name, "zmesh_orig_", name, NULL);
			uci_dev_opt(r->uci_name, "zmesh_set_", name, NULL);
		}
	}
}

/* "\toption <name> '<val>'" as uci writes it */
static size_t put_sandbox_opt(size_t off, const char *name, const char *val)
{
	char q[272];
	size_t n = 0U;

	for (; *val && n + 5U < sizeof(q); ++val) {
		if (*val == '\'') {
			memcpy(q + n, "'\\''", 4U);
			n += 4U;
		} else {
			q[n++] = *val;
		}
	}
	q[n] = '\0';
	return off + (size_t)snprintf(g_out_buf + off, sizeof(g_out_buf) - off,
				      "\toption %s '%s'\n", name, q);
}

/* zmesh_acl on an AP whose MAC filter is the controller's: which list, "" for none */
static void acl_mark(const struct zmesh_wsc_acl *acl, char out[20])
{
	uint32_t h = 2166136261U;
	size_t i;

	out[0] = '\0';
	if (acl->policy == ZMESH_WSC_ACL_OFF || acl->count == 0U)
		return;
	for (i = 0U; i < (size_t)acl->count * 6U; ++i)
		h = (h ^ acl->macs[i / 6U][i % 6U]) * 16777619U;
	(void)snprintf(out, 20U, "%u-%u-%08lx", (unsigned)acl->policy,
		       (unsigned)acl->count, (unsigned long)h);
}

static void uci_rename_opt(const char *sec, const char *from, const char *to)
{
	char expr[96];
	char *av[5] = { "uci", "-q", "rename", expr, NULL };

	(void)snprintf(expr, sizeof(expr), "wireless.%.31s.%s=%s", sec, from, to);
	(void)run_exec_sync(av); /* not there: fine */
}

/* The MAC list on one AP; the user's own filter is kept as zmesh_acl_* */
static void write_acl(const struct zwrt_iface_cfg *vi, const struct zmesh_wsc_acl *acl)
{
	char mode_k[64], list_k[64], mark_k[64], mark[20], mac[18];
	uint8_t i;

	(void)snprintf(mode_k, sizeof(mode_k), "wireless.%.31s.macfilter", vi->uci_name);
	(void)snprintf(list_k, sizeof(list_k), "wireless.%.31s.maclist", vi->uci_name);
	(void)snprintf(mark_k, sizeof(mark_k), "wireless.%.31s.zmesh_acl", vi->uci_name);
	acl_mark(acl, mark);
	if (vi->acl[0]) {
		uci_del_k(mode_k);
		uci_del_k(list_k);
	} else {
		uci_rename_opt(vi->uci_name, "macfilter", "zmesh_acl_macfilter");
		uci_rename_opt(vi->uci_name, "maclist", "zmesh_acl_maclist");
	}
	if (!mark[0]) {
		uci_del_k(mark_k);
		uci_rename_opt(vi->uci_name, "zmesh_acl_macfilter", "macfilter");
		uci_rename_opt(vi->uci_name, "zmesh_acl_maclist", "maclist");
		return;
	}
	uci_set_kv(mode_k, acl->policy == ZMESH_WSC_ACL_ALLOW ? "allow" : "deny");
	for (i = 0U; i < acl->count; ++i) {
		zmesh_format_mac(acl->macs[i], mac);
		uci_add_list_kv(list_k, mac);
	}
	uci_set_kv(mark_k, mark);
}

static size_t emit_sandbox_roam_opts(char *buf, size_t cap, size_t off,
				     const struct zmesh_intent_ir *intent,
				     const char *enc)
{
	uint16_t mdid = intent->mdid ? intent->mdid : 0x5A4DU;
	bool can_ft = intent->roam_11r && strcmp(enc, "none") != 0 &&
		      strlen(intent->passphrase) >= 8U;
	bool is_sae = (strcmp(enc, "sae") == 0 || strcmp(enc, "sae-mixed") == 0);

	off += (size_t)snprintf(buf + off, cap - off,
				"\toption ieee80211k '%u'\n\toption bss_transition '%u'\n",
				intent->roam_11k ? 1U : 0U,
				intent->roam_11v ? 1U : 0U);
	if (can_ft) {
		off += (size_t)snprintf(buf + off, cap - off,
					"\toption ieee80211r '1'\n"
					"\toption mobility_domain '%04x'\n"
					"\toption ft_over_ds '0'\n",
					(unsigned)mdid);
		if (is_sae) {
			char kh[33];
			if (zmesh_derive_ft_kh_key(intent->passphrase, mdid,
						   intent->ssid, kh)) {
				off += (size_t)snprintf(buf + off, cap - off,
							"\toption ft_psk_generate_local '0'\n"
							"\tlist r0kh 'ff:ff:ff:ff:ff:ff,*,%s'\n"
							"\tlist r1kh '00:00:00:00:00:00,00:00:00:00:00:00,%s'\n",
							kh, kh);
			}
		} else {
			off += (size_t)snprintf(buf + off, cap - off,
						"\toption ft_psk_generate_local '1'\n");
		}
	} else {
		off += (size_t)snprintf(buf + off, cap - off,
					"\toption ieee80211r '0'\n");
	}
	return off;
}

static __attribute__((noinline)) bool rewrite_sandbox_wireless(
	const struct zmesh_intent_ir *intent,
	size_t n_rad, const char *enc)
{
	char path[256];
	FILE *fp;
	char line[256];
	size_t out_off = 0U;
	bool in_target_iface = false;
	bool wrote_ssid = false, wrote_enc = false, wrote_key = false;
	char cur_sec[32] = "";
	size_t i;

	build_path(path, sizeof(path), "/etc/config/wireless");
	fp = fopen(path, "r");
	if (!fp)
		return false;

	g_out_buf[0] = '\0';
	while (fgets(line, sizeof(line), fp)) {
		char *p = line;
		char tok1[32], tok2[32], rest[160];

		while (*p == ' ' || *p == '\t')
			p++;
		tok1[0] = tok2[0] = rest[0] = '\0';
		if (sscanf(p, "%31s %31s %159[^\n]", tok1, tok2, rest) >= 2 &&
		    strcmp(tok1, "config") == 0) {
			if (in_target_iface) {
				if (!wrote_ssid)
					out_off = put_sandbox_opt(out_off, "ssid", intent->ssid);
				if (!wrote_enc)
					out_off = put_sandbox_opt(out_off, "encryption", enc);
				if (!wrote_key && strcmp(enc, "none") != 0 && intent->passphrase[0])
					out_off = put_sandbox_opt(out_off, "key", intent->passphrase);
				out_off = emit_sandbox_roam_opts(g_out_buf, sizeof(g_out_buf),
								 out_off, intent, enc);
			}
			in_target_iface = false;
			wrote_ssid = wrote_enc = wrote_key = false;
			cur_sec[0] = '\0';
			strip_quotes(tok2);
			strip_quotes(rest);
			if (strcmp(tok2, "wifi-iface") == 0) {
				(void)snprintf(cur_sec, sizeof(cur_sec), "%.31s", rest);
				for (i = 0U; i < ZWRT_MAX_IFACES; ++i) {
					if (!g_ifaces[i].uci_name[0])
						continue;
					if (strcmp(g_ifaces[i].uci_name, cur_sec) == 0 &&
					    strcmp(g_ifaces[i].mode, "ap") == 0 &&
					    (g_ifaces[i].network[0] == '\0' ||
					     strcmp(g_ifaces[i].network, "lan") == 0) &&
					    radio_matches_band_mask(g_ifaces[i].device, n_rad,
								    intent->band_mask)) {
						in_target_iface = true;
						break;
					}
				}
			}
			out_off += (size_t)snprintf(g_out_buf + out_off,
						    sizeof(g_out_buf) - out_off, "%s", line);
			continue;
		}
		if (in_target_iface && (strcmp(tok1, "option") == 0 || strcmp(tok1, "list") == 0)) {
			strip_quotes(tok2);
			if (strcmp(tok2, "ieee80211k") == 0 ||
			    strcmp(tok2, "bss_transition") == 0 ||
			    strcmp(tok2, "ieee80211r") == 0 ||
			    strcmp(tok2, "mobility_domain") == 0 ||
			    strcmp(tok2, "ft_over_ds") == 0 ||
			    strcmp(tok2, "ft_psk_generate_local") == 0 ||
			    strcmp(tok2, "r0kh") == 0 ||
			    strcmp(tok2, "r1kh") == 0) {
				continue;
			}
		}
		if (in_target_iface && strcmp(tok1, "option") == 0) {
			strip_quotes(tok2);
			if (strcmp(tok2, "ssid") == 0) {
				out_off = put_sandbox_opt(out_off, "ssid", intent->ssid);
				wrote_ssid = true;
				continue;
			}
			if (strcmp(tok2, "encryption") == 0) {
				out_off = put_sandbox_opt(out_off, "encryption", enc);
				wrote_enc = true;
				continue;
			}
			if (strcmp(tok2, "key") == 0) {
				if (strcmp(enc, "none") != 0 && intent->passphrase[0])
					out_off = put_sandbox_opt(out_off, "key", intent->passphrase);
				wrote_key = true;
				continue;
			}
			if (strcmp(tok2, "disabled") == 0) {
				out_off += (size_t)snprintf(g_out_buf + out_off,
							    sizeof(g_out_buf) - out_off,
							    "\toption disabled '0'\n");
				continue;
			}
		}
		if (out_off + strlen(line) + 1U < sizeof(g_out_buf))
			out_off += (size_t)snprintf(g_out_buf + out_off,
						    sizeof(g_out_buf) - out_off, "%s", line);
	}
	if (in_target_iface) {
		if (!wrote_ssid)
			out_off = put_sandbox_opt(out_off, "ssid", intent->ssid);
		if (!wrote_enc)
			out_off = put_sandbox_opt(out_off, "encryption", enc);
		if (!wrote_key && strcmp(enc, "none") != 0 && intent->passphrase[0])
			out_off = put_sandbox_opt(out_off, "key", intent->passphrase);
		out_off = emit_sandbox_roam_opts(g_out_buf, sizeof(g_out_buf),
						 out_off, intent, enc);
	}
	fclose(fp);

	fp = fopen(path, "wb");
	if (!fp)
		return false;
	(void)fwrite(g_out_buf, 1U, out_off, fp);
	return fclose(fp) == 0;
}

/*
 * @token is what this transaction wrote into its pending file. Numbers start
 * again with the agent, so the name alone could be a newer one's.
 */
static __attribute__((noinline)) void spawn_2pc_deadman(uint32_t tx_id, uint16_t timeout_sec,
							const char *token)
{
	char pend_path[160], bak_path[160], dst_path[256], now_tok[64];
	pid_t pid;

	if (g_dry_run || timeout_sec == 0U)
		return;
	(void)snprintf(pend_path, sizeof(pend_path), "%.95s/zwrt-tx-pending.%u",
		       g_work_dir, (unsigned)tx_id);
	(void)snprintf(bak_path, sizeof(bak_path), "%.95s/zwrt-wireless.bak.%u",
		       g_work_dir, (unsigned)tx_id);
	build_path(dst_path, sizeof(dst_path), "/etc/config/wireless");

	pid = fork();
	if (pid < 0)
		return;
	if (pid == 0) {
		int devnull;
		pid_t grand;

		(void)setsid();
		grand = fork();
		if (grand < 0)
			_exit(127);
		if (grand > 0)
			_exit(0);

		/* FG-ZRM-47: Close inherited stdio pipes so 45s timer never hangs parent pipes */
		devnull = open("/dev/null", O_RDWR);
		if (devnull >= 0) {
			(void)dup2(devnull, STDIN_FILENO);
			(void)dup2(devnull, STDOUT_FILENO);
			(void)dup2(devnull, STDERR_FILENO);
			if (devnull > 2)
				(void)close(devnull);
		}
		(void)sleep(timeout_sec);
		if (read_small_file(pend_path, now_tok, sizeof(now_tok)) &&
		    strcmp(now_tok, token) == 0) {
			(void)copy_file_raw(bak_path, dst_path);
			(void)unlink(pend_path);
			(void)unlink(bak_path);
			if (g_root_prefix[0] == '\0') {
				char *av[3] = { ZWRT_WIFI_CMD, "reload", NULL };
				execvp(av[0], av);
			}
		}
		_exit(0);
	}
	{
		int status = 0;
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
			;
	}
}

static zmesh_err_t zwrt_apply_intent(const struct zmesh_intent_ir *intent,
				     char *log_buf, size_t log_sz)
{
	static uint32_t tok_seq;
	size_t n_rad = 0U, n_if = 0U, i, matched = 0U, changed = 0U, radios;
	const char *enc;
	char acl[20];
	char src_path[256], bak_path[160], pend_path[160];
	char token[64];
	bool radio_write;
	uint16_t dm_sec;

	if (!intent || !intent->ssid[0])
		return ZMESH_ERR_INVAL;
	if (!is_safe_uci_val(intent->ssid) || !is_safe_uci_val(intent->passphrase))
		return ZMESH_ERR_INVAL;

	parse_wireless_uci(&n_rad, &n_if);
	enc = akm_to_uci_enc(intent);
	acl_mark(&intent->acl, acl);

	{
		uint16_t want_mdid = intent->mdid ? intent->mdid : 0x5A4DU;
		char want_md_s[8], want_r0[64] = "";
		bool want_ft = intent->roam_11r && strcmp(enc, "none") != 0 &&
			       strlen(intent->passphrase) >= 8U;
		bool want_sae = (strcmp(enc, "sae") == 0 || strcmp(enc, "sae-mixed") == 0);
		(void)snprintf(want_md_s, sizeof(want_md_s), "%04x", (unsigned)want_mdid);
		if (want_ft && want_sae) {
			char kh[33];
			if (zmesh_derive_ft_kh_key(intent->passphrase, want_mdid, intent->ssid, kh))
				(void)snprintf(want_r0, sizeof(want_r0), "ff:ff:ff:ff:ff:ff,*,%s", kh);
		}
		for (i = 0U; i < n_if; ++i) {
			const struct zwrt_iface_cfg *vi = &g_ifaces[i];
			if (!is_lan_ap(vi))
				continue;
			if (!radio_matches_band_mask(vi->device, n_rad, intent->band_mask))
				continue;
			matched++;
			if (strcmp(vi->ssid, intent->ssid) != 0 ||
			    strcmp(vi->encryption, enc) != 0 ||
			    (strcmp(enc, "none") != 0 && strcmp(vi->key, intent->passphrase) != 0) ||
			    vi->ieee80211r != want_ft ||
			    strcmp(vi->ieee80211k, intent->roam_11k ? "1" : "0") != 0 ||
			    strcmp(vi->bss_transition, intent->roam_11v ? "1" : "0") != 0 ||
			    (want_ft && strcasecmp(vi->mobility_domain, want_md_s) != 0) ||
			    (want_ft && want_sae && (strcmp(vi->ft_psk_gen, "0") != 0 || strcmp(vi->r0kh, want_r0) != 0)) ||
			    (!want_ft && (vi->r0kh[0] != '\0' || vi->mobility_domain[0] != '\0')) ||
			    (intent->acl.present && strcmp(vi->acl, acl) != 0) ||
			    vi->disabled) {
				changed++;
			}
		}
	}

	if (intent->radio_cfg.present)
		live_update(n_rad);
	radios = plan_radios(&intent->radio_cfg, n_rad, &radio_write);

	if (matched == 0U && !radio_write) {
		if (log_buf && log_sz > 0U)
			(void)snprintf(log_buf, log_sz, "zwrt: no matching ap wifi-iface");
		return ZMESH_ERR_NOENT;
	}
	if (changed == 0U && !radio_write) {
		if (log_buf && log_sz > 0U)
			(void)snprintf(log_buf, log_sz,
				       "zwrt: idempotent skip (ssid=%s enc=%s matched=%zu)",
				       intent->ssid, enc, matched);
		return ZMESH_OK;
	}

	(void)mkdir(g_work_dir, 0755);
	build_path(src_path, sizeof(src_path), "/etc/config/wireless");
	(void)snprintf(bak_path, sizeof(bak_path), "%.95s/zwrt-wireless.bak.%u",
		       g_work_dir, (unsigned)intent->tx_id);
	(void)snprintf(pend_path, sizeof(pend_path), "%.95s/zwrt-tx-pending.%u",
		       g_work_dir, (unsigned)intent->tx_id);

	if (!g_dry_run) {
		FILE *pf;
		(void)copy_file_raw(src_path, bak_path);
		(void)snprintf(token, sizeof(token), "tx=%u %u.%llu.%u", (unsigned)intent->tx_id,
			       (unsigned)getpid(), (unsigned long long)zmesh_mono_ms(),
			       (unsigned)++tok_seq);
		pf = fopen(pend_path, "wb");
		if (pf) {
			fprintf(pf, "%s\n", token);
			fclose(pf);
		}
	}

	if (g_root_prefix[0] != '\0' && !g_root_commands) {
		if (!rewrite_sandbox_wireless(intent, n_rad, enc))
			return ZMESH_ERR_IO;
	} else if (!g_dry_run) {
		uint16_t mdid = intent->mdid ? intent->mdid : 0x5A4DU;
		bool can_ft = intent->roam_11r && strcmp(enc, "none") != 0 &&
			      strlen(intent->passphrase) >= 8U;
		bool is_sae = (strcmp(enc, "sae") == 0 || strcmp(enc, "sae-mixed") == 0);
		char md_s[8], kh[33] = "";
		(void)snprintf(md_s, sizeof(md_s), "%04x", (unsigned)mdid);
		if (can_ft && is_sae)
			(void)zmesh_derive_ft_kh_key(intent->passphrase, mdid, intent->ssid, kh);

		g_uci_failed = false;
		write_radio_plan(n_rad);
		for (i = 0U; i < n_if && changed > 0U; ++i) {
			const struct zwrt_iface_cfg *vi = &g_ifaces[i];
			char key_buf[80];
			if (!is_lan_ap(vi))
				continue;
			if (!radio_matches_band_mask(vi->device, n_rad, intent->band_mask))
				continue;

			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ssid", vi->uci_name);
			uci_set_kv(key_buf, intent->ssid);
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.encryption", vi->uci_name);
			uci_set_kv(key_buf, enc);
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.key", vi->uci_name);
			if (strcmp(enc, "none") != 0 && intent->passphrase[0])
				uci_set_kv(key_buf, intent->passphrase);
			else
				uci_del_k(key_buf);
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.disabled", vi->uci_name);
			uci_set_kv(key_buf, "0");
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ieee80211k", vi->uci_name);
			uci_set_kv(key_buf, intent->roam_11k ? "1" : "0");
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.bss_transition", vi->uci_name);
			uci_set_kv(key_buf, intent->roam_11v ? "1" : "0");
			if (intent->acl.present && strcmp(vi->acl, acl) != 0)
				write_acl(vi, &intent->acl);

			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.r0kh", vi->uci_name);
			uci_del_k(key_buf);
			(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.r1kh", vi->uci_name);
			uci_del_k(key_buf);

			if (can_ft) {
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ieee80211r", vi->uci_name);
				uci_set_kv(key_buf, "1");
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.mobility_domain", vi->uci_name);
				uci_set_kv(key_buf, md_s);
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ft_over_ds", vi->uci_name);
				uci_set_kv(key_buf, "0");
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ft_psk_generate_local", vi->uci_name);
				uci_set_kv(key_buf, is_sae ? "0" : "1");
				if (is_sae && kh[0]) {
					char kh_val[80];
					(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.r0kh", vi->uci_name);
					(void)snprintf(kh_val, sizeof(kh_val), "ff:ff:ff:ff:ff:ff,*,%s", kh);
					uci_add_list_kv(key_buf, kh_val);
					(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.r1kh", vi->uci_name);
					(void)snprintf(kh_val, sizeof(kh_val), "00:00:00:00:00:00,00:00:00:00:00:00,%s", kh);
					uci_add_list_kv(key_buf, kh_val);
				}
			} else {
				/* FG-ZRM-32: Explicitly set ieee80211r='0' and purge all 11r keys when disabled */
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ieee80211r", vi->uci_name);
				uci_set_kv(key_buf, "0");
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.mobility_domain", vi->uci_name);
				uci_del_k(key_buf);
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ft_over_ds", vi->uci_name);
				uci_del_k(key_buf);
				(void)snprintf(key_buf, sizeof(key_buf), "wireless.%.31s.ft_psk_generate_local", vi->uci_name);
				uci_del_k(key_buf);
			}
		}
		{
			char *av_reload[3] = { ZWRT_WIFI_CMD, "reload", NULL };

			if (!uci_commit_wireless()) {
				(void)unlink(pend_path);
				(void)unlink(bak_path);
				for (i = 0U; i < n_rad && radio_write; ++i)
					g_live[i].cfg_err = ZMESH_RCFG_ERR_WRITE;
				if (log_buf && log_sz > 0U)
					(void)snprintf(log_buf, log_sz,
						       "zwrt: /etc/config/wireless could not be written");
				return ZMESH_ERR_IO;
			}
			/* Only markers of ours went away: nothing to reload for */
			if (changed + radios > 0U) {
				spawn_exec_detached(av_reload);
				live_expire();
			}
		}
	}

	dm_sec = g_deadman_override ? g_deadman_override : 45U;
	if (!g_dry_run)
		spawn_2pc_deadman(intent->tx_id, dm_sec, token);

	if (log_buf && log_sz > 0U) {
		(void)snprintf(log_buf, log_sz,
			       "zwrt: applied ssid=%s enc=%s band_mask=0x%x changed=%zu/%zu radios=%zu%s",
			       intent->ssid, enc, (unsigned)intent->band_mask,
			       changed, matched, radios, g_dry_run ? " (dry-run)" : "");
	}
	return ZMESH_OK;
}

static zmesh_err_t zwrt_confirm_2pc(uint32_t tx_id, char *log_buf, size_t log_sz)
{
	char pend_path[160], bak_path[160];

	if (tx_id == 0U) {
		/* Whatever is still pending, from before a restart of the agent */
		DIR *d = opendir(g_work_dir);
		struct dirent *de;

		while (d && (de = readdir(d)) != NULL) {
			if (strncmp(de->d_name, "zwrt-tx-pending.", 16U) != 0 &&
			    strncmp(de->d_name, "zwrt-wireless.bak.", 18U) != 0)
				continue;
			(void)snprintf(pend_path, sizeof(pend_path), "%.95s/%.40s",
				       g_work_dir, de->d_name);
			(void)unlink(pend_path);
		}
		if (d)
			(void)closedir(d);
		return ZMESH_OK;
	}
	(void)snprintf(pend_path, sizeof(pend_path), "%.95s/zwrt-tx-pending.%u",
		       g_work_dir, (unsigned)tx_id);
	(void)snprintf(bak_path, sizeof(bak_path), "%.95s/zwrt-wireless.bak.%u",
		       g_work_dir, (unsigned)tx_id);
	(void)unlink(pend_path);
	(void)unlink(bak_path);
	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: 2pc confirmed tx=%u", (unsigned)tx_id);
	return ZMESH_OK;
}

static zmesh_err_t zwrt_rollback(uint32_t tx_id, char *log_buf, size_t log_sz)
{
	char pend_path[160], bak_path[160], dst_path[256];

	(void)snprintf(pend_path, sizeof(pend_path), "%.95s/zwrt-tx-pending.%u",
		       g_work_dir, (unsigned)tx_id);
	(void)snprintf(bak_path, sizeof(bak_path), "%.95s/zwrt-wireless.bak.%u",
		       g_work_dir, (unsigned)tx_id);
	build_path(dst_path, sizeof(dst_path), "/etc/config/wireless");

	if (!copy_file_raw(bak_path, dst_path))
		return ZMESH_ERR_NOENT;
	(void)unlink(pend_path);
	(void)unlink(bak_path);
	{
		char *av_reload[3] = { ZWRT_WIFI_CMD, "reload", NULL };
		spawn_exec_detached(av_reload);
		live_expire();
	}
	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: rolled back tx=%u", (unsigned)tx_id);
	return ZMESH_OK;
}

/* The AP a client is on, else the first one that runs */
static const char *sta_ap(const char *ifname, const uint8_t sta_mac[6])
{
	size_t i;

	if (ifname && ifname[0])
		return ifname;
	for (i = 0U; i < g_sta_cached; ++i) {
		if (memcmp(g_sta_cache[i].mac, sta_mac, 6U) == 0)
			return g_sta_cache[i].ifname;
	}
	for (i = 0U; i < ZMESH_MAX_RADIOS; ++i) {
		if (g_live[i].n_ap > 0U)
			return g_live[i].ap[0].ifname;
	}
	return "phy0-ap0";
}

static zmesh_err_t zwrt_send_btm(const struct zmesh_roam_req_ir *req,
				 char *log_buf, size_t log_sz)
{
	char obj[48], payload[384], nbrs[160], sta_s[18], dst_s[18];
	char *av[6];
	bool is_soft;
	unsigned tmr;
	size_t npos = 0U;
	uint8_t ci, added = 0U;

	if (!req)
		return ZMESH_ERR_INVAL;
	is_soft = ((req->steer_flags & ZMESH_STEER_F_SOFT) != 0U) &&
		  ((req->steer_flags & ZMESH_STEER_F_HARD) == 0U);
	tmr = is_soft ? 0U : (unsigned)(req->disassoc_timer ? req->disassoc_timer : 100U);
	zmesh_format_mac(req->sta_mac, sta_s);
	zmesh_format_mac(req->dst_bssid, dst_s);
	(void)snprintf(obj, sizeof(obj), "hostapd.%.15s",
		       sta_ap(req->ifname, req->sta_mac));

	nbrs[0] = '\0';
	for (ci = 0U; ci < req->cand_count && ci < ZMESH_MAX_BTM_CANDS; ++ci) {
		if (strlen(req->cand_nr_hex[ci]) >= 26U) {
			int w = snprintf(nbrs + npos, sizeof(nbrs) - npos,
					 "%s\"%.32s\"", added ? "," : "",
					 req->cand_nr_hex[ci]);
			if (w > 0 && npos + (size_t)w < sizeof(nbrs)) {
				npos += (size_t)w;
				added++;
			}
		}
	}
	/* Only the primary channel is known here: as a 20 MHz BSS */
	if (added == 0U && req->dst_channel != 0U &&
	    zmesh_is_verified_unicast_bssid(req->dst_bssid)) {
		char one_hex[34];
		uint8_t ch = req->dst_channel;
		(void)zmesh_build_11k_nr_body(req->dst_bssid, (ch <= 14U) ? 0U : 1U,
					      ch, 20U, true, false, true, 0xFFU,
					      NULL, 0U, one_hex, sizeof(one_hex));
		if (one_hex[0]) {
			(void)snprintf(nbrs, sizeof(nbrs), "\"%s\"", one_hex);
			added = 1U;
		}
	}

	if (added > 0U) {
		(void)snprintf(payload, sizeof(payload),
			       "{\"addr\":\"%s\",\"neighbors\":[%s],"
			       "\"disassociation_imminent\":%s,"
			       "\"disassociation_timer\":%u,\"abridged\":true}",
			       sta_s, nbrs, is_soft ? "false" : "true", tmr);
	} else {
		(void)snprintf(payload, sizeof(payload),
			       "{\"addr\":\"%s\",\"disassociation_imminent\":%s,"
			       "\"disassociation_timer\":%u,\"abridged\":true}",
			       sta_s, is_soft ? "false" : "true", tmr);
	}
	av[0] = "ubus";
	av[1] = "call";
	av[2] = obj;
	av[3] = "bss_transition_request";
	av[4] = payload;
	av[5] = NULL;
	(void)run_exec_sync(av);
	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: %s-btm %s -> %s ch=%u cands=%u",
			       is_soft ? "soft" : "hard", sta_s, dst_s,
			       (unsigned)req->dst_channel, (unsigned)added);
	return ZMESH_OK;
}

static void zwrt_flush_one_if(const char *ifn, const char *sta_s)
{
	char obj[48], payload[96], if_copy[16];
	char *av[8];

	if (!ifn || !ifn[0] || !sta_s)
		return;
	(void)snprintf(if_copy, sizeof(if_copy), "%.15s", ifn);
	(void)snprintf(obj, sizeof(obj), "hostapd.%s", if_copy);
	(void)snprintf(payload, sizeof(payload),
		       "{\"addr\":\"%s\",\"reason\":3,\"deauth\":true,\"ban_time\":0}", sta_s);
	av[0] = "ubus";
	av[1] = "call";
	av[2] = obj;
	av[3] = "del_client";
	av[4] = payload;
	av[5] = NULL;
	(void)run_exec_sync(av);

	av[0] = "bridge";
	av[1] = "fdb";
	av[2] = "del";
	av[3] = (char *)sta_s;
	av[4] = "dev";
	av[5] = if_copy;
	av[6] = "master";
	av[7] = NULL;
	(void)run_exec_sync(av);

	av[6] = "self";
	(void)run_exec_sync(av);
}

static void zwrt_flush_npu_roam(const uint8_t sta_mac[6])
{
#ifdef __linux__
	struct zwrt_npu_roam_req {
		uint8_t  sta_mac[6];
		uint16_t vid;
		uint32_t new_ifindex;
		uint32_t flags;
		uint32_t flushed_fdb;
		uint32_t flushed_flows;
	} req;
	int fd = open("/dev/zx279133-ctl", O_RDWR | O_CLOEXEC);
	if (fd >= 0) {
		memset(&req, 0, sizeof(req));
		memcpy(req.sta_mac, sta_mac, 6U);
		req.flags = 0U; /* FG-ZRM-26: STRICTLY 0 — never ALL_BACKHAUL */
		(void)ioctl(fd, (unsigned long)_IOWR('N', 0x0b, struct zwrt_npu_roam_req), &req);
		(void)close(fd);
	}
#else
	(void)sta_mac;
#endif
}

static zmesh_err_t zwrt_flush_sta(const uint8_t sta_mac[6], const char *old_ifname,
				  char *log_buf, size_t log_sz)
{
	char sta_s[18];
	unsigned flushed_ifs = 0U;

	if (!sta_mac)
		return ZMESH_ERR_INVAL;
	zmesh_format_mac(sta_mac, sta_s);

	if (old_ifname && old_ifname[0]) {
		zwrt_flush_one_if(old_ifname, sta_s);
		flushed_ifs = 1U;
	} else {
		DIR *d = opendir("/var/run/hostapd");
		if (d) {
			struct dirent *de;
			while ((de = readdir(d)) != NULL) {
				if (de->d_name[0] == '.' || strcmp(de->d_name, "global") == 0)
					continue;
				zwrt_flush_one_if(de->d_name, sta_s);
				flushed_ifs++;
			}
			(void)closedir(d);
		}
		if (flushed_ifs == 0U) {
			zwrt_flush_one_if("phy0-ap0", sta_s);
			zwrt_flush_one_if("phy1-ap0", sta_s);
			flushed_ifs = 2U;
		}
	}

	zwrt_flush_npu_roam(sta_mac);
	g_due.sta = 0ULL;

	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: flushed sta %s (%u ifs + npu)",
			       sta_s, flushed_ifs);
	return ZMESH_OK;
}

static zmesh_err_t zwrt_assoc_ctrl(const uint8_t sta_mac[6], const char *ifname,
				   bool block_sta, char *log_buf, size_t log_sz)
{
	char obj[48], payload[96], sta_s[18];
	char *av[6];

	if (!sta_mac)
		return ZMESH_ERR_INVAL;
	zmesh_format_mac(sta_mac, sta_s);
	(void)snprintf(obj, sizeof(obj), "hostapd.%.15s",
		       sta_ap(ifname, sta_mac));
	if (block_sta) {
		(void)snprintf(payload, sizeof(payload),
			       "{\"addr\":\"%s\",\"reason\":5,\"deauth\":true,\"ban_time\":15000}",
			       sta_s);
		av[0] = "ubus";
		av[1] = "call";
		av[2] = obj;
		av[3] = "del_client";
		av[4] = payload;
		av[5] = NULL;
		(void)run_exec_sync(av);
	}
	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: assoc_ctrl %s block=%d",
			       sta_s, block_sta ? 1 : 0);
	return ZMESH_OK;
}

static zmesh_backhaul_tier_t zwrt_detect_backhaul(const uint8_t ctrl_mac[6],
						  char *uplink_if, size_t if_sz)
{
	char path[256], pbuf[32];
	FILE *fp;
	uint16_t found_port = 0U;
	struct {
		uint8_t  mac_addr[6];
		uint8_t  port_no;
		uint8_t  is_local;
		uint32_t ageing_timer_value;
		uint8_t  port_hi;
		uint8_t  pad0;
		uint16_t unused;
	} fdb[16];
	size_t n, i;
	DIR *dir;
	struct dirent *de;

	if (uplink_if && if_sz > 0U)
		uplink_if[0] = '\0';
	if (!ctrl_mac)
		return ZMESH_LINK_WIRED;

	(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/brforward",
		       g_root_prefix, g_bridge);
	fp = fopen(path, "rb");
	if (fp) {
		while ((n = fread(fdb, sizeof(fdb[0]), 16U, fp)) > 0U) {
			for (i = 0U; i < n; ++i) {
				if (fdb[i].is_local)
					continue;
				if (memcmp(fdb[i].mac_addr, ctrl_mac, 6U) == 0) {
					found_port = (uint16_t)((uint16_t)fdb[i].port_no |
								((uint16_t)fdb[i].port_hi << 8));
					break;
				}
			}
			if (found_port != 0U)
				break;
		}
		fclose(fp);
	}

	if (found_port != 0U) {
		(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/brif",
			       g_root_prefix, g_bridge);
		dir = opendir(path);
		if (dir) {
			while ((de = readdir(dir)) != NULL) {
				if (de->d_name[0] == '.')
					continue;
				(void)snprintf(path, sizeof(path),
					       "%.95s/sys/class/net/%.15s/brif/%.32s/port_no",
					       g_root_prefix, g_bridge, de->d_name);
				if (read_small_file(path, pbuf, sizeof(pbuf)) &&
				    (uint16_t)strtoul(pbuf, NULL, 0) == found_port) {
					zmesh_backhaul_tier_t tier =
						strncmp(de->d_name, "mesh", 4U) == 0 ?
						ZMESH_LINK_80211S :
						(strstr(de->d_name, "-sta") != NULL ||
						 strncmp(de->d_name, "sta", 3U) == 0) ?
						ZMESH_LINK_WIFI_4ADDR : ZMESH_LINK_WIRED;
					if (uplink_if && if_sz > 0U)
						(void)snprintf(uplink_if, if_sz, "%.15s",
							       de->d_name);
					(void)snprintf(g_uplink_if, sizeof(g_uplink_if), "%.15s",
						       de->d_name);
					closedir(dir);
					return tier;
				}
			}
			closedir(dir);
		}
	}

	/* Fallback: if `pon` is already bridged into br-lan, report optical wired backhaul */
	(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/brif/pon",
		       g_root_prefix, g_bridge);
	if (access(path, F_OK) == 0) {
		if (uplink_if && if_sz > 0U)
			(void)snprintf(uplink_if, if_sz, "pon");
		return ZMESH_LINK_WIRED;
	}
	return ZMESH_LINK_WIRED;
}

static bool read_sysfs_line(const char *path, char *out, size_t out_sz)
{
	FILE *fp;
	size_t n;

	if (!path || !out || out_sz == 0U)
		return false;
	out[0] = '\0';
	fp = fopen(path, "r");
	if (!fp)
		return false;
	if (!fgets(out, (int)out_sz, fp)) {
		fclose(fp);
		return false;
	}
	fclose(fp);
	n = strlen(out);
	while (n > 0U && (out[n - 1U] == '\n' || out[n - 1U] == '\r' || out[n - 1U] == ' '))
		out[--n] = '\0';
	return out[0] != '\0';
}

static bool is_physical_lan_port_name(const char *name)
{
	if (!name || !name[0])
		return false;
	if (strncmp(name, "lan", 3U) == 0 && name[3] >= '0' && name[3] <= '9')
		return true;
	if (strcmp(name, "wan") == 0 ||
	    (strncmp(name, "wan", 3U) == 0 && name[3] >= '0' && name[3] <= '9'))
		return true;
	return false;
}

static int cmp_port_name(const void *a, const void *b)
{
	const struct zmesh_port_ir *pa = (const struct zmesh_port_ir *)a;
	const struct zmesh_port_ir *pb = (const struct zmesh_port_ir *)b;
	return strcmp(pa->ifname, pb->ifname);
}

static __attribute__((noinline)) zmesh_err_t zwrt_probe_ports(struct zmesh_port_ir *ports,
							      size_t max_ports,
							      size_t *count_out)
{
	char netdir[160], path[192], buf[32];
	DIR *dir;
	struct dirent *de;
	size_t n = 0U, eth_start = 0U, i;
	bool has_pon_uplink = false;

	if (!ports || !count_out || max_ports == 0U)
		return ZMESH_ERR_INVAL;
	*count_out = 0U;

	/* 1. Check optical FTTR uplink (`pon` bridged into br-lan or carrier=1) */
	(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/brif/pon",
		       g_root_prefix, g_bridge);
	if (access(path, F_OK) == 0) {
		has_pon_uplink = true;
	} else {
		(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/pon/carrier",
			       g_root_prefix);
		if (read_sysfs_line(path, buf, sizeof(buf)) && buf[0] == '1')
			has_pon_uplink = true;
	}
	if (has_pon_uplink && n < max_ports) {
		struct zmesh_port_ir *p = &ports[n++];
		bool up = false;

		memset(p, 0, sizeof(*p));
		(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/pon/carrier",
			       g_root_prefix);
		if (read_sysfs_line(path, buf, sizeof(buf)) && buf[0] == '1')
			up = true;
		p->slot = 0U;
		(void)snprintf(p->ifname, sizeof(p->ifname), "fttr0");
		(void)snprintf(p->label, sizeof(p->label), "FTTR0");
		p->up = up;
		/* Unless the controller was found behind another port */
		p->is_uplink = !g_uplink_if[0] || strcmp(g_uplink_if, "pon") == 0;
		(void)snprintf(p->role, sizeof(p->role), "%s", p->is_uplink ? "uplink" : "lan");
		p->speed_mbps = up ? 2500U : 0U;
		p->max_speed_mbps = 2500U;
		(void)snprintf(p->duplex, sizeof(p->duplex), "full");
		eth_start = n;
	}

	/* 2. Enumerate real physical Ethernet LAN/WAN ports from /sys/class/net */
	(void)snprintf(netdir, sizeof(netdir), "%.95s/sys/class/net", g_root_prefix);
	dir = opendir(netdir);
	if (dir) {
		while ((de = readdir(dir)) != NULL && n < max_ports) {
			struct zmesh_port_ir *p;
			int spd = 0;
			size_t j;

			if (!is_physical_lan_port_name(de->d_name))
				continue;
			p = &ports[n++];
			memset(p, 0, sizeof(*p));
			(void)snprintf(p->ifname, sizeof(p->ifname), "%.15s", de->d_name);
			for (j = 0U; p->ifname[j] && j + 1U < sizeof(p->label); ++j) {
				char c = p->ifname[j];
				p->label[j] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
			}
			/* A WAN port in the LAN bridge is a LAN port */
			(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/brif/%.15s",
				       g_root_prefix, g_bridge, p->ifname);
			p->is_uplink = strcmp(g_uplink_if, p->ifname) == 0;
			(void)snprintf(p->role, sizeof(p->role), "%s",
				       p->is_uplink ? "uplink" :
				       (strncmp(p->ifname, "wan", 3U) == 0 &&
					access(path, F_OK) != 0) ? "wan" : "lan");

			(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/carrier",
				       g_root_prefix, p->ifname);
			if (read_sysfs_line(path, buf, sizeof(buf)) && buf[0] == '1')
				p->up = true;

			if (p->up) {
				(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/speed",
					       g_root_prefix, p->ifname);
				if (read_sysfs_line(path, buf, sizeof(buf))) {
					spd = atoi(buf);
					if (spd > 0)
						p->speed_mbps = (uint32_t)spd;
				}
				(void)snprintf(path, sizeof(path), "%.95s/sys/class/net/%.15s/duplex",
					       g_root_prefix, p->ifname);
				if (read_sysfs_line(path, buf, sizeof(buf))) {
					if (strncmp(buf, "full", 4U) == 0)
						(void)snprintf(p->duplex, sizeof(p->duplex), "full");
					else if (strncmp(buf, "half", 4U) == 0)
						(void)snprintf(p->duplex, sizeof(p->duplex), "half");
				}
			}
			p->max_speed_mbps = (p->speed_mbps > 1000U) ? p->speed_mbps : 1000U;
		}
		closedir(dir);
	}

	if (n > eth_start + 1U)
		qsort(&ports[eth_start], n - eth_start, sizeof(ports[0]), cmp_port_name);
	for (i = eth_start; i < n; ++i)
		ports[i].slot = (uint8_t)(i - eth_start + 1U);

	*count_out = n;
	return ZMESH_OK;
}

static char g_zwrt_nr_json[2048];
static struct zmesh_radio_ir g_zwrt_nr_radios[ZMESH_MAX_RADIOS];

static bool push_neighbors(const char *ifname, const uint8_t bssid[6], const char *ssid,
			   const struct zmesh_nr_entry_ir *entries, size_t count)
{
	char obj[48];
	char *av[6] = { "ubus", "call", obj, "rrm_nr_set", g_zwrt_nr_json, NULL };
	size_t pos, added = 0U, i;
	int n;

	pos = (size_t)snprintf(g_zwrt_nr_json, sizeof(g_zwrt_nr_json), "{\"list\":[");
	for (i = 0U; i < count && i < ZMESH_MAX_NR_ENTRIES; ++i) {
		const struct zmesh_nr_entry_ir *e = &entries[i];
		char bmac[18], essid[136];

		if (!e->nr_hex26[0] || !e->ssid[0])
			continue;
		if (!zmesh_mac_is_zero(bssid) && memcmp(bssid, e->bssid, 6U) == 0)
			continue;
		/* FG-ZRM-31: strict exact SSID match when local VAP SSID is known */
		if (ssid[0] && strcmp(ssid, e->ssid) != 0)
			continue;

		zmesh_format_mac(e->bssid, bmac);
		zmesh_json_escape(essid, sizeof(essid), e->ssid);
		n = snprintf(g_zwrt_nr_json + pos, sizeof(g_zwrt_nr_json) - pos,
			     "%s[\"%s\",\"%s\",\"%s\"]",
			     (added > 0U) ? "," : "", bmac, essid, e->nr_hex26);
		if (n <= 0 || pos + (size_t)n + 4U >= sizeof(g_zwrt_nr_json))
			break;
		pos += (size_t)n;
		added++;
	}
	(void)snprintf(g_zwrt_nr_json + pos, sizeof(g_zwrt_nr_json) - pos, "]}");
	(void)snprintf(obj, sizeof(obj), "hostapd.%.15s", ifname);
	return run_exec_sync(av) == 0;
}

static zmesh_err_t zwrt_sync_neighbors(const struct zmesh_nr_entry_ir *entries,
				       size_t count, char *log_buf, size_t log_sz)
{
	size_t rcnt = 0U, r, pushed_vaps = 0U, failed = 0U;
	uint8_t k;

	if (count > 0U && !entries)
		return ZMESH_ERR_INVAL;
	if (zwrt_probe_radios(g_zwrt_nr_radios, ZMESH_MAX_RADIOS, &rcnt,
			      NULL, 0U, NULL, 0U) != ZMESH_OK)
		return ZMESH_ERR_NOENT;

	for (r = 0U; r < rcnt && r < ZMESH_MAX_RADIOS; ++r) {
		const struct zmesh_radio_ir *rad = &g_zwrt_nr_radios[r];

		if (!rad->up && !no_commands())
			continue;
		for (k = 0U; k <= rad->extra_count; ++k) {
			const char *ifn = k ? rad->extra[k - 1U].ifname : rad->ifname;

			if (push_neighbors(ifn, k ? rad->extra[k - 1U].bssid : rad->bssid,
					   k ? rad->extra[k - 1U].ssid : rad->ssid,
					   entries, count))
				pushed_vaps++;
			else
				failed++;
		}
	}

	if (log_buf && log_sz > 0U)
		(void)snprintf(log_buf, log_sz, "zwrt: synced %zu neighbors across %zu VAPs",
			       count, pushed_vaps);
	/* All off: they get the list when they come up, see refresh_telemetry */
	return (failed > 0U) ? ZMESH_ERR_IO : ZMESH_OK;
}

/* The roaming options as they are configured, once a controller has set them */
static bool zwrt_load_roam(struct zmesh_intent_ir *out)
{
	size_t n_rad = 0U, n_if = 0U, i;

	parse_wireless_uci(&n_rad, &n_if);
	for (i = 0U; i < n_if; ++i) {
		const struct zwrt_iface_cfg *vi = &g_ifaces[i];

		if (!is_lan_ap(vi) || !vi->ieee80211k[0] || !vi->bss_transition[0])
			continue;
		out->roam_11k = vi->ieee80211k[0] == '1';
		out->roam_11v = vi->bss_transition[0] == '1';
		out->roam_11r = vi->ieee80211r;
		out->mdid = (uint16_t)strtoul(vi->mobility_domain, NULL, 16);
		return true;
	}
	return false;
}

static const struct zmesh_agent_backend_ops g_zwrt_ops = {
	.id              = "zwrt",
	.name            = "ZWRT OpenWrt 25.12 (mac80211/mt76)",
	.probe_radio     = zwrt_probe_radio,
	.apply_intent    = zwrt_apply_intent,
	.send_btm        = zwrt_send_btm,
	.rollback        = zwrt_rollback,
	.probe_radios    = zwrt_probe_radios,
	.collect_stas    = zwrt_collect_stas,
	.preempt         = NULL,
	.confirm_2pc     = zwrt_confirm_2pc,
	.flush_sta       = zwrt_flush_sta,
	.assoc_ctrl      = zwrt_assoc_ctrl,
	.detect_backhaul = zwrt_detect_backhaul,
	.probe_ports     = zwrt_probe_ports,
	.load_roam       = zwrt_load_roam,
	.radio_cfg       = true,
	.mac_acl         = true,
	.radio_cfg_due   = zwrt_radio_cfg_due,
	.sync_neighbors  = zwrt_sync_neighbors
};

const struct zmesh_agent_backend_ops *zmesh_agent_backend_zwrt_ops(void)
{
	return &g_zwrt_ops;
}
