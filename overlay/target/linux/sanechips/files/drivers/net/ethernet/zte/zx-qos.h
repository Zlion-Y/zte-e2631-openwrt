/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zx-qos.h - SCH/QMG 只读解码（纯逻辑）。
 *
 * 寄存器与位域来自原厂 8B8 固件 tm.ko 的 SchRegTable(.data+0x6b48) /
 * QmgRegTable(.data+0x6dbc)；语义见 re/ffe/tm-ko-acl-fastl3.md §17。
 * 这里只做解码，不产生任何写操作。
 */
#ifndef _ZX_QOS_H
#define _ZX_QOS_H

#include <stdint.h>

/* SCH */
#define ZX_SCH_REG_CTRL00	0x0d5000	/* [9:0] 队列 SP 使能 */
#define ZX_SCH_REG_CFG01	0x0d5001	/* 全局调度配置 */
#define ZX_SCH_REG_CFG02	0x0d5002	/* [7:0] 次级参数, bit8 DWRR */
#define ZX_SCH_REG_FILLTIME	0x0d5009	/* [5:0] */
#define ZX_SCH_REG_GLOBAL	0x0d500a	/* [17:0] */
#define ZX_SCH_REG_QUEUE	0x0d50d0	/* 41 个队列寄存器 */
#define ZX_SCH_QUEUES		41

/* QMG */
#define ZX_QMG_REG_THD		0x0d3000	/* [12:0] up, [25:13] dn */
#define ZX_QMG_REG_OPT1		0x0d3001	/* bit0 深度, bit1 外部 DDR */
#define ZX_QMG_REG_DDRMODE	0x0d3002	/* [1:0] */
#define ZX_QMG_REG_TRAP		0x0d3003	/* [10:0] */
#define ZX_QMG_REG_STAT0	0x0d3011
#define ZX_QMG_STATS		6

static inline uint32_t zx_sch_sp_mask(uint32_t ctrl00)
{
	return ctrl00 & 0x3ffu;
}

static inline int zx_sch_dwrr_enabled(uint32_t cfg02)
{
	return (cfg02 >> 8) & 1;
}

static inline uint32_t zx_sch_sec_param(uint32_t cfg02)
{
	return cfg02 & 0xffu;
}

static inline uint32_t zx_sch_fill_time(uint32_t v)
{
	return v & 0x3fu;
}

static inline uint32_t zx_sch_global(uint32_t v)
{
	return v & 0x3ffffu;
}

static inline uint32_t zx_qmg_up_thd(uint32_t v)
{
	return v & 0x1fffu;
}

static inline uint32_t zx_qmg_dn_thd(uint32_t v)
{
	return (v >> 13) & 0x1fffu;
}

static inline int zx_qmg_ext_ddr_only(uint32_t v)
{
	return (v >> 1) & 1;
}

static inline int zx_qmg_ddr_depth_bit(uint32_t v)
{
	return v & 1;
}

static inline uint32_t zx_qmg_trap_cfg(uint32_t v)
{
	return v & 0x7ffu;
}

/* 整形速率单位是 kbps（§18.1 已推导），这里只做展示换算 */
static inline uint64_t zx_qos_kbps_to_bps(uint32_t kbps)
{
	return (uint64_t)kbps * 1000ull;
}

#endif /* _ZX_QOS_H */
