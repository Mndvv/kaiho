/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Breadcrumb writer — see breadcrumb.h.
 *
 * The DRAM log at 0x48081000 is mapped 1:1 via the identity/kseg window, so
 * writes go straight to the retained buffer stock preloader/LK reads. We keep
 * a moving write cursor at the start so each line is <bufsize>-safe.
 */
#include <lk/debug.h>
#include <stdarg.h>
#include <string.h>
#include <stdio.h>
#include <platform/mt_typedefs.h>
#include <arch/ops.h>
#include "breadcrumb.h"

#define BC_DRAM_SIZE    0x2000u   /* conservative slice of the 0x10000 log */
#define BC_PSTORE_SIZE  0x1000u   /* conservative slice of the pstore console */

static uint32_t dram_off;
static uint32_t pstore_off;

/* After the MMU is on (which is the case for every bc_* call in the WRAP
 * persona), the low physical addresses are NOT identity-mapped — kaiho maps
 * DRAM io as phys + VIRT_OFFSET. Writing the bare physical address (e.g.
 * 0x0011D800) faults with a level-0 translation data abort (confirmed:
 * FAR=0x0011d800, ELR=bc_sram_checkpoint+0x10). Map through the kernel VA. */
#define VIRT_OFFSET 0xffff000000000000ULL
#define BC_KVA(pa)  ((volatile void *)(uintptr_t)((uint64_t)(pa) + VIRT_OFFSET))

void bc_sram_checkpoint(uint32_t cp) {
    /* store via the kernel VA (SRAM is mapped phys 0x00100000+ at
     * 0xffff000000100000). */
    volatile uint32_t *magic = (volatile uint32_t *)BC_KVA(BC_SRAM_ADDR);
    volatile uint32_t *cpv   = (volatile uint32_t *)BC_KVA(BC_SRAM_ADDR + 4);
    *magic = BC_MAGIC;
    *cpv = cp;
}

static void bc_write_raw(volatile uint8_t *base, uint32_t size, uint32_t *off,
                         const char *buf, size_t len) {
    if (!buf || len == 0) return;
    if (len > size) len = size;
    if (*off + len > size) *off = 0;
    volatile uint8_t *dst = base + *off;
    for (size_t i = 0; i < len; i++) dst[i] = (uint8_t)buf[i];
    if (len < size) dst[len] = '\n';
    *off += (uint32_t)len + 1;
}

void bc_puts(const char *buf) {
    if (!buf) return;
    size_t len = strlen(buf);
    bc_write_raw((volatile uint8_t *)BC_KVA(BC_DRAM_LOG), BC_DRAM_SIZE, &dram_off, buf, len);
    bc_write_raw((volatile uint8_t *)BC_KVA(BC_PSTORE_ADDR), BC_PSTORE_SIZE, &pstore_off, buf, len);
}

void bc_printf(const char *fmt, ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) { if (n > (int)sizeof(tmp)) n = (int)sizeof(tmp); tmp[sizeof(tmp)-1] = 0; bc_puts(tmp); }
}

void bc_handoff_put(uint32_t cp, uint32_t arg) {
    volatile uint32_t *base = (volatile uint32_t *)BC_KVA(BC_HANDOFF_ADDR);
    base[1] = arg;                       /* payload first, magic last */
    base[0] = cp;
    base[2] = BC_HANDOFF_MAGIC;
    /* These are cached writes through the kseg alias; the next boot (and ATF,
     * which takes the CPU out of the SMC) reads the physical SRAM bytes. Without
     * the clean every boot reported "prv none", so the record proved nothing. */
    arch_clean_invalidate_cache_range((addr_t)(uintptr_t)base, 32);
    __asm__ volatile("dsb sy" ::: "memory");
}

bool bc_handoff_get(uint32_t *cp, uint32_t *arg) {
    volatile uint32_t *base = (volatile uint32_t *)BC_KVA(BC_HANDOFF_ADDR);
    arch_invalidate_cache_range((addr_t)(uintptr_t)base, 32);
    if (base[2] != BC_HANDOFF_MAGIC)
        return false;
    if (cp) *cp = base[0];
    if (arg) *arg = base[1];
    return true;
}
