// SPDX-License-Identifier: GPL-2.0-only
/*
 * Copyright (C) 2026 Navid Ghahremani <ghahramani.navid@gmail.com>
 */

#include <asm/mach/arch.h>
#include <linux/bitfield.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/of_address.h>

/*
 * The block at 0x00a20000 routes the DMA of the PCIe controllers and of the
 * NPP's IDM port through the Cortex-A9 Accelerator Coherency Port, so that
 * those masters snoop the CPU caches.  The stock 4.1 kernel programs it in
 * zx279128_init_machine() (CONFIG_IO_CACHE_COHERENCY) and its mt7916 driver
 * then marks the radio DMA-coherent; the values are the stock ones.  Out of
 * reset the window is off.  The device tree enables it with a
 * "zte,zx279128s-acp" node and marks the masters behind it dma-coherent,
 * which is only correct with the window on: this runs before any of them
 * is probed.
 *
 * Only these registers are touched: reading 0x400 and up hangs the bus.
 */
static const struct {
	u32 off, val;
} zx279128s_acp_seq[] __initconst = {
	{ 0x80, 0x40000001 },	/* window start (DRAM at 0x40000000) | enable */
	{ 0x84, 0xbfffffff },	/* window end */
	{ 0x88, 0x1f0f1f0f },	/* AxCACHE/AxUSER of the two master ports */
	{ 0x78, 0x1f0f1f0f },
	{ 0x00, 0x0d000000 },	/* enables (bits 26, 27; reset value 0x01000000) */
};

static int __init zx279128s_acp_init(void)
{
	struct device_node *np;
	void __iomem *base;
	int i;

	np = of_find_compatible_node(NULL, NULL, "zte,zx279128s-acp");
	if (!np)
		return 0;
	base = of_iomap(np, 0);
	of_node_put(np);
	/* the masters marked dma-coherent would corrupt memory */
	if (!base)
		panic("zx279128s: cannot map the ACP window\n");
	for (i = 0; i < ARRAY_SIZE(zx279128s_acp_seq); i++)
		writel(zx279128s_acp_seq[i].val, base + zx279128s_acp_seq[i].off);
	iounmap(base);
	pr_info("zx279128s: ACP window on, PCIe and IDM DMA is cache-coherent\n");
	return 0;
}
/* before customize_machine() creates the platform devices */
postcore_initcall(zx279128s_acp_init);

/* Stock getbootsel() reads TOP_MISC[7:6] and clears the NAND pinmux word
 * in parallel mode. Do this before the default OF platform population.
 */
static void __init zx279128s_select_nand(void)
{
	static struct property status = {
		.name = "status",
		.length = sizeof("okay"),
		.value = "okay",
	};
	struct device_node *root __free(device_node) = of_find_node_by_path("/");
	struct device_node *node __free(device_node) = NULL;
	void __iomem *reg;
	u32 bootsel;

	if (!root || !of_property_present(root, "zte,boot-nand-controllers"))
		return;
	reg = ioremap(0x94000040, sizeof(u32));
	if (!reg)
		return;
	bootsel = FIELD_GET(GENMASK(7, 6), readl(reg));
	iounmap(reg);
	switch (bootsel) {
	case 1:
		node = of_parse_phandle(root, "zte,boot-nand-controllers", 0);
		if (!node)
			return;
		reg = ioremap(0x94200008, sizeof(u32));
		if (!reg)
			return;
		writel(0, reg);
		readl(reg);
		iounmap(reg);
		break;
	case 3:
		node = of_parse_phandle(root, "zte,boot-nand-controllers", 1);
		break;
	default:
		pr_warn("zx279128s: unsupported NAND boot selection %u\n", bootsel);
		return;
	}
	if (node && !of_update_property(node, &status))
		pr_info("zx279128s: bootsel=%u NAND controller %pOF\n", bootsel, node);
}

static const char *const zx279128s_dt_compat[] __initconst = {
	"zte,zx279128s",
	NULL,
};

DT_MACHINE_START(ZX279128S, "ZTE zx279128s (Device Tree)")
	.dt_compat	= zx279128s_dt_compat,
	.init_machine	= zx279128s_select_nand,
	/* Keep the L2 cache setup of the boot loader and the device tree */
	.l2c_aux_val	= 0,
	.l2c_aux_mask	= ~0,
MACHINE_END
