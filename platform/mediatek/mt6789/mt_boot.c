/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * ARM64 Linux boot handoff (ATF MTK_SIP_KERNEL_BOOT_AARCH64 0xC2000115).
 *
 * See include/platform/mt_boot.h for the register contract, which is taken
 * verbatim from stock MTK LK (rock-fenrir/bin/stone.bin, handoff tail at
 * 0x50f0d580 -> trampoline 0x50f15cb4 -> smc #0 with x0=0xC2000115,
 * x1=kernel, x2=dtb, x3=0, x4=1).
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <arch/arm64.h>
#include <arch/ops.h>
#include <platform/mt_boot.h>
#include <platform/mt_typedefs.h>
#include "breadcrumb.h"

/* SIP function id for MTK_SIP_KERNEL_BOOT_AARCH64 */
#define MTK_SIP_KERNEL_BOOT_AARCH64 0xC2000115ULL

/* The generic writel()/readl() helpers in <lk/reg.h> use BARE physical
 * addresses which are unmapped under kaiho's MMU (that caused the historical
 * TOPRGU data abort). We never touch MMIO here, so nothing to worry about —
 * but do not add raw writel() calls to this file. */

static void flush_range(uint64_t pa, size_t len) {
    if (!len)
        return;
    uint64_t va = pa | 0xffff000000000000ULL;
    uint64_t start = va & ~0x3fULL;
    uint64_t end = (va + len + 0x3fULL) & ~0x3fULL;
    arch_clean_invalidate_cache_range((addr_t)start, (size_t)(end - start));
}

status_t kaiho_boot_linux_smc(uint64_t entry_pa, uint64_t dtb_pa, uint64_t *smc_ret) {
    /* Make sure the kernel image and DTB are visible in DRAM before ATF takes
     * over. The kernel boots with caches off and will set up its own. */
    extern uint8_t _start[];
    (void)_start;
    flush_range(entry_pa, 0x4000000ULL);   /* first 64 MiB of the kernel window */
    flush_range(dtb_pa, 0x40000ULL);       /* 256 KiB covers the 195 KiB FDT */
    __asm__ volatile("dsb sy" ::: "memory");

    dprintf(CRITICAL, "kaiho_boot: SMC 0xC2000115 entry=0x%llx dtb=0x%llx\n",
            (unsigned long long)entry_pa, (unsigned long long)dtb_pa);

    register uint64_t x0 __asm__("x0") = MTK_SIP_KERNEL_BOOT_AARCH64;
    register uint64_t x1 __asm__("x1") = entry_pa;
    register uint64_t x2 __asm__("x2") = dtb_pa;
    register uint64_t x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = 1;

    /* Mask all interrupts and hand off. The SRAM record tells the next boot
     * whether the SMC returned (ATF refused) or never came back (ATF ran the
     * kernel, which then reset us). */
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    bc_handoff_put(BC_CP_ATF_IN, (uint32_t)(entry_pa >> 20));
    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4)
                     :
                     : "memory");

    /* Only reached if ATF rejected the call. */
    bc_handoff_put(BC_CP_ATF_OUT, (uint32_t)x0);
    if (smc_ret)
        *smc_ret = x0;
    dprintf(CRITICAL, "kaiho_boot: SMC returned 0x%llx (ATF did not take over)\n",
            (unsigned long long)x0);
    return ERR_NOT_SUPPORTED;
}

status_t kaiho_boot_linux(uint64_t entry_pa, uint64_t dtb_pa) {
    return kaiho_boot_linux_smc(entry_pa, dtb_pa, NULL);
}
