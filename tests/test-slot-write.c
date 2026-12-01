/* Exercise the fixed-offset write path without an MTD device. */
#include <stdarg.h>
#include <sys/ioctl.h>
#include <unistd.h>

static int fake_ioctl(int fd, unsigned long request, ...);
static off_t fake_seek(int fd, off_t offset, int whence);
static ssize_t fake_write(int fd, const void *data, size_t length);
static ssize_t fake_pread(int fd, void *data, size_t length, off_t offset);

#define ioctl fake_ioctl
#define lseek fake_seek
#define write fake_write
#define pread fake_pread
#define main fwslot_unused_main
#include "../overlay/package/firmware/e2631-fwslot/src/e2631-fwslot.c"
#undef main
#undef ioctl
#undef lseek
#undef write
#undef pread

enum fault { NONE, SEEK_ERROR, SHORT_WRITE, WRONG_DATA, SHORT_READ };
static enum fault fault;
static unsigned int writes, reads;
static bool wrong_operation;
static unsigned char programmed[32];

static int fake_ioctl(int fd, unsigned long request, ...)
{
	(void)fd;
	wrong_operation = true;
	if (request == MEMGETINFO) {
		va_list arguments;
		struct mtd_info_user *info;

		va_start(arguments, request);
		info = va_arg(arguments, struct mtd_info_user *);
		va_end(arguments);
		*info = (struct mtd_info_user){ .size = 96, .erasesize = 32 };
		return 0;
	}
	errno = EINVAL;
	return -1;
}

static off_t fake_seek(int fd, off_t offset, int whence)
{
	if (fd != 17 || offset != 32 || whence != SEEK_SET)
		wrong_operation = true;
	if (fault == SEEK_ERROR) {
		errno = EIO;
		return -1;
	}
	return offset;
}

static ssize_t fake_write(int fd, const void *data, size_t length)
{
	writes++;
	if (fd != 17 || length != sizeof(programmed)) {
		wrong_operation = true;
		return -1;
	}
	memcpy(programmed, data, length);
	return fault == SHORT_WRITE ? (ssize_t)length - 1 : (ssize_t)length;
}

static ssize_t fake_pread(int fd, void *data, size_t length, off_t offset)
{
	reads++;
	if (fd != 17 || offset != 32 || length != sizeof(programmed)) {
		wrong_operation = true;
		return -1;
	}
	memcpy(data, programmed, length);
	if (fault == WRONG_DATA)
		((uint8_t *)data)[0] ^= 1;
	return fault == SHORT_READ ? (ssize_t)length - 1 : (ssize_t)length;
}

int main(void)
{
	struct mtd device = { .fd = 17, .span = 96, .info.erasesize = 32 };
	const uint8_t body[32] = { 0x5a };
	uint8_t readback[32];
	unsigned int failures = 0;
	const struct {
		enum fault fault;
		unsigned int writes, reads;
		const char *label;
	} cases[] = {
		{ NONE, 1, 1, "fixed-offset write and readback" },
		{ SEEK_ERROR, 0, 0, "seek failure stops before writing" },
		{ SHORT_WRITE, 1, 0, "short write stops at the same block" },
		{ WRONG_DATA, 1, 1, "corrupted readback stops at the same block" },
		{ SHORT_READ, 1, 1, "short readback stops at the same block" },
	};
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		fault = cases[i].fault;
		writes = reads = 0;
		wrong_operation = false;
		int result = write_block(&device, 32, body, readback);
		bool passed = !wrong_operation && ((result == 0) == (fault == NONE)) &&
			writes == cases[i].writes && reads == cases[i].reads;

		printf("%s: %s\n", passed ? "PASS" : "FAIL", cases[i].label);
		failures += !passed;
	}
	return failures != 0;
}
