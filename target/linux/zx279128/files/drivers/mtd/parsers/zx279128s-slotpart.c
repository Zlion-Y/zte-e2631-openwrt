// SPDX-License-Identifier: GPL-2.0-only
/*
 * Parse a bootloader-managed pair of firmware slots described by device tree.
 * Rebase the rootfs and other slot header when slot 0 is active. The parser
 * reads only version headers and leaves all board flash offsets in DT.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/align.h>
#include <linux/module.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/of.h>
#include <linux/slab.h>

#include "zx279128s-slotpart-core.c"

struct zx_slotpart_part {
	char *label;
	uint64_t ofs, size;
	uint32_t mask;
	struct device_node *np;	/* borrowed: the DT node of the partition */
};

/* Names are kstrdup'ed into the returned array and only freed by .cleanup,
 * which the mtd core calls when the partitions go away.
 */
static void zx_slotpart_cleanup(const struct mtd_partition *pparts, int nr)
{
	int i;

	for (i = 0; i < nr; i++)
		kfree(pparts[i].name);
	kfree(pparts);
}

/* Read the fixed partitions out of the "partitions" node as the default
 * table.  Returns the count, 0 when the DT does not describe one.
 */
static int zx_slotpart_of_parts(struct device_node *np,
				struct zx_slotpart_part **out)
{
	struct device_node *child;
	struct zx_slotpart_part *parts;
	int nr = 0;

	for_each_child_of_node(np, child)
		if (of_property_present(child, "reg"))
			nr++;
	if (!nr)
		return 0;
	parts = kcalloc(nr, sizeof(*parts), GFP_KERNEL);
	if (!parts)
		return -ENOMEM;
	nr = 0;
	for_each_child_of_node(np, child) {
		struct zx_slotpart_part *p = &parts[nr];
		u32 reg[2];
		const char *label;

		if (!of_property_present(child, "reg"))
			continue;
		if (of_property_read_u32_array(child, "reg", reg, 2))
			continue;
		p->np = child;	/* borrowed, like the ofpart parser does */
		p->ofs = reg[0];
		p->size = reg[1];
		p->mask = of_property_read_bool(child, "read-only") ?
			  MTD_WRITEABLE : 0;
		if (!of_property_read_string(child, "label", &label)) {
			p->label = kstrdup(label, GFP_KERNEL);
			if (!p->label)
				goto err;
		}
		nr++;
	}
	*out = parts;
	return nr;
err:
	while (nr--)
		kfree(parts[nr].label);
	kfree(parts);
	return -ENOMEM;
}

static uint64_t zx_slotpart_overlay_offset(struct mtd_info *master,
					 struct zx_slotpart_part *rootfs)
{
	uint8_t header[ZX_SP_SQUASHFS_HEADER_SIZE];
	size_t retlen;
	int ret;

	if (!master->erasesize || !IS_ALIGNED(rootfs->ofs, master->erasesize) ||
	    rootfs->size < sizeof(header))
		return 0;

	ret = mtd_read(master, rootfs->ofs, sizeof(header), &retlen, header);
	if ((ret && !mtd_is_bitflip(ret)) || retlen != sizeof(header))
		return 0;

	return zx_sp_overlay_offset(header, rootfs->size, master->erasesize);
}

static bool zx_slotpart_has_magic(struct mtd_info *master, u64 offset,
				  const char expected[4])
{
	char magic[4];
	size_t len = 0;
	int ret = mtd_read(master, offset, sizeof(magic), &len, magic);

	return (!ret || mtd_is_bitflip(ret)) && len == sizeof(magic) &&
	       !memcmp(magic, expected, sizeof(magic));
}

static int zx_slotpart_parse(struct mtd_info *master,
			     const struct mtd_partition **pparts,
			     struct mtd_part_parser_data *data)
{
	struct zx_slotpart_part *parts = NULL, *rootfs = NULL;
	struct mtd_partition *out;
	/* the 2x512-byte header buffers blow the 1024-byte frame budget: heap */
	struct zx_slotpart_in *in;
	struct zx_slotpart_out dec;
	struct device_node *np, *flash;
	u64 data_offset = 0;
	int nr, i, ret;
	u32 slot[2][2], expanded = 0;
	u8 expanded_hdr[ZX_SP_HDR_SIZE];

	flash = mtd_get_of_node(master);
	np = flash ? of_get_child_by_name(flash, "partitions") : NULL;
	if (!np)
		return 0;

	in = kzalloc(sizeof(*in), GFP_KERNEL);
	if (!in) {
		of_node_put(np);
		return -ENOMEM;
	}

	ret = of_property_read_u32_array(np, "zte,slot0", slot[0], 2) ||
	      of_property_read_u32_array(np, "zte,slot1", slot[1], 2) ||
	      of_property_read_u32(np, "zte,fs-delta", &in->fs_delta) ||
	      of_property_read_u32(np, "zte,hdr-delta", &in->hdr_delta);
	if (ret || in->fs_delta >= in->hdr_delta) {
		ret = -EINVAL;
		goto out_node;
	}

	of_property_read_u32(np, "zte,expanded-hdr-delta", &expanded);
	if (expanded && (expanded <= in->hdr_delta ||
	    !master->erasesize || !IS_ALIGNED(expanded, master->erasesize))) {
		ret = -EINVAL;
		goto out_node;
	}

	for (i = 0; i < 2; i++) {
		u32 base = slot[i][0], size = slot[i][1];

		if (!base || (u64)base + size > master->size ||
		    size < ZX_SP_HDR_SIZE || in->hdr_delta > size - ZX_SP_HDR_SIZE ||
		    expanded > size - ZX_SP_HDR_SIZE) {
			ret = -EINVAL;
			goto out_node;
		}
		in->base[i] = base;
	}

	nr = zx_slotpart_of_parts(np, &parts);
	of_node_put(np);
	if (nr <= 0) {
		kfree(parts);
		kfree(in);
		return nr ? nr : -EINVAL;
	}

	/* Read both slot headers through the normal mtd path. */
	for (i = 0; i < 2; i++) {
		size_t retlen;

		ret = mtd_read(master, in->base[i] + in->hdr_delta, ZX_SP_HDR_SIZE, &retlen,
			       in->hdr[i]);
		in->have_hdr[i] = (!ret || mtd_is_bitflip(ret)) && retlen == ZX_SP_HDR_SIZE;
		if (expanded) {
			ret = mtd_read(master, in->base[i] + expanded, sizeof(expanded_hdr),
				       &retlen, expanded_hdr);
			if ((!ret || mtd_is_bitflip(ret)) && retlen == sizeof(expanded_hdr) &&
			    zx_sp_expanded_header_valid(expanded_hdr, in->base[i], expanded,
							in->fs_delta) &&
			    zx_sp_rd32(expanded_hdr, 0x4c) == in->base[0] &&
			    zx_sp_rd32(expanded_hdr, 0x5c) == in->base[1] &&
			    zx_slotpart_has_magic(master, in->base[i] + 32, "\x27\x05\x19\x56") &&
			    zx_slotpart_has_magic(master, in->base[i] + in->fs_delta, "hsqs") &&
			    (!in->have_hdr[i] || !zx_sp_header_valid(in->hdr[i]) ||
			     zx_sp_rd32(expanded_hdr, ZX_SP_SERIAL_OFS) >
			     zx_sp_rd32(in->hdr[i], ZX_SP_SERIAL_OFS))) {
				memcpy(in->hdr[i], expanded_hdr, sizeof(expanded_hdr));
				in->have_hdr[i] = 1;
				in->actual_hdr_delta[i] = expanded;
			}
		}
		if (!in->have_hdr[i])
			pr_info("slot %d header at %08x unreadable (%d)\n",
				i, in->base[i], ret);
	}
	zx_slotpart_decide(in, &dec);
	pr_info("%s\n", dec.note);

	if (dec.changed) {
		int moved = 0;

		for (i = 0; i < nr; i++) {
			if (!parts[i].label)
				continue;
			if (!strcmp(parts[i].label, "rootfs")) {
				parts[i].ofs = dec.rootfs_ofs;
				parts[i].size = dec.rootfs_size;
				moved++;
			}
			if (!strcmp(parts[i].label, "slot1-header")) {
				parts[i].ofs = dec.other_hdr_ofs;
				moved++;
			}
		}
		if (moved != 2)
			pr_warn("expected to move rootfs and slot1-header, moved %d; keeping the offsets as adjusted\n",
				moved);
	}

	/* The persistent board DT selects the rootfs using the 7.3 MTD
	 * binding. Derive its JFFS2 tail after rebasing to the active slot.
	 */
	for (i = 0; i < nr; i++) {
		if (!of_property_read_bool(parts[i].np, "linux,rootfs"))
			continue;
		rootfs = &parts[i];
		data_offset = zx_slotpart_overlay_offset(master, rootfs);
		if (!data_offset)
			pr_warn("no valid SquashFS overlay extent for %s\n", rootfs->label);
		break;
	}

	out = kcalloc(nr + !!data_offset, sizeof(*out), GFP_KERNEL);
	if (!out)
		goto out_parts;

	if (data_offset) {
		out[nr].name = kstrdup("rootfs_data", GFP_KERNEL);
		if (!out[nr].name) {
			kfree(out);
			goto out_parts;
		}
		out[nr].offset = rootfs->ofs + data_offset;
		out[nr].size = rootfs->size - data_offset;
		out[nr].mask_flags = rootfs->mask;
	}

	for (i = 0; i < nr; i++) {
		out[i].name = parts[i].label;	/* ownership moves here */
		out[i].offset = parts[i].ofs;
		out[i].size = parts[i].size;
		out[i].mask_flags = parts[i].mask;
		/* Without this the mtd device has no OF node, the
		 * nvmem-layout under "tag" never registers, and the
		 * gmac driver's of_get_mac_address() defers for ever. */
		out[i].of_node = parts[i].np;
	}
	kfree(parts);
	kfree(in);
	*pparts = out;

	return nr + !!data_offset;

out_parts:
	while (nr--)
		kfree(parts[nr].label);
	kfree(parts);
	kfree(in);
	return -ENOMEM;

out_node:
	of_node_put(np);
	kfree(in);
	return ret;
}

static const struct of_device_id zx_slotpart_of_match_table[] = {
	{ .compatible = "zte,zx279128s-slotpart" },
	{},
};
MODULE_DEVICE_TABLE(of, zx_slotpart_of_match_table);

static struct mtd_part_parser zx_slotpart_parser = {
	.parse_fn = zx_slotpart_parse,
	.cleanup = zx_slotpart_cleanup,
	.name = "zx279128s-slotpart",
	.of_match_table = zx_slotpart_of_match_table,
};
module_mtd_part_parser(zx_slotpart_parser);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("ZTE ZX279128S slot-aware MTD partition parser");
