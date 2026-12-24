// SPDX-License-Identifier: GPL-2.0-only
/* Bad-block audit and userdata maintenance for the E2631. */
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <fcntl.h>
#include <mtd/mtd-user.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { BLOCK = 0x20000, PAGE = 2048, MAX_OOB = 128 };
struct repair_request {
	uint32_t offset, value; /* backup CRC or qualification mode */
};
#define E2631_RECOVER_BAD_BLOCK _IOW('M', 0xf0, struct repair_request)
#define E2631_TEST_BLOCK _IOW('M', 0xf1, struct repair_request)

static const struct region {
	const char *name;
	uint32_t start, size;
} regions[] = {
	{ "slot0",    0x00700000, 0x01c00000 },
	{ "slot1",    0x02300000, 0x01c00000 },
	{ "userdata", 0x03f00000, 0x02f00000 },
};

struct flash {
	int fd;
	struct mtd_info_user info;
};

static int sysfs_offset(int index, uint32_t expected)
{
	char path[96];
	unsigned long offset;
	int valid;

	snprintf(path, sizeof(path), "/sys/class/mtd/mtd%d/offset", index);
	FILE *file = fopen(path, "r");
	if (!file)
		return 0;
	valid = fscanf(file, "%lu", &offset) == 1 && offset == expected;
	fclose(file);
	return valid;
}

static int open_flash(struct flash *flash, const char *name, uint32_t size,
		      uint32_t offset, bool whole, bool repair)
{
	char line[256], label[128], path[64];
	unsigned int listed_size, erase_size;
	int index;
	FILE *table = fopen("/proc/mtd", "r");

	if (!table)
		return -1;
	flash->fd = -1;
	while (fgets(line, sizeof(line), table)) {
		if (sscanf(line, "mtd%d: %x %x \"%127[^\"]\"", &index, &listed_size,
			   &erase_size, label) != 4 || strcmp(label, name))
			continue;
		if (listed_size != size || erase_size != BLOCK ||
		    (whole ? index != 0 : !sysfs_offset(index, offset)))
			break;
		snprintf(path, sizeof(path), "/dev/mtd%d%s", index, repair ? "" : "ro");
		flash->fd = open(path, (repair ? O_RDWR : O_RDONLY) | O_CLOEXEC);
		if (!repair && flash->fd < 0 && errno == ENOENT) {
			snprintf(path, sizeof(path), "/dev/mtd%d", index);
			flash->fd = open(path, O_RDONLY | O_CLOEXEC);
		}
		break;
	}
	fclose(table);
	if (flash->fd < 0)
		return -1;
	if (ioctl(flash->fd, MEMGETINFO, &flash->info) < 0 ||
	    flash->info.type != MTD_NANDFLASH || flash->info.size != size ||
	    flash->info.erasesize != BLOCK || flash->info.writesize != PAGE ||
	    (flash->info.oobsize != 64 && flash->info.oobsize != MAX_OOB)) {
		close(flash->fd);
		return -1;
	}
	return 0;
}

static int raw_oob(const struct flash *flash, uint32_t offset, unsigned char *oob)
{
	struct mtd_oob_buf request = {
		.start = offset, .length = flash->info.oobsize, .ptr = oob,
	};

	if (ioctl(flash->fd, MEMREADOOB, &request) < 0)
		return -1;
	/* Legacy MEMREADOOB reports the number read in the start field. */
	if (request.start != flash->info.oobsize) {
		errno = EIO;
		return -1;
	}
	return 0;
}

/* MTDFILEMODE can succeed even when the first RAW access is rejected.
 * SkyHigh G3 exposes the spare area only with on-die ECC enabled. */
static int select_read_mode(struct flash *flash, uint32_t offset)
{
	unsigned char oob[MAX_OOB];

	if (ioctl(flash->fd, MTDFILEMODE, MTD_FILE_MODE_RAW) < 0)
		return -1;
	if (!raw_oob(flash, offset, oob))
		return 0;
	if (errno != EOPNOTSUPP ||
	    ioctl(flash->fd, MTDFILEMODE, MTD_FILE_MODE_NORMAL) < 0 ||
	    raw_oob(flash, offset, oob))
		return -1;
	fputs("RAW unavailable, using ECC-enabled data and visible OOB.\n", stderr);
	return 0;
}

static int scan(struct flash *flash, const struct region *region, uint32_t base)
{
	unsigned int marked = 0, raw_candidates = 0, query_errors = 0, raw_errors = 0;
	const bool raw = select_read_mode(flash, base) == 0;

	if (!raw)
		fprintf(stderr, "%s: raw OOB unavailable: %s\n", region->name, strerror(errno));
	for (uint32_t pos = 0; pos < region->size; pos += BLOCK) {
		int64_t offset = base + pos;
		int bad = ioctl(flash->fd, MEMGETBADBLOCK, &offset);
		unsigned char oob[3][MAX_OOB];
		bool raw_ok = raw && raw_oob(flash, offset, oob[0]) == 0 &&
			      raw_oob(flash, offset + PAGE, oob[1]) == 0 &&
			      raw_oob(flash, offset + BLOCK - PAGE, oob[2]) == 0;
		bool candidate = raw_ok && (oob[0][0] != 0xff || oob[0][1] != 0xff ||
					    oob[1][0] != 0xff || oob[1][1] != 0xff ||
					    oob[2][0] != 0xff);

		marked += bad > 0;
		query_errors += bad < 0;
		raw_errors += !raw_ok;
		raw_candidates += candidate;
		if (bad != 0 || candidate || !raw_ok) {
			printf("%s 0x%08x kernel=%s", region->name, region->start + pos,
			       bad < 0 ? "error" : bad ? "marked" : "unmarked");
			if (raw_ok)
				printf(" oob_first=%02x%02x oob_second=%02x%02x oob_last=%02x\n",
				       oob[0][0], oob[0][1], oob[1][0], oob[1][1], oob[2][0]);
			else
				puts(" oob=unavailable");
		}
	}
	printf("%s: blocks=%u kernel_marked=%u raw_candidates=%u query_errors=%u raw_errors=%u\n",
	       region->name, region->size / BLOCK, marked, raw_candidates, query_errors, raw_errors);
	return query_errors || raw_errors ? 2 : 0;
}

static int raw_page(const struct flash *flash, uint32_t offset, unsigned char *data)
{
	if (pread(flash->fd, data, PAGE, offset) != PAGE)
		return -1;
	return raw_oob(flash, offset, data + PAGE);
}

static uint32_t crc32_step(uint32_t crc, const unsigned char *data, size_t size)
{
	for (size_t i = 0; i < size; i++) {
		crc ^= data[i];
		for (unsigned int bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ ((crc & 1) ? 0xedb88320u : 0);
	}
	return crc;
}

static int repair_block(struct flash *flash, uint32_t offset, const char *path)
{
	unsigned char live[PAGE + MAX_OOB], saved[PAGE + MAX_OOB];
	size_t stride = PAGE + flash->info.oobsize;
	struct repair_request request = { offset, 0xffffffffu };
	FILE *backup = fopen(path, "rb");
	int result = 2;

	if (!backup) {
		perror(path);
		return result;
	}
	if (select_read_mode(flash, offset)) {
		perror("read mode");
		goto out;
	}
	for (uint32_t pos = 0; pos < BLOCK; pos += PAGE) {
		if (fread(saved, 1, stride, backup) != stride ||
		    raw_page(flash, offset + pos, live) < 0 || memcmp(saved, live, stride)) {
			fputs("The raw backup is incomplete or differs from this block.\n", stderr);
			goto out;
		}
		request.value = crc32_step(request.value, live, stride);
	}
	if (fgetc(backup) != EOF || ferror(backup)) {
		fputs("Expected a backup of exactly one erase block.\n", stderr);
		goto out;
	}
	if (ioctl(flash->fd, E2631_RECOVER_BAD_BLOCK, &request) < 0) {
		if (errno == ENOTRECOVERABLE) {
			fputs("Test failed, bad-block marker restored and verified.\n", stderr);
			result = 3;
		} else if (errno == EBUSY)
			fputs("Userdata is in use. Detach UBI before recovery.\n", stderr);
		else if (errno == EPERM)
			fputs("Block is not eligible: check the marker, backup, and userdata layout.\n", stderr);
		else
			perror("userdata recovery");
		goto out;
	}
	puts("Block passed both patterns and final erase verification. Run --scan again.");
	result = 0;
out:
	fclose(backup);
	return result;
}

static int backup_block(struct flash *flash, uint32_t offset)
{
	unsigned char data[PAGE + MAX_OOB];

	if (isatty(STDOUT_FILENO)) {
		fputs("Redirect stdout to a backup file before running --backup.\n", stderr);
		return 2;
	}
	if (select_read_mode(flash, offset)) {
		perror("read mode");
		return 2;
	}
	for (uint32_t pos = 0; pos < BLOCK; pos += PAGE) {
		if (raw_page(flash, offset + pos, data) < 0 ||
		    fwrite(data, 1, PAGE + flash->info.oobsize, stdout) != PAGE + flash->info.oobsize) {
			fprintf(stderr, "Incomplete backup at page +0x%x. Discard partial output.\n", pos);
			return 2;
		}
	}
	return fflush(stdout) ? 2 : 0;
}

static int qualify(struct flash *flash, const struct region *region, bool erase)
{
	/* Round up 20 expected bad blocks per 1024 for 376 PEBs. This
	 * ceiling applies only to NEW failures, never to existing markers. */
	uint32_t suspect[8];
	unsigned good = 0, skipped = 0, count = 0;

	for (uint32_t pos = 0; pos < region->size; pos += BLOCK) {
		struct repair_request req = { pos, erase };
		if (!(pos % (32 * BLOCK)))
			fprintf(stderr, "userdata: testing block %u/%u\n",
				pos / BLOCK + 1, region->size / BLOCK);
		int rc = ioctl(flash->fd, E2631_TEST_BLOCK, &req);
		if (rc < 0 || rc > 2) {
			fprintf(stderr, "userdata: test at 0x%08x failed: %s\n",
				region->start + pos, rc < 0 ? strerror(errno) : "invalid reply");
			return 2;
		}
		if (!rc) {
			good++;
			continue;
		}
		if (rc == 2) {
			fprintf(stderr, "userdata: suspect at 0x%08x\n", region->start + pos);
			if (count == sizeof(suspect) / sizeof(suspect[0])) {
				fputs("userdata: widespread failures, no new markers written\n", stderr);
				return 2;
			}
			suspect[count++] = pos;
			continue;
		}
		int64_t offset = pos;
		if (ioctl(flash->fd, MEMGETBADBLOCK, &offset) != 1) {
			fputs("userdata: bad block not excluded from MTD, aborting\n", stderr);
			return 2;
		}
		skipped++;
	}
	if (!good) {
		fputs("userdata: no verified usable blocks\n", stderr);
		return 2;
	}
	for (unsigned i = 0; i < count; i++) {
		struct repair_request req = { suspect[i], 2 };
		int64_t offset = suspect[i];
		if (ioctl(flash->fd, E2631_TEST_BLOCK, &req) != 3 ||
		    ioctl(flash->fd, MEMGETBADBLOCK, &offset) != 1) {
			fprintf(stderr, "userdata: cannot confirm retirement at 0x%08x\n",
				region->start + suspect[i]);
			return 2;
		}
		fprintf(stderr, "userdata: retired 0x%08x after repeated failure\n",
			region->start + suspect[i]);
	}
	printf("userdata: tested good=%u existing_bad=%u retired=%u\n", good, skipped, count);
	return 0;
}

int main(int argc, char **argv)
{
	const struct region *userdata = &regions[2];
	struct flash whole, partition;
	uint32_t address = 0;
	const bool repair = argc == 4 && !strcmp(argv[1], "--repair");
	int result = 0;

	if (argc == 3 && !strcmp(argv[1], "--qualify")) {
		bool erase = !strcmp(argv[2], "ERASE_USERDATA_PARTITION");
		const char *confirm = getenv("E2631_CONFIRM");
		if (erase && (!confirm || strcmp(confirm, argv[2])))
			return 2;
		if ((!erase && strcmp(argv[2], "blank")) ||
		    open_flash(&partition, userdata->name, userdata->size,
			       userdata->start, false, true) < 0)
			return 2;
		result = qualify(&partition, userdata, erase);
		close(partition.fd);
		return result;
	}
	if ((argc == 3 && !strcmp(argv[1], "--backup")) || repair) {
		char *end;
		unsigned long value = strtoul(argv[2], &end, 16);

		if (end == argv[2] || *end || value < userdata->start ||
		    value >= userdata->start + userdata->size || value % BLOCK) {
			fputs("Expected an aligned absolute userdata address.\n", stderr);
			return 2;
		}
		address = value;
	} else if (argc != 1 && (argc != 2 || strcmp(argv[1], "--scan"))) {
		fprintf(stderr, "Usage: %s [--scan | --backup 0xADDRESS > block.raw | --repair 0xADDRESS block.raw]\n", argv[0]);
		return 2;
	}
	bool stock = !repair && open_flash(&whole, "Whole flash", 0x08000000, 0, true, false) == 0;
	if (!address)
		printf("view=%s; raw_candidates are observations, not proof of false markers\n",
		       stock ? "stock-whole-flash" : "openwrt-partitions");
	for (size_t i = address ? 2 : 0; i < sizeof(regions) / sizeof(regions[0]); i++) {
		const struct region *region = &regions[i];
		struct flash *flash = stock ? &whole : &partition;
		uint32_t base = stock ? region->start : 0;

		if (!stock && open_flash(flash, region->name, region->size, region->start, false, repair) < 0) {
			fprintf(stderr, "%s: expected E2631 MTD mapping unavailable\n", region->name);
			result = 2;
			continue;
		}
		if (repair)
			result = repair_block(flash, address - region->start, argv[3]);
		else if ((!address && scan(flash, region, base)) ||
			 (address && backup_block(flash, base + address - region->start)))
			result = 2;
		if (!stock)
			close(flash->fd);
	}
	if (stock)
		close(whole.fd);
	return result;
}
