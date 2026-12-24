// SPDX-License-Identifier: GPL-2.0-only
/* No MTD device. Exercise the actual kernel pattern loop and userspace policy. */
#define _FILE_OFFSET_BITS 64
#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>

static int fake_ioctl(int fd, unsigned long request, ...);
#define main unused_audit_main
#define ioctl fake_ioctl
#include "../overlay/package/firmware/e2631-fwslot/src/e2631-nand-audit.c"
#undef ioctl
#undef main

typedef uint8_t u8;
typedef uint32_t u32;
enum { NAND_PAGE_READ, NAND_PAGE_WRITE };
struct nand_pos { unsigned page; };
struct mtd_info { unsigned erasesize, writesize; };
struct nand_device { struct mtd_info mtd; };
struct spinand_device { struct nand_device nand; };
struct nand_page_io_req {
	struct nand_pos pos;
	unsigned datalen;
	int type, mode;
	union { void *in; const void *out; } databuf;
};
#define spinand_to_nand(spi) (&(spi)->nand)
#define nanddev_to_mtd(dev) (&(dev)->mtd)
#define nanddev_pos_to_row(dev, p) ((p)->page + 0x7e00)

enum fault { NONE, SHORT_PROGRAM, WRONG_ROW, ECC_FAILURE, TIMEOUT, ERASE_FAILURE, DIRTY };
static enum fault fault;
static u8 data[BLOCK], first[BLOCK];
static unsigned writes, reads, erases;

static int spinand_erase(struct nand_device *nand, const struct nand_pos *pos)
{
	assert(nand->mtd.erasesize == BLOCK && !pos->page);
	erases++;
	memset(data, 0xff, sizeof(data));
	return fault == ERASE_FAILURE ? -EIO : 0;
}

static int spinand_write_page(struct spinand_device *spi, struct nand_page_io_req *req)
{
	(void)spi;
	assert(req->type == NAND_PAGE_WRITE && req->mode == MTD_OPS_PLACE_OOB);
	assert(req->pos.page == writes % 64 && req->datalen == PAGE);
	unsigned off = PAGE * req->pos.page;
	memcpy(data + off, req->databuf.out, PAGE);
	if (writes < 64)
		memcpy(first + off, data + off, PAGE);
	else
		for (unsigned i = off; i < off + PAGE; i++)
			assert((data[i] ^ first[i]) == 0xff);
	if (fault == SHORT_PROGRAM && req->pos.page == 63)
		memset(data + off, 0xff, 512);
	writes++;
	return fault == TIMEOUT ? -ETIMEDOUT : 0;
}

static int spinand_read_page(struct spinand_device *spi, struct nand_page_io_req *req)
{
	(void)spi;
	assert(req->type == NAND_PAGE_READ && writes == (reads / 64 + 1) * 64);
	assert(req->pos.page == reads % 64 && req->datalen == PAGE);
	unsigned page = fault == WRONG_ROW ? req->pos.page ^ 1 : req->pos.page;
	memcpy(req->databuf.in, data + PAGE * page, PAGE);
	reads++;
	return fault == ECC_FAILURE ? -EBADMSG : 2; /* correctable */
}

static int spinand_recover_check(struct spinand_device *spi, struct nand_pos pos,
				 bool erased, u32 crc)
{
	assert(spi && !pos.page && erased && !crc && erases == 3);
	for (unsigned i = 0; i < BLOCK; i++)
		assert(data[i] == 0xff);
	return fault == DIRTY ? -EIO : 0;
}

#include "../overlay/target/linux/sanechips/files/drivers/mtd/nand/spi/e2631-userdata.h"

static int run_pattern(enum fault inject)
{
	struct spinand_device spi = { .nand.mtd = { BLOCK, PAGE } };
	u8 expected[PAGE], actual[PAGE];
	fault = inject;
	writes = reads = erases = 0;
	return e2631_test_block(&spi, (struct nand_pos){0}, expected, actual);
}

enum situation { MIXED, MASS_FAILURE, ALL_BAD, BBT_MISSING, BUSY, INTERMITTENT, RAW_UNSUPPORTED };
static enum situation scenario;
static unsigned tested, confirmed;
static int fake_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	assert(fd == 17);
	va_start(ap, request);
	if (request == MEMGETBADBLOCK) {
		int64_t offset = *va_arg(ap, int64_t *);
		va_end(ap);
		assert(offset >= 0 && offset < regions[2].size && !(offset % BLOCK));
		return scenario != BBT_MISSING;
	}
	if (request == E2631_TEST_BLOCK) {
		struct repair_request *r = va_arg(ap, struct repair_request *);
		va_end(ap);
		if (r->value == 2) {
			assert(tested == 376 && r->offset == 9 * BLOCK);
			confirmed++;
			return scenario == INTERMITTENT ? -1 : 3;
		}
		assert(r->offset == BLOCK * tested++ && r->value == 0);
		if (scenario == BUSY) {
			errno = EBUSY;
			return -1;
		}
		if (scenario == MASS_FAILURE)
			return 2;
		if (scenario == ALL_BAD || r->offset < 3 * BLOCK)
			return 1;
		return r->offset == 9 * BLOCK ? 2 : 0;
	}
	assert(scenario == RAW_UNSUPPORTED);
	if (request == MTDFILEMODE) {
		int mode = va_arg(ap, int);
		va_end(ap);
		assert(mode == (tested ? MTD_FILE_MODE_NORMAL : MTD_FILE_MODE_RAW));
		return 0;
	}
	assert(request == MEMREADOOB);
	struct mtd_oob_buf *buf = va_arg(ap, struct mtd_oob_buf *);
	va_end(ap);
	if (!tested++) {
		errno = EOPNOTSUPP;
		return -1;
	}
	buf->start = buf->length;
	return 0;
}

int main(void)
{
	struct flash f = { .fd = 17, .info.oobsize = 64 };
	assert(run_pattern(NONE) == 0 && reads == 128 && writes == 128 && erases == 3);
	assert(run_pattern(SHORT_PROGRAM) == -EIO && reads == 64);
	assert(run_pattern(WRONG_ROW) == -EIO);
	assert(run_pattern(ECC_FAILURE) == -EBADMSG);
	assert(run_pattern(TIMEOUT) == -ETIMEDOUT);
	assert(run_pattern(ERASE_FAILURE) == -EIO && !writes);
	assert(run_pattern(DIRTY) == -EIO);
	for (scenario = MIXED; scenario < RAW_UNSUPPORTED; scenario++) {
		tested = confirmed = 0;
		assert(qualify(&f, &regions[2], false) == (scenario == MIXED ? 0 : 2));
		assert(confirmed == (scenario == MIXED || scenario == INTERMITTENT));
	}
	tested = 0;
	assert(select_read_mode(&f, 0) == 0 && tested == 2);
	puts("PASS: userdata block qualification and failure policy");
	return 0;
}
