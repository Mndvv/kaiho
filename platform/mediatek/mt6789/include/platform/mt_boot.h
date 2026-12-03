/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * ARM64 Linux boot handoff — T2.3b.
 *
 * kaiho runs as BL33 (non-secure EL1) with its own MMU. The vendor contract
 * for entering an AArch64 Linux kernel is the ATF SMC
 * MTK_SIP_KERNEL_BOOT_AARCH64. MTK ATF registers it as 0xC2000200
 * (plat/mediatek/common/mtk_sip_svc.{c,h}: AARCH64 0xC2000200, AARCH32
 * 0x82000200); 0xC2000115 is the mt6795-era id, tried as a fallback because
 * an unregistered id is answered with SMC_UNK and the call returns into LK:
 *
 *   x0 = 0xC2000200 (SIP function id)
 *   x1 = kernel entry point (physical)
 *   x2 = DTB physical address
 *   x3 = 0
 *   x4 = 1
 *   smc #0
 *
 * ATF then sets up the EL/entry state and jumps to the kernel, with x0 = DTB
 * per the arm64 boot protocol. This ATF registers no SIP service at all (every
 * probe id returns SMC_UNK), so kaiho_boot_linux() falls back to entering the
 * kernel from LK itself: it clears its own MMU and lands on a physical
 * trampoline that branches to the kernel entry (mt_boot_entry.S).
 */
#pragma once
#include <lk/err.h>

/* Hand the kernel at entry_pa with the FDT at dtb_pa to Linux.
 * Tries the ATF SMC first; on this device no SIP service is registered, so it
 * falls back to entering the kernel from LK itself (MMU off, physical entry).
 * Never returns. */
status_t kaiho_boot_linux(uint64_t entry_pa, uint64_t dtb_pa);

/* Same, but also exports the SMC result (returns if ATF rejects the call). */
status_t kaiho_boot_linux_smc(uint64_t entry_pa, uint64_t dtb_pa, uint64_t *smc_ret);

/* Full T2.3b boot flow: read boot_a + vendor_boot_a from UFS, decompress the
 * kernel, stage the FDT, then hand off. Never returns on success. */
status_t kaiho_boot_linux_from_storage(void);
