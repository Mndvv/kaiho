/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * ARM64 Linux boot handoff (ATF MTK_SIP_KERNEL_BOOT_AARCH64).
 *
 * See include/platform/mt_boot.h for the register contract: x0 = SIP id,
 * x1 = kernel entry, x2 = dtb, x3 = 0, x4 = 1, smc #0.
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <stdio.h>
#include <string.h>
#include <arch/arm64.h>
#include <arch/ops.h>
#include <platform/mt_boot.h>
#include <platform/mt_pstore.h>
#include <platform/mt_typedefs.h>
#include "breadcrumb.h"

/* MTK ATF registers the kernel-boot SIP as MTK_SIP_KERNEL_BOOT_AARCH64
 * 0xC2000200 (plat/mediatek/common/mtk_sip_svc.{c,h}); 0xC2000115 is the
 * mt6795-era id that only old ATF builds register. An unregistered id is
 * answered with SMC_UNK, so the call returns into LK instead of booting. */
#define MTK_SIP_KERNEL_BOOT_AARCH64     0xC2000200ULL
#define MTK_SIP_KERNEL_BOOT_AARCH64_OLD 0xC2000115ULL

/* Where mt_linux.c decompresses the boot image's kernel and how much it allows. */
#define KAIHO_KERNEL_PA                 0x40000000ULL
#define KAIHO_KERNEL_MAX                0x06000000ULL

extern void kaiho_status(uint32_t row, const char *s);

/* SMC_UNK for an unregistered SIP id (tf-a uses -1, some forks -2). */
static bool smc_unknown(uint64_t ret) {
    return (uint32_t)ret == 0xFFFFFFFFu || (uint32_t)ret == 0xFFFFFFFEu;
}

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

static uint64_t smc_boot(uint64_t id, uint64_t entry_pa, uint64_t dtb_pa, uint64_t flag) {
    register uint64_t x0 __asm__("x0") = id;
    register uint64_t x1 __asm__("x1") = entry_pa;
    register uint64_t x2 __asm__("x2") = dtb_pa;
    register uint64_t x3 __asm__("x3") = 0;
    register uint64_t x4 __asm__("x4") = flag;

    __asm__ volatile("dsb sy" ::: "memory");
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4)
                     :
                     : "memory");
    return x0;
}

status_t kaiho_boot_linux_smc(uint64_t entry_pa, uint64_t dtb_pa, uint64_t *smc_ret) {
    /* Make sure the kernel image and DTB are visible in DRAM before the kernel
     * runs with caches off (it turns its own on later). The Image was
     * decompressed at KERNEL_PA, so the flush must start there and not at the
     * entry: the header and the first 512 KiB of text are below entry_pa. */
    flush_range(KAIHO_KERNEL_PA, KAIHO_KERNEL_MAX);
    flush_range(dtb_pa, 0x40000ULL);       /* 256 KiB covers the 195 KiB FDT */
    __asm__ volatile("dsb sy" ::: "memory");

    dprintf(CRITICAL, "kaiho_boot: SMC entry=0x%llx dtb=0x%llx\n",
            (unsigned long long)entry_pa, (unsigned long long)dtb_pa);

    /* Mask all interrupts and hand off. The SRAM record tells the next boot
     * whether the SMC returned (ATF refused) or never came back (ATF ran the
     * kernel, which then reset us). */
    __asm__ volatile("msr daifset, #0xf" ::: "memory");
    bc_handoff_put(BC_CP_ATF_IN, (uint32_t)(entry_pa >> 20));
    /* DRAM survives the reset; SRAM does not (the handoff record has read back
     * "none" on every boot). This counter is the cross-boot proof that kaiho
     * reached the handoff, and it shares the reserved window with ramoops. */
    mt_pstore_mark_jump();
    __asm__ volatile("dsb sy" ::: "memory");

    /* mtk_sip_def.h (MTK's own BL33 table) defines the kernel-boot call as
     * 0x115, and that is the id whose SMC "hung" in the last image: ATF does
     * not answer it, it stores x1..x4 as the kernel pc/args (mtk_plat_common.c
     * save_kernel_info) and erets straight into the Image. So 0x115 goes
     * first, and only a *return* from it means ATF refused. 0x200 is the newer
     * id some MTK ATFs use; it returns SMC_UNK here, so it is only a fallback.
     * PSCI and SIP_SVC_VERSION were already answered in the previous image
     * (psci=00010001, and no SIP service), so they are not probed again. */
    static const struct {
        uint64_t id;
        uint8_t is_boot;
        const char *name;
    } probes[] = {
        { MTK_SIP_KERNEL_BOOT_AARCH64_OLD, 1, "0115" },
        { MTK_SIP_KERNEL_BOOT_AARCH64, 1, "0200" },
    };

    char line[32];
    uint64_t ret = 0;
    for (unsigned i = 0; i < sizeof(probes) / sizeof(probes[0]); i++) {
        /* Row before the call: a boot id that ATF honours never returns, so
         * the row still on screen is the proof that the CPU left kaiho. */
        snprintf(line, sizeof(line), "L smc %s -> kernel", probes[i].name);
        kaiho_status(10 + i, line);
        ret = smc_boot(probes[i].id,
                       probes[i].is_boot ? entry_pa : 0,
                       probes[i].is_boot ? dtb_pa : 0,
                       probes[i].is_boot ? 1 : 0);
        snprintf(line, sizeof(line), "L smc %s=%08x", probes[i].name, (uint32_t)ret);
        kaiho_status(10 + i, line);
        bc_handoff_put(BC_CP_ATF_OUT, (uint32_t)ret);
        dprintf(CRITICAL, "kaiho_boot: SMC 0x%08x returned 0x%x\n",
                (uint32_t)probes[i].id, (uint32_t)ret);

        /* A boot id that ATF did handle consumes its one-shot flag; stop
         * probing so the result stays meaningful. */
        if (probes[i].is_boot && !smc_unknown(ret))
            break;
    }

    if (smc_ret)
        *smc_ret = ret;
    return ERR_NOT_SUPPORTED;
}

/* ---------------------------------------------------------------------------
 * Direct entry (no ATF involvement)
 *
 * The ATF on this device answers SMC_UNK to every SIP id probed, including
 * SIP_SVC_VERSION, so there is no SIP service to hand the kernel to. kaiho
 * enters the kernel itself:
 *
 *   1. copy kaiho_entry_trampoline to KAIHO_TRAMPOLINE_PA and patch in the
 *      kernel entry and DTB physical addresses,
 *   2. clean the trampoline, kernel and DTB out to the PoC,
 *   3. point VBAR_EL1 at the trampoline's *physical* address and clear
 *      SCTLR_EL1.M/C/I,
 *   4. the next fetch is an unmapped address and faults; the exception lands
 *      at the physical trampoline with translation off, which branches to the
 *      kernel with x0 = DTB, as the arm64 boot protocol requires.
 *
 * The kernel itself then re-enables its own MMU and caches.
 * ------------------------------------------------------------------------ */
#define KAIHO_TRAMPOLINE_PA 0x48000000ULL   /* free DRAM: DTB ends ~0x47cb0000 */
#define KAIHO_KSEG_BASE     0xffff000000000000ULL

extern uint8_t kaiho_entry_trampoline[];
extern uint8_t kaiho_entry_trampoline_lit[];
extern uint8_t kaiho_entry_trampoline_end[];

static void boot_kernel_direct(uint64_t entry_pa, uint64_t dtb_pa)
    __attribute__((noreturn));

static void boot_kernel_direct(uint64_t entry_pa, uint64_t dtb_pa) {
    uint8_t *dst = (uint8_t *)(uintptr_t)(KAIHO_TRAMPOLINE_PA | KAIHO_KSEG_BASE);
    size_t len = (size_t)(kaiho_entry_trampoline_end - kaiho_entry_trampoline);
    size_t lit = (size_t)(kaiho_entry_trampoline_lit - kaiho_entry_trampoline);

    dprintf(CRITICAL, "kaiho_boot: direct entry pa=0x%llx dtb=0x%llx tramp=0x%llx\n",
            (unsigned long long)entry_pa, (unsigned long long)dtb_pa,
            (unsigned long long)KAIHO_TRAMPOLINE_PA);

    memcpy(dst, kaiho_entry_trampoline, len);
    memcpy(dst + lit, &entry_pa, sizeof(entry_pa));
    memcpy(dst + lit + sizeof(uint64_t), &dtb_pa, sizeof(dtb_pa));

    /* Both the code the CPU will fetch with caches off and the literal pool
     * must be in DRAM, not in a dirty cache line. */
    arch_clean_invalidate_cache_range((addr_t)dst, len);
    __asm__ volatile("dsb sy" ::: "memory");

    __asm__ volatile(
        "msr    daifset, #0xd\n"        /* D/I/F masked: kernel entry state */
        "msr    daifclr, #0x4\n"        /* A clear: the aborted fetch after the
                                         * MMU goes off is an SError, and a masked
                                         * SError is never delivered -> the CPU
                                         * wedges with no vector and no output. */
        "ic     iallu\n"
        "dsb    sy\n"
        "isb\n"
        "msr    vbar_el1, %0\n"
        "isb\n"
        "mrs    x9, sctlr_el1\n"
        "bic    x9, x9, #(1 << 0)\n"     /* M: MMU off  */
        "bic    x9, x9, #(1 << 2)\n"     /* C: data cache off */
        "bic    x9, x9, #(1 << 12)\n"    /* I: instruction cache off */
        "msr    sctlr_el1, x9\n"
        "isb\n"
        "wfe\n"
        "b      .\n"
        :
        : "r"(KAIHO_TRAMPOLINE_PA)
        : "x9", "memory");

    __builtin_unreachable();
}

status_t kaiho_boot_linux(uint64_t entry_pa, uint64_t dtb_pa) {
#if KAIHO_BOOT_DIRECT
    /* KAIHO_BOOT_DIRECT=1: skip ATF entirely. The 0115 SMC never returns and
     * the device then resets with no log anywhere, so this ATF's kernel-boot
     * call cannot be trusted to deliver the CPU to the Image. The trampoline
     * below enters the kernel with the exact arm64 boot protocol state: EL1,
     * MMU/caches off, x0 = DTB. */
    dprintf(CRITICAL, "kaiho_boot: direct mode, skipping SMC\n");
#else
    /* The ATF has no SIP service on this device (every id returns SMC_UNK), so
     * after the probes enter the kernel from LK with the MMU off instead of
     * waiting on a handoff that will never happen. */
    (void)kaiho_boot_linux_smc(entry_pa, dtb_pa, NULL);
#endif

    kaiho_status(15, "L direct entry -> kernel");
#if KAIHO_BOOT_DIRECT
    bc_handoff_put(BC_CP_DIRECT, (uint32_t)(entry_pa >> 20));
#else
    bc_handoff_put(BC_CP_ATF_IN, (uint32_t)(entry_pa >> 20));
#endif
    mt_pstore_mark_jump();   /* pstore marker for both paths */
    boot_kernel_direct(entry_pa, dtb_pa);
    return ERR_NOT_SUPPORTED;
}
