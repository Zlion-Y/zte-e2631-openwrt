/* SPDX-License-Identifier: GPL-2.0-only */
/* What zmesh-agent reads from an M2, without its headers: the names collide with ours */
#ifndef WSC_M2_AGENT_H
#define WSC_M2_AGENT_H

#include <stddef.h>
#include <stdint.h>

struct agent_m2 {
	char    ssid[33];
	char    key[65];
	uint8_t rf_bands;

	int     bh_present;
	uint8_t bh_mode;
	uint8_t bh_channel;
	char    bh_id[33];
	char    bh_key[64];

	int      rcfg_present;
	uint8_t  policy;
	uint16_t mdid;
	uint8_t  radios;
	struct {
		uint8_t  band, subband, set, channel, gen;
		uint16_t width;
		int8_t   txpower;
		uint8_t  level, disabled;
	} r[4];

	int     acl_present;
	uint8_t acl_policy;
	uint8_t acl_count;
	uint8_t acl[32][6];
};

/* A new M1 of the agent; all M2s after it answer this one. 0 when it worked */
int agent_m1(const uint8_t mac[6], uint8_t *buf, size_t cap, size_t *len);
/* M2 number @nth of the CMDU through the agent's own parser. 0 when it worked */
int agent_parse_m2(const uint8_t *cmdu, size_t len, unsigned int nth, struct agent_m2 *out);

#endif
