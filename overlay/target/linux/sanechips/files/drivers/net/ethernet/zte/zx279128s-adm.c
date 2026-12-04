// SPDX-License-Identifier: GPL-2.0-only
/*
 * zx279128s-adm - ADM（令牌桶/准入）诊断模块，默认关闭。
 *
 * 原厂 tm.ko 用 32 个令牌桶做端口限速（C 桶 / E 桶 / 填充时间），
 * 经 0x0E5005 命令字 + 0x0E5006 状态位 + 0x0E5007..0x0E500A 数据口访问，
 * 静态还原见 re/ffe/tm-ko-acl-fastl3.md §16。
 *
 * 与 ACL 表不同的是，ADM 的读路径是存在的（厂商有 adm_get_bucket_c/e/
 * fill_time）：命令字 op=1 之后可以直接读数据口。本模块因此提供 read，
 * 让“写进去的是什么”第一次可以被验证——但仍不自动挂任何限速，
 * 也不改调度器（SCH/QMG），只做单桶读写。
 *
 * 用法：
 *   insmod zx279128s-adm.ko enable=1 base_addr=0x92000000
 *   echo status > /proc/zx-adm
 *   echo write 3 0 0x1234 0x5678 0x9abc 0xdef0 > /proc/zx-adm
 *   echo read 3 0 > /proc/zx-adm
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

#include "zx-adm.h"

static bool enable;
module_param(enable, bool, 0444);
MODULE_PARM_DESC(enable, "真正允许写硬件（默认 0）");

static unsigned long base_addr;
module_param(base_addr, ulong, 0444);
MODULE_PARM_DESC(base_addr, "tm 块物理基址，例如 0x92000000");

static unsigned long base_size = 0x400000;
module_param(base_size, ulong, 0444);
MODULE_PARM_DESC(base_size, "映射长度（默认 4 MiB）");

static int poll_max = 19;
module_param(poll_max, int, 0444);
MODULE_PARM_DESC(poll_max, "轮询状态位的最大次数（厂商 19）");

static void __iomem *tm_base;
static DEFINE_MUTEX(adm_lock);
static struct proc_dir_entry *adm_proc;

static const char *adm_help =
	"status                             读 0x0E5006\n"
	"cmd <op> <bank> <idx>              直接写命令字 0x0E5005\n"
	"write <idx> <bank> <w0> <w1> <w2> <w3>  写一个桶（需 enable=1）\n"
	"read <idx> <bank>                  读回四字（op=1，需 enable=1）\n";

static int adm_wait_idle(void)
{
	int i;

	for (i = 0; i < poll_max; i++) {
		if (!(readl(tm_base + ZX_ADM_REG_STAT) & 1))
			return 0;
		cpu_relax();
	}
	return -ETIMEDOUT;
}

static int adm_write_bucket(int idx, int bank, const u32 w[ZX_ADM_WORDS])
{
	int i, ret;

	if (!zx_adm_bucket_ok(idx) || !zx_adm_bank_ok(bank))
		return -EINVAL;

	ret = adm_wait_idle();
	if (ret)
		return ret;

	writel(zx_adm_cmd_word(ZX_ADM_CMD_OP_WRITE, bank, idx),
	       tm_base + ZX_ADM_REG_CMD);
	for (i = 0; i < ZX_ADM_WORDS; i++)
		writel(w[i], tm_base + zx_adm_data_reg(i));

	return adm_wait_idle();
}

static int adm_read_bucket(int idx, int bank, u32 w[ZX_ADM_WORDS])
{
	int i, ret;

	if (!zx_adm_bucket_ok(idx) || !zx_adm_bank_ok(bank))
		return -EINVAL;

	ret = adm_wait_idle();
	if (ret)
		return ret;

	writel(zx_adm_cmd_word(ZX_ADM_CMD_OP_READ, bank, idx),
	       tm_base + ZX_ADM_REG_CMD);
	ret = adm_wait_idle();
	if (ret)
		return ret;

	for (i = 0; i < ZX_ADM_WORDS; i++)
		w[i] = readl(tm_base + zx_adm_data_reg(i));
	return 0;
}

static ssize_t adm_proc_write(struct file *f, const char __user *ubuf,
			      size_t len, loff_t *ppos)
{
	char *buf, *cmd, *arg;
	ssize_t ret = len;
	u32 w[ZX_ADM_WORDS];
	int idx, bank;

	if (len == 0 || len > 512)
		return -EINVAL;

	buf = memdup_user_nul(ubuf, len);
	if (IS_ERR(buf))
		return PTR_ERR(buf);

	cmd = strim(buf);
	arg = strchr(cmd, ' ');
	if (arg)
		*arg++ = '\0';

	mutex_lock(&adm_lock);

	if (!strcmp(cmd, "help")) {
		pr_info("\n%s", adm_help);
		goto out;
	}
	if (!strcmp(cmd, "status")) {
		if (!tm_base) {
			ret = -ENODEV;
			goto out;
		}
		pr_info("stat(0x0E5006) = 0x%08x\n",
			readl(tm_base + ZX_ADM_REG_STAT));
		goto out;
	}
	if (!strcmp(cmd, "cmd")) {
		int op, off;

		if (!arg || sscanf(arg, "%d %d %d", &op, &bank, &off) != 3 ||
		    !zx_adm_bank_ok(bank) || !zx_adm_bucket_ok(off)) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝写硬件\n");
			ret = -EPERM;
			goto out;
		}
		writel(zx_adm_cmd_word(op, bank, off), tm_base + ZX_ADM_REG_CMD);
		pr_info("cmd 0x%08x\n", zx_adm_cmd_word(op, bank, off));
		goto out;
	}
	if (!strcmp(cmd, "write")) {
		if (!arg || sscanf(arg, "%i %i %i %i %i %i", &idx, &bank, &w[0],
				   &w[1], &w[2], &w[3]) != 6 ||
		    !zx_adm_bucket_ok(idx) || !zx_adm_bank_ok(bank)) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝写硬件\n");
			ret = -EPERM;
			goto out;
		}
		ret = adm_write_bucket(idx, bank, w);
		pr_info("write bucket %d bank %d -> %d\n", idx, bank, ret);
		goto out;
	}
	if (!strcmp(cmd, "read")) {
		if (!arg || sscanf(arg, "%i %i", &idx, &bank) != 2 ||
		    !zx_adm_bucket_ok(idx) || !zx_adm_bank_ok(bank)) {
			ret = -EINVAL;
			goto out;
		}
		if (!enable || !tm_base) {
			pr_info("enable=0 或未映射，拒绝读硬件\n");
			ret = -EPERM;
			goto out;
		}
		ret = adm_read_bucket(idx, bank, w);
		if (!ret)
			pr_info("bucket %d bank %d: %08x %08x %08x %08x\n",
				idx, bank, w[0], w[1], w[2], w[3]);
		goto out;
	}

	pr_info("未知命令 '%s'，echo help 查看用法\n", cmd);
	ret = -EINVAL;

out:
	mutex_unlock(&adm_lock);
	kfree(buf);
	return ret;
}

static const struct proc_ops adm_proc_ops = {
	.proc_write = adm_proc_write,
};

static int __init adm_init(void)
{
	if (!enable)
		pr_warn("默认不写硬件；确认桶参数后以 enable=1 重新加载\n");

	if (base_addr) {
		tm_base = ioremap(base_addr, base_size);
		if (!tm_base)
			return -ENOMEM;
		pr_info("mapped 0x%lx +0x%lx\n", base_addr, base_size);
	} else {
		pr_warn("未给 base_addr，无法访问寄存器\n");
	}

	adm_proc = proc_create("zx-adm", 0600, NULL, &adm_proc_ops);
	if (!adm_proc) {
		if (tm_base)
			iounmap(tm_base);
		return -ENOMEM;
	}
	return 0;
}

static void __exit adm_exit(void)
{
	proc_remove(adm_proc);
	if (tm_base)
		iounmap(tm_base);
}

module_init(adm_init);
module_exit(adm_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ZX279128S ADM token-bucket diagnostic writer (default off)");
