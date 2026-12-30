// SPDX-License-Identifier: GPL-2.0-only
/*
 * e2631-fwslot - select and flash the ZTE ZXHN E2631 firmware slots from Linux.
 *
 * E2631 keeps two whole-system firmware slots in SPI NAND:
 *   slot 0 @ 0x00700000 .. 0x02300000   (28 MiB)
 *   slot 1 @ 0x02300000 .. 0x03F00000   (28 MiB)
 * and the vendor bootloader (cspboot) starts the valid slot with the higher
 * version-header serial; equal serials start slot 0.  Only CRC1 of the header
 * is checked by the bootloader, and CRC1 covers [0x00:0xa4] - which is before
 * the serial - so changing the serial never invalidates it.
 *
 * Native ZWRT upgrades rewrite the running ZWRT slot through sysupgrade,
 * after checking the other slot contains an intact factory system.
 * The slot header carries the exact ZWRT identifier used by the writer.
 * The switch command checks and retitles the other slot for the next boot.
 *
 * Reads and writes stay inside the two slot windows.  Where the running system
 * maps a slot as one partition that partition is used; where it does not (the
 * vendor table only exposes the first 3.25 MiB of each slot) the whole-flash
 * device is used instead and every offset is checked against the slot.
 * Bootloader, tag, wifi and config partitions are never touched.
 */
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <mtd/mtd-user.h>

#include "e2631-slot26.h"

#define VER_HDR_SIZE	0x200
#define OUTER_HDR_SIZE	0x14
#define KERNEL_MAGIC_SIZE 32	/* 33333333 cccccccc 88888888 dddddddd + 16 x ff */
#define UBOOT_SIZE	0	/* E2631 upgrade packages carry no bootloader */

/*
 * Version header fields this tool reads or writes, relative to the start of the
 * 512-byte header. Fields it must not disturb - the upgrade keys at +0x08 and
 * +0x0c, +0xb8 which the vendor switch path wants zero, the hardware string at
 * +0x110 and the slot address table at +0x1e0 - are copied through from the
 * package untouched.
 */
#define H_VERSION	0x10
#define H_FW_SIZE	0x30	/* body size; also where the header lands when
				 * the body is block aligned, which stock is.
				 */
#define H_KERNEL_SIZE	0x34
#define H_KERNEL_FILEOFS 0x38
#define H_KERNEL_CRC	0x3c
#define H_FS_SIZE	0x40
#define H_FS_FILEOFS	0x44
#define H_FS_CRC	0x48
#define H_SLOT0		0x4c
#define H_SLOT1		0x5c
#define H_PRODUCT	0x6c
#define H_BOOT_INCLUDED 0x8c
#define H_CRC		0xa4	/* CRC32 over [0x00:0xa4] - checked by cspboot */
#define H_BUILD		0xa8
#define H_INNER_MAGIC	0xf4
#define H_SLOT_START	0x1f0
#define H_SERIAL	0x1f4
#define H_NEW		0x1f8
#define H_CRC2		0x1fc	/* CRC32 over [0x00:0x1fc] - covers the serial */

#define PRODUCT		"ZXHN E2631 V1.0.0"
#define ZWRT_SLOT_VERSION "OpenWrt ZWRT"

/* The two firmware slots, by absolute offset in the whole flash. */
static const uint32_t slot_start[2] = { 0x00700000, 0x02300000 };
static const uint32_t slot_span = E2631_SLOT_SIZE;
static const uint32_t openwrt_header_offset = 0x01500000;
static const uint32_t expanded_header_offset = 0x01b00000;
static const uint32_t openwrt_rootfs_offset = E2631_SLOT_ROOTFS;

/* Partition labels this tool expects in the board device tree. Looking up by
 * name rather than by /sys/.../offset keeps working on kernels that do not
 * export the partition offset.
 */
static const char *slot_label[2] = { "slot0", "slot1" };

static const uint8_t inner_magic[16] = {
	0x33,0x33,0x33,0x33, 0x66,0x66,0x66,0x66,
	0x99,0x99,0x99,0x99, 0xcc,0xcc,0xcc,0xcc,
};

static uint32_t crc_table[256];

static void crc_init(void)
{
	for (uint32_t i = 0; i < 256; i++) {
		uint32_t c = i;
		for (int k = 0; k < 8; k++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
		crc_table[i] = c;
	}
}

static uint32_t crc32_update(uint32_t c, const void *buf, size_t len)
{
	const uint8_t *p = buf;

	while (len--)
		c = crc_table[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c;
}

static uint32_t crc32(const void *buf, size_t len)
{
	return crc32_update(0xffffffffu, buf, len) ^ 0xffffffffu;
}

static uint32_t rd32(const uint8_t *p, size_t ofs)
{
	return p[ofs] | p[ofs + 1] << 8 | p[ofs + 2] << 16 |
	       (uint32_t)p[ofs + 3] << 24;
}

static void wr32(uint8_t *p, size_t ofs, uint32_t v)
{
	p[ofs] = v; p[ofs + 1] = v >> 8;
	p[ofs + 2] = v >> 16; p[ofs + 3] = v >> 24;
}

/* noreturn is load-bearing for the compiler, not just documentation: the
 * bounded-path checks in backup_slot_head rely on the compiler seeing that
 * the over-length branch terminates, so every snprintf fit after it is
 * provable (-Werror=format-truncation is on in the target build). */
static void __attribute__((__noreturn__)) die(const char *msg)
{
	fprintf(stderr, "e2631-fwslot: %s: %s\n", msg, strerror(errno));
	exit(1);
}

static void lock_slot_write(void)
{
	int fd = open("/tmp/.e2631-fwslot.lock", O_RDONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);

	/* Keep the lock until the command exits, including on write errors. */
	if (fd < 0 || flock(fd, LOCK_EX | LOCK_NB) < 0)
		die("cannot lock E2631 firmware slots for writing");
}

static long mtd_sysfs_u(int index, const char *attr)
{
	char path[64], buf[32];
	int fd, n;

	snprintf(path, sizeof(path), "/sys/class/mtd/mtd%d/%s", index, attr);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return -1;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	return strtol(buf, NULL, 0);
}

static void mtd_sysfs_s(int index, const char *attr, char *out, size_t len)
{
	char path[64], buf[128];
	int fd, n;

	out[0] = 0;
	snprintf(path, sizeof(path), "/sys/class/mtd/mtd%d/%s", index, attr);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	if (n && buf[n - 1] == '\n')
		buf[n - 1] = 0;
	snprintf(out, len, "%.*s", (int)(len - 1), buf);
}

/* Find the MTD partition carrying the given label. */
static int mtd_find_by_label(const char *label)
{
	DIR *d = opendir("/sys/class/mtd");
	struct dirent *e;
	int found = -1;
	char name[64];

	if (!d)
		die("open /sys/class/mtd");
	while ((e = readdir(d))) {
		int idx;

		if (sscanf(e->d_name, "mtd%d", &idx) != 1 || strchr(e->d_name, 'r'))
			continue;
		mtd_sysfs_s(idx, "name", name, sizeof(name));
		if (!strcmp(name, label)) {
			found = idx;
			break;
		}
	}
	closedir(d);
	return found;
}

/* Fallback: locate a partition by its absolute flash offset, if the kernel
 * exports it. Returns -1 when the attribute is unavailable.
 */
static int mtd_find_by_offset(uint32_t offset)
{
	DIR *d = opendir("/sys/class/mtd");
	struct dirent *e;
	int found = -1;

	if (!d)
		return -1;
	while ((e = readdir(d))) {
		int idx;

		if (sscanf(e->d_name, "mtd%d", &idx) != 1 || strchr(e->d_name, 'r'))
			continue;
		if (mtd_sysfs_u(idx, "offset") == (long)offset) {
			found = idx;
			break;
		}
	}
	closedir(d);
	return found;
}

static int slot_mtd(int slot)
{
	int idx = mtd_find_by_label(slot_label[slot]);

	if (idx < 0)
		idx = mtd_find_by_offset(slot_start[slot]);
	return idx;
}

struct mtd {
	int fd;
	struct mtd_info_user info;
	/* Every offset below is relative to the slot; base translates it. */
	uint64_t base;
	uint32_t span;
};

static void mtd_open(struct mtd *m, int index, bool writable)
{
	char path[32];

	snprintf(path, sizeof(path), "/dev/mtd%d", index);
	m->fd = open(path, writable ? O_RDWR : O_RDONLY);
	if (m->fd < 0)
		die(path);
	if (ioctl(m->fd, MEMGETINFO, &m->info) < 0)
		die("MEMGETINFO");
	m->base = 0;
	m->span = m->info.size;
}

/*
 * Turn a slot-relative offset into a device offset, and stop anything that
 * would leave the slot: through the whole-flash device an unchecked offset
 * would land in the neighbouring slot or in the bootloader.
 */
static uint64_t slot_ofs(struct mtd *m, uint64_t ofs)
{
	if (ofs >= m->span) {
		fprintf(stderr, "e2631-fwslot: offset %#llx is past the slot, refusing\n",
			(unsigned long long)ofs);
		exit(1);
	}
	return m->base + ofs;
}

static int mtd_bad_status(struct mtd *m, uint64_t ofs)
{
	long long o = slot_ofs(m, ofs);

	return ioctl(m->fd, MEMGETBADBLOCK, &o);
}

static int slot26_bad(void *ctx, unsigned int ofs)
{
	int ret = mtd_bad_status(ctx, ofs);

	return ret < 0 ? -errno : ret;
}

static int slot26_plan(struct mtd *m, struct e2631_slot26_map *map)
{
	if (m->span != E2631_SLOT_SIZE || m->info.erasesize != E2631_SLOT_ERASESIZE)
		return -EINVAL;
	return e2631_slot26_build_map(map, slot26_bad, m);
}

static int slot26_payload_plan(struct mtd *m, const uint8_t *hdr, long hpos,
			       struct e2631_slot26_map *map)
{
	const uint32_t prefix = OUTER_HDR_SIZE + VER_HDR_SIZE;

	if (m->span != E2631_SLOT_SIZE || m->info.erasesize != E2631_SLOT_ERASESIZE ||
	    hpos < 0 || (uint64_t)hpos > E2631_SLOT26_HEADER_LIMIT ||
	    rd32(hdr, H_KERNEL_FILEOFS) != prefix + KERNEL_MAGIC_SIZE ||
	    rd32(hdr, H_KERNEL_SIZE) != E2631_SLOT_ROOTFS - KERNEL_MAGIC_SIZE ||
	    rd32(hdr, H_FS_FILEOFS) != prefix + E2631_SLOT_ROOTFS)
		return -EINVAL;
	return e2631_slot26_payload_map(map, slot26_bad, m, rd32(hdr, H_FS_SIZE), hpos);
}

static void slot26_require_map(struct mtd *m, struct e2631_slot26_map *map)
{
	int ret = slot26_plan(m, map);

	if (ret > 0) {
		fprintf(stderr, "E2631 26 MiB layout allows at most %u skipped eraseblocks\n",
			E2631_SLOT26_BAD_BLOCKS);
		errno = ENOSPC;
		die("26 MiB slot exceeds the bad-block budget");
	}
	if (ret < 0) {
		errno = -ret;
		die("cannot determine the 26 MiB slot layout");
	}
}

static bool erased_bytes(const uint8_t *data, size_t len)
{
	for (size_t i = 0; i < len; i++)
		if (data[i] != 0xff)
			return false;
	return true;
}

static bool ubi_ec_header(const uint8_t *data)
{
	uint32_t stored = (uint32_t)data[60] << 24 | (uint32_t)data[61] << 16 |
			  (uint32_t)data[62] << 8 | data[63];

	return !memcmp(data, "UBI#", 4) && data[4] == 1 &&
	       crc32_update(0xffffffffu, data, 60) == stored;
}

static const char *userdata_state(struct mtd *m)
{
	uint32_t bs = m->info.erasesize;
	const char *state = "no-good-blocks";
	uint8_t *buf = malloc(bs);

	if (!buf)
		die("out of memory");
	for (uint64_t ofs = 0; ofs < m->span; ofs += bs) {
		int bad = mtd_bad_status(m, ofs);

		if (bad < 0)
			die("cannot read userdata bad-block status");
		if (bad)
			continue;
		if (pread(m->fd, buf, bs, slot_ofs(m, ofs)) != (ssize_t)bs)
			die("cannot read userdata erase block");
		if (erased_bytes(buf, bs)) {
			if (!strcmp(state, "no-good-blocks"))
				state = "blank";
			continue;
		}
		if (!ubi_ec_header(buf)) {
			state = "other";
			break;
		}
		state = "ubi";
	}
	free(buf);
	return state;
}

static int cmd_userdata_state(void)
{
	int idx = mtd_find_by_label("userdata");
	struct mtd m;

	if (idx < 0 || mtd_sysfs_u(idx, "offset") != 0x03f00000)
		errno = ENODEV, die("missing E2631 userdata partition");
	mtd_open(&m, idx, false);
	if (m.span != 0x02f00000 || m.info.erasesize < 64 ||
	    m.span % m.info.erasesize)
		errno = EINVAL, die("invalid E2631 userdata geometry");
	puts(userdata_state(&m));
	close(m.fd);
	return 0;
}

static int mtd_erase(struct mtd *m, uint64_t ofs)
{
	struct erase_info_user e = { .start = slot_ofs(m, ofs), .length = m->info.erasesize };

	ioctl(m->fd, MEMUNLOCK, &e);
	return ioctl(m->fd, MEMERASE, &e);
}

static void mtd_read(struct mtd *m, uint64_t ofs, void *buf, size_t len)
{
	if (lseek(m->fd, slot_ofs(m, ofs), SEEK_SET) < 0 ||
	    read(m->fd, buf, len) != (ssize_t)len)
		die("mtd read");
}

static void slot_read(struct mtd *m, const struct e2631_slot26_map *map,
		      uint64_t ofs, uint8_t *buf, size_t len)
{
	if (!map) {
		mtd_read(m, ofs, buf, len);
		return;
	}
	while (len) {
		size_t count = E2631_SLOT_ERASESIZE - ofs % E2631_SLOT_ERASESIZE;

		if (count > len)
			count = len;
		mtd_read(m, e2631_slot26_phys(map, ofs), buf, count);
		ofs += count;
		buf += count;
		len -= count;
	}
}

/* A device that contains the whole slot but is not the slot itself: under the
 * vendor firmware no partition spans a slot (kernel1/kernel2 cover its first
 * 3.25 MiB), and only the master flash reaches the payload and the version
 * header at the end of it.
 */
static int mtd_find_covering(uint64_t offset, uint32_t size)
{
	DIR *d = opendir("/sys/class/mtd");
	struct dirent *e;
	int found = -1;

	if (!d)
		return -1;
	while ((e = readdir(d))) {
		int idx;

		if (sscanf(e->d_name, "mtd%d", &idx) != 1 || strchr(e->d_name, 'r'))
			continue;
		if (mtd_sysfs_u(idx, "offset") == 0 &&
		    mtd_sysfs_u(idx, "size") >= (long)(offset + size)) {
			found = idx;
			break;
		}
	}
	closedir(d);
	return found;
}

/*
 * Open the slot as a window of slot_span bytes whose offsets start at zero,
 * whichever way the running system happens to map the flash. Returns the mtd
 * number, or -1 when nothing on this system reaches the slot.
 */
static int slot_open(struct mtd *m, int slot, bool writable)
{
	int idx = slot_mtd(slot);

	if (idx >= 0) {
		mtd_open(m, idx, writable);
		if (m->info.size == slot_span)
			return idx;
		close(m->fd);
	}

	idx = mtd_find_covering(slot_start[slot], slot_span);
	if (idx < 0) {
		fprintf(stderr,
			"e2631-fwslot: nothing maps slot %d (%#x + %#x) on this system.\n",
			slot, slot_start[slot], slot_span);
		return -1;
	}
	mtd_open(m, idx, writable);
	m->base = slot_start[slot];
	m->span = slot_span;
	if (writable)
		fprintf(stderr, "  slot %d reached through mtd%d (whole flash, from %#llx)\n",
			slot, idx, (unsigned long long)slot_start[slot]);
	return idx;
}

static int slot_open_or_die(struct mtd *m, int slot, bool writable)
{
	int idx = slot_open(m, slot, writable);

	if (idx < 0)
		exit(1);
	return idx;
}

/* Find this slot's version header by scanning erase blocks. Only what cspboot
 * goes by: the inner magic, then CRC1.
 */
static long slot_scan_from(struct mtd *m, uint32_t *serial, uint64_t ofs)
{
	uint8_t hdr[VER_HDR_SIZE];
	uint32_t bs = m->info.erasesize;

	for (; ofs + VER_HDR_SIZE <= m->span; ofs += bs) {
		int bad = mtd_bad_status(m, ofs);

		if (bad < 0)
			die("could not read slot bad-block status");
		if (bad)
			continue;
		mtd_read(m, ofs, hdr, sizeof(hdr));
		if (memcmp(hdr + H_INNER_MAGIC, inner_magic, 16))
			continue;
		if (crc32(hdr, H_CRC) != rd32(hdr, H_CRC))
			continue;
		if (serial)
			*serial = rd32(hdr, H_SERIAL);
		return ofs;
	}
	return -1;
}

static long slot_scan(struct mtd *m, uint32_t *serial)
{
	return slot_scan_from(m, serial, 0);
}

static uint32_t max_serial(void)
{
	uint32_t best = 0;

	for (int s = 0; s < 2; s++) {
		struct mtd m;
		uint32_t serial;

		slot_open_or_die(&m, s, false);
		if (slot_scan(&m, &serial) >= 0 && serial > best)
			best = serial;
		close(m.fd);
	}
	return best;
}

/*
 * cspboot puts the slot it booted into the kernel command line, as the trailing
 * seven fields after the literal "U-Boot":
 *   console=... mem=256M; U-Boot V1.0.0 20250325110003 0x700000 0x0 0xaf 0xa3
 * The fourth is the flash base address of the running slot.
 */
static long running_slot_offset(void)
{
	char buf[4096], tag[32], ver[32], date[64];
	unsigned long base = 0, x0 = 0, x1 = 0, x2 = 0;
	FILE *f = fopen("/proc/cmdline", "r");
	char *p;
	int n;

	if (!f)
		return -1;
	n = fread(buf, 1, sizeof(buf) - 1, f);
	fclose(f);
	if (n <= 0)
		return -1;
	buf[n] = 0;
	p = strstr(buf, "U-Boot");
	if (p) {
		if (sscanf(p, "%31s %31s %63s %lx %lx %lx %lx", tag, ver, date,
			   &base, &x0, &x1, &x2) >= 4)
			return (long)base;
		return -1;
	}

	/*
	 * OpenWrt gets here: CONFIG_CMDLINE_FORCE replaces the vendor bootargs,
	 * and this is exactly the system that has to be able to switch back.
	 * The partition the root filesystem lives on says where we are - its
	 * sysfs offset is an absolute flash offset, so it falls inside one slot.
	 *
	 * Only trust that on our own image. A vendor system without the trailer
	 * would answer with the single "rootfs" of its static table (slot A),
	 * which says nothing about the slot it really booted; the whole-slot
	 * partitions exist in the E2631 device tree and nowhere else.
	 */
	{
		int idx;
		long ofs;

		if (mtd_find_by_label("slot0") < 0)
			return -1;
		idx = mtd_find_by_label("rootfs");
		if (idx < 0)
			return -1;
		ofs = mtd_sysfs_u(idx, "offset");
		if (ofs < 0)
			return -1;
		return ofs;
	}
}

static int slot_index(long offset)
{
	int s;

	/* Range, not equality: the rootfs of a slot is not at the slot's start. */
	for (s = 0; s < 2; s++)
		if (offset >= (long)slot_start[s] && offset < (long)(slot_start[s] + slot_span))
			return s;
	return -1;
}

struct region {
	const char *fail;
	uint64_t start, len;
	uint32_t want, crc;
};

static void region_feed(struct region *r, uint64_t pos, const uint8_t *buf,
			size_t n)
{
	uint64_t lo = pos > r->start ? pos : r->start;
	uint64_t end = r->start + r->len;
	uint64_t hi = pos + n < end ? pos + n : end;

	if (lo < hi)
		r->crc = crc32_update(r->crc, buf + (lo - pos), hi - lo);
}

/*
 * Check a slot the way the header describes it: header CRCs, then the kernel
 * and root filesystem regions, read in good blocks from the start of the slot.
 * The package records file offsets; the slot only knows the distance between
 * them, so the rootfs sits at kstart + (foff - koff).
 */
static const char *slot_verify(struct mtd *m, const uint8_t *hdr)
{
	uint32_t bs = m->info.erasesize;
	uint64_t body_len = rd32(hdr, H_FW_SIZE);
	uint32_t koff = rd32(hdr, H_KERNEL_FILEOFS);
	uint32_t foff = rd32(hdr, H_FS_FILEOFS);
	uint64_t kstart = UBOOT_SIZE + KERNEL_MAGIC_SIZE;
	uint64_t pos = 0, ofs = 0, verify_len = 0;
	const char *bad = NULL;
	struct region r[2];
	uint8_t *buf;

	if (crc32(hdr, H_CRC) != rd32(hdr, H_CRC) ||
	    crc32(hdr, H_CRC2) != rd32(hdr, H_CRC2))
		return "version header CRC mismatch";
	if (foff < koff)
		return "bad firmware layout";
	if (rd32(hdr, H_BOOT_INCLUDED) != 0)
		return "package claims to update the bootloader";

	r[0] = (struct region){ "kernel CRC mismatch", kstart,
			       rd32(hdr, H_KERNEL_SIZE),
			       rd32(hdr, H_KERNEL_CRC), 0xffffffffu };
	r[1] = (struct region){ "root filesystem CRC mismatch",
			       kstart + (foff - koff), rd32(hdr, H_FS_SIZE),
			       rd32(hdr, H_FS_CRC), 0xffffffffu };
	if (body_len > m->span)
		return "bad firmware layout";
	for (int i = 0; i < 2; i++) {
		uint64_t end = r[i].start + r[i].len;

		if (end > body_len)
			return "bad firmware layout";
		if (end > verify_len)
			verify_len = end;
	}

	buf = malloc(bs);
	if (!buf)
		return "out of memory";
	while (pos < verify_len) {
		size_t n = verify_len - pos < bs ? verify_len - pos : bs;
		int status;

		if (ofs + bs > m->span) {
			bad = "payload runs past the end of the slot";
			break;
		}
		status = mtd_bad_status(m, ofs);
		if (status < 0) {
			bad = "bad-block status read error";
			break;
		}
		if (status) {
			ofs += bs;
			continue;
		}
		if (pread(m->fd, buf, n, slot_ofs(m, ofs)) != (ssize_t)n) {
			bad = "read error";
			break;
		}
		for (int i = 0; i < 2; i++)
			region_feed(&r[i], pos, buf, n);
		pos += n;
		ofs += bs;
	}
	free(buf);
	if (bad)
		return bad;
	for (int i = 0; i < 2; i++)
		if ((r[i].crc ^ 0xffffffffu) != r[i].want)
			return r[i].fail;
	return NULL;
}

static const char *slot_verify_at(struct mtd *m, const uint8_t *hdr, long hpos)
{
	if (rd32(hdr, H_FW_SIZE) == E2631_SLOT26_BODY) {
		struct e2631_slot26_map map;

		if (slot26_payload_plan(m, hdr, hpos, &map))
			return "26 MiB payload does not fit before the version header";
	}
	return slot_verify(m, hdr);
}

struct package {
	uint8_t *data;
	const uint8_t *body;
	uint32_t body_len;
};

static int write_block(struct mtd *m, uint64_t ofs, const uint8_t *buf,
		       uint8_t *readback)
{
	uint32_t bs = m->info.erasesize;
	long long offset = slot_ofs(m, ofs);
	ssize_t written;

	/* The caller has already erased the required blocks. */
	if (lseek(m->fd, offset, SEEK_SET) < 0)
		return -1;
	written = write(m->fd, buf, bs);
	if (written != (ssize_t)bs) {
		if (written >= 0)
			errno = EIO;
		fprintf(stderr, "write failed at slot offset %#llx\n", (unsigned long long)ofs);
		return -1;
	}
	if (pread(m->fd, readback, bs, offset) != (ssize_t)bs ||
	    memcmp(buf, readback, bs)) {
		errno = EIO;
		fprintf(stderr, "readback failed at slot offset %#llx\n", (unsigned long long)ofs);
		return -1;
	}
	return 0;
}

/*
 * Erase every good block of the slot, as the vendor flasher does. A header an
 * older firmware left behind would otherwise still look valid to cspboot and
 * take precedence over the new one.
 */
static void check_slot_block(struct mtd *m, uint64_t ofs)
{
	int status = mtd_bad_status(m, ofs);

	if (status < 0)
		die("cannot read required slot block status");
	if (status) {
		fprintf(stderr, "bad block at required slot offset %#llx\n",
			(unsigned long long)ofs);
		errno = ENOSPC;
		die("firmware cannot be written at the boot offsets");
	}
}

static void erase_slot(struct mtd *m, uint64_t required, uint64_t header_ofs)
{
	uint32_t bs = m->info.erasesize;
	long header = slot_scan(m, NULL);

	/* Clear the existing selector before changing any part of its body. */
	if (header >= 0 && mtd_erase(m, header) < 0)
		die("could not erase the previous version header");

	for (uint64_t ofs = 0; ofs < m->span; ofs += bs) {
		if (header >= 0 && ofs == (uint64_t)header)
			continue;
		if (!mtd_erase(m, ofs))
			continue;
		if (errno == EIO && mtd_bad_status(m, ofs) > 0) {
			if (ofs < required || ofs == header_ofs) {
				fprintf(stderr, "bad block at required slot offset %#llx\n",
					(unsigned long long)ofs);
				errno = ENOSPC;
				die("firmware cannot be written at the boot offsets");
			}
			fprintf(stderr, "skipping bad block at unused slot offset %#llx\n",
				(unsigned long long)ofs);
			continue;
		}
		fprintf(stderr, "erase failed at slot offset %#llx\n", (unsigned long long)ofs);
		die("firmware erase stopped");
	}
}

static void slot26_recheck_map(struct mtd *m, const struct e2631_slot26_map *map)
{
	struct e2631_slot26_map current;

	slot26_require_map(m, &current);
	if (memcmp(map, &current, sizeof(current))) {
		errno = EIO;
		die("bad-block map changed during the slot write");
	}
}

static void erase_slot26(struct mtd *m)
{
	const uint32_t bs = m->info.erasesize;
	bool headers[E2631_SLOT_SIZE / E2631_SLOT_ERASESIZE] = { false };
	long hpos;

	/* Invalidate every old selector before modifying its payload. */
	for (hpos = slot_scan(m, NULL); hpos >= 0;
	     hpos = slot_scan_from(m, NULL, (uint64_t)hpos + bs))
		headers[hpos / bs] = true;
	for (uint64_t ofs = 0; ofs < m->span; ofs += bs)
		if (headers[ofs / bs] && mtd_erase(m, ofs) < 0)
			die("could not erase a previous version header");
	for (uint64_t ofs = 0; ofs < m->span; ofs += bs) {
		int bad = mtd_bad_status(m, ofs);

		if (bad < 0)
			die("could not read slot bad-block status");
		if (bad || headers[ofs / bs])
			continue;
		if (mtd_erase(m, ofs) < 0)
			die("26 MiB slot erase stopped");
	}
}

static void write_slot_image(struct mtd *m, const struct package *p, const uint8_t *hdr,
			     const struct e2631_slot26_map *map)
{
	uint32_t bs = m->info.erasesize;
	uint64_t ofs = 0;
	uint64_t header_ofs = ((uint64_t)p->body_len + bs - 1) / bs * bs;
	uint64_t kernel_end = KERNEL_MAGIC_SIZE + (uint64_t)rd32(hdr, H_KERNEL_SIZE);
	uint32_t koff = rd32(hdr, H_KERNEL_FILEOFS), foff = rd32(hdr, H_FS_FILEOFS);
	uint64_t rootfs_end = KERNEL_MAGIC_SIZE + (uint64_t)(foff - koff) + rd32(hdr, H_FS_SIZE);
	uint64_t required = kernel_end > rootfs_end ? kernel_end : rootfs_end;
	uint64_t content_len = p->body_len;
	uint8_t *blk = malloc((size_t)bs * 2);
	uint8_t *readback;
	const char *why;

	if (foff < koff || required > content_len)
		errno = EINVAL, die("invalid firmware extent");
	while (content_len > required && p->body[content_len - 1] == 0xff)
		content_len--;
	if (!blk)
		die("out of memory");
	readback = blk + bs;
	if (map) {
		header_ofs = map->phys[E2631_SLOT26_BODY_BLOCKS];
		slot26_recheck_map(m, map);
		erase_slot26(m);
		slot26_recheck_map(m, map);
	} else {
		/* Legacy images need the original physical boot offsets. */
		for (uint64_t pos = 0; pos < content_len; pos += bs)
			check_slot_block(m, pos);
		check_slot_block(m, header_ofs);
		erase_slot(m, content_len, header_ofs);
	}
	for (; ofs < content_len; ofs += bs) {
		const uint8_t *chunk = p->body + ofs;
		size_t n = content_len - ofs < bs ? content_len - ofs : bs;

		if (n < bs) {
			memset(blk, 0xff, bs);
			memcpy(blk, chunk, n);
			chunk = blk;
		}
		if (write_block(m, map ? e2631_slot26_phys(map, ofs) : ofs,
				chunk, readback) < 0)
			die("firmware write stopped");
	}

	/* Verify the body as cspboot will read it before publishing the header. */
	why = slot_verify(m, hdr);
	if (why) {
		fprintf(stderr, "e2631-fwslot: body verification failed (%s)\n", why);
		exit(1);
	}
	if (map)
		slot26_recheck_map(m, map);

	memset(blk, 0xff, bs);
	memcpy(blk, hdr, VER_HDR_SIZE);
	if (write_block(m, header_ofs, blk, readback) < 0) {
		/* A partial write may still have published a valid 512-byte header. */
		if (mtd_erase(m, header_ofs) < 0)
			perror("could not clear the failed version header");
		errno = EIO;
		die("version header write stopped");
	}
	free(blk);
}

/* Rewrite one slot header with a new serial: erase the block, write it whole.
 * NAND can only turn bits off, so an in-place write would land as the AND of
 * old and new - which is exactly how the vendor's own switch command breaks.
 */
static int retitle_slot(int slot, uint32_t serial)
{
	struct mtd m;
	long hpos;
	uint32_t got;
	int idx;
	uint8_t hdr[VER_HDR_SIZE];
	uint8_t old[VER_HDR_SIZE];
	const char *why;

	/*
	 * Refuse to touch a slot this system only reaches through the whole flash.
	 * Under the vendor firmware its 4.1.25 MTD stack reads data written by our
	 * kernel with a different ECC/bad-block layout, so the scan can hand back
	 * another slot's header - and bumping "the" header it found then writes a
	 * valid-looking copy into the target slot, where cspboot prefers it over
	 * the real one and falls back. Seen on hardware on 2026-10-13. Switching is
	 * only dependable from OpenWrt, where each slot is its own partition.
	 */
	idx = slot_open(&m, slot, true);
	if (idx < 0)
		return 1;
	if (m.base != 0) {
		fprintf(stderr,
			"e2631-fwslot: this system has no slot%d partition, so its header cannot be "
			"located reliably; switch slots from OpenWrt instead\n", slot);
		close(m.fd);
		return 1;
	}
	hpos = slot_scan(&m, &got);
	if (hpos < 0) {
		fprintf(stderr, "e2631-fwslot: slot %d holds no valid firmware header\n", slot);
		close(m.fd);
		return 1;
	}
	mtd_read(&m, hpos, hdr, sizeof(hdr));
	memcpy(old, hdr, sizeof(old));

	/* cspboot does not fall back: never point it at a broken slot. */
	why = slot_verify_at(&m, hdr, hpos);
	if (why) {
		fprintf(stderr, "e2631-fwslot: slot %d is damaged (%s), not switching\n",
			slot, why);
		close(m.fd);
		return 1;
	}

	wr32(hdr, H_SERIAL, serial);
	/* H_CRC covers [0:0xa4] and is unaffected; H_CRC2 covers the serial. */
	wr32(hdr, H_CRC2, crc32(hdr, H_CRC2));

	/*
	 * Rewrite the header block as read-modify-write. The live vendor image
	 * has data directly after the 512-byte header inside the same erase
	 * block (0x3860200 reads back full of bytes, not erased), so writing
	 * "header + 0xff" would throw that away. NAND needs an erase before it
	 * can be written, which is why the block is read first.
	 */
	{
		uint8_t *blk = malloc(m.info.erasesize);

		if (!blk)
			die("out of memory");
		mtd_read(&m, hpos, blk, m.info.erasesize);
		memcpy(blk, hdr, VER_HDR_SIZE);
		if (mtd_erase(&m, hpos) < 0)
			die("erase header block");
		if (lseek(m.fd, slot_ofs(&m, hpos), SEEK_SET) < 0 ||
		    write(m.fd, blk, m.info.erasesize) != (ssize_t)m.info.erasesize)
			die("write header");

		/*
		 * Read it back and put the original block back if the header
		 * does not verify. This is the rollback path: a damaged header
		 * here costs the boot loader its way back to the stock slot,
		 * and nothing falls back on its own.
		 */
		mtd_read(&m, hpos, hdr, sizeof(hdr));
		why = slot_verify_at(&m, hdr, hpos);
		if (why) {
			fprintf(stderr, "e2631-fwslot: slot %d header reads back damaged (%s)\n",
				slot, why);
			memcpy(blk, old, VER_HDR_SIZE);
			if (mtd_erase(&m, hpos) == 0 &&
			    lseek(m.fd, slot_ofs(&m, hpos), SEEK_SET) >= 0 &&
			    write(m.fd, blk, m.info.erasesize) == (ssize_t)m.info.erasesize)
				fprintf(stderr, "e2631-fwslot: original header restored, "
					"slot %d left as it was\n", slot);
			else
				fprintf(stderr, "e2631-fwslot: RESTORE FAILED - slot %d needs "
					"its header rebuilt by hand\n", slot);
			free(blk);
			close(m.fd);
			return 1;
		}
		free(blk);
	}
	close(m.fd);
	printf("ok: slot %d header at %#lx now serial %u\n", slot,
	       (unsigned long)hpos, serial);
	return 0;
}

enum slot_identity {
	ID_EMPTY,	/* nothing that reads back as a valid header */
	ID_VENDOR,	/* "V1.0.0.*" - the factory scheme */
	ID_OURS,	/* exact ZWRT slot identifier */
	ID_UNKNOWN,	/* a valid header of some other provenance */
};

static enum slot_identity header_identity(const uint8_t *hdr)
{
	if (memcmp(hdr + H_INNER_MAGIC, inner_magic, 16))
		return ID_EMPTY;
	if (crc32(hdr, H_CRC) != rd32(hdr, H_CRC))
		return ID_EMPTY;
	if (!memcmp(hdr + H_VERSION, ZWRT_SLOT_VERSION, sizeof(ZWRT_SLOT_VERSION)))
		return ID_OURS;
	if (!strncmp((const char *)hdr + H_VERSION, "V1.0.0.", 7))
		return ID_VENDOR;
	return ID_UNKNOWN;
}

static const char *identity_name(enum slot_identity id)
{
	switch (id) {
	case ID_EMPTY:   return "empty";
	case ID_VENDOR:  return "vendor image";
	case ID_OURS:    return "our image";
	case ID_UNKNOWN: return "unidentified image";
	}
	return "unknown";
}

/* What a slot holds, decided without opening it for writing.  `intact` means
 * the header verifies the way cspboot checks it AND the body matches the
 * CRCs the header records.
 */
struct slot_state {
	bool known;		/* a device reaches the slot at all */
	enum slot_identity identity;
	bool intact;
	long hpos;
	uint8_t hdr[VER_HDR_SIZE];
	const char *damage;	/* slot_verify() verdict when not intact */
};

static void slot_state_read(int s, struct slot_state *st)
{
	struct mtd m;
	long hpos;

	memset(st, 0, sizeof(*st));
	if (slot_open(&m, s, false) < 0)
		return;
	st->known = true;
	hpos = slot_scan(&m, NULL);
	st->hpos = hpos;
	if (hpos >= 0) {
		mtd_read(&m, hpos, st->hdr, sizeof(st->hdr));
		st->identity = header_identity(st->hdr);
		st->damage = slot_verify_at(&m, st->hdr, hpos);
		st->intact = st->identity != ID_EMPTY && !st->damage;
	}
	close(m.fd);
}

static const char *upgrade_guard(const struct slot_state *other)
{
	if (!other->known)
		return "cannot read the factory fallback slot";
	if (other->identity != ID_VENDOR)
		return "the other slot does not contain a factory system";
	if (!other->intact)
		return "the factory fallback slot failed integrity verification";
	return NULL;
}

static uint32_t native_be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 |
	       (uint32_t)p[2] << 8 | p[3];
}

static FILE *native_open_image(const char *path, const char *member, pid_t *pid)
{
	int output[2];

	*pid = 0;
	if (!member)
		return fopen(path, "rb");
	if (pipe(output) < 0)
		die("could not create a native image pipe");
	*pid = fork();
	if (*pid < 0)
		die("could not start tar");
	if (*pid == 0) {
		close(output[0]);
		if (dup2(output[1], STDOUT_FILENO) < 0)
			_exit(126);
		close(output[1]);
		execlp("tar", "tar", "-xOf", path, member, (char *)NULL);
		_exit(127);
	}
	close(output[1]);
	return fdopen(output[0], "rb");
}

struct installed_region {
	struct mtd *m;
	uint64_t offset;
	size_t size;
	const struct e2631_slot26_map *map;
};

static void native_compare(const struct installed_region *region, size_t offset,
			   const uint8_t *data, size_t size)
{
	uint8_t installed[4096];

	if (!region || offset >= region->size)
		return;
	if (size > region->size - offset)
		size = region->size - offset;
	while (size) {
		size_t count = size < sizeof(installed) ? size : sizeof(installed);

		slot_read(region->m, region->map, region->offset + offset, installed, count);
		if (memcmp(installed, data, count)) {
			errno = EINVAL;
			die("slot identity recovery requires reinstalling the exact running ZWRT image");
		}
		data += count;
		offset += count;
		size -= count;
	}
}

static size_t native_read_image(const char *path, const char *member, uint8_t *body,
			       uint8_t *header, size_t header_len, size_t limit,
			       uint32_t *payload_crc, const struct installed_region *region)
{
	uint8_t chunk[32 * 1024];
	uint32_t crc = 0xffffffffu;
	size_t len = header_len;
	pid_t pid, result;
	FILE *f = native_open_image(path, member, &pid);
	int status;

	if (!f)
		die(path);
	if (fread(header, 1, header_len, f) != header_len)
		die("invalid native image header");
	native_compare(region, 0, header, header_len);
	if (body)
		memcpy(body, header, header_len);
	while (len < limit) {
		size_t count = limit - len < sizeof(chunk) ? limit - len : sizeof(chunk);

		count = fread(chunk, 1, count, f);
		if (!count)
			break;
		native_compare(region, len, chunk, count);
		if (payload_crc)
			crc = crc32_update(crc, chunk, count);
		if (body)
			memcpy(body + len, chunk, count);
		len += count;
	}
	if ((region && len < region->size) || fgetc(f) != EOF || ferror(f))
		die("invalid native image size or read failure");
	fclose(f);
	if (pid) {
		do {
			result = waitpid(pid, &status, 0);
		} while (result < 0 && errno == EINTR);
		if (result < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
			die("could not extract native image member");
	}
	if (payload_crc)
		*payload_crc = crc ^ 0xffffffffu;
	return len;
}

/* Native OpenWrt slot updates inherit the running OpenWrt slot's header.
 * No vendor upload package is generated. The legacy boot CRC fields describe
 * the new payload; old data is left on the other slot and in userdata.
 */
static int cmd_native(const char *kernel, const char *rootfs, bool check,
		      uint32_t header_offset)
{
	static const uint8_t marker[16] = {
		0x33, 0x33, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xcc,
		0x88, 0x88, 0x88, 0x88, 0xdd, 0xdd, 0xdd, 0xdd,
	};
	const size_t kmax = openwrt_rootfs_offset - KERNEL_MAGIC_SIZE;
	const size_t rmax = header_offset - openwrt_rootfs_offset;
	const size_t block = E2631_SLOT_ERASESIZE;
	const size_t kofs = OUTER_HDR_SIZE + VER_HDR_SIZE + KERNEL_MAGIC_SIZE;
	const char *board = header_offset == E2631_SLOT26_BODY ? "zte_zxhn-e2631-26m" :
			    header_offset == expanded_header_offset ? "zte_zxhn-e2631-27m" :
			    "zte_zxhn-e2631";
	struct slot_state current, fallback;
	struct package p = { .body_len = header_offset };
	uint8_t hdr[VER_HDR_SIZE], uimage[64], squashfs[96], *k = NULL, *rf = NULL;
	size_t klen, rlen, rend;
	uint64_t used;
	uint32_t payload_crc, kernel_crc, serial;
	struct mtd m;
	struct installed_region existing_kernel, existing_root;
	struct e2631_slot26_map map;
	const struct e2631_slot26_map *read_map = NULL, *write_map = NULL;
	char member[64];
	bool recover_identity;
	int running = slot_index(running_slot_offset());

	if (running < 0)
		die("native upgrade cannot identify the running slot");
	slot_state_read(running, &current);
	slot_state_read(running ^ 1, &fallback);
	/* Only a byte-identical native reinstall can repair the identity of
	 * a running ZWRT payload carrying a factory display version.
	 */
	recover_identity = header_offset != openwrt_header_offset && !rootfs &&
		current.identity == ID_VENDOR &&
		rd32(current.hdr, H_FW_SIZE) == header_offset;
	if (!current.intact || (current.identity != ID_OURS && !recover_identity) ||
	    memcmp(current.hdr + H_PRODUCT, PRODUCT, sizeof(PRODUCT) - 1) ||
	    rd32(current.hdr, H_BOOT_INCLUDED) ||
	    (rd32(current.hdr, H_FW_SIZE) != openwrt_header_offset &&
	     rd32(current.hdr, H_FW_SIZE) != expanded_header_offset &&
	     rd32(current.hdr, H_FW_SIZE) != E2631_SLOT26_BODY) ||
	    rd32(current.hdr, H_KERNEL_FILEOFS) != kofs ||
	    rd32(current.hdr, H_FS_FILEOFS) != OUTER_HDR_SIZE + VER_HDR_SIZE + openwrt_rootfs_offset ||
	    rd32(current.hdr, H_SLOT0) != slot_start[0] ||
	    rd32(current.hdr, H_SLOT1) != slot_start[1])
		die("native upgrade requires an intact existing E2631 ZWRT slot");
	if (upgrade_guard(&fallback))
		die("native upgrade requires an intact factory fallback slot");

	slot_open_or_die(&m, running, false);
	if (m.base || m.info.size != slot_span || m.info.erasesize != block)
		die("native upgrade requires a whole E2631 slot partition");
	if (rd32(current.hdr, H_FW_SIZE) == E2631_SLOT26_BODY) {
		if (slot26_payload_plan(&m, current.hdr, current.hpos, &map))
			die("cannot map the running 26 MiB payload");
		read_map = &map;
	}
	slot_read(&m, read_map, KERNEL_MAGIC_SIZE, uimage, sizeof(uimage));
	slot_read(&m, read_map, openwrt_rootfs_offset, squashfs, sizeof(squashfs));
	if (native_be32(uimage) != 0x27051956 || memcmp(squashfs, "hsqs", 4))
		die("running slot does not contain an OpenWrt uImage and SquashFS");
	if (recover_identity) {
		uint64_t running_fs_size = rd32(squashfs, 40) | (uint64_t)rd32(squashfs, 44) << 32;
		uint32_t running_kernel_size = native_be32(uimage + 12);

		if ((!read_map && current.hpos != (long)header_offset) ||
		    rd32(current.hdr, H_SLOT_START) != slot_start[running] ||
		    running_kernel_size < 1 || running_kernel_size > kmax - sizeof(uimage) ||
		    running_fs_size < sizeof(squashfs) || running_fs_size >= rmax)
			die("running slot geometry is invalid for identity recovery");
		existing_kernel = (struct installed_region){&m, KERNEL_MAGIC_SIZE,
							    running_kernel_size + sizeof(uimage),
							    read_map};
		existing_root = (struct installed_region){&m, openwrt_rootfs_offset,
							  (size_t)running_fs_size, read_map};
	}

	if (!check) {
		p.body = p.data = malloc(p.body_len);
		if (!p.body)
			die("native slot buffer allocation failed");
		k = p.data + KERNEL_MAGIC_SIZE;
		rf = p.data + openwrt_rootfs_offset;
		memset(p.data, 0xff, p.body_len);
		memcpy(p.data, marker, sizeof(marker));
	}

	snprintf(member, sizeof(member), "sysupgrade-%s/kernel", board);
	klen = native_read_image(kernel, rootfs ? NULL : member,
				 k, uimage, sizeof(uimage), kmax, &payload_crc,
				 recover_identity ? &existing_kernel : NULL);
	if (native_be32(uimage) != 0x27051956 ||
	    native_be32(uimage + 12) != klen - sizeof(uimage) ||
	    native_be32(uimage + 16) != 0x40008000 ||
	    native_be32(uimage + 20) != 0x40008000 ||
	    memcmp(uimage + 28, "\005\002\002\000", 4) ||
	    native_be32(uimage + 24) != payload_crc)
		die("invalid persistent ARM uImage payload");
	if ((!memcmp(uimage + 32, "E2631-slot26", sizeof("E2631-slot26"))) !=
	    (header_offset == E2631_SLOT26_BODY))
		die("persistent kernel and slot layout do not match");
	kernel_crc = native_be32(uimage + 4);
	memset(uimage + 4, 0, 4);
	if (kernel_crc != crc32(uimage, sizeof(uimage)))
		die("invalid persistent uImage header CRC");
	if (!check)
		memset(k + klen, 0, kmax - klen);

	snprintf(member, sizeof(member), "sysupgrade-%s/root", board);
	rlen = native_read_image(rootfs ? rootfs : kernel, rootfs ? NULL : member,
				 rf, squashfs, sizeof(squashfs), rmax, NULL,
				 recover_identity ? &existing_root : NULL);
	if (memcmp(squashfs, "hsqs", 4))
		die("native rootfs must be SquashFS");
	used = rd32(squashfs, 40) | (uint64_t)rd32(squashfs, 44) << 32;
	if (used < sizeof(squashfs) || used > rlen)
		die("invalid SquashFS extent");
	rend = ((size_t)used + block - 1) / block * block;
	if (rend > rmax - block || rlen > rend)
		die("native image leaves insufficient room for the internal overlay");
	if (recover_identity) {
		if (klen != existing_kernel.size || used != existing_root.size)
			die("slot identity recovery requires the same kernel and SquashFS lengths");
		puts("Slot identity recovery: native kernel and SquashFS match the installed image");
	}
	close(m.fd);

	slot_open_or_die(&m, running, !check);
	if (m.base || m.info.size != slot_span || m.info.erasesize != block)
		die("native upgrade requires a whole E2631 slot partition");
	if (header_offset == E2631_SLOT26_BODY) {
		slot26_require_map(&m, &map);
		write_map = &map;
	} else {
		for (uint64_t pos = 0; pos < openwrt_rootfs_offset + rend; pos += block)
			check_slot_block(&m, pos);
		check_slot_block(&m, header_offset);
	}

	if (!check) {
		memcpy(hdr, current.hdr, sizeof(hdr));
		memset(hdr + H_VERSION, 0, 32);
		memcpy(hdr + H_VERSION, ZWRT_SLOT_VERSION, sizeof(ZWRT_SLOT_VERSION) - 1);
		wr32(hdr, H_FW_SIZE, header_offset);
		wr32(hdr, H_KERNEL_FILEOFS, kofs);
		wr32(hdr, H_KERNEL_SIZE, kmax);
		wr32(hdr, H_KERNEL_CRC, crc32(k, kmax));
		wr32(hdr, H_FS_FILEOFS, OUTER_HDR_SIZE + VER_HDR_SIZE + openwrt_rootfs_offset);
		wr32(hdr, H_FS_SIZE, rend);
		wr32(hdr, H_FS_CRC, crc32(rf, rend));
		wr32(hdr, H_CRC, crc32(hdr, H_CRC));

		serial = max_serial();
		if (serial == UINT32_MAX)
			die("cannot select a greater slot serial");
		wr32(hdr, H_SLOT_START, slot_start[running]);
		wr32(hdr, H_SERIAL, serial + 1);
		wr32(hdr, H_NEW, 1);
		wr32(hdr, H_CRC2, crc32(hdr, H_CRC2));
		write_slot_image(&m, &p, hdr, write_map);
	}
	close(m.fd);
	free(p.data);
	printf("E2631 native slot %d: %s\n", running, check ? "preflight passed" : "write verified");
	return 0;
}

/* Read-only prerequisite for sysupgrade: the running slot must be known, and
 * the other slot must hold the intact vendor fallback an in-place upgrade
 * relies on.  Exit code 0 prints the state; anything else refuses before
 * sysupgrade takes the system apart.
 */
static int cmd_upgrade_check(void)
{
	struct slot_state states[2];
	int running;
	const char *why;

	running = slot_index(running_slot_offset());
	if (running < 0)
		die("upgrade-check: cannot tell which slot is running, from "
		    "/proc/cmdline or from the rootfs partition; refusing to update");
	slot_state_read(running ^ 1, &states[running ^ 1]);
	why = upgrade_guard(&states[running ^ 1]);
	if (why) {
		fprintf(stderr, "e2631-fwslot: slot %d currently holds: %s%s%s\n",
			running ^ 1,
			states[running ^ 1].known
				? identity_name(states[running ^ 1].identity)
				: "unreachable",
			states[running ^ 1].intact ? " (intact)" : "",
			states[running ^ 1].damage ? " (damaged body)" : "");
		die(why);
	}
	printf("ok: running slot %d with an intact vendor fallback in slot %d\n",
	       running, running ^ 1);
	return 0;
}

/* The original web UI does not call this check. Run in the original kernel
 * before its flasher is started so the NAND bad-block view matches.
 */
static int cmd_slot26_check_target(void)
{
	struct e2631_slot26_map map;
	struct slot_state stock;
	struct mtd m;
	int running = slot_index(running_slot_offset());

	if (running < 0 || slot_mtd(0) >= 0 || slot_mtd(1) >= 0)
		die("cannot identify the running stock slot");
	slot_state_read(running, &stock);
	if (stock.identity != ID_VENDOR || !stock.intact)
		die("26 MiB first-install preflight requires an intact running stock slot");
	slot_open_or_die(&m, running ^ 1, false);
	slot26_require_map(&m, &map);
	close(m.fd);
	printf("E2631 target slot %d: %u skipped blocks, physical header offset %#x\n",
	       running ^ 1, (map.phys[E2631_SLOT26_BODY_BLOCKS] - E2631_SLOT26_BODY) /
	       E2631_SLOT_ERASESIZE, map.phys[E2631_SLOT26_BODY_BLOCKS]);
	return 0;
}

static int cmd_switch(void)
{
	int running = slot_index(running_slot_offset());

	if (running < 0)
		errno = ENODEV, die("cannot tell which slot is running from /proc/cmdline");
	return retitle_slot(running ^ 1, max_serial() + 1);
}

static int cmd_boot(int slot)
{
	if (slot < 0 || slot > 1)
		die("bad slot number");
	return retitle_slot(slot, max_serial() + 1);
}

struct slot_info {
	int mtd;
	bool whole;		/* the partition is the slot, not a view of it */
	bool valid;
	long hpos;
	uint8_t hdr[VER_HDR_SIZE];
	const char *broken;
};

static void slot_info_read(int s, struct slot_info *si)
{
	struct mtd m;
	uint32_t serial;

	memset(si, 0, sizeof(*si));
	si->mtd = slot_open(&m, s, false);
	if (si->mtd < 0)
		return;
	si->whole = m.base == 0;
	si->hpos = slot_scan(&m, &serial);
	if (si->hpos >= 0) {
		si->valid = true;
		mtd_read(&m, si->hpos, si->hdr, sizeof(si->hdr));
		si->broken = slot_verify_at(&m, si->hdr, si->hpos);
	}
	close(m.fd);
}

static int next_slot(const struct slot_info *si)
{
	int best = -1;

	for (int s = 0; s < 2; s++) {
		if (!si[s].valid || si[s].broken)
			continue;
		if (best < 0 || rd32(si[s].hdr, H_SERIAL) > rd32(si[best].hdr, H_SERIAL))
			best = s;
	}
	return best;
}

static void json_str(const uint8_t *s, size_t max)
{
	putchar('"');
	for (size_t i = 0; i < max && s[i]; i++) {
		if (s[i] == '"' || s[i] == '\\')
			printf("\\%c", s[i]);
		else if (s[i] < 0x20 || s[i] >= 0x7f)
			printf("\\u%04x", s[i]);
		else
			putchar(s[i]);
	}
	putchar('"');
}

static int cmd_info(bool json)
{
	int running = slot_index(running_slot_offset());
	struct slot_info si[2];
	int next;

	for (int s = 0; s < 2; s++)
		slot_info_read(s, &si[s]);
	next = next_slot(si);

	if (json) {
		printf("{\"running\":%d,\"next\":%d,\"slots\":[", running, next);
		for (int s = 0; s < 2; s++) {
			printf("%s{\"slot\":%d,\"mtd\":%d,\"partition_is_slot\":%s,\"valid\":%s,\"intact\":%s",
			       s ? "," : "", s, si[s].mtd, si[s].whole ? "true" : "false",
			       si[s].valid ? "true" : "false",
			       si[s].valid && !si[s].broken ? "true" : "false");
			if (si[s].valid) {
				printf(",\"serial\":%u,\"header_at\":\"0x%lx\",\"version\":",
				       rd32(si[s].hdr, H_SERIAL),
				       (unsigned long)si[s].hpos);
				json_str(si[s].hdr + H_VERSION, 32);
				printf(",\"build\":");
				json_str(si[s].hdr + H_BUILD, 16);
				printf(",\"product\":");
				json_str(si[s].hdr + H_PRODUCT, 52);
				if (si[s].broken) {
					printf(",\"damage\":");
					json_str((const uint8_t *)si[s].broken,
						 strlen(si[s].broken));
				}
			}
			printf("}");
		}
		printf("]}\n");
		return 0;
	}

	printf("running slot: %d\n", running);
	for (int s = 0; s < 2; s++) {
		printf("slot %d: base %#x span %#x mtd%d", s, slot_start[s],
		       slot_span, si[s].mtd);
		if (si[s].mtd < 0) {
			printf(" (no device reaches the slot)\n");
			continue;
		}
		if (!si[s].whole)
			printf(" (viewed through the whole-flash mtd)");
		if (!si[s].valid) {
			printf(" (no valid version header)\n");
			continue;
		}
		printf(" header@%#lx serial=%u version=\"%.32s\"%s%s%s\n",
		       (unsigned long)si[s].hpos, rd32(si[s].hdr, H_SERIAL),
		       (const char *)si[s].hdr + H_VERSION,
		       s == running ? " [running]" : "",
		       s == next ? " [next boot]" : "",
		       si[s].broken ? "" : "");
		if (si[s].broken)
			printf("       damaged: %s (cspboot will not be pointed here)\n",
			       si[s].broken);
	}
	return 0;
}

int main(int argc, char **argv)
{
	crc_init();
	if (argc == 2 && !strcmp(argv[1], "userdata-state"))
		return cmd_userdata_state();
	if ((argc == 3 || argc == 4) &&
	    (!strcmp(argv[1], "native-check") || !strcmp(argv[1], "native-upgrade"))) {
		bool check = !strcmp(argv[1], "native-check");

		if (!check)
			lock_slot_write();
		if (argc == 4 && !strcmp(argv[2], "--26m"))
			return cmd_native(argv[3], NULL, check, E2631_SLOT26_BODY);
		if (argc == 4 && !strcmp(argv[2], "--27m"))
			return cmd_native(argv[3], NULL, check, expanded_header_offset);
		return cmd_native(argv[2], argv[3], check, openwrt_header_offset);
	}
	if (argc == 2 && !strcmp(argv[1], "upgrade-check"))
		return cmd_upgrade_check();
	if (argc == 2 && !strcmp(argv[1], "slot26-check-target"))
		return cmd_slot26_check_target();
	if (argc == 2 && !strcmp(argv[1], "switch")) {
		lock_slot_write();
		return cmd_switch();
	}
	if (argc == 3 && !strcmp(argv[1], "boot")) {
		lock_slot_write();
		return cmd_boot(atoi(argv[2]));
	}
	if (argc == 2 && !strcmp(argv[1], "info"))
		return cmd_info(false);
	if (argc == 3 && !strcmp(argv[1], "info") && !strcmp(argv[2], "-j"))
		return cmd_info(true);

	fprintf(stderr,
		"usage: e2631-fwslot native-check [--26m|--27m] <sysupgrade.tar>    verify the image and slot prerequisites\n"
		"       e2631-fwslot native-upgrade [--26m|--27m] <sysupgrade.tar>  update from the sysupgrade RAMFS\n"
		"       e2631-fwslot upgrade-check                  verify the factory fallback slot\n"
		"       e2631-fwslot slot26-check-target             check the inactive slot from stock\n"
		"       e2631-fwslot switch                         verify and select the other slot\n"
		"       e2631-fwslot boot <0|1>                     verify and select the named slot\n"
		"       e2631-fwslot info [-j]                      show both slots\n"
		"       e2631-fwslot userdata-state                 inspect the userdata partition\n");
	return 1;
}
