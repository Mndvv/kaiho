/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * ARM64 Linux boot handoff — T2.3b.
 *
 * kaiho runs as BL33 (non-secure EL1) with its own MMU. The vendor contract
 * for entering an AArch64 Linux kernel is the ATF SMC
 * MTK_SIP_KERNEL_BOOT_AARCH64 (0xC2000115), exactly as stock MTK LK uses
 * (rock-fenrir/bin/stone.bin @ 0x50f0d580):
 *
 *   x0 = 0xC2000115 (SIP function id)
 *   x1 = kernel entry point (physical)
 *   x2 = DTB physical address
 *   x3 = 0
 *   x4 = 1
 *   smc #0
 *
 * ATF then sets up the EL/entry state and jumps to the kernel. kaiho does NOT
 * need to disable its own MMU: the SMC is an exception to EL3 and ATF controls
 * the handoff. The kernel is entered with x0 = DTB per the arm64 boot protocol.
 */
#pragma once
#include <lk/err.h>

/* Hand the kernel at entry_pa with the FDT at dtb_pa to Linux via ATF.
 * Flushes the kernel/DTB ranges to PoC first. Never returns on success. */
status_t kaiho_boot_linux(uint64_t entry_pa, uint64_t dtb_pa);

/* Same, but also exports the SMC result (returns if ATF rejects the call). */
status_t kaiho_boot_linux_smc(uint64_t entry_pa, uint64_t dtb_pa, uint64_t *smc_ret);

/* Full T2.3b boot flow: read boot_a + vendor_boot_a from UFS, decompress the
 * kernel, stage the FDT, then hand off. Never returns on success. */
status_t kaiho_boot_linux_from_storage(void);
