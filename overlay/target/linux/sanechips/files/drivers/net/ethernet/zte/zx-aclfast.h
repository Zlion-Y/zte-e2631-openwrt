/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * zx-aclfast.h - 纯逻辑部分：ACL fast-L3 表的哈希、桶映射与命令字。
 *
 * 这些常量来自原厂 8B8 固件的静态反汇编（tm.ko / switch.ko），
 * 与硬件寄存器无关，因此可以在主机上编译并用 unit test 校验
 * （tests/test-aclfast.c）。内核侧 zx279128s-aclfast.c 只负责 MMIO。
 *
 * 证据索引见 re/ffe/tm-ko-acl-fastl3.md 的 §2/§3。
 */
#ifndef _ZX_ACLFAST_H
#define _ZX_ACLFAST_H

#include <stdint.h>
#include <string.h>

#define ZX_ACL_SLOTS		520	/* 硬件表项总数 */
#define ZX_ACL_ENTRY_LEN	60	/* 每条表项字节数 */
#define ZX_ACL_BUCKETS		512	/* crc & 0x1ff */
#define ZX_ACL_KEY_LEN		40	/* 参与哈希的键长 */

#define ZX_ACL_POLY		0x04c11db7u	/* 非反射 CRC-32 */

/* 间接寄存器（tm 块内偏移） */
#define ZX_ACL_REG_CMD		0x0e3005
#define ZX_ACL_REG_STAT		0x0e3006
#define ZX_ACL_REG_DATA		0x0e3007

/* 直写寄存器（tm 块内偏移） */
#define ZX_ACL_REG_HDR_BITS	0x0aa0
#define ZX_ACL_REG_HDR_NIB	0x0aa4
#define ZX_ACL_REG_HDR_TTL	0x0aa8

#define ZX_ACL_CMD_OP_SHIFT	27
#define ZX_ACL_CMD_BANK_SHIFT	22
#define ZX_ACL_CMD_OP_WRITE	0u

/* 非反射 CRC-32（初值 0，逐位实现；表驱动版本见 tm.ko .data+0xa7c） */
static inline uint32_t zx_acl_crc32_byte(uint32_t crc, uint8_t b)
{
	int i;

	crc ^= (uint32_t)b << 24;
	for (i = 0; i < 8; i++)
		crc = (crc & 0x80000000u) ? (crc << 1) ^ ZX_ACL_POLY
					  : (crc << 1);
	return crc;
}

static inline uint32_t zx_acl_crc32(const uint8_t *key, int len)
{
	uint32_t crc = 0;
	int i;

	for (i = 0; i < len; i++)
		crc = zx_acl_crc32_byte(crc, key[i]);
	return crc;
}

static inline uint32_t zx_acl_bucket(const uint8_t *key, int len)
{
	return zx_acl_crc32(key, len) & (ZX_ACL_BUCKETS - 1);
}

/* 逻辑索引 -> (bank, bank 内偏移)。范围 0..519。 */
static inline int zx_acl_bank_of(int idx, int *off)
{
	if (idx < 0 || idx >= ZX_ACL_SLOTS)
		return -1;
	if (idx < 256) {
		*off = idx;
		return 2;
	}
	if (idx < 384) {
		*off = idx - 256;
		return 3;
	}
	if (idx < 448) {
		*off = idx - 384;
		return 4;
	}
	if (idx < 512) {
		*off = idx - 448;
		return 5;
	}
	*off = idx - 512;
	return 6;
}

/* 命令字：op<<27 | bank<<22 | bank 内偏移 */
static inline uint32_t zx_acl_cmd_word(uint32_t op, int bank, int off)
{
	return (op << ZX_ACL_CMD_OP_SHIFT) |
	       ((uint32_t)bank << ZX_ACL_CMD_BANK_SHIFT) |
	       (uint32_t)off;
}

/* 单个 hex 字符 -> 0..15，非法返回 -1 */
static inline int zx_acl_hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

/* 解析连续 hex 串到 out（n 字节）。全串合法才写，失败不留半截。 */
static inline int zx_acl_parse_hex(const char *s, uint8_t *out, int n)
{
	int i;

	for (i = 0; i < n * 2; i++)
		if (zx_acl_hexval(s[i]) < 0)
			return -1;

	for (i = 0; i < n; i++)
		out[i] = (uint8_t)((zx_acl_hexval(s[i * 2]) << 4) |
				   zx_acl_hexval(s[i * 2 + 1]));
	return 0;
}

#endif /* _ZX_ACLFAST_H */
