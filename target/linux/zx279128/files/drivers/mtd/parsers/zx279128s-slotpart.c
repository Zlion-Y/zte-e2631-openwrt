// SPDX-License-Identifier: GPL-2.0-only
/*
 * Parse a bootloader-managed pair of firmware slots described by device tree.
 * Rebase legacy rootfs partitions or expose an E2631 logical rootfs.
 */
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/align.h>
#include <linux/crc32.h>
#include <linux/module.h>
#include <linux/mtd/e2631-slot26.h>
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

	for (i = 0; i < nr; i++) {
		kfree(pparts[i].name);
		kfree(pparts[i].block_map);
	}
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

struct zx_slot26_flash {
	struct mtd_info *master;
	u32 base;
};

struct zx_slot26_candidate {
	struct e2631_slot26_map map;
	u32 root_blocks;
};

static int zx_slot26_bad(void *ctx, unsigned int ofs)
{
	struct zx_slot26_flash *flash = ctx;

	return mtd_block_isbad(flash->master, flash->base + ofs);
}

static bool zx_slotpart_read(struct mtd_info *master, u64 ofs, size_t size, u8 *buf)
{
	size_t len = 0;
	int ret = mtd_read(master, ofs, size, &len, buf);

	return (!ret || mtd_is_bitflip(ret)) && len == size;
}

static bool zx_slot26_crc(const struct zx_slot26_flash *flash,
			  const struct e2631_slot26_map *map, u32 start,
			  u32 size, u32 expected, u8 *scratch)
{
	u32 crc = ~0U;

	while (size) {
		u32 len = min3(size, 4096U, E2631_SLOT_ERASESIZE -
			      start % E2631_SLOT_ERASESIZE);

		if (!zx_slotpart_read(flash->master, flash->base +
				      e2631_slot26_phys(map, start), len, scratch))
			return false;
		crc = crc32_le(crc, scratch, len);
		start += len;
		size -= len;
	}
	return (crc ^ ~0U) == expected;
}

static bool zx_slot26_scan(struct mtd_info *master, struct zx_slotpart_in *in,
			  unsigned int slot, struct zx_slot26_candidate *cand,
			  u8 *scratch)
{
	struct zx_slot26_flash flash = { .master = master, .base = in->base[slot] };
	const struct e2631_slot26_map *map = &cand->map;
	u8 uimage[64], squash[ZX_SP_SQUASHFS_HEADER_SIZE], *hdr = in->hdr[slot];
	u32 pos, hpos = 0, fs_size, body;

	for (pos = E2631_SLOT_ROOTFS + E2631_SLOT_OVERLAY_MIN + E2631_SLOT_ERASESIZE;
	     pos <= E2631_SLOT26_HEADER_LIMIT;
	     pos += E2631_SLOT_ERASESIZE) {
		int bad = zx_slot26_bad(&flash, pos);

		if (bad < 0)
			return false;
		if (bad || !zx_slotpart_read(master, flash.base + pos, ZX_SP_HDR_SIZE, scratch))
			continue;
		body = zx_sp_rd32(scratch, 0x30);
		if (pos < body || !e2631_slot_layout_valid(body, zx_sp_rd32(scratch, 0x40)) ||
		    !zx_sp_expanded_header_valid(scratch, flash.base, body,
						E2631_SLOT_ROOTFS) ||
		    zx_sp_rd32(scratch, 0x4c) != in->base[0] ||
		    zx_sp_rd32(scratch, 0x5c) != in->base[1] ||
		    (crc32_le(~0U, scratch, 0x1fc) ^ ~0U) != zx_sp_rd32(scratch, 0x1fc))
			continue;
		if (!hpos || zx_sp_rd32(scratch, ZX_SP_SERIAL_OFS) >
			     zx_sp_rd32(hdr, ZX_SP_SERIAL_OFS)) {
			memcpy(hdr, scratch, ZX_SP_HDR_SIZE);
			hpos = pos;
		}
	}
	if (!hpos)
		return false;

	body = zx_sp_rd32(hdr, 0x30);
	fs_size = zx_sp_rd32(hdr, 0x40);
	if (e2631_slot26_payload_map(&cand->map, zx_slot26_bad, &flash, body, fs_size, hpos))
		return false;

	if (!zx_slotpart_read(master, flash.base + e2631_slot26_phys(map, 32),
			      sizeof(uimage), uimage) ||
	    memcmp(uimage, "\x27\x05\x19\x56", 4) ||
	    memcmp(uimage + 32, E2631_SLOT_VAR_KERNEL_NAME, sizeof(E2631_SLOT_VAR_KERNEL_NAME)) ||
	    !zx_slotpart_read(master, flash.base + e2631_slot26_phys(map, E2631_SLOT_ROOTFS),
			      sizeof(squash), squash))
		return false;

	if (zx_sp_overlay_offset(squash, body - E2631_SLOT_ROOTFS,
				 E2631_SLOT_ERASESIZE) != fs_size ||
	    !zx_slot26_crc(&flash, map, 32, E2631_SLOT_ROOTFS - 32,
			   zx_sp_rd32(hdr, 0x3c), scratch) ||
	    !zx_slot26_crc(&flash, map, E2631_SLOT_ROOTFS, fs_size,
			   zx_sp_rd32(hdr, 0x48), scratch))
		return false;

	cand->root_blocks = fs_size / E2631_SLOT_ERASESIZE;
	in->actual_hdr_delta[slot] = hpos;
	return true;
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
	struct zx_slot26_candidate *candidates = NULL;
	const struct zx_slot26_candidate *mapped = NULL;
	struct device_node *np, *flash;
	u64 overlay_ofs = 0, overlay_size = 0;
	u32 *block_map = NULL;
	bool require_slot26;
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
	require_slot26 = of_property_read_bool(np, "zte,require-variable-slot-map");
	if (expanded && (expanded <= in->hdr_delta ||
	    !master->erasesize || !IS_ALIGNED(expanded, master->erasesize))) {
		ret = -EINVAL;
		goto out_node;
	}

	for (i = 0; i < 2; i++) {
		u32 base = slot[i][0], size = slot[i][1];

		if (!base || (u64)base + size > master->size ||
		    size < ZX_SP_HDR_SIZE || in->hdr_delta > size - ZX_SP_HDR_SIZE ||
		    expanded > size - ZX_SP_HDR_SIZE ||
		    (require_slot26 &&
		     (size != E2631_SLOT_SIZE || master->erasesize != E2631_SLOT_ERASESIZE ||
		      !IS_ALIGNED(base, E2631_SLOT_ERASESIZE) ||
		      in->fs_delta != E2631_SLOT_ROOTFS))) {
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

	if (require_slot26) {
		u8 *scratch;

		ret = -ENOMEM;
		candidates = kcalloc(2, sizeof(*candidates), GFP_KERNEL);
		scratch = kmalloc(4096, GFP_KERNEL);
		if (!candidates || !scratch) {
			kfree(scratch);
			goto out_parts;
		}
		for (i = 0; i < 2; i++)
			in->have_hdr[i] = zx_slot26_scan(master, in, i, &candidates[i],
							scratch);
		kfree(scratch);
		goto decide;
	}

	/* The legacy kernels still use their original physical layout. */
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
decide:
	zx_slotpart_decide(in, &dec);
	if (require_slot26) {
		if (dec.active < 0) {
			pr_err("no verified E2631 variable slot matches the NAND good-block map\n");
			ret = -EINVAL;
			goto out_parts;
		}
		mapped = &candidates[dec.active];
	}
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
		if (mapped) {
			const u32 *blocks = mapped->map.phys + E2631_SLOT_ROOTFS / E2631_SLOT_ERASESIZE;
			u64 base = in->base[dec.active];
			u32 after_root = blocks[mapped->root_blocks - 1] + E2631_SLOT_ERASESIZE;
			u32 overlay_start = after_root;
			unsigned int j;

			ret = -ENOMEM;
			block_map = kmalloc_array(mapped->root_blocks, sizeof(*block_map),
						  GFP_KERNEL);
			if (!block_map)
				goto out_parts;
			for (j = 0; j < mapped->root_blocks; j++)
				block_map[j] = blocks[j] - blocks[0];
			rootfs->ofs = base + blocks[0];
			rootfs->size = after_root - blocks[0];
			/* fstools reads the first word to identify JFFS2. The
			 * installer puts the backup in the first good block.
			 */
			while (overlay_start < in->actual_hdr_delta[dec.active] &&
			       mtd_block_isbad(master, base + overlay_start) > 0)
				overlay_start += E2631_SLOT_ERASESIZE;
			overlay_ofs = base + overlay_start;
			overlay_size = in->actual_hdr_delta[dec.active] - overlay_start;
			pr_info("slot %d: rootfs at %#llx, header at %#llx (logical %#x)\n",
				dec.active, rootfs->ofs, base + in->actual_hdr_delta[dec.active],
				zx_sp_rd32(in->hdr[dec.active], 0x30));
		} else {
			u64 data_offset = zx_slotpart_overlay_offset(master, rootfs);

			if (data_offset) {
				overlay_ofs = rootfs->ofs + data_offset;
				overlay_size = rootfs->size - data_offset;
			} else {
				pr_warn("no valid SquashFS overlay extent for %s\n", rootfs->label);
			}
		}
		break;
	}

	if (require_slot26 && !rootfs) {
		ret = -EINVAL;
		goto out_parts;
	}
	ret = -ENOMEM;
	out = kcalloc(nr + !!overlay_size, sizeof(*out), GFP_KERNEL);
	if (!out)
		goto out_parts;

	if (overlay_size) {
		out[nr].name = kstrdup("rootfs_data", GFP_KERNEL);
		if (!out[nr].name) {
			kfree(out);
			goto out_parts;
		}
		out[nr].offset = overlay_ofs;
		out[nr].size = overlay_size;
		out[nr].mask_flags = rootfs->mask;
	}

	for (i = 0; i < nr; i++) {
		out[i].name = parts[i].label;	/* ownership moves here */
		out[i].offset = parts[i].ofs;
		out[i].size = parts[i].size;
		out[i].mask_flags = parts[i].mask;
		if (mapped && &parts[i] == rootfs) {
			out[i].mask_flags |= MTD_WRITEABLE;
			out[i].add_flags |= MTD_PARTITION_BLOCK_MAP;
			out[i].block_map = block_map;
			out[i].block_map_len = mapped->root_blocks;
		}
		/* Without this the mtd device has no OF node, the
		 * nvmem-layout under "tag" never registers, and the
		 * gmac driver's of_get_mac_address() defers for ever. */
		out[i].of_node = parts[i].np;
	}
	kfree(parts);
	kfree(in);
	kfree(candidates);
	*pparts = out;

	return nr + !!overlay_size;

out_parts:
	while (nr--)
		kfree(parts[nr].label);
	kfree(parts);
	kfree(in);
	kfree(candidates);
	kfree(block_map);
	return ret;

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
