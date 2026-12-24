/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by spi/core.c. Caller holds the device lock and excludes UBI. */
static void e2631_pattern(u8 *buf, unsigned int len, u32 row, bool invert)
{
	u32 x = row + 1;

	/* Distinct pages also expose stale-cache and row addressing errors. */
	while (len--) {
		x ^= x << 13;
		x ^= x >> 17;
		x ^= x << 5;
		*buf++ = invert ? ~x : x;
	}
}

static int e2631_test_block(struct spinand_device *spinand, struct nand_pos pos,
			     u8 *expected, u8 *actual)
{
	struct nand_device *nand = spinand_to_nand(spinand);
	struct mtd_info *mtd = nanddev_to_mtd(nand);
	struct nand_page_io_req req = {
		.pos = pos,
		.datalen = mtd->writesize,
		.mode = MTD_OPS_PLACE_OOB,
	};
	unsigned int pages = mtd->erasesize / mtd->writesize;
	unsigned int pass;
	int ret;

	for (pass = 0; pass < 2; pass++) {
		ret = spinand_erase(nand, &pos);
		if (ret)
			return ret;

		req.type = NAND_PAGE_WRITE;
		req.databuf.out = expected;
		for (req.pos.page = 0; req.pos.page < pages; req.pos.page++) {
			e2631_pattern(expected, req.datalen,
				       nanddev_pos_to_row(nand, &req.pos), pass);
			ret = spinand_write_page(spinand, &req);
			if (ret)
				return ret;
		}

		/* Read after the entire block was programmed, including page 63. */
		req.type = NAND_PAGE_READ;
		req.databuf.in = actual;
		for (req.pos.page = 0; req.pos.page < pages; req.pos.page++) {
			ret = spinand_read_page(spinand, &req);
			if (ret < 0)
				return ret;
			e2631_pattern(expected, req.datalen,
				       nanddev_pos_to_row(nand, &req.pos), pass);
			if (memcmp(actual, expected, req.datalen))
				return -EIO;
		}
	}

	ret = spinand_erase(nand, &pos);
	if (ret)
		return ret;
	return spinand_recover_check(spinand, pos, true, 0);
}
