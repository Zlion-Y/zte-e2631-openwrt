// SPDX-License-Identifier: GPL-2.0-only
/*
 * zx279128s-aclfast - ACL fast-L3 表的诊断/写入模块（默认关闭）。
 *
 * 背景：原厂 IPv6 单播卸载走的是 tm.ko 的 ACL fast-L3 session 表
 * （CRC32 选桶 + 520 x 60 B 表项），静态还原见
 * re/ffe/tm-ko-acl-fastl3.md。这里只提供“把这套表项写进去 / 读状态”的
 * 最小能力，供将来有串口或可刷机条件时做真机校验。
 *
 * 为什么默认关闭、且不接 flowtable：
 *   - 表项字段还没做真机读回校验，猜错只会静默丢包；
 *   - 0x0E3006 只有 1 bit 状态，没有可靠读回路径。
 * 所以本模块不自动挂任何流，只在显式 insmod 且 enable=1 后，
 * 由人工通过 /proc/zx-aclfast 下发一条已经人工确认过的 60 B 表项。
 *
 * 用法：
 *   insmod zx279128s-aclfast.ko enable=1 base=0x92000000 size=0x400000
 *   echo help > /proc/zx-aclfast
 *   echo status > /proc/zx-aclfast
 *   echo write 256 <120 个 hex 字符> > /proc/zx-aclfast
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/delay.h>
#include <linux/io.h>
#include <linux/mutex.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#include "zx-aclfast.h"

static bool enable;
module_param(enable, bool, 0444);
MODULE_PARM_DESC(enable, "真正允许写硬件（默认 0，只读/演练）");

static unsigned long base_addr;
module_param(base_addr, ulong, 0444);
MODULE_PARM_DESC(base_addr, "tm 块物理基址，例如 0x92000000");

static unsigned long base_size = 0x400000;
module_param(base_size, ulong, 0444);
MODULE_PARM_DESC(base_size, "映射长度（默认 4 MiB）");

static int poll_max = 19;
module_param(poll_max, int, 0444);
MODULE_PARM_DESC(poll_max, "写命令字前轮询状态位的最大次数（厂商 19）");

static void __iomem *tm_base;
static DEFINE_MUTEX(acl_lock);
static struct proc_dir_entry *acl_proc;

static const char *acl_help =
	"status                 读 0x0E3006 状态位\n"
	"bank <idx>             打印 0..519 的 bank/偏移\n"
	"crc <80 hex>           对 40 B 键算 crc 与桶号\n"
	"cmd <op> <bank> <off>  直接写命令字 0x0E3005（调试用）\n"
	"write <idx> <120 hex>  把 60 B 表项写入 idx（需 enable=1）\n"
	"hdr <bits> <nib> <ttl> 写三个直写寄存器 0xaa0/0xaa4/0xaa8\n";

static int acl_wait_idle(void __iomem *base)
{
	int i;

	for (i = 0; i < poll_max; i++) {
		if (!(readl(base + ZX_ACL_REG_STAT) & 1))
			return 0;
		cpu_relax();
	}
	return -ETIMEDOUT;
}

/* 按厂商序列写一条 60 B 表项（§3.3） */
static int acl_write_entry(int idx, const u8 *e)
{
	int bank, off, i, ret;
	u32 w[ZX_ACL_ENTRY_LEN / 4];

	bank = zx_acl_bank_of(idx, &off);
	if (bank < 0)
		return -EINVAL;

	memcpy(w, e, sizeof(w));

	ret = acl_wait_idle(tm_base);
	if (ret)
		return ret;

	writel(zx_acl_cmd_word(ZX_ACL_CMD_OP_WRITE, bank, off),
	       tm_base + ZX_ACL_REG_CMD);
	/* 数据口 stride=1（描述符表 maxidx=17/stride=1），每个字 +1 地址 */
	for (i = ARRAY_SIZE(w) - 1; i >= 0; i--)
		writel(w[i], tm_base + ZX_ACL_REG_DATA + i);

	return acl_wait_idle(tm_base);
}

static ssize_t acl_proc_write(struct file *f, const char __user *ubuf,
			      size_t len, loff_t *ppos)
{
	char *buf, *cmd, *arg;
	ssize_t ret = len;
	u8 entry[ZX_ACL_ENTRY_LEN];
	u8 key[ZX_ACL_KEY_LEN];
	int idx, bank, off;

	if (len == 0 || len > 512)
		return -EINVAL;

	buf = memdup_user_nul(ubuf, len);
	if (IS_ERR(buf))
		return PTR_ERR(buf);

	cmd = strim(buf);
	arg = strchr(cmd, ' ');
	if (arg)
		*arg++ = '\0';

	mutex_lock(&acl_lock);

	if (!strcmp(cmd, "help")) {
		pr_info("\n%s", acl_help);
		goto out;
	}
	if (!strcmp(cmd, "status")) {
		if (!tm_base) {
			ret = -ENODEV;
			goto out;
		}
		pr_info("stat(0x0E3006) = 0x%08x\n",
			readl(tm_base + ZX_ACL_REG_STAT));
		goto out;
	}
	if (!strcmp(cmd, "bank")) {
		if (!arg || kstrtoint(arg, 0, &idx)) {
			ret = -EINVAL;
			goto out;
		}
		bank = zx_acl_bank_of(idx, &off);
		if (bank < 0) {
			pr_info("idx %d 越界（0..%d）\n", idx, ZX_ACL_SLOTS - 1);
		} else {
			pr_info("idx %d -> bank %d off %d\n", idx, bank, off);
		}
		goto out;
	}
	if (!strcmp(cmd, "crc")) {
		if (!arg || strlen(arg) < ZX_ACL_KEY_LEN * 2 ||
		    zx_acl_parse_hex(arg, key, ZX_ACL_KEY_LEN)) {
			ret = -EINVAL;
			goto out;
		}
		pr_info("crc = 0x%08x bucket = %u\n", zx_acl_crc32(key, sizeof(key)),
			zx_acl_bucket(key, sizeof(key)));
		goto out;
	}
	if (!strcmp(cmd, "cmd")) {
		int op, cbank, coff;

		if (!arg || sscanf(arg, "%d %d %d", &op, &cbank, &coff) != 3) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝写硬件\n");
			ret = -EPERM;
			goto out;
		}
		writel(zx_acl_cmd_word(op, cbank, coff), tm_base + ZX_ACL_REG_CMD);
		pr_info("cmd word 写入 0x%08x\n",
			zx_acl_cmd_word(op, cbank, coff));
		goto out;
	}
	if (!strcmp(cmd, "write")) {
		char *hex;

		if (!arg) {
			ret = -EINVAL;
			goto out;
		}
		hex = strchr(arg, ' ');
		if (!hex) {
			ret = -EINVAL;
			goto out;
		}
		*hex++ = '\0';
		if (kstrtoint(arg, 0, &idx) || strlen(strim(hex)) < ZX_ACL_ENTRY_LEN * 2 ||
		    zx_acl_parse_hex(strim(hex), entry, ZX_ACL_ENTRY_LEN)) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝写硬件\n");
			ret = -EPERM;
			goto out;
		}
		ret = acl_write_entry(idx, entry);
		pr_info("write idx %d -> %d\n", idx, ret);
		goto out;
	}
	if (!strcmp(cmd, "hdr")) {
		u32 bits, nib, ttl;

		if (!arg || sscanf(arg, "%i %i %i", &bits, &nib, &ttl) != 3) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝写硬件\n");
			ret = -EPERM;
			goto out;
		}
		writel(bits, tm_base + ZX_ACL_REG_HDR_BITS);
		writel(nib, tm_base + ZX_ACL_REG_HDR_NIB);
		writel(ttl, tm_base + ZX_ACL_REG_HDR_TTL);
		pr_info("hdr 写入完成\n");
		goto out;
	}

	pr_info("未知命令 '%s'，echo help 查看用法\n", cmd);
	ret = -EINVAL;

out:
	mutex_unlock(&acl_lock);
	kfree(buf);
	return ret;
}

static const struct proc_ops acl_proc_ops = {
	.proc_write = acl_proc_write,
};

static int __init aclfast_init(void)
{
	if (!enable)
		pr_warn("默认不写硬件；确认表项内容后以 enable=1 重新加载\n");

	if (base_addr) {
		tm_base = ioremap(base_addr, base_size);
		if (!tm_base)
			return -ENOMEM;
		pr_info("mapped 0x%lx +0x%lx\n", base_addr, base_size);
	} else {
		pr_warn("未给 base_addr，只能做 crc/bank 计算\n");
	}

	acl_proc = proc_create("zx-aclfast", 0600, NULL, &acl_proc_ops);
	if (!acl_proc) {
		if (tm_base)
			iounmap(tm_base);
		return -ENOMEM;
	}
	return 0;
}

static void __exit aclfast_exit(void)
{
	proc_remove(acl_proc);
	if (tm_base)
		iounmap(tm_base);
}

module_init(aclfast_init);
module_exit(aclfast_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ZX279128S ACL fast-L3 diagnostic writer (default off)");
