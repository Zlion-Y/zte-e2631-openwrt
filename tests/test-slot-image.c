/* Test the whole slot write sequence with an in-memory NAND model. */
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long request, ...);
static off_t fake_seek(int fd, off_t offset, int whence);
static ssize_t fake_read(int fd, void *buffer, size_t count);
static ssize_t fake_write(int fd, const void *buffer, size_t count);
static ssize_t fake_pread(int fd, void *buffer, size_t count, off_t offset);

#define ioctl fake_ioctl
#define lseek fake_seek
#define read fake_read
#define write fake_write
#define pread fake_pread
#define main fwslot_unused_main
#include "../overlay/package/firmware/e2631-fwslot/src/e2631-fwslot.c"
#undef main
#undef ioctl
#undef lseek
#undef read
#undef write
#undef pread

enum {
	BLOCK = 1024, SLOT = BLOCK * 6, PAYLOAD = BLOCK * 2 + 117,
	BODY = BLOCK * 4, PAD = BLOCK * 3, HEADER = BLOCK * 4,
	TAIL = BLOCK * 5, DEVICE = 17,
};

static struct model {
	uint8_t flash[2 * SLOT];
	unsigned int bad_marks, writes[6], erases[6];
	unsigned int first_erase;
	bool crossed_slot;
} *flash;

static off_t current;
static off_t fail_erase, fail_write, known_bad;

static bool in_target(int fd, size_t offset, size_t count)
{
	if (fd == DEVICE && offset >= SLOT && offset <= 2 * SLOT && count <= 2 * SLOT - offset)
		return true;
	flash->crossed_slot = true;
	errno = EINVAL;
	return false;
}

static int fake_ioctl(int fd, unsigned long request, ...)
{
	va_list args;
	int result = -1;

	va_start(args, request);
	if (request == MEMGETBADBLOCK) {
		long long offset = *va_arg(args, long long *);
		result = in_target(fd, offset, BLOCK) ? offset - SLOT == known_bad : -1;
	} else if (request == MEMUNLOCK || request == MEMERASE) {
		const struct erase_info_user *erase = va_arg(args, struct erase_info_user *);
		if (in_target(fd, erase->start, erase->length) && erase->length == BLOCK) {
			result = 0;
			if (request == MEMERASE) {
				size_t offset = erase->start - SLOT;
				if (flash->first_erase == SLOT)
					flash->first_erase = offset;
				flash->erases[offset / BLOCK]++;
				if ((off_t)offset == fail_erase || (off_t)offset == known_bad) {
					result = -1;
					errno = EIO;
				} else {
					memset(flash->flash + erase->start, 0xff, BLOCK);
				}
			}
		}
	} else {
		flash->bad_marks++;
		errno = EINVAL;
	}
	va_end(args);
	return result;
}

static off_t fake_seek(int fd, off_t offset, int whence)
{
	if (whence != SEEK_SET || !in_target(fd, offset, 0))
		return -1;
	current = offset;
	return offset;
}

static ssize_t fake_pread(int fd, void *buffer, size_t count, off_t offset)
{
	if (!in_target(fd, offset, count))
		return -1;
	memcpy(buffer, flash->flash + offset, count);
	return count;
}

static ssize_t fake_read(int fd, void *buffer, size_t count)
{
	ssize_t result = fake_pread(fd, buffer, count, current);
	if (result >= 0)
		current += result;
	return result;
}

static ssize_t fake_write(int fd, const void *buffer, size_t count)
{
	const uint8_t *data = buffer;
	if (!in_target(fd, current, count) || count != BLOCK)
		return -1;
	flash->writes[(current - SLOT) / BLOCK]++;
	if (current - SLOT == fail_write)
		count /= 2;
	for (size_t i = 0; i < count; i++)
		flash->flash[current + i] &= data[i];
	current += count;
	return count;
}

static bool all_bytes(const uint8_t *data, size_t length, uint8_t value)
{
	for (size_t i = 0; i < length; i++)
		if (data[i] != value)
			return false;
	return true;
}

static void make_header(uint8_t *hdr, const uint8_t *body)
{
	uint32_t start = UBOOT_SIZE + KERNEL_MAGIC_SIZE;
	memset(hdr, 0, VER_HDR_SIZE);
	memcpy(hdr + H_INNER_MAGIC, inner_magic, sizeof(inner_magic));
	wr32(hdr, H_FW_SIZE, BODY);
	wr32(hdr, H_KERNEL_FILEOFS, 0x214 + start);
	wr32(hdr, H_KERNEL_SIZE, BLOCK - start);
	wr32(hdr, H_KERNEL_CRC, crc32(body + start, BLOCK - start));
	wr32(hdr, H_FS_FILEOFS, 0x214 + BLOCK);
	wr32(hdr, H_FS_SIZE, PAYLOAD - BLOCK);
	wr32(hdr, H_FS_CRC, crc32(body + BLOCK, PAYLOAD - BLOCK));
	wr32(hdr, H_CRC, crc32(hdr, H_CRC));
	wr32(hdr, H_CRC2, crc32(hdr, H_CRC2));
}

int main(void)
{
	struct mtd device = { .fd = DEVICE, .base = SLOT, .span = SLOT, .info.erasesize = BLOCK };
	uint8_t body[BODY], hdr[VER_HDR_SIZE];
	const struct package package = { .body = body, .body_len = BODY };
	unsigned int failures = 0;
	const struct {
		off_t erase, write, marked;
		bool success;
		unsigned int writes;
		const char *label;
	} cases[] = {
		{ -1, -1, -1, true, 4, "complete fixed-offset write" },
		{ -1, -1, PAD, true, 4, "skip a marked padding block without moving the header" },
		{ -1, -1, TAIL, true, 4, "skip a marked block beyond the header" },
		{ -1, -1, BLOCK, false, 0, "marked payload block cannot be relocated" },
		{ -1, -1, HEADER, false, 0, "marked version-header block cannot be relocated" },
		{ -1, BLOCK, -1, false, 2, "body failure leaves the header and later blocks erased" },
		{ -1, HEADER, -1, false, 4, "short header write is erased" },
		{ HEADER, -1, -1, false, 0, "old header erase failure preserves the old body" },
		{ TAIL, -1, -1, false, 0, "unmarked tail erase failure stops before publishing a new image" },
	};
	flash = mmap(NULL, sizeof(*flash), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (flash == MAP_FAILED)
		return 1;
	for (size_t i = 0; i < PAYLOAD; i++)
		body[i] = (i >> 4) ^ (i >> 10);
	memset(body + PAYLOAD, 0xff, BODY - PAYLOAD);
	make_header(hdr, body);

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		int status;
		unsigned int writes = 0;
		bool success = cases[i].success;

		memset(flash, 0, sizeof(*flash));
		memset(flash->flash, 0xa6, SLOT);
		memset(flash->flash + SLOT, 0x11, SLOT);
		memcpy(flash->flash + SLOT + HEADER, hdr, sizeof(hdr));
		flash->first_erase = SLOT;
		fail_erase = cases[i].erase;
		fail_write = cases[i].write;
		known_bad = cases[i].marked;
		fflush(NULL);
		pid_t child = fork();
		if (child < 0)
			return 1;
		if (!child) {
			write_slot_image(&device, &package, hdr);
			_exit(0);
		}
		if (waitpid(child, &status, 0) != child)
			return 1;
		for (size_t page = 0; page < 6; page++)
			writes += flash->writes[page];
		bool preflight_failed = known_bad == BLOCK || known_bad == HEADER;
		bool pass = WIFEXITED(status) && WEXITSTATUS(status) == (success ? 0 : 1) &&
			!flash->crossed_slot && !flash->bad_marks && writes == cases[i].writes &&
			flash->first_erase == (preflight_failed ? SLOT : HEADER) &&
			all_bytes(flash->flash, SLOT, 0xa6);
		if (success)
			pass = pass && !memcmp(flash->flash + SLOT, body, PAYLOAD) &&
				!memcmp(flash->flash + SLOT + HEADER, hdr, sizeof(hdr));
		else if (fail_erase == HEADER || preflight_failed)
			pass = pass && all_bytes(flash->flash + SLOT, HEADER, 0x11);
		else
			pass = pass && all_bytes(flash->flash + SLOT + HEADER, BLOCK, 0xff);
		if (fail_write == BLOCK)
			pass = pass && all_bytes(flash->flash + SLOT + 2 * BLOCK, BLOCK, 0xff);
		printf("%s: %s\n", pass ? "PASS" : "FAIL", cases[i].label);
		failures += !pass;
	}
	memset(flash, 0, sizeof(*flash));
	memset(flash->flash + SLOT + BLOCK, 0xff, SLOT - BLOCK);
	known_bad = 0;
	bool pass = !strcmp(userdata_state(&device), "blank");
	printf("%s: read-only userdata scan skips an existing bad block\n", pass ? "PASS" : "FAIL");
	failures += !pass;
	flash->flash[SLOT + BLOCK + 512] = 0;
	pass = !strcmp(userdata_state(&device), "other");
	printf("%s: read-only userdata scan preserves nonempty content\n", pass ? "PASS" : "FAIL");
	failures += !pass;
	uint8_t *ec = flash->flash + SLOT + BLOCK;
	memset(ec, 0, 64);
	memcpy(ec, "UBI#", 4);
	ec[4] = 1;
	uint32_t crc = crc32_update(0xffffffffu, ec, 60);
	for (size_t i = 0; i < 4; i++)
		ec[60 + i] = crc >> (24 - i * 8);
	pass = !strcmp(userdata_state(&device), "ubi") && !flash->bad_marks;
	printf("%s: existing UBI is recognized without writing\n", pass ? "PASS" : "FAIL");
	failures += !pass;
	munmap(flash, sizeof(*flash));
	return failures != 0;
}
