// SPDX-License-Identifier: GPL-2.0-only
#include <unistd.h>

int main(void)
{
	static const char banner[] =
		"ZXHN E2631 Denali RAM diagnostic. Read ID and registers are on the serial console.\n";

	(void)write(STDOUT_FILENO, banner, sizeof(banner) - 1);
	for (;;)
		pause();
}
