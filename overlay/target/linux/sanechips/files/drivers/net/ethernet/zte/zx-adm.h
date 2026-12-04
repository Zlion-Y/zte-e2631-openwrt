/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zx-adm.h - ADM（令牌桶/准入）的纯逻辑常量与编码。
 *
 * 来自原厂 8B8 固件 tm.ko 的静态反汇编：
 *   AdmRegTable(.data+0x3c90): 命令 0x0E5005 / 状态 0x0E5006 /
 *   数据 0x0E5007..0x0E500A（4 个字），桶索引 0..31，值 28 bit。
 *   adm_set_indirect_rw_cmd: cmd = op<<27 | bank<<22 | off（bank 0..3）。
 * 证据索引见 re/ffe/tm-ko-acl-fastl3.md §16。
 */
#ifndef _ZX_ADM_H
#define _ZX_ADM_H

#include <stdint.h>

#define ZX_ADM_REG_CMD		0x0e5005
#define ZX_ADM_REG_STAT		0x0e5006
#define ZX_ADM_REG_DATA		0x0e5007

#define ZX_ADM_BUCKETS		32	/* idx 0..31 */
#define ZX_ADM_BANKS		4	/* bank 0..3 */
#define ZX_ADM_WORDS		4	/* 0x0E5007..0x0E500A */
#define ZX_ADM_VALUE_MAX	0x0fffffffu	/* 28 bit */

#define ZX_ADM_CMD_OP_SHIFT	27
#define ZX_ADM_CMD_BANK_SHIFT	22
#define ZX_ADM_CMD_OP_WRITE	0u
#define ZX_ADM_CMD_OP_READ	1u

static inline int zx_adm_bucket_ok(int idx)
{
	return idx >= 0 && idx < ZX_ADM_BUCKETS;
}

static inline int zx_adm_bank_ok(int bank)
{
	return bank >= 0 && bank < ZX_ADM_BANKS;
}

/* 与 tm.ko adm_set_indirect_rw_cmd 一致的命令字编码 */
static inline uint32_t zx_adm_cmd_word(uint32_t op, int bank, int off)
{
	return (op << ZX_ADM_CMD_OP_SHIFT) |
	       ((uint32_t)bank << ZX_ADM_CMD_BANK_SHIFT) |
	       (uint32_t)off;
}

/* 数据口地址：0x0E5007 + 字索引（描述符表 stride=1，即每个字 +1 地址） */
static inline uint32_t zx_adm_data_reg(int word)
{
	return ZX_ADM_REG_DATA + (uint32_t)word;
}

#endif /* _ZX_ADM_H */
