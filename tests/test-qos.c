// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host-side checks for the SCH/QMG decode helpers in zx-qos.h.
 */
#include <stdint.h>
#include <stdio.h>

#include "zx-qos.h"

static int fails;

#define CHECK(cond, fmt, ...)						\
	do {								\
		if (!(cond)) {						\
			printf("FAIL %s:%d: " fmt "\n", __func__, __LINE__, \
			       ##__VA_ARGS__);				\
			fails++;					\
		}							\
	} while (0)

static void test_sch_decode(void)
{
	CHECK(zx_sch_sp_mask(0x3ff) == 0x3ff, "sp mask full");
	CHECK(zx_sch_sp_mask(0x400) == 0, "sp mask bit10 leaked");
	CHECK(zx_sch_dwrr_enabled(0x100) == 1, "dwrr bit8");
	CHECK(zx_sch_dwrr_enabled(0x0ff) == 0, "dwrr low byte");
	CHECK(zx_sch_sec_param(0x1ab) == 0xab, "sec param");
	CHECK(zx_sch_fill_time(0x7f) == 0x3f, "fill time 6 bit");
	CHECK(zx_sch_global(0x3ffff) == 0x3ffff, "global 18 bit");
	CHECK(zx_sch_global(0x40000) == 0, "global bit18 leaked");
}

static void test_qmg_decode(void)
{
	CHECK(zx_qmg_up_thd(0x1fff) == 0x1fff, "up thd");
	CHECK(zx_qmg_up_thd(0x3ffe000) == 0, "up thd high bits leaked");
	CHECK(zx_qmg_dn_thd(0x3ffe000) == 0x1fff, "dn thd");
	CHECK(zx_qmg_ext_ddr_only(0x2) == 1, "ext ddr bit1");
	CHECK(zx_qmg_ddr_depth_bit(0x1) == 1, "depth bit0");
	CHECK(zx_qmg_trap_cfg(0x7ff) == 0x7ff, "trap 11 bit");
	CHECK(zx_qmg_trap_cfg(0x800) == 0, "trap bit11 leaked");
}

static void test_rate_unit(void)
{
	/* §18.1：整形速率单位是 kbps */
	CHECK(zx_qos_kbps_to_bps(1600000) == 1600000000ull, "1.6G");
	CHECK(zx_qos_kbps_to_bps(2048000) == 2048000000ull, "2.048G");
}

static void test_reg_layout(void)
{
	/* 队列寄存器 41 个，必须落在 0x0D50D0..0x0D50F8 */
	CHECK(ZX_SCH_REG_QUEUE + ZX_SCH_QUEUES - 1 == 0x0d50f8,
	      "queue window end 0x%x", ZX_SCH_REG_QUEUE + ZX_SCH_QUEUES - 1);
}

static void test_red_decode(void)
{
	CHECK(zx_red_cfg_bits(0x1f) == 0x1f, "red cfg bits");
	CHECK(zx_red_cfg_bits(0x20) == 0, "red cfg bit5 leaked");
	CHECK(zx_red_thd_lo(0xffff) == 0xffff, "red thd lo");
	CHECK(zx_red_thd_hi(0x7fff0000) == 0x7fff, "red thd hi");
	CHECK(zx_red_thd_hi(0x80000000) == 0, "red thd bit31 leaked");
	CHECK(zx_red_prob(0x1fff) == 0x1fff, "red prob");
	CHECK(zx_red_prob(0x2000) == 0, "red prob bit13 leaked");
}

static void test_mc_window(void)
{
	/* 组播表 49 槽、stride 1，必须落在 4 MiB 映射内 */
	CHECK(ZX_MC_SLOTS == 49, "mc slots");
	CHECK(ZX_MC_REG_W0 + ZX_MC_SLOTS < 0x400000, "mc w0 window");
	CHECK(ZX_MC_REG_FLAG + ZX_MC_SLOTS < 0x400000, "mc flag window");
	CHECK(ZX_MC_REG_EXT + 9 < 0x400000, "mc ext window");
}

int main(void)
{
	test_sch_decode();
	test_qmg_decode();
	test_rate_unit();
	test_reg_layout();
	test_red_decode();
	test_mc_window();

	if (fails) {
		printf("qos: %d failure(s)\n", fails);
		return 1;
	}
	printf("qos: ok\n");
	return 0;
}
