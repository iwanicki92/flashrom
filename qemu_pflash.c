/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 iwanicki92 <iwanicki92@gmail.com>
 */

/*
 * QEMU "cfi.pflash01" device, the flash behind "-drive if=pflash" on x86
 * machines. It takes the Intel command set, and erase uses the 82802ab.c code.
 *
 * Its ID bytes read as zero unless the "id0" to "id3" properties of the device
 * are set, so the device is told apart by its CFI query table instead. The
 * table also gives its size, which is any multiple of the 4 KiB sector.
 */

#include "flash.h"
#include "parallel.h"
#include "chipdrivers.h"
#include "helpers.h"
#include "log.h"
#include <stdbool.h>

#define CMD_PROGRAM_BYTE	0x40
#define CMD_CLEAR_STATUS	0x50
#define CMD_READ_STATUS		0x70
#define CMD_READ_ID		0x90
#define CMD_CFI_QUERY		0x98
#define CMD_CONFIRM		0xd0
#define CMD_WRITE_BUFFER	0xe8
#define CMD_READ_ARRAY		0xff

#define STATUS_READY		(1U << 7)
#define STATUS_PROGRAM_ERROR	(1U << 4)
#define STATUS_LOCKED		(1U << 1)

/* Offsets in the CFI query table, in bytes for an 8-bit device */
#define CFI_QRY			0x10
#define CFI_CMD_SET		0x13
#define CFI_WRITE_BUFFER	0x2a
#define CFI_ERASE_REGIONS	0x2c
#define CFI_REGION0_BLOCKS	0x2d
#define CFI_REGION0_SIZE	0x2f

#define CFI_CMD_SET_INTEL	0x0001

static uint16_t read_le16(struct flashctx *flash, chipaddr addr)
{
	const uint8_t low = chip_readb(flash, addr);
	const uint8_t high = chip_readb(flash, addr + 1);

	return low | high << 8;
}

int probe_qemu_pflash(struct flashctx *flash)
{
	const unsigned int window = flash->chip->total_size * KiB;
	/*
	 * The device ends at the top of the window, which may be larger than
	 * the device. With the "device-width" property unset, as on x86
	 * machines, QEMU decodes ID and CFI reads from the low 8 address bits,
	 * so any 256-byte aligned address inside the device will do.
	 */
	const chipaddr base = flash->virtual_memory + window - 256;
	uint8_t id1, id2;

	/*
	 * QEMU maps the device to end at 4 GiB. A board that sets flashbase
	 * has its flash elsewhere, and the top of the window is not flash.
	 */
	if (flash->physical_memory != 0xffffffff - window + 1)
		return 0;

	chip_writeb(flash, CMD_READ_ARRAY, base);
	chip_writeb(flash, CMD_READ_ID, base);
	id1 = chip_readb(flash, base);
	id2 = chip_readb(flash, base + 1);
	chip_writeb(flash, CMD_READ_ARRAY, base);

	msg_cdbg("%s: id1 0x%02x, id2 0x%02x", __func__, id1, id2);
	/* No real chip has the manufacturer ID 0x00. */
	if (id1 != 0 || id2 != 0) {
		msg_cdbg("\n");
		return 0;
	}

	chip_writeb(flash, CMD_CFI_QUERY, base);
	const bool qry = chip_readb(flash, base + CFI_QRY) == 'Q' &&
			 chip_readb(flash, base + CFI_QRY + 1) == 'R' &&
			 chip_readb(flash, base + CFI_QRY + 2) == 'Y';
	const uint16_t cmd_set = read_le16(flash, base + CFI_CMD_SET);
	const uint16_t buffer_bits = read_le16(flash, base + CFI_WRITE_BUFFER);
	const uint8_t regions = chip_readb(flash, base + CFI_ERASE_REGIONS);
	const unsigned int blocks = read_le16(flash, base + CFI_REGION0_BLOCKS) + 1;
	const unsigned int block_size = read_le16(flash, base + CFI_REGION0_SIZE) * 256;
	chip_writeb(flash, CMD_READ_ARRAY, base);

	if (!qry) {
		msg_cdbg(", no CFI table\n");
		return 0;
	}
	msg_cdbg(", CFI command set 0x%04x, %u B write buffer, %u erase region(s) of %u x %u B\n",
		 cmd_set, 1U << (buffer_bits & 0xf), regions, blocks, block_size);
	if (cmd_set != CFI_CMD_SET_INTEL || buffer_bits > 8 || regions != 1 ||
	    block_size < KiB || block_size % KiB != 0 || blocks > window / block_size)
		return 0;

	const unsigned int size = blocks * block_size;
	if (size != window) {
		unmap_flash(flash);
		flash->chip->total_size = size / KiB;
		if (map_flash(flash))
			return 0;
	}
	/* The write buffer is the largest unit programmed by one command. */
	flash->chip->page_size = 1U << buffer_bits;
	flash->chip->block_erasers[0].eraseblocks[0].size = block_size;
	flash->chip->block_erasers[0].eraseblocks[0].count = blocks;

	return 1;
}

/*
 * Program through the write buffer, which QEMU stores in the image with one
 * write per buffer. Programming single bytes with 82802ab.c takes about 1 ms
 * per byte, as each byte switches QEMU out of and back into read mode.
 */
int write_qemu_pflash(struct flashctx *flash, const uint8_t *buf, unsigned int start, unsigned int len)
{
	const chipaddr bios = flash->virtual_memory;
	const unsigned int buffer_size = flash->chip->page_size;
	int ret = 0;

	chip_writeb(flash, CMD_CLEAR_STATUS, bios);
	while (len) {
		const unsigned int n = min(len, buffer_size - start % buffer_size);
		const chipaddr dst = bios + start;
		unsigned int i;

		if (n == 1) {
			/*
			 * QEMU 9.0.1 to 11.1.3 reject a buffered write of one
			 * byte (fixed in 10.0.16 and 11.1.4).
			 */
			chip_writeb(flash, CMD_PROGRAM_BYTE, dst);
			chip_writeb(flash, *buf, dst);
		} else {
			chip_writeb(flash, CMD_WRITE_BUFFER, dst);
			chip_writeb(flash, n - 1, dst);
			for (i = 0; i < n; i++)
				chip_writeb(flash, buf[i], dst + i);
			chip_writeb(flash, CMD_CONFIRM, dst);
		}

		/*
		 * QEMU completes the write at once, so the status shows only
		 * errors. It has to be asked for, because QEMU 9.0.0 and later
		 * go back to read mode when a buffered write fails.
		 */
		chip_writeb(flash, CMD_READ_STATUS, dst);
		const uint8_t status = chip_readb(flash, dst);
		if (!(status & STATUS_READY) || status & (STATUS_PROGRAM_ERROR | STATUS_LOCKED)) {
			msg_cerr("QEMU pflash write failed at 0x%06x, status 0x%02x\n", start, status);
			ret = -1;
			break;
		}

		start += n;
		buf += n;
		len -= n;
		update_progress(flash, FLASHROM_PROGRESS_WRITE, n);
	}
	chip_writeb(flash, CMD_READ_ARRAY, bios);

	return ret;
}
