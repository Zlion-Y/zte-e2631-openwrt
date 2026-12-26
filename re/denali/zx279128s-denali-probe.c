// SPDX-License-Identifier: GPL-2.0-only
/* Read-only NAND identification for an E2631 RAM diagnostic image. */
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/string.h>

#include "nand/raw/denali.h"

#define ZX_BOOTSEL		GENMASK(7, 6)
#define ZX_BOOTSEL_PARALLEL	1
#define ZX_DENALI_INDEX		0x00
#define ZX_DENALI_DATA		0x10
#define ZX_DENALI_CMD		0x0c000000
#define ZX_DENALI_ADDR		0x0c000001
#define ZX_DENALI_READ		0x0c000002

/* These ranges overlap existing clock and pinctrl mappings. Read just
 * the word defined in the diagnostic DT, without claiming the provider.
 */
static int zx_read_board_word(struct platform_device *pdev, const char *name,
			      u32 *value)
{
	struct resource *res;
	void __iomem *reg;

	res = platform_get_resource_byname(pdev, IORESOURCE_MEM, name);
	if (!res || resource_size(res) != sizeof(*value))
		return -EINVAL;
	reg = ioremap(res->start, resource_size(res));
	if (!reg)
		return -ENOMEM;
	*value = readl(reg);
	iounmap(reg);
	return 0;
}

/* Denali bank 0, indexed host interface. The only command put on the
 * NAND bus is READ ID. The 0x20 address selects the ONFI signature.
 */
static void zx_denali_read_id(void __iomem *host, u8 addr, u8 id[4])
{
	unsigned int i;

	writel(ZX_DENALI_CMD, host + ZX_DENALI_INDEX);
	writel(NAND_CMD_READID, host + ZX_DENALI_DATA);
	writel(ZX_DENALI_ADDR, host + ZX_DENALI_INDEX);
	writel(addr, host + ZX_DENALI_DATA);
	udelay(1);
	writel(ZX_DENALI_READ, host + ZX_DENALI_INDEX);
	for (i = 0; i < 4; i++)
		id[i] = readl(host + ZX_DENALI_DATA);
}

static int zx_denali_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	void __iomem *regs, *host;
	u32 bootsel, mux, features, revision;
	u8 id[4], repeat[4], onfi[4];
	int ret;

	ret = zx_read_board_word(pdev, "boot-select", &bootsel);
	if (ret)
		return ret;
	if (FIELD_GET(ZX_BOOTSEL, bootsel) != ZX_BOOTSEL_PARALLEL) {
		dev_info(dev, "bootsel=%lu; skipping parallel NAND probe\n",
			 FIELD_GET(ZX_BOOTSEL, bootsel));
		return -ENODEV;
	}

	ret = zx_read_board_word(pdev, "pinmux", &mux);
	if (ret)
		return ret;
	/* The OEM parallel boot path clears this mux word. Keep the loader's
	 * setup and report a different value before touching the NAND bus.
	 */
	if (mux) {
		dev_err(dev, "parallel NAND mux word %#x; skipping READ ID\n", mux);
		return -ENODEV;
	}

	regs = devm_platform_ioremap_resource_byname(pdev, "denali_reg");
	if (IS_ERR(regs))
		return PTR_ERR(regs);
	features = readl(regs + FEATURES);
	revision = readl(regs + REVISION);
	dev_info(dev, "Denali revision=%#x features=%#x\n", revision, features);
	if (!revision || revision == U32_MAX || features == U32_MAX ||
	    !(features & FEATURES__INDEX_ADDR))
		return -ENODEV;

	host = devm_platform_ioremap_resource_byname(pdev, "nand_data");
	if (IS_ERR(host))
		return PTR_ERR(host);
	zx_denali_read_id(host, 0, id);
	zx_denali_read_id(host, 0, repeat);
	if (memcmp(id, repeat, sizeof(id)) ||
	    !memchr_inv(id, 0xff, sizeof(id)) || !memchr_inv(id, 0, sizeof(id))) {
		dev_err(dev, "unreliable NAND READ ID: %4phC / %4phC\n", id, repeat);
		return -EIO;
	}

	zx_denali_read_id(host, 0x20, onfi);
	dev_info(dev, "parallel NAND ID=%4phC ONFI signature=%4phC\n", id, onfi);
	dev_info(dev, "controller registers: page=%#x spare=%#x pages/block=%#x width=%#x\n",
		 readl(regs + DEVICE_MAIN_AREA_SIZE), readl(regs + DEVICE_SPARE_AREA_SIZE),
		 readl(regs + PAGES_PER_BLOCK), readl(regs + DEVICE_WIDTH));
	dev_info(dev, "controller registers: ECC=%#x correction=%#x spare skip=%#x acc clocks=%#x\n",
		 readl(regs + ECC_ENABLE), readl(regs + ECC_CORRECTION),
		 readl(regs + SPARE_AREA_SKIP_BYTES), readl(regs + ACC_CLKS));
	return 0;
}

static const struct of_device_id zx_denali_match[] = {
	{ .compatible = "zte,zx279128s-denali-probe" },
	{}
};
MODULE_DEVICE_TABLE(of, zx_denali_match);

static struct platform_driver zx_denali_driver = {
	.probe = zx_denali_probe,
	.driver = {
		.name = "zx279128s-denali-probe",
		.of_match_table = zx_denali_match,
	},
};
module_platform_driver(zx_denali_driver);

MODULE_DESCRIPTION("ZTE ZX279128S Denali NAND RAM diagnostic");
MODULE_LICENSE("GPL");
