// SPDX-License-Identifier: GPL-2.0-only
//
// E2631 zxboot leaves the Ethernet DMA engines using lower DDR after TFTP.
// Hold them in reset before the zImage reuses that DDR. The Linux Ethernet
// driver releases reset and initializes its own rings.

	.syntax unified
	.arm
	.text
	.global _start
_start:
	movw	r3, #0x0008
	movt	r3, #0x9200
	mov	ip, #0
	str	ip, [r3]
	dsb	sy
	b	zimage
	.balign	64
zimage:
