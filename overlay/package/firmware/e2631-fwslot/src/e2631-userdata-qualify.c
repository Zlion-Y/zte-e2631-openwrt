// SPDX-License-Identifier: GPL-2.0-only
/* Internal block qualification stage of e2631-userdata-init --rebuild. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define E2631_QUALIFY_USERDATA_BLOCK _IOW('M', 0xf2, uint32_t)

enum { USERDATA_START = 0x03f00000, USERDATA_SIZE = 0x02f00000, BLOCK = 0x20000 };

int main(int argc, char **argv)
{
	unsigned int passed = 0, recovered = 0, skipped = 0, unconfirmed = 0;
	int fd;

	if (argc != 2) {
		fputs("Run e2631-userdata-init --rebuild.\n", stderr);
		return 2;
	}
	fd = open(argv[1], O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(argv[1]);
		return 2;
	}
	for (uint32_t offset = 0; offset < USERDATA_SIZE; offset += BLOCK) {
		int status = ioctl(fd, E2631_QUALIFY_USERDATA_BLOCK, &offset);
		const char *result;

		switch (status) {
		case 0:
			passed++;
			continue;
		case 1:
			recovered++;
			result = "passed on retry";
			break;
		case 2:
			skipped++;
			result = "failed twice, persistent exclusion verified";
			break;
		default:
			if (status < 0 && errno == EUCLEAN) {
				unconfirmed++;
				result = "failed twice, persistent exclusion could not be verified";
				break;
			}
			fprintf(stderr, "0x%08x: qualification stopped: %s\n",
				USERDATA_START + offset,
				status < 0 ? strerror(errno) : "unexpected kernel response");
			close(fd);
			return 2;
		}
		fprintf(stderr, "0x%08x: %s\n", USERDATA_START + offset, result);
	}
	close(fd);
	fprintf(stderr, "Qualified %u blocks: %u first pass, %u retry pass, %u excluded, %u unconfirmed.\n",
		USERDATA_SIZE / BLOCK, passed, recovered, skipped, unconfirmed);
	if (unconfirmed || !(passed + recovered))
		return 2;
	printf("%u\n", skipped);
	return 0;
}
