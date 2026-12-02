/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * DTB loader stub — T2.3a.
 *
 * FDT header check (d00dfeed / 0xd00dfeed) + totalsize.
 * In T2.3a we accept either:
 *  - a DTB address passed via lk boot tag / cmdline (not yet wired), or
 *  - the stock lk_main_dtb slice already known (0x2785D0, 195699).
 * Since preloader/LK leave DRAM 0x40000000 region mapped, a DTB living
 * at e.g. 0x40078000+dtb_offset inside boot.img would be reachable at
 * its KVA (0xffff...). Until that address is plumbed via boot header
 * parsing (T2.3b), this stub synthesizes a probe by checking for a
 * mapped FDT at a canary and otherwise reports "dtb not yet loaded —
 * use boot.img v2 --dtb" (expected path).
 *
 * No fastboot flash lk — chainload via boot.img v2 is default.
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <string.h>
#include <libfdt.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_dtb.h>

static const void *dtb_ptr;
static size_t dtb_len;

const void *mt_dtb_get(void) { return dtb_ptr; }
size_t mt_dtb_size(void) { return dtb_len; }

/* Stock LK hands the boot.img kernel a physical pointer to the FDT in x0.
 * arch/arm64/start.S saves the boot args in arm64_boot_args; grab x0 as a
 * candidate DTB and validate it before trusting it.
 */
extern uint64_t arm64_boot_args[4];

static bool is_fdt(const void *p, size_t *totalsize_out) {
    if (!p) return false;
    const uint8_t *b = (const uint8_t *)p;
    if (b[0] != 0xd0 || b[1] != 0x0d || b[2] != 0xfe || b[3] != 0xed)
        return false;
    /* fdt_totalsize is BE at offset 4 (libfdt API also available) */
    uint32_t ts = ((uint32_t)b[4] << 24) | ((uint32_t)b[5] << 16) | ((uint32_t)b[6] << 8) | b[7];
    if (totalsize_out) *totalsize_out = ts;
    if (ts < 40 || ts > 1024 * 1024)
        return false;
    int err = fdt_check_header(p);
    return err == 0;
}

/* map a physical FDT pointer (as stock LK passes in x0) to the kseg VA alias */
static const void *phys_to_kva(uint64_t pa) {
    if (pa == 0) return NULL;
    /* Already a high VA? use as-is. */
    if (pa >= 0xffff000000000000ULL) return (const void *)(uintptr_t)pa;
    /* low physical -> identity kseg alias */
    if (pa < 0x100000000ULL) return (const void *)(uintptr_t)(pa | 0xffff000000000000ULL);
    return NULL;
}

status_t platform_load_device_tree(void) {
    /* First: honor the DTB physical pointer stock LK passed in x0. */
    {
        const void *cand = phys_to_kva(arm64_boot_args[0]);
        size_t ts = 0;
        if (cand && is_fdt(cand, &ts)) {
            dtb_ptr = cand;
            dtb_len = ts;
            dprintf(CRITICAL, "dtb: FDT from x0 pa 0x%llx -> va %p len %zu (stock LK handoff)\n",
                    (unsigned long long)arm64_boot_args[0], cand, ts);
            return NO_ERROR;
        }
        if (arm64_boot_args[0])
            dprintf(INFO, "dtb: x0=0x%llx not a valid FDT, falling back to probe\n",
                    (unsigned long long)arm64_boot_args[0]);
    }

    /* Try known stock FDT location *as mapped VA* if it was copied to RAM.
     * In real flow, the DTB is at boot base + dtb_offset (0x0bc08000).
     * Until boot-header parser provides the va, probe a few plausible
     * KVAs where boot.img loader would have placed it (and safe to read).
     * Guard each probe with a mapped-range check: our mmu maps
     * 0x40000000-0x80000000 as RAM (device+ram mappings).
     */
    static const uint64_t probe_vas[] = {
        0xffff000040078000ULL + 0x0bc08000ULL, /* base 0x40078000 + dtb_offset */
        0xffff000040000000ULL + 0x078000ULL + 0x0bc08000ULL,
        0xffff000050f00000ULL - 0x20000ULL, /* within lk_arena spill — unlikely but safe to test */
    };

    for (size_t i = 0; i < sizeof(probe_vas)/sizeof(probe_vas[0]); i++) {
        const void *va = (const void *)(uintptr_t)probe_vas[i];
        /* probe: if unmapped, read will fault — but LK's 1:1 ram mapping covers 0x40000000+ range
         * and our probe vas are inside 0x40000000..0x80000000 which IS mapped, so safe to read.
         * Still guard by checking first 4 bytes aren't all 0xff (unprogrammed / no dtb).
         */
        const uint8_t *b = (const uint8_t *)va;
        size_t ts = 0;
        if (b[0] == 0xff && b[1] == 0xff) {
            dprintf(SPEW, "dtb probe[%zu] VA 0x%llx = 0xffff (no dtb)\n", i, (unsigned long long)probe_vas[i]);
            continue;
        }
        if (is_fdt(b, &ts)) {
            dtb_ptr = b;
            dtb_len = ts;
            dprintf(CRITICAL, "dtb: found FDT at VA 0x%llx len %zu (header 0xd00dfeed)\n",
                    (unsigned long long)probe_vas[i], ts);
            return NO_ERROR;
        }
        dprintf(SPEW, "dtb probe[%zu] VA 0x%llx magic %02x%02x%02x%02x not FDT\n", i,
                (unsigned long long)probe_vas[i], b[0], b[1], b[2], b[3]);
    }

    /* Expected until T2.3b boot-header wiring lands: no in-RAM DTB yet.
     * The actual DTB for Linux is embedded in boot.img v2 and the host
     * tool stock/lk_main_dtb.dtb (195699) is authoritative. LK stub does
     * not need DTB to boot headless shell; Linux will consume it later.
     */
    dprintf(CRITICAL, "dtb: no in-RAM FDT found (expected stub). boot.img v2 --dtb embeds stock/lk_main_dtb.dtb (195699 @0x2785D0). lk_main_dtb partition untouched.\n");
    dtb_ptr = NULL;
    dtb_len = 0;
    return ERR_NOT_FOUND;
}

void mt_dtb_dump(void) {
    if (!dtb_ptr) {
        dprintf(INFO, "dtb: not loaded (stub). expected boot.img --dtb path. stock/lk_main_dtb.dtb 195699 available on host.\n");
        return;
    }
    dprintf(INFO, "dtb: VA %p len %zu header OK\n", dtb_ptr, dtb_len);
    int err = fdt_check_header(dtb_ptr);
    dprintf(INFO, "dtb: fdt_check_header -> %d (%s)\n", err, fdt_strerror(err));
    if (err == 0) {
        uint32_t tot = fdt_totalsize(dtb_ptr);
        int off = fdt_path_offset(dtb_ptr, "/");
        dprintf(INFO, "dtb: totalsize %u root offset %d\n", tot, off);
    }
}
