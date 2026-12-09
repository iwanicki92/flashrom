/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * SPDX-FileCopyrightText: 2026 iwanicki92 <iwanicki92@gmail.com>
 */

	{
		/*
		 * QEMU emulates no chip of its own, so take the name of the
		 * device model. Size and erase blocks are set by the probe from
		 * the CFI table. The size here is the largest that x86 QEMU
		 * accepts, with "-machine max-fw-size=16M". QEMU stores written
		 * bytes as they are, which covers the bit-clearing writes of
		 * real Intel flash.
		 */
		.vendor		= "QEMU",
		.name		= "pflash (cfi.pflash01)",
		.bustype	= BUS_FWH,
		.manufacture_id	= 0x00,
		.model_id	= 0x00,
		.total_size	= SIZE_16MiB,
		.page_size	= 256,
		/* QEMU ignores the lock commands, there is no write protection. */
		.tested		= {.probe = OK, .read = OK, .erase = OK, .write = OK, .wp = NA},
		.probe		= PROBE_QEMU_PFLASH,
		.probe_timing	= TIMING_IGNORED,
		.block_erasers	=
		{
			{
				.eraseblocks = { {4 * KiB, 4096} },
				.block_erase = ERASE_BLOCK_82802AB,
			},
		},
		.gran		= WRITE_GRAN_1BIT,
		.write		= WRITE_QEMU_PFLASH,
		.read		= READ_MEMMAPPED,
		.voltage	= {0},
	},
