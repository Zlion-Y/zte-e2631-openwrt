// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side checks for the ACL fast-L3 pure logic in zx-aclfast.h.
 *
 * These run on the build host (gcc -Werror), so the constants that came out of
 * the vendor disassembly are pinned by a test that does not need the board.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "zx-aclfast.h"

static int fails;

#define CHECK(cond, fmt, ...)						\
	do {								\
		if (!(cond)) {						\
			printf("FAIL %s:%d: " fmt "\n", __func__, __LINE__, \
			       ##__VA_ARGS__);				\
			fails++;					\
		}							\
	} while (0)

/* 厂商 .data+0xa7c 的表头：0, 0x04c11db7, 0x09823b6e */
static void test_crc_table_head(void)
{
	CHECK(zx_acl_crc32_byte(0, 0x00) == 0x00000000, "tbl[0]");
	CHECK(zx_acl_crc32_byte(0, 0x01) == 0x04c11db7, "tbl[1] = %08x",
	      zx_acl_crc32_byte(0, 0x01));
	CHECK(zx_acl_crc32_byte(0, 0x02) == 0x09823b6e, "tbl[2] = %08x",
	      zx_acl_crc32_byte(0, 0x02));
}

/* 40 字节键 -> 桶号必落在 0..511 */
static void test_bucket_range(void)
{
	unsigned int i;
	uint8_t key[ZX_ACL_KEY_LEN];

	memset(key, 0, sizeof(key));
	for (i = 0; i < 4096; i++) {
		uint32_t b;

		key[0] = (uint8_t)i;
		key[39] = (uint8_t)(i >> 3);
		b = zx_acl_bucket(key, sizeof(key));
		CHECK(b < ZX_ACL_BUCKETS, "bucket %u", b);
	}
}

/* 单 bit 变化必然改变 CRC（多项式非零） */
static void test_crc_sensitive(void)
{
	uint8_t a[ZX_ACL_KEY_LEN], b[ZX_ACL_KEY_LEN];

	memset(a, 0, sizeof(a));
	memset(b, 0, sizeof(b));
	b[16] = 1;
	CHECK(zx_acl_crc32(a, sizeof(a)) != zx_acl_crc32(b, sizeof(b)),
	      "one-bit change did not change crc");
}

static void test_bank_map(void)
{
	static const struct { int idx, bank, off; } v[] = {
		{ 0, 2, 0 }, { 255, 2, 255 },
		{ 256, 3, 0 }, { 383, 3, 127 },
		{ 384, 4, 0 }, { 447, 4, 63 },
		{ 448, 5, 0 }, { 511, 5, 63 },
		{ 512, 6, 0 }, { 519, 6, 7 },
	};
	unsigned int i;
	int off;

	for (i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		int bank = zx_acl_bank_of(v[i].idx, &off);

		CHECK(bank == v[i].bank && off == v[i].off,
		      "idx %d -> bank %d off %d (want %d/%d)", v[i].idx,
		      bank, off, v[i].bank, v[i].off);
	}
	CHECK(zx_acl_bank_of(-1, &off) == -1, "idx -1 accepted");
	CHECK(zx_acl_bank_of(ZX_ACL_SLOTS, &off) == -1, "idx 520 accepted");

	/* 每个 bank 的容量加起来必须正好是 520 */
	CHECK(256 + 128 + 64 + 64 + 8 == ZX_ACL_SLOTS, "bank coverage");
}

static void test_cmd_word(void)
{
	CHECK(zx_acl_cmd_word(0, 2, 0x1f) == ((2u << 22) | 0x1f), "cmd(0,2,0x1f)");
	CHECK(zx_acl_cmd_word(0, 6, 7) == ((6u << 22) | 7), "cmd(0,6,7)");
	/* op=1 的方向未定，这里只固定编码位置 */
	CHECK((zx_acl_cmd_word(1, 0, 0) >> 27) == 1, "op bit position");
}

static void test_hex_parse(void)
{
	uint8_t out[4];
	int i;

	CHECK(zx_acl_parse_hex("00ff10aB", out, 4) == 0, "parse failed");
	CHECK(out[0] == 0x00 && out[1] == 0xff && out[2] == 0x10 &&
	      out[3] == 0xab, "parse value");
	for (i = 0; i < 4; i++)
		out[i] = 0xcc;
	CHECK(zx_acl_parse_hex("00zz", out, 2) != 0, "bad hex accepted");
	CHECK(out[0] == 0xcc, "partial write on failure");
}

int main(void)
{
	test_crc_table_head();
	test_bucket_range();
	test_crc_sensitive();
	test_bank_map();
	test_cmd_word();
	test_hex_parse();

	if (fails) {
		printf("aclfast: %d failure(s)\n", fails);
		return 1;
	}
	printf("aclfast: ok\n");
	return 0;
}
