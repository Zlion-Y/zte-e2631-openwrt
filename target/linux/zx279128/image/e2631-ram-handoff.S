// SPDX-License-Identifier: GPL-2.0-only
//
// E2631 zxboot leaves the Ethernet DMA engines using lower DDR after TFTP.
// Stop CPU DMA and BMU before asserting the Ethernet reset. Their enable
// state can survive that reset. The Linux driver initializes the new rings.

	.syntax unified
	.arm
	.text
	.global _start
_start:
	movw	r3, #0
	movt	r3, #0x9235
	ldr	ip, [r3]
	bic	ip, ip, #0x000f0000	@ ZX_DMA_CTRL_EN
	str	ip, [r3]
	dsb	sy
	movw	r3, #0x8000
	movt	r3, #0x9234
	mov	ip, #0
	str	ip, [r3]		@ ZX_BMU_CTRL
	dsb	sy
	movw	r3, #0x0008
	movt	r3, #0x9200
	str	ip, [r3]		@ ZX_GLB_RESET
	dsb	sy
	b	zimage
	.balign	64
zimage:
