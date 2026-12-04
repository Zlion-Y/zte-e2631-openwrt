// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side checks for the ADM pure logic in zx-adm.h.
 */
#include <stdint.h>
#include <stdio.h>

#include "zx-adm.h"

static int fails;

#define CHECK(cond, fmt, ...)						\
	do {								\
		if (!(cond)) {						\
			printf("FAIL %s:%d: " fmt "\n", __func__, __LINE__, \
			       ##__VA_ARGS__);				\
			fails++;					\
		}							\
	} while (0)

static void test_bucket_range(void)
{
	CHECK(zx_adm_bucket_ok(0), "bucket 0");
	CHECK(zx_adm_bucket_ok(ZX_ADM_BUCKETS - 1), "bucket 31");
	CHECK(!zx_adm_bucket_ok(-1), "bucket -1 accepted");
	CHECK(!zx_adm_bucket_ok(ZX_ADM_BUCKETS), "bucket 32 accepted");
}

static void test_bank_range(void)
{
	CHECK(zx_adm_bank_ok(0) && zx_adm_bank_ok(3), "banks 0..3");
	CHECK(!zx_adm_bank_ok(4), "bank 4 accepted");
	CHECK(!zx_adm_bank_ok(-1), "bank -1 accepted");
}

static void test_cmd_word(void)
{
	CHECK(zx_adm_cmd_word(0, 0, 31) == 31, "write cmd low");
	CHECK(zx_adm_cmd_word(1, 0, 0) == (1u << 27), "read op bit");
	CHECK(zx_adm_cmd_word(0, 3, 0) == (3u << 22), "bank field");
	CHECK(zx_adm_cmd_word(0, 0, 0) == 0, "zero cmd");
}

static void test_data_regs(void)
{
	CHECK(zx_adm_data_reg(0) == 0x0e5007, "data word 0");
	CHECK(zx_adm_data_reg(3) == 0x0e500a, "data word 3 = %x",
	      zx_adm_data_reg(3));
	/* 四个字必须连续且都在窗口内（stride=1） */
	CHECK(zx_adm_data_reg(ZX_ADM_WORDS - 1) - zx_adm_data_reg(0) ==
	      ZX_ADM_WORDS - 1, "data stride");
}

static void test_value_max(void)
{
	CHECK(ZX_ADM_VALUE_MAX == 0x0fffffffu, "28-bit value ceiling");
}

int main(void)
{
	test_bucket_range();
	test_bank_range();
	test_cmd_word();
	test_data_regs();
	test_value_max();

	if (fails) {
		printf("adm: %d failure(s)\n", fails);
		return 1;
	}
	printf("adm: ok\n");
	return 0;
}
