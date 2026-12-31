// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the production writer against a NAND model in shared memory. */
#include <assert.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long request, ...);
static off_t fake_seek(int fd, off_t offset, int whence);
static ssize_t fake_read(int fd, void *data, size_t length);
static ssize_t fake_pread(int fd, void *data, size_t length, off_t offset);
static ssize_t fake_write(int fd, const void *data, size_t length);

#define ioctl fake_ioctl
#define lseek fake_seek
#define read fake_read
#define pread fake_pread
#define write fake_write
#define main fwslot_cli
#include "../src/e2631-fwslot.c"
#undef main
#undef write
#undef pread
#undef read
#undef lseek
#undef ioctl

#define BLOCK E2631_SLOT_ERASESIZE
#define BLOCKS (E2631_SLOT_SIZE / BLOCK)
#define ROOT_SIZE (3 * BLOCK)
#define OLD_HEADER 0x01500000U
#define SMALL_BODY (E2631_SLOT_ROOTFS + ROOT_SIZE + E2631_SLOT_OVERLAY_MIN)
#define FAKE_FD 17

enum fault { NONE, BAD_QUERY, ERASE_ERROR, MAP_CHANGE, BODY_SHORT, HEADER_SHORT, POWER_CUT,
	     CONFIG_READBACK };
static enum fault fault;
static off_t cursor;
static struct nand {
	uint8_t bytes[E2631_SLOT_SIZE];
	bool bad[BLOCKS];
	unsigned int erases, body_writes, header_writes;
} *nand;

static bool header_at(unsigned int ofs)
{
	const uint8_t *hdr = nand->bytes + ofs;

	return !memcmp(hdr + H_INNER_MAGIC, inner_magic, sizeof(inner_magic)) &&
	       crc32(hdr, H_CRC) == rd32(hdr, H_CRC);
}

static int fake_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	const struct erase_info_user *erase;
	unsigned int ofs;

	assert(fd == FAKE_FD);
	va_start(ap, request);
	if (request == MEMGETBADBLOCK) {
		long long pos = *va_arg(ap, long long *);

		va_end(ap);
		assert(pos >= 0 && pos < E2631_SLOT_SIZE && !(pos % BLOCK));
		if (fault == BAD_QUERY && pos == 2 * BLOCK) {
			errno = EIO;
			return -1;
		}
		return nand->bad[pos / BLOCK];
	}

	assert(request == MEMUNLOCK || request == MEMERASE);
	erase = va_arg(ap, const struct erase_info_user *);
	ofs = erase->start;
	va_end(ap);
	assert(erase->length == BLOCK && ofs < E2631_SLOT_SIZE && !(ofs % BLOCK));
	if (request == MEMUNLOCK)
		return 0;
	assert(!nand->bad[ofs / BLOCK]);
	if (fault == ERASE_ERROR && ofs == BLOCK) {
		errno = EIO;
		return -1;
	}
	nand->erases++;
	if (fault == MAP_CHANGE && ofs == BLOCK)
		nand->bad[2] = true;
	memset(nand->bytes + ofs, 0xff, BLOCK);
	return 0;
}

static off_t fake_seek(int fd, off_t offset, int whence)
{
	assert(fd == FAKE_FD && whence == SEEK_SET && offset >= 0 && offset < E2631_SLOT_SIZE);
	return cursor = offset;
}

static ssize_t fake_pread(int fd, void *data, size_t length, off_t offset)
{
	assert(fd == FAKE_FD && offset >= 0 && offset + length <= E2631_SLOT_SIZE);
	assert(!nand->bad[offset / BLOCK]);
	memcpy(data, nand->bytes + offset, length);
	if (fault == CONFIG_READBACK && length == BLOCK &&
	    offset == E2631_SLOT_ROOTFS + ROOT_SIZE + BLOCK)
		((uint8_t *)data)[0] ^= 1;
	return length;
}

static ssize_t fake_read(int fd, void *data, size_t length)
{
	ssize_t count = fake_pread(fd, data, length, cursor);

	cursor += count;
	return count;
}

static ssize_t fake_write(int fd, const void *data, size_t length)
{
	const uint8_t *buf = data;
	bool header = !memcmp(buf + H_INNER_MAGIC, inner_magic, sizeof(inner_magic));
	size_t programmed = length;

	assert(fd == FAKE_FD && length == BLOCK && cursor >= 0 &&
	       cursor + length <= E2631_SLOT_SIZE && !(cursor % BLOCK));
	assert(!nand->bad[cursor / BLOCK]);
	assert(!header_at(OLD_HEADER));
	if (header) {
		nand->header_writes++;
		if (fault == HEADER_SHORT)
			programmed = 512;
	} else {
		nand->body_writes++;
		if (fault == BODY_SHORT)
			programmed = length - 1;
		if (fault == POWER_CUT)
			_exit(99);
	}
	for (size_t i = 0; i < programmed; i++)
		assert((nand->bytes[cursor + i] & buf[i]) == buf[i]);
	memcpy(nand->bytes + cursor, buf, programmed);
	cursor += programmed;
	return programmed;
}

static void make_header(uint8_t *hdr, const uint8_t *body, unsigned int size)
{
	memset(hdr, 0, VER_HDR_SIZE);
	memcpy(hdr + H_INNER_MAGIC, inner_magic, sizeof(inner_magic));
	wr32(hdr, H_FW_SIZE, size);
	wr32(hdr, H_KERNEL_FILEOFS, OUTER_HDR_SIZE + VER_HDR_SIZE + KERNEL_MAGIC_SIZE);
	wr32(hdr, H_KERNEL_SIZE, E2631_SLOT_ROOTFS - KERNEL_MAGIC_SIZE);
	wr32(hdr, H_KERNEL_CRC, crc32(body + KERNEL_MAGIC_SIZE,
				     E2631_SLOT_ROOTFS - KERNEL_MAGIC_SIZE));
	wr32(hdr, H_FS_FILEOFS, OUTER_HDR_SIZE + VER_HDR_SIZE + E2631_SLOT_ROOTFS);
	wr32(hdr, H_FS_SIZE, ROOT_SIZE);
	wr32(hdr, H_FS_CRC, crc32(body + E2631_SLOT_ROOTFS, ROOT_SIZE));
	wr32(hdr, H_CRC, crc32(hdr, H_CRC));
	wr32(hdr, H_CRC2, crc32(hdr, H_CRC2));
}

static void run_case(const char *label, const unsigned int *bad, size_t bad_count,
		     enum fault inject, unsigned int size, int status, unsigned int header_ofs)
{
	struct mtd m = { .fd = FAKE_FD, .span = E2631_SLOT_SIZE,
			 .info.erasesize = BLOCK, .info.size = E2631_SLOT_SIZE };
	struct package p = { .body_len = size };
	struct e2631_slot26_map map;
	uint8_t hdr[VER_HDR_SIZE], *root = malloc(ROOT_SIZE);
	int result;
	pid_t child;

	p.data = malloc(size);
	assert(p.data && root);
	p.body = p.data;
	memset(nand, 0, sizeof(*nand));
	memset(nand->bytes, 0xff, sizeof(nand->bytes));
	memset(p.data, 0xff, size);
	memset(p.data, 0x51, E2631_SLOT_ROOTFS);
	memcpy(p.data + KERNEL_MAGIC_SIZE + 32, E2631_SLOT_VAR_KERNEL_NAME,
	       sizeof(E2631_SLOT_VAR_KERNEL_NAME));
	for (unsigned int i = 0; i < ROOT_SIZE / BLOCK; i++)
		memset(p.data + E2631_SLOT_ROOTFS + i * BLOCK, 0x60 + i, BLOCK);
	for (size_t i = 0; i < bad_count; i++)
		nand->bad[bad[i] / BLOCK] = true;
	make_header(hdr, p.body, size);
	make_header(nand->bytes + OLD_HEADER, p.body, size);
	fault = inject;

	fflush(stdout);
	child = fork();
	assert(child >= 0);
	if (child == 0) {
		slot26_require_map(&m, &map, size);
		write_slot_image(&m, &p, hdr, &map);
		_exit(0);
	}
	assert(waitpid(child, &result, 0) == child && WIFEXITED(result));
	assert(WEXITSTATUS(result) == status);

	if (!status) {
		assert(!header_at(OLD_HEADER));
		assert(header_at(header_ofs));
		assert(nand->header_writes == 1);
		assert(slot_scan(&m, NULL) == (long)header_ofs);
		assert(slot_layout(&m) == SLOT_LAYOUT_VAR);
		assert(!slot_verify_at(&m, nand->bytes + header_ofs, header_ofs, SLOT_LAYOUT_VAR));
		assert(slot26_plan(&m, &map, size) == 0);
		for (unsigned int pos = 0; pos < ROOT_SIZE; pos += BLOCK)
			mtd_read(&m, e2631_slot26_phys(&map, E2631_SLOT_ROOTFS + pos),
				 root + pos, BLOCK);
		assert(!memcmp(root, p.body + E2631_SLOT_ROOTFS, ROOT_SIZE));
		if (!bad_count) {
			nand->bad[(E2631_SLOT_ROOTFS + ROOT_SIZE) / BLOCK] = true;
			assert(!slot_verify_at(&m, nand->bytes + header_ofs, header_ofs, SLOT_LAYOUT_VAR));
			nand->bad[E2631_SLOT_ROOTFS / BLOCK] = true;
			assert(slot_verify_at(&m, nand->bytes + header_ofs, header_ofs, SLOT_LAYOUT_VAR));
			puts("PASS: later overlay bad block leaves the payload readable");
			puts("PASS: later payload bad block is detected by CRC");
		}
	} else {
		assert(!header_at(header_ofs));
		if (inject == BAD_QUERY || inject == NONE) {
			assert(header_at(OLD_HEADER));
			assert(!nand->erases && !nand->body_writes && !nand->header_writes);
		} else {
			assert(!header_at(OLD_HEADER));
			assert(nand->header_writes == (inject == HEADER_SHORT));
		}
	}

	free(root);
	free(p.data);
	printf("PASS: %s\n", label);
}

static void test_fallback_products(void)
{
	static const char *const supported[] = {
		"ZXHN E1630 V1.0.0", "ZXHN E2631 V1.0.0",
		"ZXHN E2633 V1.0.0", "ZXHN E2638 V1.0.0",
	};
	struct slot_state fallback = {
		.known = true, .identity = ID_VENDOR, .intact = true,
		.layout = SLOT_LAYOUT_VENDOR,
	};

	for (size_t i = 0; i < sizeof(supported) / sizeof(supported[0]); i++) {
		memcpy(fallback.hdr + H_PRODUCT, supported[i], strlen(supported[i]));
		assert(!upgrade_guard(&fallback));
	}
	fallback.intact = false;
	assert(upgrade_guard(&fallback));
	fallback.intact = true;
	fallback.layout = SLOT_LAYOUT_VAR;
	assert(upgrade_guard(&fallback));
	fallback.layout = SLOT_LAYOUT_VENDOR;
	memcpy(fallback.hdr + H_PRODUCT, "ZXHN E2637 V1.0.0", sizeof("ZXHN E2637 V1.0.0"));
	assert(upgrade_guard(&fallback));
	puts("PASS: four factory fallback identities require the vendor layout and intact payload");
}

static void test_config_backup(void)
{
	const unsigned int overlay_ofs = E2631_SLOT_ROOTFS + ROOT_SIZE;
	const size_t size = BLOCK + 8193;
	struct mtd m = { .fd = FAKE_FD, .span = E2631_SLOT_SIZE,
			 .info.erasesize = BLOCK, .info.size = E2631_SLOT_SIZE };
	struct package pkg = { .body_len = SMALL_BODY };
	struct e2631_slot26_map map;
	uint8_t hdr[VER_HDR_SIZE], *saved = malloc(size);
	FILE *archive = tmpfile();
	size_t restored = 0;
	int status;
	pid_t child;

	assert(saved && archive);
	for (size_t i = 0; i < size; i++)
		saved[i] = (i ^ (i >> 12)) & 0xff;
	assert(fwrite(saved, 1, size, archive) == size);
	rewind(archive);
	pkg.data = malloc(pkg.body_len);
	assert(pkg.data);
	pkg.body = pkg.data;
	memset(pkg.data, 0xff, pkg.body_len);
	memset(pkg.data, 0x51, overlay_ofs);
	/* The complete archive must fit before the writer touches flash. */
	assert(seed_config_overlay(pkg.data + overlay_ofs, BLOCK, archive, size) < 0);
	assert(errno == ENOSPC);
	rewind(archive);
	memset(pkg.data + overlay_ofs, 0xff, pkg.body_len - overlay_ofs);
	assert(!seed_config_overlay(pkg.data + overlay_ofs, 2 * BLOCK, archive, size));
	fclose(archive);
	make_header(hdr, pkg.body, pkg.body_len);

	for (int pass = 0; pass < 2; pass++) {
		memset(nand, 0, sizeof(*nand));
		memset(nand->bytes, 0xff, sizeof(nand->bytes));
		make_header(nand->bytes + OLD_HEADER, pkg.body, pkg.body_len);
		nand->bad[overlay_ofs / BLOCK] = true;
		nand->bad[overlay_ofs / BLOCK + 2] = true;
		fault = pass ? NONE : CONFIG_READBACK;
		fflush(stdout);
		child = fork();
		assert(child >= 0);
		if (child == 0) {
			slot26_require_map(&m, &map, pkg.body_len);
			write_slot_image(&m, &pkg, hdr, &map);
			_exit(0);
		}
		assert(waitpid(child, &status, 0) == child && WIFEXITED(status));
		assert(WEXITSTATUS(status) == !pass);
		assert(!header_at(OLD_HEADER));
		assert(header_at(SMALL_BODY + 2 * BLOCK) == !!pass);
	}
	assert(slot26_plan(&m, &map, pkg.body_len) == 0);
	assert(e2631_slot26_phys(&map, overlay_ofs) == overlay_ofs + BLOCK);
	assert(e2631_slot26_phys(&map, overlay_ofs + BLOCK) == overlay_ofs + 3 * BLOCK);
	for (size_t phys = overlay_ofs; phys < SMALL_BODY + 2 * BLOCK && restored < size; phys += BLOCK) {
		if (nand->bad[phys / BLOCK])
			continue;
		for (size_t pos = phys; pos < phys + BLOCK; ) {
			struct jffs2_unknown_node header;
			size_t length;

			memcpy(&header, nand->bytes + pos, sizeof(header));
			if (le16toh(header.magic.v16) == 0xffff)
				break;
			assert(le16toh(header.magic.v16) == JFFS2_MAGIC_BITMASK);
			assert(le32toh(header.hdr_crc.v32) ==
			       crc32_update(0, &header, offsetof(struct jffs2_unknown_node, hdr_crc)));
			length = le32toh(header.totlen.v32);
			assert(length >= sizeof(header) && length <= phys + BLOCK - pos);
			if (le16toh(header.nodetype.v16) == JFFS2_NODETYPE_DIRENT) {
				struct jffs2_raw_dirent entry;

				assert(length == sizeof(entry) + strlen("sysupgrade.tgz"));
				memcpy(&entry, nand->bytes + pos, sizeof(entry));
				assert(le32toh(entry.pino.v32) == 1 && le32toh(entry.ino.v32) == 2);
				assert(entry.type == DT_REG);
				assert(!memcmp(nand->bytes + pos + sizeof(entry),
					       "sysupgrade.tgz", entry.nsize));
			} else {
				struct jffs2_raw_inode inode;
				const uint8_t *data = nand->bytes + pos + sizeof(inode);
				size_t n;

				assert(le16toh(header.nodetype.v16) == JFFS2_NODETYPE_INODE);
				memcpy(&inode, nand->bytes + pos, sizeof(inode));
				n = le32toh(inode.dsize.v32);
				assert(n > 0 && n <= size - restored && length == sizeof(inode) + n);
				assert(le32toh(inode.isize.v32) == size);
				assert(le32toh(inode.offset.v32) == restored);
				assert(le32toh(inode.mode.m) == (S_IFREG | 0600));
				assert(le32toh(inode.data_crc.v32) == crc32_update(0, data, n));
				assert(!memcmp(data, saved + restored, n));
				restored += n;
			}
			pos += (length + 3) & ~(size_t)3;
		}
	}
	assert(restored == size);
	free(pkg.data);
	free(saved);
	puts("PASS: configuration crosses bad blocks, and readback failure prevents header commit");
}

int main(void)
{
	const unsigned int middle[] = { E2631_SLOT_ROOTFS + BLOCK };
	const unsigned int eight[] = {
		0, BLOCK, E2631_SLOT_ROOTFS, E2631_SLOT_ROOTFS + 2 * BLOCK,
		0x1000000, 0x1800000, E2631_SLOT26_BODY, E2631_SLOT26_BODY + BLOCK,
	};
	unsigned int tail_bad[E2631_SLOT26_BAD_BLOCKS + 1];

	nand = mmap(NULL, sizeof(*nand), PROT_READ | PROT_WRITE,
		    MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	assert(nand != MAP_FAILED);
	crc_init();
	test_fallback_products();
	assert(E2631_SLOT26_BODY_BLOCKS == 207 && E2631_SLOT26_BAD_BLOCKS == 16);
	for (unsigned int i = 0; i <= E2631_SLOT26_BAD_BLOCKS; i++)
		tail_bad[i] = E2631_SLOT26_BODY + i * BLOCK;

	run_case("clean 26 MiB slot", NULL, 0, NONE, E2631_SLOT26_BODY, 0, E2631_SLOT26_BODY);
	run_case("bad block inside SquashFS", middle, 1, NONE, E2631_SLOT26_BODY, 0, E2631_SLOT26_BODY + BLOCK);
	run_case("eight distributed bad blocks", eight, 8, NONE, E2631_SLOT26_BODY, 0, E2631_SLOT26_BODY + 8 * BLOCK);
	run_case("sixteen bad blocks keep the header within the physical slot", tail_bad,
		 E2631_SLOT26_BAD_BLOCKS, NONE, E2631_SLOT26_BODY, 0, E2631_SLOT26_HEADER_LIMIT);
	run_case("seventeen bad blocks leave the old slot intact", tail_bad,
		 E2631_SLOT26_BAD_BLOCKS + 1, NONE, E2631_SLOT26_BODY, 1, E2631_SLOT26_HEADER_LIMIT);
	run_case("bad-block status error before erase", NULL, 0, BAD_QUERY, E2631_SLOT26_BODY, 1, E2631_SLOT26_BODY);
	run_case("erase error leaves the replacement unselected", NULL, 0, ERASE_ERROR, E2631_SLOT26_BODY, 1, E2631_SLOT26_BODY);
	run_case("map change during erase leaves the replacement unselected", NULL, 0, MAP_CHANGE, E2631_SLOT26_BODY, 1, E2631_SLOT26_BODY);
	run_case("short body write leaves the replacement unselected", NULL, 0, BODY_SHORT, E2631_SLOT26_BODY, 1, E2631_SLOT26_BODY);
	run_case("power loss during body write leaves the replacement unselected", NULL, 0, POWER_CUT, E2631_SLOT26_BODY, 99, E2631_SLOT26_BODY);
	run_case("partial version header is erased", NULL, 0, HEADER_SHORT, E2631_SLOT26_BODY, 1, E2631_SLOT26_BODY);
	run_case("compact image needs only its actual good blocks", tail_bad,
		 E2631_SLOT26_BAD_BLOCKS + 1, NONE, SMALL_BODY, 0, SMALL_BODY);
	unsigned int exact[BLOCKS - SMALL_BODY / BLOCK];

	for (unsigned int i = 0; i < sizeof(exact) / sizeof(exact[0]); i++) {
		exact[i] = SMALL_BODY + i * BLOCK;
		/* Keep the old selector readable until preflight has succeeded. */
		if (exact[i] == OLD_HEADER)
			exact[i] = SMALL_BODY - BLOCK;
	}
	run_case("compact image fits with exactly enough good blocks", exact,
		 sizeof(exact) / sizeof(exact[0]) - 1, NONE, SMALL_BODY, 0, E2631_SLOT26_HEADER_LIMIT);
	run_case("compact image one good block short leaves the slot intact", exact,
		 sizeof(exact) / sizeof(exact[0]), NONE, SMALL_BODY, 1, E2631_SLOT26_HEADER_LIMIT);
	test_config_backup();
	munmap(nand, sizeof(*nand));
	return 0;
}
