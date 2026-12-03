/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Breadcrumb writer — persistent magic + checkpoint log for blind debugging.
 *
 * Writes to buffers stock preloader/LK already reserved (expdb.log:647-650):
 *   SRAM  0x0011D800  sram_plat_dbg_info (0x400)  — pre-MMU, non-cached
 *   SRAM  0x0011DF00  sram_log_store     (0x100)
 *   DRAM  0x48081000  dram log           (0x10000) — post-MMU KVA kseg
 *   DRAM  0x48090000  pstore console     (0x40000)
 *
 * Pull with:  mtkclient r 0x11D800 0x400 sram.bin
 *             mtkclient r 0x48081000 0x2000 dram.bin   (or strings on expdb)
 */
#pragma once
#include <stdint.h>

#define BC_MAGIC        0x4B414948u /* "KAIH" */
#define BC_SRAM_ADDR    0x0011D800u
#define BC_SRAM_LOG     0x0011DF00u
#define BC_DRAM_LOG     0x48081000u
#define BC_PSTORE_ADDR  0x48090000u

/* Append an ASCII line (magic-prefixed) to DRAM log + pstore console.
 * Safe to call after MMU. buf must be null-terminated. */
void bc_puts(const char *buf);

/* Formatted variant. */
void bc_printf(const char *fmt, ...);

/* Write an assembly-safe magic+checkpoint to SRAM (used before MMU). */
void bc_sram_checkpoint(uint32_t cp);

/* Handoff record, kept beside the checkpoint (SRAM survives a warm reset, so
 * the next LK boot can show what happened on the way into ATF). */
#define BC_HANDOFF_ADDR 0x0011D840u
#define BC_HANDOFF_MAGIC 0x48414E44u /* "HAND" */
#define BC_CP_ATF_IN  6u             /* SMC issued but never returned */
#define BC_CP_ATF_OUT 7u             /* SMC returned: ATF refused to take over */
#define BC_CP_DIRECT  8u             /* kaiho entered the kernel by itself */
void bc_handoff_put(uint32_t cp, uint32_t arg);
bool bc_handoff_get(uint32_t *cp, uint32_t *arg);
