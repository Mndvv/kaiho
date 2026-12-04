/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * pstore/ramoops console capture — blind debugging without a serial port.
 *
 * The GKI kernel on boot_a is built with CONFIG_PSTORE=y, PSTORE_RAM=y,
 * PSTORE_CONSOLE=y, PSTORE_PMSG=y, so once it is given a "ramoops" node it
 * saves every kernel console write into reserved DRAM. That DRAM survives a
 * warm reset, which makes it the only way to read the kernel's own log from a
 * device whose panel has no fbcon (CONFIG_VT is off) and whose UART is not
 * exposed: the next kaiho boot reads the buffer back and puts its tail on the
 * screen.
 *
 * The window sits inside the DTB's /memory (0x40000000 + 1 GiB) and above the
 * initramfs, which ends at 0x69100000 for a 34 MiB rd.
 */
#pragma once
#include <stdint.h>

#define MT_PSTORE_PA       0x6A000000ULL
#define MT_PSTORE_SIZE     0x00200000ULL
#define MT_JUMPMARK_PA     0x6C000000ULL
#define MT_JUMPMARK_SIZE   0x00001000ULL

/* Add the ramoops + jump-marker reserved-memory nodes to an FDT that has been
 * opened with room (fdt_open_into). Returns 0 or a negative fdt error. */
int mt_pstore_add_dt(void *fdt);

/* Draw the tail of the previous boot's kernel log in the block at
 * PSTORE_PX_Y, 68 columns of 16 px cells. */
void mt_pstore_show_prev(void);

/* Write the full captured text (not just the on-screen window) to the expdb
 * partition, flush the device cache and verify it by reading it back.
 * part_off/part_size are expdb's byte offset and size on LU2. The record lands
 * 4 MiB before the end of the partition; its offset within the partition is on
 * the L expdb status row. Returns NO_ERROR only on a verified write. */
status_t mt_pstore_dump_expdb(uint64_t part_off, uint64_t part_size);

/* Record in DRAM that kaiho is about to enter the kernel, and report on the
 * next boot whether the record survived. */
void mt_pstore_mark_jump(void);
uint32_t mt_pstore_get_jump_count(void);
