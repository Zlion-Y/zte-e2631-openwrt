/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef E2631_SLOT26_H
#define E2631_SLOT26_H

/* These are logical offsets in the stock flasher's stream of good blocks. */
#define E2631_SLOT_ERASESIZE		0x00020000U
#define E2631_SLOT_SIZE			0x01c00000U
#define E2631_SLOT_ROOTFS		0x00400000U
#define E2631_SLOT26_SIZE		0x01a00000U
#define E2631_SLOT26_BODY		(E2631_SLOT26_SIZE - E2631_SLOT_ERASESIZE)
#define E2631_SLOT26_HEADER_LIMIT	(E2631_SLOT_SIZE - E2631_SLOT_ERASESIZE)
#define E2631_SLOT26_BODY_BLOCKS	(E2631_SLOT26_BODY / E2631_SLOT_ERASESIZE)
#define E2631_SLOT26_BAD_BLOCKS		((E2631_SLOT_SIZE - E2631_SLOT26_SIZE) / E2631_SLOT_ERASESIZE)
#define E2631_SLOT_OVERLAY_MIN		0x00400000U
#define E2631_SLOT_VAR_KERNEL_NAME	"E2631-slot-v1"
#define E2631_SLOT_VAR_BOARD		"zte_zxhn-e2631-v1"

struct e2631_slot26_map {
	unsigned int phys[E2631_SLOT26_BODY_BLOCKS + 1];
};

/*
 * Collect the first requested good blocks. A positive result from is_bad()
 * consumes physical space only. Return 1 for insufficient good blocks or
 * propagate a negative status error.
 */
static inline int e2631_slot26_collect(struct e2631_slot26_map *map,
				      int (*is_bad)(void *, unsigned int), void *ctx,
				      unsigned int blocks, unsigned int limit)
{
	unsigned int count = 0, pos;

	for (pos = 0; pos <= limit; pos += E2631_SLOT_ERASESIZE) {
		int status = is_bad(ctx, pos);

		if (status < 0)
			return status;
		if (status)
			continue;
		map->phys[count++] = pos;
		if (count == blocks)
			return 0;
	}
	return 1;
}

static inline int e2631_slot26_build_map(struct e2631_slot26_map *map,
					int (*is_bad)(void *, unsigned int), void *ctx,
					unsigned int body)
{
	if (body <= E2631_SLOT_ROOTFS + E2631_SLOT_OVERLAY_MIN ||
	    body > E2631_SLOT26_BODY || body % E2631_SLOT_ERASESIZE)
		return 1;
	return e2631_slot26_collect(map, is_bad, ctx, body / E2631_SLOT_ERASESIZE + 1,
				    E2631_SLOT26_HEADER_LIMIT);
}

static inline int e2631_slot_layout_valid(unsigned int body, unsigned int root_size)
{
	return body <= E2631_SLOT26_BODY && !(body % E2631_SLOT_ERASESIZE) &&
	       body > E2631_SLOT_ROOTFS + E2631_SLOT_OVERLAY_MIN &&
	       root_size && !(root_size % E2631_SLOT_ERASESIZE) &&
	       root_size <= body - E2631_SLOT_ROOTFS - E2631_SLOT_OVERLAY_MIN;
}

/*
 * When reading an installed slot only the CRC-covered payload is mapped.
 * JFFS2 may lose another block after installation without moving the header.
 */
static inline int e2631_slot26_payload_map(struct e2631_slot26_map *map,
					  int (*is_bad)(void *, unsigned int), void *ctx,
					  unsigned int body, unsigned int root_size,
					  unsigned int header)
{
	if (!e2631_slot_layout_valid(body, root_size) ||
	    header < body || header > E2631_SLOT26_HEADER_LIMIT ||
	    header % E2631_SLOT_ERASESIZE)
		return 1;

	return e2631_slot26_collect(map, is_bad, ctx,
				    (E2631_SLOT_ROOTFS + root_size) / E2631_SLOT_ERASESIZE,
				    header - 2 * E2631_SLOT_ERASESIZE);
}

static inline unsigned int
e2631_slot26_phys(const struct e2631_slot26_map *map, unsigned int logical)
{
	return map->phys[logical / E2631_SLOT_ERASESIZE] + logical % E2631_SLOT_ERASESIZE;
}

#endif
