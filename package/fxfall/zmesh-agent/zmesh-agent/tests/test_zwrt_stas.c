/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * test_zwrt_stas.c - what a ZWRT agent reads from its Wi-Fi (clients, live
 * state of the radios) and how it applies radio settings: with fake iw, ubus
 * and wifi commands and the real uci on a config of its own.
 */
#define ZWRT_WIFI_CMD "zt-wifi"
#include "../src/backends/backend_zwrt.c"

#include <assert.h>

/* A fake iw in PATH: clients on one netdev only, in the format of iw 6.x */
static const char g_iw[] =
	"#!/bin/sh\n"
	"[ \"$1 $3 $4\" = \"dev station dump\" ] || exit 1\n"
	"[ \"$2\" = \"$ZT_IF\" ] || exit 237\n"
	"printf 'Station 02:00:00:00:00:a1 (on %s)\\n' \"$2\"\n"
	"printf '\\tinactive time:\\t10 ms\\n\\tsignal:  \\t-48 [-50, -52] dBm\\n'\n"
	"printf '\\tsignal avg:\\t-47 [-49, -51] dBm\\n\\ttx bitrate:\\t1201.0 MBit/s 80MHz HE-MCS 11\\n'\n"
	"printf '\\trx bitrate:\\t864.8 MBit/s\\n\\tauthorized:\\tyes\\n\\tassociated:\\tyes\\n'\n"
	"printf '\\tconnected time:\\t77 seconds\\n'\n"
	"printf 'Station 02:00:00:00:00:a2 (on %s)\\n\\tsignal:  \\t-60 dBm\\n' \"$2\"\n"
	"printf '\\tauthorized:\\tno\\n\\tassociated:\\tyes\\n'\n"
	"printf 'Station 02:00:00:00:00:a3 (on %s)\\n\\tsignal:  \\t-61 dBm\\n' \"$2\"\n"
	"printf '\\tauthorized:\\tyes\\n\\tassociated:\\tyes\\n'\n";

static void put(const char *path, const char *txt, mode_t mode)
{
	FILE *fp = fopen(path, "w");

	assert(fp);
	fputs(txt, fp);
	assert(fclose(fp) == 0);
	assert(chmod(path, mode) == 0);
}

static size_t dump(const char *ifname, struct zmesh_sta_metric_ir *stas, size_t max)
{
	struct zmesh_bss_ir b = { .bssid = { 0x02, 0U, 0U, 0U, 0U, 0xB1 } };
	size_t n = 0U;

	(void)snprintf(b.ifname, sizeof(b.ifname), "%s", ifname);
	if (dump_stations(&b, 1U, stas, max, &n) != ZMESH_OK)
		return 0U;
	return n;
}

static void check_dump(void)
{
	struct zmesh_sta_metric_ir s[4];

	memset(s, 0, sizeof(s));
	assert(dump("phy1-ap0", s, 4U) == 2U);	/* a2 is not authorized */
	assert(s[0].mac[5] == 0xA1U && s[1].mac[5] == 0xA3U);
	assert(s[0].bssid[5] == 0xB1U && s[0].band == 1U);
	assert(strcmp(s[0].ifname, "phy1-ap0") == 0);
	assert(s[0].rssi_dbm == -47 && s[1].rssi_dbm == -61);
	assert(s[0].tx_mbps == 1201U && s[0].rx_mbps == 864U && s[0].online_sec == 77U);
	assert(dump("phy1-ap0", s, 1U) == 1U);
	assert(dump("phy9-ap0", s, 4U) == 0U);
}

static void probe(const char *root, const char *radio0, const char *radio1,
		  const char *if0, const char *if1)
{
	struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	char path[192], txt[512];
	size_t n = 0U;

	(void)snprintf(path, sizeof(path), "%s/etc/config/wireless", root);
	(void)snprintf(txt, sizeof(txt),
		       "config wifi-device 'radio0'\n\toption band '2g'\n%s"
		       "config wifi-device 'radio1'\n\toption band '5g'\n%s", radio0, radio1);
	put(path, txt, 0600);
	zmesh_zwrt_set_root_prefix(root);
	assert(zwrt_probe_radios(r, ZMESH_MAX_RADIOS, &n, NULL, 0U, NULL, 0U) == ZMESH_OK);
	assert(n == 2U);
	assert(strcmp(r[0].ifname, if0) == 0 && strcmp(r[1].ifname, if1) == 0);
	(void)unlink(path);
	zmesh_zwrt_set_root_prefix("");
}

/* The BSSID of a radio is the address of its AP, not the one of the wiphy */
static void probe_bssid(const char *root)
{
	static const char *const dirs[] = {
		"/sys", "/sys/class", "/sys/class/ieee80211", "/sys/class/ieee80211/phy0",
		"/sys/class/net", "/sys/class/net/br-lan", "/sys/class/net/phy0.1-ap0"
	};
	static const uint8_t wiphy[6] = { 0x02, 0U, 0U, 0U, 0x10, 0U };
	static const uint8_t ap[6] = { 0x02, 0U, 0U, 0U, 0x10, 0x0AU };
	struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	char path[192];
	size_t i, n = 0U;

	for (i = 0U; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
		(void)snprintf(path, sizeof(path), "%s%s", root, dirs[i]);
		assert(mkdir(path, 0700) == 0);
	}
	(void)snprintf(path, sizeof(path), "%s/sys/class/ieee80211/phy0/macaddress", root);
	put(path, "02:00:00:00:10:00\n", 0600);
	(void)snprintf(path, sizeof(path), "%s/sys/class/net/br-lan/address", root);
	put(path, "02:00:00:00:20:00\n", 0600);
	(void)snprintf(path, sizeof(path), "%s/sys/class/net/phy0.1-ap0/address", root);
	put(path, "02:00:00:00:10:0a\n", 0600);
	(void)snprintf(path, sizeof(path), "%s/etc/config/wireless", root);
	put(path, "config wifi-device 'radio0'\n\toption band '2g'\n\toption radio '0'\n"
	    "config wifi-device 'radio1'\n\toption band '5g'\n\toption radio '1'\n", 0600);
	zmesh_zwrt_set_root_prefix(root);
	assert(zwrt_probe_radios(r, ZMESH_MAX_RADIOS, &n, NULL, 0U, NULL, 0U) == ZMESH_OK);
	assert(n == 2U);
	/* radio0 has no netdev (AP off): no BSSID. Both have an ID of their own */
	assert(zmesh_mac_is_zero(r[0].bssid) && memcmp(r[0].ruid, wiphy, 6U) == 0);
	assert(memcmp(r[1].bssid, ap, 6U) == 0 && memcmp(r[1].ruid, wiphy, 5U) == 0);
	assert(r[1].ruid[5] == 1U && !r[0].up && r[0].valid == ZMESH_RV_STATE);
	zmesh_zwrt_set_root_prefix("");

	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/sys/class/ieee80211/phy0/macaddress", root);
	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/sys/class/net/br-lan/address", root);
	(void)unlink(path);
	(void)snprintf(path, sizeof(path), "%s/sys/class/net/phy0.1-ap0/address", root);
	(void)unlink(path);
	for (i = sizeof(dirs) / sizeof(dirs[0]); i > 0U; --i) {
		(void)snprintf(path, sizeof(path), "%s%s", root, dirs[i - 1U]);
		assert(rmdir(path) == 0);
	}
}

/* ---------------- Live state and settings, with fake commands ---------------- */

static char g_zt[64]; /* root prefix; $ZT in the scripts below */

static const char g_fake_iw[] =
	"#!/bin/sh\n"
	"echo \"iw $*\" >> $ZT/log\n"
	"case \"$*\" in\n"
	"dev) cat $ZT/iwdev ;;\n"
	"*\"survey dump\") cat $ZT/survey ;;\n"
	"*\"station dump\") [ -e $ZT/sta.$2 ] && cat $ZT/sta.$2; exit 0 ;;\n"
	"phy*channels) cat $ZT/channels ;;\n"
	"*) exit 1 ;;\n"
	"esac\n";
static const char g_fake_ubus[] =
	"#!/bin/sh\n"
	"echo \"ubus $*\" >> $ZT/log\n"
	"case \"$*\" in\n"
	"*\"call network.wireless status\") cat $ZT/status ;;\n"
	"*get_status) cat $ZT/hapd ;;\n"
	"esac\n";
static const char g_fake_uci[] =
	"#!/bin/sh\n"
	"[ \"$1\" = commit ] && [ -e $ZT/full ] && exit 1\n"
	"PATH=${PATH#*:}\n"	/* not this one again */
	"exec uci -c $ZT/etc/config -t $ZT/uci \"$@\"\n";
static const char g_fake_wifi[] = "#!/bin/sh\necho x >> $ZT/reloads\n";

static const char g_status[] =
	"{\"radio0\":{\"up\":true,\"pending\":false,\"disabled\":false,"
	"\"config\":{\"band\":\"2g\",\"channel\":\"auto\",\"htmode\":\"HE40\",\"x\":[\"}\",\"\\\"\"]},"
	"\"interfaces\":[{\"section\":\"guest0\",\"ifname\":\"phy0.0-ap1\",\"config\":"
	"{\"mode\":\"ap\",\"ssid\":\"Guest\",\"network\":[\"guest\"]},\"vlans\":[],\"stations\":[]},"
	"{\"section\":\"ap0\",\"ifname\":\"phy0.0-ap0\",\"config\":"
	"{\"mode\":\"ap\",\"ssid\":\"Tom's \\\"Net\\\"\",\"network\":[\"lan\"]}}]},\n"
	"\"radio1\":{\"up\":true,\"pending\":false,\"config\":{\"band\":\"5g\",\"htmode\":\"EHT160\"},"
	"\"interfaces\":[{\"section\":\"ap1\",\"ifname\":\"phy0.1-ap0\",\"config\":"
	"{\"mode\":\"ap\",\"ssid\":\"Home\",\"network\":[\"lan\"]}}]},\n"
	"\"radio2\":{\"up\":false,\"pending\":false,\"disabled\":true,\"config\":{},\"interfaces\":[]}}\n";
static const char g_iwdev[] =
	"phy#0\n"
	"\tInterface phy0.1-ap0\n\t\tifindex 21\n\t\ttype AP\n"
	"\t\tchannel 36 (5180 MHz), width: 160 MHz, center1: 5250 MHz\n\t\ttxpower 25.50 dBm\n"
	"\tInterface phy0.0-ap1\n\t\ttype AP\n"
	"\t\tchannel 9 (2452 MHz), width: 20 MHz, center1: 2452 MHz\n\t\ttxpower 3.00 dBm\n"
	"\tInterface phy0.0-ap0\n\t\ttype AP\n"
	"\t\tchannel 9 (2452 MHz), width: 20 MHz, center1: 2452 MHz\n\t\ttxpower 26.00 dBm\n";
static const char g_channels[] =
	"Band 1:\n"
	"\t* 2412 MHz [1] \n\t  Maximum TX power: 20.0 dBm\n\t  Channel widths: 20MHz HT40+\n"
	"\t* 2432 MHz [5] \n\t  Maximum TX power: 20.0 dBm\n"
	"\t* 2452 MHz [9] \n\t  Maximum TX power: 20.0 dBm\n"
	"\t* 2484 MHz [14] (disabled)\n"
	"Band 2:\n"
	"\t* 5180 MHz [36] \n\t  Maximum TX power: 23.0 dBm\n"
	"\t* 5200 MHz [40] \n\t  Maximum TX power: 23.0 dBm\n"
	"\t* 5220 MHz [44] \n\t  Maximum TX power: 23.0 dBm\n"
	"\t* 5240 MHz [48] \n\t  Maximum TX power: 23.0 dBm\n"
	"\t* 5260 MHz [52] (disabled)\n"
	"\t* 5745 MHz [149] \n\t  Maximum TX power: 30.0 dBm\n"
	"\t* 5825 MHz [165] \n\t  Maximum TX power: 30.0 dBm\n";
static const char g_board[] =
	"{\"model\":{\"id\":\"x\"},\"wlan\":{\"phy0\":{\"path\":\"soc/pcie\",\"info\":{\"bands\":{"
	"\"2G\":{\"ht\":true,\"modes\":[\"NOHT\",\"HT20\",\"HE20\",\"HE40\"],\"default_channel\":1},"
	"\"5G\":{\"modes\":[\"VHT80\",\"HE20\",\"HE80\",\"EHT160\"]}},"
	"\"radios\":[{\"index\":0,\"freq_ranges\":[[2401000,2495000]],\"bands\":{}},"
	"{\"index\":1,\"freq_ranges\":[[5150000,5350000],[5725000,5895000]],\"bands\":{}},"
	"{\"index\":2,\"freq_ranges\":[[5470000,5725000]],\"bands\":{}}]}}}}\n";
static const char g_wireless[] =
	"config wifi-device 'radio0'\n\toption band '2g'\n\toption path 'soc/pcie'\n"
	"\toption radio '0'\n\toption channel 'auto'\n\toption htmode 'HE40'\n"
	"config wifi-iface 'ap0'\n\toption device 'radio0'\n\toption mode 'ap'\n"
	"\toption network 'lan'\n\toption ssid 'Tom'\\''s \"Net\"'\n\toption encryption 'none'\n"
	"config wifi-device 'radio1'\n\toption band '5g'\n\toption path 'soc/pcie'\n"
	"\toption radio '1'\n\toption channel '149'\n\toption htmode 'HE20'\n\toption txpower '18'\n"
	"config wifi-iface 'ap1'\n\toption device 'radio1'\n\toption mode 'ap'\n"
	"\toption network 'lan'\n\toption ssid 'Home'\n\toption encryption 'none'\n"
	"config wifi-device 'radio2'\n\toption band '5g'\n\toption path 'soc/pcie'\n"
	"\toption radio '2'\n\toption disabled '1'\n";

static void zput(const char *rel, const char *txt)
{
	char p[192];

	(void)snprintf(p, sizeof(p), "%s/%s", g_zt, rel);
	put(p, txt, strncmp(rel, "bin/", 4U) ? 0600 : 0700);
}

/* JSON as a unit prints it: over many lines */
static void put_pretty(const char *rel, const char *js)
{
	static char out[8192];
	size_t n = 0U;
	bool str = false;

	for (; *js && n + 4U < sizeof(out); ++js) {
		out[n++] = *js;
		if (str && *js == '\\') {
			out[n++] = *++js;
		} else if (*js == '"') {
			str = !str;
		} else if (!str && strchr("{[,:", *js)) {
			out[n++] = (*js == ':') ? ' ' : '\n';
			out[n++] = '\t';
		}
	}
	out[n] = '\0';
	zput(rel, out);
}

/* Lines of a file, 0 without one; it is emptied */
static size_t zlines(const char *rel)
{
	char p[192];
	size_t n = 0U;
	FILE *fp;
	int c;

	(void)snprintf(p, sizeof(p), "%s/%s", g_zt, rel);
	fp = fopen(p, "r");
	while (fp && (c = fgetc(fp)) != EOF)
		n += c == '\n';
	if (fp)
		fclose(fp);
	(void)unlink(p);
	return n;
}

/* The reload runs detached. A second one would come at the same time */
static size_t reloads(void)
{
	char p[192];
	unsigned int i;

	(void)snprintf(p, sizeof(p), "%s/reloads", g_zt);
	for (i = 0U; i < 20U && access(p, F_OK) != 0; ++i)
		(void)usleep(50000);
	(void)usleep(200000);
	return zlines("reloads");
}

static bool cfg_is(const char *sec, const char *opt, const char *want)
{
	char key[80], out[96];
	char *av[] = { "uci", "-q", "get", key, NULL };
	int rc;

	(void)snprintf(key, sizeof(key), "wireless.%s.%s", sec, opt);
	rc = run_exec_capture(av, out, sizeof(out));
	out[strcspn(out, "\n")] = '\0';
	return want ? (rc == 0 && strcmp(out, want) == 0) : rc != 0;
}

/* The interfaces as ever and one more */
static void put_iwdev(const char *more)
{
	char txt[1024];

	(void)snprintf(txt, sizeof(txt), "%s%s", g_iwdev, more);
	zput("iwdev", txt);
}

static void probe_all(struct zmesh_radio_ir *r)
{
	size_t n = 0U;

	assert(zwrt_probe_radios(r, ZMESH_MAX_RADIOS, &n, NULL, 0U, NULL, 0U) == ZMESH_OK);
	assert(n == 3U);
}

static void check_live(void)
{
	static struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	static struct zmesh_sta_metric_ir st[ZMESH_MAX_AGENT_STAS];
	static char big[100U * 128U];
	size_t n = 0U, off = 0U;
	unsigned int i;

	probe_all(r);
	/* Configured auto / HE40, running on 9 with 20 MHz */
	assert(r[0].up && !r[0].disabled && r[0].channel == 9U && r[0].bw_mhz == 20U);
	assert(r[0].gen == ZMESH_GEN_HE && r[0].txpower_dbm == 26);
	assert(r[0].cfg_channel == 0U && r[0].cfg_width == 40U && r[0].cfg_gen == ZMESH_GEN_HE);
	assert(strcmp(r[0].ifname, "phy0.0-ap0") == 0 && strcmp(r[0].ssid, "Tom's \"Net\"") == 0);
	assert(r[0].bssid[5] == 0x01U && r[0].extra_count == 1U);
	assert(strcmp(r[0].extra[0].ssid, "Guest") == 0 && r[0].extra[0].bssid[5] == 0x02U);
	assert(r[0].modes == (ZMESH_MODE_BIT(0U, 0U) | ZMESH_MODE_BIT(2U, 0U) | ZMESH_MODE_BIT(2U, 1U)));
	assert(r[0].chans == ((1ULL << 0) | (1ULL << 4) | (1ULL << 8)));
	assert(r[1].up && r[1].channel == 36U && r[1].bw_mhz == 160U && r[1].gen == ZMESH_GEN_EHT);
	assert(r[1].txpower_dbm == 26 && r[1].cfg_channel == 149U && r[1].cfg_txpower == 18);
	assert(r[1].max_txpower == 30 && r[1].subband == 0U);
	/* The load needs two samples */
	assert((r[0].valid & ZMESH_RV_UTIL) == 0U);
	/* Off: listed, with nothing but that */
	assert(r[2].disabled && !r[2].up && r[2].valid == ZMESH_RV_STATE);
	/* It has only channels that are not allowed here: none, not those of radio1 */
	assert(r[2].chans == 0ULL && r[1].chans == ((0xFULL << 0) | (1ULL << 20) | (1ULL << 24)));
	assert(r[2].subband == 1U && r[2].channel == 0U && zmesh_mac_is_zero(r[2].bssid));
	assert(memcmp(r[0].ruid, r[1].ruid, 6U) != 0 && memcmp(r[1].ruid, r[2].ruid, 6U) != 0);

	/* Nothing is asked again at once */
	(void)zlines("log");
	for (i = 0U; i < 20U; ++i)
		probe_all(r);
	assert(zlines("log") == 0U);

	zput("survey", "Survey data from phy0.0-ap0\n\tfrequency:\t\t\t2412 MHz\n"
	     "\tchannel active time:\t\t9 ms\n\tchannel busy time:\t\t9 ms\n"
	     "\tfrequency:\t\t\t2452 MHz [in use]\n\tnoise:\t\t\t\t-90 dBm\n"
	     "\tchannel active time:\t\t3000 ms\n\tchannel busy time:\t\t1000 ms\n");
	g_due.survey = 0ULL;
	probe_all(r);
	assert((r[0].valid & ZMESH_RV_UTIL) != 0U && r[0].util == 102U); /* 800 of 2000 */
	assert((r[1].valid & ZMESH_RV_UTIL) == 0U);

	/* Listening for radar: not up yet */
	zput("iwdev", "\tInterface phy0.1-ap0\n"
	     "\t\tchannel 100 (5500 MHz), width: 80 MHz, center1: 5530 MHz\n");
	zput("hapd", "{\"status\":\"DFS\",\"dfs\":{\"cac_seconds\":60,\"cac_active\":true}}\n");
	g_due.iw = 0ULL;
	probe_all(r);
	assert(!r[1].up && r[1].starting && r[1].valid == ZMESH_RV_STATE && !r[0].up);
	/* 160 MHz on channel 36 have radar channels too */
	zput("iwdev", g_iwdev);
	g_due.iw = 0ULL;
	probe_all(r);
	assert(r[0].up && !r[1].up && r[1].starting);
	zput("hapd", "{\"status\":\"ENABLED\"}\n");
	g_due.iw = 0ULL;
	probe_all(r);
	assert(r[0].up && r[1].up);

	/* Clients of the second AP too, and more output than any buffer holds */
	zput("sta.phy0.0-ap1", "Station 02:00:00:00:00:a1 (on phy0.0-ap1)\n\tsignal:\t-50 dBm\n");
	for (i = 0U; i < 100U; ++i)
		off += (size_t)snprintf(big + off, sizeof(big) - off,
					"Station 02:00:00:00:01:%02x (on phy0.1-ap0)\n"
					"\tsignal:\t-60 dBm\n\tauthorized:\tyes\n", i);
	zput("sta.phy0.1-ap0", big);
	assert(zwrt_collect_stas(st, ZMESH_MAX_AGENT_STAS, &n) == ZMESH_OK);
	assert(n == ZMESH_MAX_AGENT_STAS);
	assert(st[0].mac[5] == 0xA1U && st[0].bssid[5] == 0x02U && st[1].bssid[5] == 0x03U);
	(void)zlines("sta.phy0.0-ap1");
	(void)zlines("sta.phy0.1-ap0");
	printf("[PASS] live state: netifd names, channel, width, power, load, CAC, off, clients\n");
}

static struct zmesh_radio_cfg_ir *set_radio(struct zmesh_intent_ir *in, uint8_t band, uint8_t set)
{
	struct zmesh_radio_cfg_ir *c = &in->radio_cfg.r[in->radio_cfg.count++];

	memset(c, 0, sizeof(*c));
	c->band = band;
	c->set = set;
	return c;
}

static void apply_cfg(struct zmesh_intent_ir *in, zmesh_err_t want)
{
	char log[160] = "";

	in->tx_id++;
	assert(zwrt_apply_intent(in, log, sizeof(log)) == want);
	(void)zwrt_confirm_2pc(in->tx_id, NULL, 0U);
}

static void check_settings(void)
{
	static struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	static struct zmesh_intent_ir in;
	struct zmesh_radio_cfg_ir *c;
	char p[192];

	memset(&in, 0, sizeof(in));
	(void)snprintf(in.ssid, sizeof(in.ssid), "It's \"Me\"");
	(void)snprintf(in.passphrase, sizeof(in.passphrase), "pass'word");
	in.akm_mask = ZMESH_AKM_PSK2;
	in.roam_11k = in.roam_11v = true;
	(void)reloads();

	/* Names only, no extension: the radios stay as they are. Quotes survive */
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "ssid", "It's \"Me\"") && cfg_is("ap1", "key", "pass'word"));
	assert(cfg_is("radio1", "channel", "149") && reloads() == 1U);
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 0U);
	/* 802.11v alone is a change */
	in.roam_11v = false;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "bss_transition", "0") && reloads() == 1U);
	{
		struct zmesh_intent_ir old = { .mdid = 0U };

		assert(zwrt_load_roam(&old) && old.roam_11k && !old.roam_11v && !old.roam_11r);
	}

	/* Settings and a new name: one reload */
	in.radio_cfg.present = true;
	(void)snprintf(in.ssid, sizeof(in.ssid), "Home2");
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_POWER_LEVEL);
	c->channel = 36U;
	c->gen = ZMESH_GEN_HE;
	c->width = 80U;
	c->power_level = 2U;
	c = set_radio(&in, 0U, ZMESH_SET_DISABLED);
	c->disabled = true;
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 1U && cfg_is("ap1", "ssid", "Home2"));
	assert(cfg_is("radio1", "channel", "36") && cfg_is("radio1", "htmode", "HE80"));
	assert(cfg_is("radio1", "txpower", "17"));	/* 23 - 6 */
	assert(cfg_is("radio1", "zmesh_orig_channel", "149"));
	assert(cfg_is("radio0", "disabled", "1") && cfg_is("radio0", "zmesh_orig_disabled", "__unset__"));
	probe_all(r);
	assert(r[1].cfg_channel == 36U && r[1].cfg_width == 80U && r[1].cfg_txpower == 17);
	assert(r[0].disabled && r[1].cfg_err == ZMESH_RCFG_OK);
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 0U);

	/* Not possible: refused, the rest of it still done */
	in.radio_cfg.count = 0U;
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_TXPOWER);
	c->channel = 52U;	/* disabled here */
	c->gen = ZMESH_GEN_HE;
	c->width = 80U;
	c->txpower_dbm = 12;
	apply_cfg(&in, ZMESH_OK);
	probe_all(r);
	assert(r[1].cfg_err == ZMESH_RCFG_ERR_CHANNEL);
	assert(cfg_is("radio1", "channel", "36") && cfg_is("radio1", "txpower", "12"));
	/* The setting for the 2.4 GHz radio is gone: back to what it was */
	assert(cfg_is("radio0", "disabled", NULL) && cfg_is("radio0", "zmesh_orig_disabled", NULL));
	c->channel = 165U;	/* no 80 MHz around it */
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_MODE && cfg_is("radio1", "channel", "36"));
	c->channel = 36U;
	c->gen = ZMESH_GEN_VHT;
	c->width = 160U;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_MODE && cfg_is("radio1", "htmode", "HE80"));

	/* A level with channel auto: no matter which channel is running, or none */
	{
		static const char *const chan[] = { "36 (5180", "149 (5745", NULL };
		char txt[128];
		size_t i;

		c = &in.radio_cfg.r[0];
		c->set = ZMESH_SET_CHANNEL | ZMESH_SET_POWER_LEVEL;
		c->channel = 0U;
		c->power_level = 2U;
		(void)reloads();
		for (i = 0U; i < 3U; ++i) {
			txt[0] = '\0';
			if (chan[i])
				(void)snprintf(txt, sizeof(txt), "\tInterface phy0.1-ap0\n"
					       "\t\tchannel %s MHz), width: 20 MHz\n", chan[i]);
			zput("iwdev", txt);
			live_expire();
			apply_cfg(&in, ZMESH_OK);
			assert(g_live[1].cfg_err == ZMESH_RCFG_OK);
			assert(g_live[1].channel == (i == 0U ? 36U : i == 1U ? 149U : 0U));
			assert(cfg_is("radio1", "txpower", "17"));	/* 23 - 6 */
			assert(reloads() == (i ? 0U : 1U));
		}
		c->power_level = 3U;
		apply_cfg(&in, ZMESH_OK);
		assert(cfg_is("radio1", "txpower", "11"));
		zput("iwdev", g_iwdev);
		live_expire();
		c->set = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_TXPOWER;
		c->channel = 36U;
		c->width = 80U;
		c->gen = ZMESH_GEN_HE;
		c->txpower_dbm = 12;
		apply_cfg(&in, ZMESH_OK);
	}

	/* Backhaul on 5 GHz: only more power is allowed */
	put_iwdev("\tInterface mesh0\n\t\ttype mesh point\n"
		  "\t\tchannel 36 (5180 MHz), width: 80 MHz, center1: 5210 MHz\n");
	live_expire();
	c->txpower_dbm = 10;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("radio1", "txpower", "12"));
	c->txpower_dbm = 20;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_OK && cfg_is("radio1", "txpower", "20"));
	c->set = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_POWER_LEVEL;
	c->power_level = 3U;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("radio1", "txpower", "20"));
	c->power_level = 1U;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_OK && cfg_is("radio1", "txpower", NULL));
	/* No longer managed, but the 18 dBm from before are less */
	c->set = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("radio1", "txpower", NULL));
	assert(cfg_is("radio1", "zmesh_orig_txpower", "18"));
	c->set = ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_TXPOWER;
	c->width = 20U;
	c->txpower_dbm = 23;	/* the limit of the channel: as much as before */
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL);
	assert(cfg_is("radio1", "htmode", "HE80") && cfg_is("radio1", "txpower", "23"));
	c->txpower_dbm = 10;
	zput("iwdev", g_iwdev);
	live_expire();

	/* A full flash: an error, nothing staged, and it works the next time */
	(void)reloads();
	zput("full", "");
	apply_cfg(&in, ZMESH_ERR_IO);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_WRITE && reloads() == 0U);
	assert(cfg_is("radio1", "htmode", "HE80"));
	(void)zlines("full");
	(void)snprintf(p, sizeof(p), "%s/full", g_zt);
	(void)unlink(p);
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("radio1", "htmode", "HE20") && g_live[1].cfg_err == ZMESH_RCFG_OK);

	/* No longer managed: restored, but not the channel the user has changed */
	{
		char *av[] = { "uci", "set", "wireless.radio1.channel=40", NULL };
		char *ac[] = { "uci", "commit", "wireless", NULL };

		assert(run_exec_sync(av) == 0 && run_exec_sync(ac) == 0);
	}
	in.radio_cfg.count = 0U;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("radio1", "channel", "40") && cfg_is("radio1", "htmode", "HE20"));
	assert(cfg_is("radio1", "txpower", "18"));
	assert(cfg_is("radio1", "zmesh_orig_channel", NULL) && cfg_is("radio1", "zmesh_set_channel", NULL));
	assert(cfg_is("radio1", "zmesh_orig_txpower", NULL));
	(void)reloads();

	/* An old deadman does not undo a newer change with the same number */
	zmesh_zwrt_set_options(false, 1U, "br-lan");
	(void)snprintf(in.ssid, sizeof(in.ssid), "Old");
	in.tx_id = 7U;
	assert(zwrt_apply_intent(&in, NULL, 0U) == ZMESH_OK);
	(void)zwrt_confirm_2pc(7U, NULL, 0U);
	zmesh_zwrt_set_options(false, 60U, "br-lan");
	(void)snprintf(in.ssid, sizeof(in.ssid), "New");
	assert(zwrt_apply_intent(&in, NULL, 0U) == ZMESH_OK);
	(void)sleep(2U);
	assert(cfg_is("ap1", "ssid", "New"));
	/* Unconfirmed, it does its work, radio settings included */
	(void)zwrt_confirm_2pc(0U, NULL, 0U);
	zmesh_zwrt_set_options(false, 1U, "br-lan");
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL);
	c->channel = 44U;
	in.tx_id = 8U;
	assert(zwrt_apply_intent(&in, NULL, 0U) == ZMESH_OK && cfg_is("radio1", "channel", "44"));
	(void)sleep(2U);
	assert(cfg_is("radio1", "channel", "40") && cfg_is("radio1", "zmesh_orig_channel", NULL));
	printf("[PASS] radio settings: one reload, refused values, backhaul, restore, write error, rollback\n");
}

/* The MAC list of the controller on the APs, the user's own one is kept */
static void check_acl(void)
{
	static struct zmesh_intent_ir in;
	char cmd[512];

	memset(&in, 0, sizeof(in));
	zput("etc/config/wireless", g_wireless);
	(void)snprintf(cmd, sizeof(cmd), "uci set wireless.ap1.macfilter=deny && "
		       "uci add_list wireless.ap1.maclist=10:00:00:00:00:99 && uci commit wireless");
	assert(system(cmd) == 0);
	(void)snprintf(in.ssid, sizeof(in.ssid), "Home");
	in.akm_mask = ZMESH_AKM_OPEN;
	in.tx_id = 50U;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "macfilter", NULL) && cfg_is("ap1", "maclist", "10:00:00:00:00:99"));
	(void)reloads();

	in.acl.present = true;
	in.acl.policy = ZMESH_WSC_ACL_ALLOW;
	in.acl.count = 2U;
	memcpy(in.acl.macs, "\x10\0\0\0\0\x01\x10\0\0\0\0\x02", 12U);
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "macfilter", "allow") && cfg_is("ap1", "macfilter", "allow"));
	assert(cfg_is("ap0", "maclist", "10:00:00:00:00:01 10:00:00:00:00:02"));
	assert(cfg_is("ap1", "maclist", "10:00:00:00:00:01 10:00:00:00:00:02") && reloads() == 1U);
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 0U);
	/* Another list; one that is not in the M2 stays */
	in.acl.policy = ZMESH_WSC_ACL_DENY;
	in.acl.count = 1U;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap1", "macfilter", "deny") && cfg_is("ap1", "maclist", "10:00:00:00:00:01"));
	in.acl.present = false;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "maclist", "10:00:00:00:00:01") && reloads() == 1U);
	/* Off: as before */
	memset(&in.acl, 0, sizeof(in.acl));
	in.acl.present = true;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("ap0", "macfilter", NULL) && cfg_is("ap0", "maclist", NULL) &&
	       cfg_is("ap0", "zmesh_acl", NULL));
	assert(cfg_is("ap1", "macfilter", "deny") && cfg_is("ap1", "maclist", "10:00:00:00:00:99") &&
	       cfg_is("ap1", "zmesh_acl_maclist", NULL) && reloads() == 1U);
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 0U);
	printf("[PASS] MAC list of the controller on the APs\n");
}

/*
 * What a radio can do is not known (just started, driver without an answer):
 * nothing unchecked is written, nothing else waits for it, and it is done later.
 */
static void check_waiting(void)
{
	static struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	static struct zmesh_intent_ir in;
	struct zmesh_radio_cfg_ir *c;
	unsigned int i;

	memset(&in, 0, sizeof(in));
	zput("etc/config/wireless", g_wireless);
	(void)snprintf(in.ssid, sizeof(in.ssid), "Wait");
	in.akm_mask = ZMESH_AKM_OPEN;
	in.tx_id = 100U;
	in.radio_cfg.present = true;
	c = set_radio(&in, 0U, ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE);
	c->channel = 5U;
	c->gen = ZMESH_GEN_HE;
	c->width = 20U;
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL | ZMESH_SET_HTMODE | ZMESH_SET_TXPOWER);
	c->channel = 36U;
	c->gen = ZMESH_GEN_HE;
	c->width = 80U;
	c->txpower_dbm = 12;

	/* 2.4 GHz answers, 5 GHz does not */
	zput("channels", "Band 1:\n\t* 2432 MHz [5] \n\t  Maximum TX power: 20.0 dBm\n");
	live_reset();
	(void)reloads();
	assert(!zwrt_radio_cfg_due());
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 1U && cfg_is("ap0", "ssid", "Wait") && cfg_is("ap1", "ssid", "Wait"));
	assert(cfg_is("radio0", "channel", "5") && cfg_is("radio0", "htmode", "HE20"));
	assert(g_live[0].cfg_err == ZMESH_RCFG_OK);
	/* Both 5 GHz radios without channels: not even clear which one is meant */
	assert(g_live[1].cfg_err == ZMESH_RCFG_WAIT);
	assert(cfg_is("radio1", "channel", "149") && cfg_is("radio1", "htmode", "HE20"));
	assert(cfg_is("radio1", "txpower", "18") && cfg_is("radio1", "zmesh_orig_channel", NULL));
	/* Said so, asked again now and then, not applied again and again */
	for (i = 0U; i < 5U; ++i) {
		probe_all(r);
		assert(r[1].cfg_err == ZMESH_RCFG_WAIT && !zwrt_radio_cfg_due());
	}
	assert(g_due.caps <= zmesh_mono_ms() + LIVE_CAPS_WAIT_MS);

	/* The channels, but not the modes: what needs neither is done */
	zput("channels", g_channels);
	put_pretty("etc/board.json", "{\"wlan\":{\"phy0\":{\"path\":\"soc/pcie\",\"info\":{\"bands\":{},"
		   "\"radios\":[{\"index\":1,\"freq_ranges\":[[5150000,5350000]]},"
		   "{\"index\":2,\"freq_ranges\":[[5470000,5725000]]}]}}}}\n");
	live_reset();
	probe_all(r);
	assert(r[1].modes == 0U && zwrt_radio_cfg_due());
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("radio1", "channel", "149") && g_live[1].cfg_err == ZMESH_RCFG_WAIT);
	assert(cfg_is("radio1", "txpower", "12") && cfg_is("radio1", "zmesh_orig_channel", NULL));
	c->channel = 200U;	/* on no 5 GHz radio: no need to wait for that */
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_CHANNEL && cfg_is("radio1", "channel", "149"));
	c->channel = 36U;
	in.radio_cfg.r[1].set |= ZMESH_SET_DISABLED;
	apply_cfg(&in, ZMESH_OK);
	assert(!zwrt_radio_cfg_due());

	/* All there: once more, and then no more */
	put_pretty("etc/board.json", g_board);
	g_due.caps = 0ULL;
	probe_all(r);
	assert(zwrt_radio_cfg_due());
	(void)reloads();
	in.band_mask = ZMESH_BAND_NONE;
	(void)snprintf(in.ssid, sizeof(in.ssid), "Not this");
	apply_cfg(&in, ZMESH_OK);
	assert(reloads() == 1U && !zwrt_radio_cfg_due() && cfg_is("ap1", "ssid", "Wait"));
	assert(cfg_is("radio1", "channel", "36") && cfg_is("radio1", "htmode", "HE80"));
	assert(cfg_is("radio1", "txpower", "12") && cfg_is("radio1", "zmesh_orig_channel", "149"));
	assert(g_live[1].cfg_err == ZMESH_RCFG_OK);

	/* A failed query later: what was known stays known */
	(void)zlines("channels");
	g_due.caps = 0ULL;
	probe_all(r);
	assert(r[1].chans != 0ULL && r[1].cfg_err == ZMESH_RCFG_OK && !zwrt_radio_cfg_due());

	/* A power level is a part of a limit that is not known either */
	live_reset();
	in.radio_cfg.count = 0U;
	c = set_radio(&in, 0U, ZMESH_SET_POWER_LEVEL);
	c->power_level = 2U;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[0].cfg_err == ZMESH_RCFG_WAIT && cfg_is("radio0", "txpower", NULL));
	zput("channels", g_channels);
	g_due.caps = 0ULL;
	probe_all(r);
	assert(zwrt_radio_cfg_due());
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("radio0", "txpower", "14") && !zwrt_radio_cfg_due());
	(void)reloads();
	printf("[PASS] settings wait while the channels or modes of a radio are not known\n");
}

#define RADIO_5G(n, sub, more) \
	"config wifi-device '" n "'\n\toption band '5g'\n\toption path 'soc/pcie'\n" \
	"\toption radio '" sub "'\n\toption channel 'auto'\n\toption htmode 'HE20'\n" more

/* Two 5 GHz radios of one wiphy, the high one first in the config */
static void check_dual_5g(void)
{
	static const char board[] =
		"{\"wlan\":{\"phy0\":{\"path\":\"soc/pcie\",\"info\":{\"bands\":{"
		"\"5G\":{\"modes\":[\"HE20\",\"HE80\"]}},\"radios\":["
		"{\"index\":1,\"freq_ranges\":[[5490000,5895000]]},"
		"{\"index\":0,\"freq_ranges\":[[5170000,5330000]]}]}}}}\n";
	static struct zmesh_radio_ir r[ZMESH_MAX_RADIOS];
	static struct zmesh_intent_ir in;
	struct zmesh_radio_cfg_ir *c;
	size_t n = 0U;

	memset(&in, 0, sizeof(in));
	(void)snprintf(in.ssid, sizeof(in.ssid), "Dual");
	in.band_mask = ZMESH_BAND_NONE;
	in.radio_cfg.present = true;
	in.tx_id = 200U;
	put_pretty("status", "{}");
	zput("iwdev", "");
	zput("channels", g_channels);
	put_pretty("etc/board.json", board);
	zput("etc/config/wireless", RADIO_5G("high", "1", "") RADIO_5G("low", "0", ""));
	live_reset();
	assert(zwrt_probe_radios(r, ZMESH_MAX_RADIOS, &n, NULL, 0U, NULL, 0U) == ZMESH_OK && n == 2U);
	assert(r[0].chans == ((1ULL << 20) | (1ULL << 24)) && r[1].chans == 0xFULL);
	assert(r[0].subband == 1U && r[1].subband == 0U);
	assert(r[0].max_txpower == 30 && r[1].max_txpower == 23);
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL);
	c->channel = 40U;
	c = set_radio(&in, 1U, ZMESH_SET_CHANNEL);
	c->subband = 1U;
	c->channel = 149U;
	apply_cfg(&in, ZMESH_OK);
	assert(cfg_is("low", "channel", "40") && cfg_is("high", "channel", "149"));
	/* A channel of the other one is not possible */
	c->channel = 44U;
	apply_cfg(&in, ZMESH_ERR_NOENT);
	assert(g_live[0].cfg_err == ZMESH_RCFG_ERR_CHANNEL && cfg_is("high", "channel", "149"));
	assert(!zwrt_radio_cfg_due());

	/* A client or mesh interface on 40 is on the low one, the other is free */
	zput("iwdev", "\tInterface up0\n\t\ttype managed\n"
	     "\t\tchannel 40 (5200 MHz), width: 20 MHz, center1: 5200 MHz\n");
	live_expire();
	in.radio_cfg.r[0].channel = 36U;
	c->channel = 165U;
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("low", "channel", "40"));
	assert(g_live[0].cfg_err == ZMESH_RCFG_OK && cfg_is("high", "channel", "165"));
	/* Not connected; but configured, and only just not there */
	zput("iwdev", "\tInterface up0\n\t\ttype managed\n");
	zput("etc/config/wireless", RADIO_5G("high", "1", "") RADIO_5G("low", "0", "")
	     "config wifi-iface 'up'\n\toption device 'low'\n\toption mode 'sta'\n");
	live_expire();
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("low", "channel", "auto"));
	assert(g_live[0].cfg_err == ZMESH_RCFG_OK && cfg_is("high", "channel", "165"));

	/* Reserved for a mesh0 that is not there yet */
	zput("iwdev", "");
	zput("etc/config/wireless", RADIO_5G("high", "1", "") RADIO_5G("low", "0", ""));
	live_expire();
	zmesh_zwrt_reserve_uplink(44U);
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_ERR_BACKHAUL && cfg_is("low", "channel", "auto"));
	assert(g_live[0].cfg_err == ZMESH_RCFG_OK && cfg_is("high", "channel", "165"));
	zmesh_zwrt_reserve_uplink(0U);
	apply_cfg(&in, ZMESH_OK);
	assert(g_live[1].cfg_err == ZMESH_RCFG_OK && cfg_is("low", "channel", "36"));

	/* The part of each radio is not known: no channel is taken for its own */
	put_pretty("etc/board.json", "{\"wlan\":{\"phy0\":{\"path\":\"soc/pcie\",\"info\":{\"bands\":{"
		   "\"5G\":{\"modes\":[\"HE20\"]}}}}}}\n");
	zput("etc/config/wireless", RADIO_5G("high", "1", "") RADIO_5G("low", "0", ""));
	live_reset();
	apply_cfg(&in, ZMESH_ERR_NOENT);
	assert(g_live[0].chans == 0ULL && g_live[1].chans == 0ULL);
	assert(g_live[0].cfg_err == ZMESH_RCFG_WAIT && g_live[1].cfg_err == ZMESH_RCFG_WAIT);
	/* One of them known is enough to tell them apart */
	g_live[1].chans = 0xFULL;
	assert(radio_subband(0U) == 1U && radio_subband(1U) == 0U && zwrt_radio_cfg_due());
	g_live[1].chans = 0ULL;
	g_live[0].chans = 0xFULL << 20;
	assert(radio_subband(0U) == 1U && radio_subband(1U) == 0U);
	/* The same channels on both: the order of the config, as ever */
	g_live[1].chans = g_live[0].chans;
	assert(radio_subband(0U) == 0U && radio_subband(1U) == 1U);
	(void)reloads();
	printf("[PASS] two 5 GHz radios of one wiphy: channels, order, uplink\n");
}

static void check_fakes(const char *dir)
{
	static const char *const macs[] = { "phy0.0-ap0", "phy0.0-ap1", "phy0.1-ap0" };
	char cmd[512], env[4096], rel[64], mac[32];
	unsigned int i;

	(void)snprintf(g_zt, sizeof(g_zt), "%.50s/live", dir);
	(void)snprintf(cmd, sizeof(cmd),
		       "mkdir -p %s/bin %s/work %s/uci %s/etc/config %s/sys/class/ieee80211/phy0 "
		       "%s/sys/class/net/phy0.0-ap0 %s/sys/class/net/phy0.0-ap1 "
		       "%s/sys/class/net/phy0.1-ap0", g_zt, g_zt, g_zt, g_zt, g_zt, g_zt, g_zt, g_zt);
	assert(system(cmd) == 0);
	(void)snprintf(env, sizeof(env), "%s/bin:%s", g_zt, getenv("PATH"));
	assert(setenv("PATH", env, 1) == 0 && setenv("ZT", g_zt, 1) == 0);
	zput("bin/iw", g_fake_iw);
	zput("bin/ubus", g_fake_ubus);
	zput("bin/uci", g_fake_uci);
	zput("bin/zt-wifi", g_fake_wifi);
	put_pretty("status", g_status);
	zput("iwdev", g_iwdev);
	zput("channels", g_channels);
	zput("hapd", "{\"status\":\"ENABLED\"}\n");
	zput("survey", "\tfrequency:\t\t\t2452 MHz [in use]\n"
	     "\tchannel active time:\t\t1000 ms\n\tchannel busy time:\t\t200 ms\n");
	put_pretty("etc/board.json", g_board);
	zput("etc/config/wireless", g_wireless);
	zput("sys/class/ieee80211/phy0/macaddress", "02:00:00:00:10:00\n");
	for (i = 0U; i < 3U; ++i) {
		(void)snprintf(rel, sizeof(rel), "sys/class/net/%s/address", macs[i]);
		(void)snprintf(mac, sizeof(mac), "02:00:00:00:30:0%u\n", i + 1U);
		zput(rel, mac);
	}
	(void)snprintf(cmd, sizeof(cmd), "%.60s/work", g_zt);
	zmesh_zwrt_set_work_dir(cmd);
	zmesh_zwrt_set_options(false, 60U, "br-lan");
	zmesh_zwrt_set_root_prefix(g_zt);
	g_root_commands = true;
	check_live();
	if (system("uci -q show wireless >/dev/null") == 0) {
		check_settings();
		check_acl();
		check_waiting();
		check_dual_5g();
	} else {
		printf("[SKIP] radio settings: no uci on this host\n");
	}
	g_root_commands = false;
	zmesh_zwrt_set_root_prefix("");
	(void)snprintf(cmd, sizeof(cmd), "rm -rf %s", g_zt);
	assert(system(cmd) == 0);
}

int main(void)
{
	char dir[64], p[128], env[4096];

	(void)snprintf(dir, sizeof(dir), "/tmp/zmesh-zwrt-stas.%d", (int)getpid());
	assert(mkdir(dir, 0700) == 0);
	(void)snprintf(p, sizeof(p), "%s/iw", dir);
	put(p, g_iw, 0700);
	(void)snprintf(env, sizeof(env), "%s:%s", dir, getenv("PATH") ? getenv("PATH") : "/bin");
	assert(setenv("PATH", env, 1) == 0 && setenv("ZT_IF", "phy1-ap0", 1) == 0);

	check_dump();
	printf("[PASS] iw station dump: clients, signal, rates\n");
	(void)unlink(p);

	(void)snprintf(p, sizeof(p), "%s/etc", dir);
	assert(mkdir(p, 0700) == 0);
	(void)snprintf(p, sizeof(p), "%s/etc/config", dir);
	assert(mkdir(p, 0700) == 0);
	probe(dir, "", "", "phy0-ap0", "phy1-ap0");
	probe(dir, "\toption radio '-1'\n", "\toption radio '-1'\n", "phy0-ap0", "phy1-ap0");
	probe(dir, "\toption radio '0'\n", "\toption radio '1'\n", "phy0.0-ap0", "phy0.1-ap0");
	printf("[PASS] AP netdev names: one wiphy per radio, one wiphy for all\n");
	probe_bssid(dir);
	printf("[PASS] BSSID of a radio: the address of its AP\n");
	(void)rmdir(p);
	(void)snprintf(p, sizeof(p), "%s/etc", dir);
	(void)rmdir(p);
	check_fakes(dir);
	(void)rmdir(dir);
	printf("test_zwrt_stas: all passed\n");
	return 0;
}
