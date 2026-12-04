#include <lk/debug.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <lk/err.h>
#include <lk/reg.h>
#include <sys/types.h>
#include <platform.h>
#include <dev/uart.h>
#include <arch/arm64.h>
#include <arch/ops.h>

#include <kernel/vm.h>
#include <kernel/timer.h>

#include <mt_gic.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_gpt.h>
#include <platform/mt_clock.h>
#include <platform/mt_msdc.h>
#include <platform/mt_dtb.h>
#include "breadcrumb.h"
#include "kaiho_text.h"

/* ========================= */
/* MMU (WAJIB ADA SYMBOL)    */
/* ========================= */

#define VIRT_OFFSET 0xffff000000000000ULL

/* Stamped into the image and printed at boot so the built link personality can
 * be read without flashing it:
 *   strings build-mt6789-rock_kaiho/lk.bin | grep kaiho:personality
 * A lk-partition image must say lkpart; a chainload image flashed to `lk`
 * starts nothing at all (see target/mt6789-rock_kaiho/rules.mk). */
const char kaiho_personality[] =
#if KAIHO_BOOT_CHAINLOAD
    "kaiho:personality=chainload 0x40000000 boot.img-payload";
#else
    "kaiho:personality=lkpart 0x50f00000 fastboot-flash-lk";
#endif

/* Chainload (KAIHO_BOOT_CHAINLOAD=1): kaiho runs as boot.img v4 kernel loaded
 * at 0x40080000. Map only the low 1GiB alias of DRAM that includes the image
 * and the retained log buffers (0x48081000/0x48090000). We do NOT claim
 * 0x50f00000 (that is live stock LK / WRAP region) as normal RAM.
 *
 * WRAP (=0): linked at 0x50f00000, the stock lk partition base.
 */
struct mmu_initial_mapping mmu_initial_mappings[] = {
#if KAIHO_BOOT_CHAINLOAD
    {
        /* DRAM alias covering image (0x40000000, LK mb_kernel) through the DTB
         * (0x47c80000, LK mb_dtb) and retained logs (0x48081000/0x48090000).
         * 0x40000000..0x50000000. Does NOT claim 0x50f00000 (stock LK). */
        .phys = 0x40000000,
        .virt = 0x40000000 + VIRT_OFFSET,
        .size = 0x10000000,
        .flags = 0,
        .name = "ram",
    },
    {
        .phys = 0x00100000,
        .virt = 0x00100000 + VIRT_OFFSET,
        .size = 0x00f00000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "sram",
    },
    {
        .phys = 0x10000000,
        .virt = 0x10000000 + VIRT_OFFSET,
        .size = 0x10000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "io",
    },
#if KAIHO_FB_MARKER
    {
        /* Framebuffer for the 3-band execution marker (fb_pa 0xfe06c000).
         * DEVICE => uncached, writes hit DRAM immediately for DISP_RDMA0. */
        .phys = 0xfe000000,
        .virt = 0xfe000000 + VIRT_OFFSET,
        .size = 0x02000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "fb",
    },
    {
        /* Boot-logo decode buffer (0x13e5e7000): the live splash may scan out
         * from here rather than the main fb, so bands target both surfaces. */
        .phys = 0x13e000000,
        .virt = 0x13e000000 + VIRT_OFFSET,
        .size = 0x02000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "declogo",
    },
#endif
#else
    {
        .phys = 0x40000000,
        .virt = 0x40000000 + VIRT_OFFSET,
        .size = 0x40000000,
        .flags = 0,
        .name = "ram",
    },
    {
        .phys = 0x00100000,
        .virt = 0x00100000 + VIRT_OFFSET,
        .size = 0x00f00000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "sram",
    },
    {
        .phys = 0x10000000,
        .virt = 0x10000000 + VIRT_OFFSET,
        .size = 0x10000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "io",
    },
#if KAIHO_FB_MARKER
    {
        /* Framebuffer for the 3-band execution marker (fb_pa 0xfe06c000). */
        .phys = 0xfe000000,
        .virt = 0xfe000000 + VIRT_OFFSET,
        .size = 0x02000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "fb",
    },
    {
        /* Boot-logo decode buffer (0x13e5e7000): the live splash may scan out
         * from here rather than the main fb. */
        .phys = 0x13e000000,
        .virt = 0x13e000000 + VIRT_OFFSET,
        .size = 0x02000000,
        .flags = MMU_INITIAL_MAPPING_FLAG_DEVICE,
        .name = "declogo",
    },
#endif
#endif
    {0}
};

/* ========================= */
/* INTERRUPT — use real      */
/* platform/mediatek/mt6789/ */
/* interrupts.c (GIC)        */
/* ========================= */
/* platform_irq / platform_fiq are defined in interrupts.c */

/* ========================= */
/* DEBUG IO (UART HOOK)      */
/* ========================= */
/* platform_dputc / platform_dgetc are provided by debug.c (via mtk_get_current_uart) */

/* ========================= */
/* TIMER — real GPT driver   */
/* in mt_gpt.c + timer.c     */
/* ========================= */
/* current_time(), current_time_hires(), platform_set_periodic_timer() */
/* are provided by timer.c (GPT5) + mt_gpt.c (GPT4 free-run).          */

/* ========================= */
/* SMP STUB (WAJIB)          */
/* ========================= */

void mp_reschedule(int cpu) {}
void mp_set_curr_cpu_active(bool active) {}

struct mp_state {
    int dummy;
};

struct mp_state mp;

/* ========================= */
/* INIT                      */
/* ========================= */

/* PMM arena for the LK heap.
 * chainload: 0x41000000 (clean window after the image), 16 MiB. Never covers
 *   0x48080000+ (ram_console/mrdump) or 0x48090000+ (pstore) or 0x50f00000+
 *   (live stock LK).
 * WRAP: 0x52000000 / 16 MiB, above kaiho's image (linked at 0x50f00000; _end
 *   0x50f20000) so the arena never exposes the live code/stack as free pages.
 */
static pmm_arena_t lk_arena = {
    .name = "dram",
    .base = MEMBASE_ARENA,
    .size = MEMSIZE,
    .flags = PMM_ARENA_FLAG_KMAP,
};

void platform_init_mmu_mappings(void) {
    /* No dynamic fixups — static mmu_initial_mappings above is sufficient. */
}

#if KAIHO_FB_MARKER
/* Framebuffer bands. fb_pa = 0xfe06c000 is mapped DEVICE at
 * 0xffff0000fe000000 (offset 0x6c000). Band 1 (magenta) is done pre-MMU in
 * start.S; these are the post-MMU bands. */
#define FB_VA_BASE       0xffff0000fe000000ULL
#define FB_PA_OFFSET     0x0006c000ULL
#define DECLOGO_VA_BASE  0xffff00013e000000ULL
#define DECLOGO_PA_OFF   0x005e7000ULL   /* 0x13e5e7000 */
static void fb_fill_one(uint64_t va, uint32_t argb) {
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)va;
    for (uint32_t i = 0; i < (0x200000u / 4u); i++) p[i] = argb;
}
#if KAIHO_FB_STAGE_DEBUG
static void fb_fill(uint64_t byte_off, uint32_t argb) {
    /* Paint both candidate live surfaces so the band is visible regardless of
     * which buffer the display is scanning out. */
    fb_fill_one(FB_VA_BASE + FB_PA_OFFSET + byte_off, argb);
    fb_fill_one(DECLOGO_VA_BASE + DECLOGO_PA_OFF + byte_off, argb);
    __asm__ volatile("dsb sy" ::: "memory");
}
/* Small progress block: only this region is repainted per stage, so it does NOT
 * overwrite the on-screen text (which lives further down). Full-screen 2 MiB
 * fills destroyed the text. */
#define FB_PROGRESS_BYTES (0x40000u)  /* 256 KiB */
static void fb_fill_progress(uint32_t argb) {
    /* Write BOTH candidate live surfaces (main fb + dec-logo), as the working
     * colour bands did — the display may scan the dec-logo buffer. */
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(FB_VA_BASE + FB_PA_OFFSET);
    for (uint32_t i = 0; i < (FB_PROGRESS_BYTES / 4u); i++) p[i] = argb;
    volatile uint32_t *q = (volatile uint32_t *)(uintptr_t)(DECLOGO_VA_BASE + DECLOGO_PA_OFF);
    for (uint32_t i = 0; i < (FB_PROGRESS_BYTES / 4u); i++) q[i] = argb;
    __asm__ volatile("dsb sy" ::: "memory");
}
#define FB_BAND2_OFF (0x200000ULL)  /* cyan,  middle */
#define FB_BAND3_OFF (0x400000ULL)  /* green, lower-middle */

/* Single "progress band": painted at the SAME offset (fb+0x0, the top 2 MiB)
 * at each checkpoint, overwriting the previous colour. The FINAL colour on
 * screen therefore names the last stage reached — no ambiguity from band
 * ordering / display orientation. Callable from lk_main and low-level init. */
void kaiho_progress(int stage) {
    static const uint32_t colors[16] = {
        0xFFFF0000u, /* 0  red    : lk_main entry (reached C) */
        0xFFFF8000u, /* 1  orange : after kernel_init_early  */
        0xFFFFFF00u, /* 2  yellow : after arch_early_init    */
        0xFF00FF00u, /* 3  green  : platform_early_init entry*/
        0xFF00FFFFu, /* 4  cyan   : after uart_init_early    */
        0xFF0000FFu, /* 5  blue   : after GIC (interrupts)   */
        0xFF8000FFu, /* 6  purple : after gpt_init           */
        0xFFFFFFFFu, /* 7  white  : after TOPRGU wdt disable */
        0xFF00FF80u, /* 8  spring : after pmm_add_arena      */
        0xFFFF00FFu, /* 9  magenta: end of platform_early_init */
        0xFF400040u, /* 10 dk-purp: platform_init enter      */
        0xFF808080u, /* 11 grey   : after mt_clock_init      */
        0xFF00AA00u, /* 12 dk-grn : after mt_msdc_probe      */
        0xFFAA5500u, /* 13 brown  : after load_device_tree   */
        0xFF0055AAu, /* 14 dk-blu : end of platform_init     */
        0xFF000000u, /* 15 black  */
    };
    fb_fill_progress(colors[stage & 15]);
    /* Record the numeric stage (not just the colour) into a fixed FB slot so
     * the last stage reached can be read back exactly, independent of any
     * panel-refresh colour lag. 0xA5A50000 | stage. */
    *(volatile uint32_t *)(uintptr_t)(FB_VA_BASE + FB_PA_OFFSET + 0x3F000ULL)
        = 0xA5A50000u | (uint32_t)(stage & 0xff);
    __asm__ volatile("dsb sy" ::: "memory");
}
#else
void kaiho_progress(int stage) { (void)stage; }
#endif

/* ------------------------------------------------------------------ *
 * Fault indicator: no console geometry is known and no UART is
 * guaranteed, so we paint a coarse, geometry-independent signature into
 * the live scanout buffer (fb+0x0, 2 MiB) when a synchronous exception
 * is taken. We only encode the ESR exception class (EC, bits 31:26) as
 * the low byte of a 32bpp colour, so a single photograph of the top band
 * confirms:
 *   EC 0x24 => 0xFF000024 (data abort lower EL)
 *   EC 0x25 => 0xFF000025 (data abort same EL)
 *   EC 0x20 => 0xFF000020 (instruction abort lower EL)
 *   EC 0x21 => 0xFF000021 (instruction abort same EL)
 * The full ESR/FAR/ELR are also printed over UART1 (g_uart now defaults
 * to AP_UART0), which is the authoritative channel.
 * ------------------------------------------------------------------ */
void kaiho_fault_report(uint64_t esr, uint64_t far, uint64_t elr) {
    uint32_t ec = (uint32_t)((esr >> 26) & 0x3f);
    uint32_t color = 0xFF000000u | ec;
    fb_fill_one(FB_VA_BASE + FB_PA_OFFSET, color);
    __asm__ volatile("dsb sy" ::: "memory");
    /* Also print the numbers on screen in hex so no UART/expdb is needed.
     * Rows 21 and 34/35 so the panic screen (rows 22-32) cannot overwrite the
     * FAR/ELR lines. */
    char line[48];
    snprintf(line, sizeof(line), "SYNC EXC ec=%02x", (unsigned)ec);
    kaiho_fb_text(21, 0xFFFF0000u, 0xFF000000u, line);
    snprintf(line, sizeof(line), "ESR=%08x FARlo=%08x",
             (unsigned)esr, (unsigned)far);
    kaiho_fb_text(34, 0xFF00FF00u, 0xFF000000u, line);
    snprintf(line, sizeof(line), "FARhi=%08x ELRlo=%08x",
             (unsigned)(far >> 32), (unsigned)elr);
    kaiho_fb_text(35, 0xFF00FF00u, 0xFF000000u, line);
    snprintf(line, sizeof(line), "ELRhi=%08x ISS=%05x",
             (unsigned)(elr >> 32), (unsigned)(esr & 0x1ffffff));
    kaiho_fb_text(36, 0xFF00FF00u, 0xFF000000u, line);
}
/* On-screen status line, below the colour band. Text row 3 (24px tall cells)
 * so it never collides with the top progress band (rows 0-2 are covered by the
 * fb_fill(0x0, ...) 2 MiB band). This is how kaiho reports progress without a
 * UART: the last string drawn stays on screen across the WDT reboot. */
/* On-screen status line, drawn BELOW the colour band. kaiho_progress() fills
 * the top 2 MiB (rows 0..485 at 1080x4 stride) on every stage, so text must
 * live past that or the two overwrite each other (that produced the earlier
 * "glitchy unreadable text"). Text cell is 24px tall => row 0 starts at
 * y=0; the visible area for text is fb offset 0x200000.. (row >= 21). We start
 * at absolute row 21 (y=504px) so it is fully clear of the 2 MiB band. */
#define STATUS_ROW_BASE 21u
void kaiho_status(uint32_t row, const char *s) {
    kaiho_fb_text(STATUS_ROW_BASE + row, 0xFFFFFFFFu /* white */, 0xFF000000u /* black */, s);
}

/* Panic/assert rendering to the screen: split into <=44-char lines across
 * text rows below the status line so the reason is readable after the reboot. */
static void kaiho_screen_lines(const char *s) {
    char buf[45];
    uint32_t row = STATUS_ROW_BASE + 2;
    if (!s) return;
    kaiho_fb_text(STATUS_ROW_BASE + 1, 0xFFFF0000u /* red */, 0xFF000000u, "-- PANIC --");
    while (*s && row < STATUS_ROW_BASE + 12) {
        uint32_t n = 0;
        while (s[n] && s[n] != '\n' && n < 44) { buf[n] = s[n]; n++; }
        buf[n] = 0;
        kaiho_fb_text(row++, 0xFFFF8000u /* orange text */, 0xFF000000u, buf);
        if (s[n] == '\n') n++;
        s += n;
    }
}
void kaiho_panic_screen(const char *fmt, va_list ap) {
    char tmp[200];
    vsnprintf(tmp, sizeof(tmp), fmt ? fmt : "?", ap);
    kaiho_screen_lines(tmp);
}
void kaiho_panic_line(const char *s) {
    kaiho_screen_lines(s);
}
/* Encode the panic caller's address as four solid colour blocks (byte0..3),
 * each 120x120 px, at the top-left, drawn on both live surfaces. Solid blocks
 * need no font, so they render reliably; read bytes as: block R=byte0, G=byte1,
 * B=byte2, and a 4th block = byte3 (grayscale). */
void kaiho_panic_addr(uintptr_t caller) {
    uint32_t b0 = (caller >> 0) & 0xff, b1 = (caller >> 8) & 0xff;
    uint32_t b2 = (caller >> 16) & 0xff, b3 = (caller >> 24) & 0xff;
    uint32_t cols[4] = {
        (b0 << 16),                 /* block0: shows b0 in red   */
        (b1 << 8),                  /* block1: shows b1 in green */
        (b2 << 0),                  /* block2: shows b2 in blue  */
        (b3 * 0x010101u),           /* block3: b3 as gray        */
    };
    /* 4 solid blocks encoding the panic caller address (byte0..3) at y=1000,
     * using the TRUE panel stride 4352 (1088 px/row). */
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t x0 = i * 130;
        for (uint32_t s = 0; s < 2; s++) {
            volatile uint8_t *base = (s == 0)
                ? (volatile uint8_t *)(uintptr_t)(FB_VA_BASE + FB_PA_OFFSET)
                : (volatile uint8_t *)(uintptr_t)(DECLOGO_VA_BASE + DECLOGO_PA_OFF);
            for (uint32_t y = 0; y < 200; y++) {
                volatile uint32_t *line = (volatile uint32_t *)(base + (uint64_t)(900 + y) * 4352ull);
                for (uint32_t x = 0; x < 120; x++)
                    line[x0 + x] = 0xFF000000u | cols[i];
            }
        }
    }
    __asm__ volatile("dsb sy" ::: "memory");
}
#else
void kaiho_progress(int stage) { (void)stage; }
void kaiho_status(uint32_t row, const char *s) { (void)row; (void)s; }
void kaiho_panic_screen(const char *fmt, va_list ap) { (void)fmt; (void)ap; }
void kaiho_panic_line(const char *s) { (void)s; }
void kaiho_panic_addr(uintptr_t caller) { (void)caller; }
#endif

/* Forward decls for T2.3a probes used by the breadcrumb summary. */
extern uint32_t mt_mpidr_read(void);

extern uint64_t arm64_boot_args[4];

static void bc_summary(const char *stage) {
    /* Reads that are safe post-MMU. Values prove which subsystems came alive. */
    uint32_t pdn0 = DRV_Reg32(PERICFG_BASE + 0x10);
    uint32_t pdn1 = DRV_Reg32(PERICFG_BASE + 0x14);
    uint32_t emi  = DRV_Reg32(EMI_BASE + 0x0);
    uint32_t m0cfg = DRV_Reg32(MSDC0_BASE + 0x00);
    uint32_t m0int = DRV_Reg32(MSDC0_BASE + 0x2c);
    extern const void *mt_dtb_get(void);
    const void *fdt = mt_dtb_get();

    /* Distinct per-run tag so this string is visibly different from any prior
     * build: prints config MEMBASE/KERNEL_BASE plus the raw stock-LK x0 (DTB). */
    bc_printf("KAIHO_T2.3b_%s base=0x%08x kbase=0x%016llx x0=0x%016llx fdt=%p carrier=%s",
              stage, (uint32_t)MEMBASE, (unsigned long long)KERNEL_BASE,
              (unsigned long long)arm64_boot_args[0], fdt, "boot_a_chainload");
    bc_printf("KAIHO_T2.3b_%s PDN0=0x%08x PDN1=0x%08x EMI=0x%08x MSDC0_CFG=0x%08x MSDC0_INT=0x%08x",
              stage, pdn0, pdn1, emi, m0cfg, m0int);
    dprintf(CRITICAL, "kaiho breadcrumb[%s] written to 0x48081000 / 0x48090000 / 0x11D800\n", stage);
}

void platform_early_init(void) {
    bc_sram_checkpoint(2);   /* reached platform_early_init */
    dprintf(CRITICAL, "%s\n", kaiho_personality);
    kaiho_fb_set_orient(KAIHO_FB_ORIENT);
    kaiho_progress(3);       /* green: entered platform_early_init */
    kaiho_status(0, "1 platform_early_init enter");
#if KAIHO_FB_CALIB
    kaiho_fb_calib();        /* opt-in panel calibration; off in normal builds */
#endif
    uart_init_early();
    kaiho_progress(4);       /* cyan: after uart_init_early */
    kaiho_status(0, "2 uart_init_early ok");

#if defined(WITH_DEV_INTERRUPT) && WITH_DEV_INTERRUPT
    platform_init_interrupts();
#endif
    kaiho_progress(5);       /* blue: after GIC (interrupts) */
    kaiho_status(0, "3 GIC ok");
    gpt_init();
    kaiho_progress(6);       /* purple: after gpt_init */
    kaiho_status(0, "4 gpt_init ok  (last seen = blue/purple?)");

    /* Disable WDT (was WDT harness for preloader log dump). Normal boot must not spin.
     * TOPRGU key 0x22000000 + disable. Use DRV_WriteReg32 (ORs the KVA offset) —
     * a raw writel() writes the bare physical address which is unmapped under the
     * MMU (that was the expdb23 data abort, FAR=0x10007000). */
    DRV_WriteReg32(TOPRGU_BASE, 0x22000000);
    kaiho_progress(7);       /* white: after TOPRGU WDT disable */

#if KAIHO_BOOT_CHAINLOAD
    /* Diagnostic chainload build: do NOT expose a PMM arena. The kernel lives
     * in LK's mb_kernel (0x40000000), DTB at 0x47c80000, logs at 0x4808/9x,
     * stock LK at 0x50f00000. Allocating here risks clobbering them. */
    bc_sram_checkpoint(3);   /* arena gated (chainload diag) */
#else
    kaiho_status(0, "5 pmm_add_arena...");
    pmm_add_arena(&lk_arena);
    bc_sram_checkpoint(3);   /* arena up */
#endif
    kaiho_progress(8);       /* spring: after pmm arena */
    kaiho_status(0, "6 pmm_add_arena ok (kernel_up)");

    /* Early banner — stays. No WDT spin / infinite loop. */
    dprintf(CRITICAL, "\n\n=================================\n   HELLO WORLD FROM KAIHO LK!\n=================================\n\n");
    dprintf(CRITICAL, "kaiho mt6789 early_init: MEMBASE 0x%lx MEMSIZE 0x%x GIC+GPT up\n",
            (unsigned long)MEMBASE, (unsigned int)MEMSIZE);
    bc_summary("EARLY");
    kaiho_progress(9);       /* magenta: end of platform_early_init */
    kaiho_status(0, "7 platform_early_init DONE");
#if KAIHO_FB_CALIB
    /* Keep panel calibration and orientation colors available on demand. */
    kaiho_fb_calib();
    /* Orientation self-test: four "F"s (normal/mirror-X/mirror-Y/180). */
    kaiho_fb_orient_selftest();
#endif
}

void platform_init(void) {
    dprintf(INFO, "platform_init: T2.3a clock/msdc/dtb probe\n");
    bc_sram_checkpoint(4);   /* reached platform_init (GIC/GPT/arena ok) */
    kaiho_progress(10);      /* dk-purple: platform_init enter */
    kaiho_status(0, "P platform_init enter");

    mt_clock_init();
    kaiho_progress(11);      /* grey: after mt_clock_init */
    status_t ret = NO_ERROR;
#if KAIHO_BOOT_CHAINLOAD
    /* Diagnostic chainload build: skip the 4 MiB msdc stub malloc (no PMM arena).
     * Only do the read-only EMI/MSDC register probe via mt_msdc_dump(). */
    bc_puts("KAIHO_T2.3b: msdc stub alloc gated (chainload diag, no pmm arena)");
#else
    ret = mt_msdc_probe_and_register();
    if (ret != NO_ERROR) {
        dprintf(CRITICAL, "platform_init: msdc stub failed %d (continuing, RAM-only)\n", ret);
    }
#endif
    kaiho_progress(12);      /* dk-green: after mt_msdc_probe */
    ret = platform_load_device_tree();
    kaiho_progress(13);      /* brown: after load_device_tree */
    if (ret == NO_ERROR) {
        mt_dtb_dump();
    } else {
        dprintf(INFO, "platform_init: dtb not in RAM (stub, expected). chainload boot.img v4 for Linux.\n");
    }
    mt_msdc_dump();
    bc_sram_checkpoint(5);   /* T2.3a probes complete */
    bc_summary("DONE");
    kaiho_progress(14);      /* dk-blue: end of platform_init */
    dprintf(CRITICAL, "platform_init: done (%s)\n", kaiho_personality);

#if KAIHO_BOOT_LINUX
    /* T2.3b: real boot flow — UFS boot_a/vendor_boot_a -> Image.gz -> ATF SMC. */
    {
        extern status_t kaiho_boot_linux_from_storage(void);
        kaiho_status(0, "L boot flow: starting");
        dprintf(CRITICAL, "platform_init: KAIHO_BOOT_LINUX enabled\n");
        status_t berr = kaiho_boot_linux_from_storage();
        /* Reaching this line means the ATF SMC came back instead of booting;
         * kaiho_status(11/12) in mt_boot.c carries the id and the result. */
        kaiho_status(1, "L flow returned, ATF said no");
        dprintf(CRITICAL, "platform_init: boot flow returned %d\n", berr);
    }
#endif

#if KAIHO_FB_MARKER && KAIHO_FB_STAGE_DEBUG
    /* Band 3 (green): all of T2.3a ran. Painted in both personas. */
    fb_fill(FB_BAND3_OFF, 0xFF00FF00);
    bc_puts("KAIHO_FB: band3 green painted (T2.3a complete)");
#endif
#if KAIHO_BOOT_CHAINLOAD
    /* Deterministic termination: hold ~3 s so all 3 bands are visible, then
     * TOPRGU SWSYSRST warm reset so every attempt lands in preloader/expdb.
     * GPT4 free-runs at 13 MHz (mt_gpt.h GPT4_1MS_TICK): 104e6 ticks ~= 8 s,
     * long enough to read the SMC result rows before the reset. */
    volatile uint32_t t0 = DRV_Reg32(GPT4_DAT_REG);
    while ((uint32_t)(DRV_Reg32(GPT4_DAT_REG) - t0) < 104000000u) { ; }
    bc_puts("KAIHO_BOOT: issuing TOPRGU SWSYSRST warm reset now");
    dprintf(CRITICAL, "platform_init: TOPRGU SWSYSRST warm reset (chainload test)\n");
    DRV_WriteReg32(TOPRGU_BASE, 0x22000000);       /* WDT unlock key */
    DRV_WriteReg32(TOPRGU_BASE + 0x14, 0x12090001); /* SWSYSRST software reset */    while (1) { ; }                        /* wait for reset */
#endif
}