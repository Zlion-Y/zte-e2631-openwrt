// SPDX-License-Identifier: GPL-2.0-only
/*
 * zx279128s-qosdump - SCH/QMG 只读导出（默认不加载）。
 *
 * 用途：在没有串口/不刷机的条件下，先把厂商固件里 SCH/QMG 的**默认值**
 * 读出来当基线（re/ffe/tm-ko-acl-fastl3.md §17/§18 的寄存器地图）。
 * 本模块只读，不包含任何 writel，因此不会改变调度行为。
 *
 * 用法：
 *   insmod zx279128s-qosdump.ko base_addr=0x92000000
 *   cat /proc/zx-qosdump
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/io.h>
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>

#include "zx-qos.h"

static unsigned long base_addr;
module_param(base_addr, ulong, 0444);
MODULE_PARM_DESC(base_addr, "tm 块物理基址，例如 0x92000000");

static unsigned long base_size = 0x400000;
module_param(base_size, ulong, 0444);
MODULE_PARM_DESC(base_size, "映射长度（默认 4 MiB）");

static void __iomem *tm_base;
static struct proc_dir_entry *qos_proc;

static int qos_show(struct seq_file *s, void *v)
{
	u32 ctrl, cfg1, cfg2, ftime, glob;
	int i;

	if (!tm_base) {
		seq_puts(s, "未映射：用 base_addr=0x... 重新加载\n");
		return 0;
	}

	ctrl = readl(tm_base + ZX_SCH_REG_CTRL00);
	cfg1 = readl(tm_base + ZX_SCH_REG_CFG01);
	cfg2 = readl(tm_base + ZX_SCH_REG_CFG02);
	ftime = readl(tm_base + ZX_SCH_REG_FILLTIME);
	glob = readl(tm_base + ZX_SCH_REG_GLOBAL);

	seq_printf(s, "SCH\n");
	seq_printf(s, "  ctrl(0x%05x) = 0x%08x  sp_mask=0x%03x\n",
		   ZX_SCH_REG_CTRL00, ctrl, zx_sch_sp_mask(ctrl));
	seq_printf(s, "  cfg1(0x%05x) = 0x%08x\n", ZX_SCH_REG_CFG01, cfg1);
	seq_printf(s, "  cfg2(0x%05x) = 0x%08x  dwrr=%d sec=0x%02x\n",
		   ZX_SCH_REG_CFG02, cfg2, zx_sch_dwrr_enabled(cfg2),
		   zx_sch_sec_param(cfg2));
	seq_printf(s, "  fill(0x%05x) = 0x%08x  value=%u\n",
		   ZX_SCH_REG_FILLTIME, ftime, zx_sch_fill_time(ftime));
	seq_printf(s, "  glob(0x%05x) = 0x%08x  value=%u\n",
		   ZX_SCH_REG_GLOBAL, glob, zx_sch_global(glob));

	seq_printf(s, "  queues @0x%05x:\n", ZX_SCH_REG_QUEUE);
	for (i = 0; i < ZX_SCH_QUEUES; i++)
		seq_printf(s, "    q%02d = 0x%08x\n", i,
			   readl(tm_base + ZX_SCH_REG_QUEUE + i));

	seq_printf(s, "QMG\n");
	ctrl = readl(tm_base + ZX_QMG_REG_THD);
	seq_printf(s, "  thd(0x%05x) = 0x%08x  up=%u dn=%u\n",
		   ZX_QMG_REG_THD, ctrl, zx_qmg_up_thd(ctrl),
		   zx_qmg_dn_thd(ctrl));
	cfg1 = readl(tm_base + ZX_QMG_REG_OPT1);
	seq_printf(s, "  opt1(0x%05x) = 0x%08x  depth_bit=%d ext_ddr_only=%d\n",
		   ZX_QMG_REG_OPT1, cfg1, zx_qmg_ddr_depth_bit(cfg1),
		   zx_qmg_ext_ddr_only(cfg1));
	cfg2 = readl(tm_base + ZX_QMG_REG_DDRMODE);
	seq_printf(s, "  ddrmode(0x%05x) = 0x%08x  mode=%u\n",
		   ZX_QMG_REG_DDRMODE, cfg2, cfg2 & 3);
	cfg1 = readl(tm_base + ZX_QMG_REG_TRAP);
	seq_printf(s, "  trap(0x%05x) = 0x%08x  cfg=%u\n",
		   ZX_QMG_REG_TRAP, cfg1, zx_qmg_trap_cfg(cfg1));

	seq_printf(s, "  stats @0x%05x:\n", ZX_QMG_REG_STAT0);
	for (i = 0; i < ZX_QMG_STATS; i++)
		seq_printf(s, "    s%d = %u\n", i,
			   readl(tm_base + ZX_QMG_REG_STAT0 + i * 2));

	seq_printf(s, "RED\n");
	ctrl = readl(tm_base + ZX_RED_REG_CFG);
	seq_printf(s, "  cfg(0x%05x) = 0x%08x  bits=0x%02x\n",
		   ZX_RED_REG_CFG, ctrl, zx_red_cfg_bits(ctrl));
	cfg1 = readl(tm_base + ZX_RED_REG_THD);
	seq_printf(s, "  thd(0x%05x) = 0x%08x  lo=%u hi=%u\n",
		   ZX_RED_REG_THD, cfg1, zx_red_thd_lo(cfg1), zx_red_thd_hi(cfg1));
	cfg2 = readl(tm_base + ZX_RED_REG_EN);
	seq_printf(s, "  en(0x%05x) = 0x%08x  bit0=%d\n",
		   ZX_RED_REG_EN, cfg2, cfg2 & 1);
	for (i = 0; i < ZX_RED_TABLE_SLOTS; i++)
		seq_printf(s, "  t%d(0x%05x) = 0x%08x\n", i,
			   ZX_RED_REG_TABLE + i,
			   readl(tm_base + ZX_RED_REG_TABLE + i));
	cfg1 = readl(tm_base + ZX_RED_REG_PROB);
	seq_printf(s, "  prob(0x%05x) = 0x%08x  value=%u\n",
		   ZX_RED_REG_PROB, cfg1, zx_red_prob(cfg1));

	/*
	 * IPv6 组播表：描述符表里 stride=1，所以按 vendor 的取址方式
	 * (base + stride*idx) 读 49 个位置；数据口是三字 0x0E2007..9。
	 */
	seq_printf(s, "MC6\n");
	seq_printf(s, "  data 0x%05x.. = %08x %08x %08x\n", ZX_MC_REG_DATA0,
		   readl(tm_base + ZX_MC_REG_DATA0),
		   readl(tm_base + ZX_MC_REG_DATA0 + 1),
		   readl(tm_base + ZX_MC_REG_DATA0 + 2));
	seq_printf(s, "  ctrl(0x%05x) = 0x%08x\n", ZX_MC_REG_CTRL,
		   readl(tm_base + ZX_MC_REG_CTRL));
	for (i = 0; i < ZX_MC_SLOTS; i++) {
		seq_printf(s, "  %02d: w0=%08x w1=%08x vlan=%02x flag=%02x\n", i,
			   readl(tm_base + ZX_MC_REG_W0 + i),
			   readl(tm_base + ZX_MC_REG_W1 + i),
			   readb(tm_base + ZX_MC_REG_VLAN + i),
			   readb(tm_base + ZX_MC_REG_FLAG + i));
	}

	return 0;
}

static int qos_open(struct inode *inode, struct file *file)
{
	return single_open(file, qos_show, NULL);
}

static const struct proc_ops qos_ops = {
	.proc_open = qos_open,
	.proc_read = seq_read,
	.proc_lseek = seq_lseek,
	.proc_release = single_release,
};

static int __init qosdump_init(void)
{
	if (base_addr) {
		tm_base = ioremap(base_addr, base_size);
		if (!tm_base)
			return -ENOMEM;
	} else {
		pr_warn("未给 base_addr，/proc/zx-qosdump 会提示未映射\n");
	}

	qos_proc = proc_create("zx-qosdump", 0400, NULL, &qos_ops);
	if (!qos_proc) {
		if (tm_base)
			iounmap(tm_base);
		return -ENOMEM;
	}
	pr_info("只读导出就绪（SCH/QMG）\n");
	return 0;
}

static void __exit qosdump_exit(void)
{
	proc_remove(qos_proc);
	if (tm_base)
		iounmap(tm_base);
}

module_init(qosdump_init);
module_exit(qosdump_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ZX279128S SCH/QMG read-only baseline dump");
