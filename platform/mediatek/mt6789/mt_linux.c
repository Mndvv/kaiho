/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Boot flow orchestration — T2.3b.
 *
 *   UFS LU2 -> boot_a/boot_b (Android boot image)   -> gzip Image -> decompress
 *   UFS LU2 -> boot_a/boot_b ramdisk + vendor_boot ramdisk -> initramfs
 *   UFS LU2 -> vendor_boot_a/b (VNDRBOOT)           -> dt_table  -> raw FDT
 *   /chosen patched with bootargs + linux,initrd-start/end
 *   hand off to Linux via ATF MTK_SIP_KERNEL_BOOT_AARCH64 (see mt_boot.c).
 *
 * The slot is read from the misc partition (Android BCB bootloader_control),
 * which is what fastboot and the update path rewrite on a slot switch.
 * KAIHO_BOOT_SLOT (0 = a, 1 = b) is only the fallback when misc holds no
 * valid BCB, and the other slot is tried when the chosen one has no valid
 * Android boot image.
 *
 * Partition byte offsets are taken from MT6789_Android_scatter.xml (UFS_LU2):
 *   misc          0x00008000  (512 KiB) 0x00008000..0x00088000
 *   lk_a          0x2d600000  ( 4 MiB)  0x2d600000..0x2da00000
 *   boot_a        0x2da00000  (64 MiB)  0x2da00000..0x31a00000
 *   vendor_boot_a 0x31a00000  (64 MiB)  0x31a00000..0x35a00000
 *   boot_b        0x54200000  (64 MiB)  0x54200000..0x58200000
 *   vendor_boot_b 0x58200000  (64 MiB)  0x58200000..0x5c200000
 *   userdata      0x308800000 (~10 GiB) — untouched by this flow
 *
 * LU2 logical block size is 4096 bytes.
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <string.h>
#include <stdio.h>
#include <libfdt.h>
#include <arch/ops.h>
#include <platform/mt_typedefs.h>
#include "breadcrumb.h"
#include <platform/mt_ufs.h>
#include <platform/mt_boot.h>
#include <platform/mt_bootimg.h>
#include <platform/mt_gzip.h>
#include <platform/mt_pstore.h>

#if KAIHO_UFS_INIT_ONLY && !KAIHO_UFS_STOCK_INIT
#error "KAIHO_UFS_INIT_ONLY requires KAIHO_UFS_STOCK_INIT=1"
#endif
#if KAIHO_BOOT_LINUX && !defined(KAIHO_BOOT_DIRECT)
#error "KAIHO_BOOT_DIRECT must be defined in the build"
#endif
#if KAIHO_UFS_PRE_HBA_PEER_PROBE && !KAIHO_UFS_STOCK_INIT
#error "KAIHO_UFS_PRE_HBA_PEER_PROBE requires KAIHO_UFS_STOCK_INIT=1"
#endif

#define UFS_LU2 2

/* Slot offsets from MT6789_Android_scatter.xml (linear addresses). */
#define BOOT_A_OFF   0x2da00000ULL
#define VBOOT_A_OFF  0x31a00000ULL
#define BOOT_B_OFF   0x54200000ULL
#define VBOOT_B_OFF  0x58200000ULL
#define DTBO_A_OFF   0x35a00000ULL
#define DTBO_B_OFF   0x5da00000ULL

/* Android boot control block inside misc: the legacy bootloader_message fills
 * the first 2048 bytes, bootloader_control follows it. */
#define MISC_OFF        0x00008000ULL
#define BCB_CTRL_OFF    2048u
#define BOOT_CTRL_MAGIC 0x42414342u   /* "BCAB" */

/* Where the kernel reads its initramfs from. This is vendor_boot's
 * ramdisk_addr in the stock image (0x66f00000 = 1.6 GiB), inside the first
 * DRAM bank, so it is reachable through the same 1:1 kseg window as the
 * kernel and the DTB. */
#define RAMDISK_PA   0x66f00000ULL
#define RAMDISK_MAX  0x04000000ULL   /* 64 MiB initrd ceiling */
#define DTB_BUF_MAX  0x00100000      /* base DT (191 KiB) + merged dtbo (257 KiB) */

/* LK's live scanout buffer (kaiho_text.c FB_VA_BASE/FB_PA_OFF), kept so the
 * handoff can describe the panel state honestly if it ever drives it. */
#define FB_BASE_PA   0xfe06c000u

/* Fallback slot when misc has no valid BCB: 0 = a, 1 = b. If the chosen slot
 * has no valid Android boot image, the other slot is tried, so a wrong guess
 * cannot pick an empty partition. */
#ifndef KAIHO_BOOT_SLOT
#define KAIHO_BOOT_SLOT 0
#endif

/* Fixed DRAM windows (kaiho maps phys 0x40000000..0x80000000 as kernel VA
 * 0xffff0000_xxxxxxxx). These sit below kaiho's own image at 0x50f00000. */
#define STAGING_PA   0x49000000ULL   /* compressed kernel (gzip) staging */
#define KERNEL_PA    0x40000000ULL   /* decompressed Image load address */
#define DTB_PA       0x47c80000ULL   /* FDT load address (MTK default) */
#define KERNEL_MAX   0x06000000ULL   /* 96 MiB decompressed cap */

static inline void *pa_to_kva(uint64_t pa) {
    return (void *)(uintptr_t)(pa | 0xffff000000000000ULL);
}

extern void kaiho_status(uint32_t row, const char *s);

static uint32_t rd32(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static uint64_t rd64(const void *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32((const uint8_t *)p + 4) << 32);
}

/* All our partition offsets are 4096-aligned, so read whole blocks straight
 * into the destination (no bounce buffer needed). The destination must have
 * room for the rounded-up block count. */
static status_t ufs_read_aligned(uint64_t off, size_t nbytes, void *buf) {
    if (off & 0xfff)
        return ERR_INVALID_ARGS;
    uint32_t nblocks = (uint32_t)((nbytes + 4095) / 4096);
    return mt_ufs_read(UFS_LU2, off / 4096, nblocks, buf);
}

/* Look up an Android partition in the device GPT (LU2, LBA1). The scatter
 * offsets are a template only: a custom ROM can repartition, and then every
 * hardcoded offset addresses the wrong data. Returns ERR_NOT_FOUND when the GPT
 * cannot be read or has no such entry, and the caller keeps the scatter value. */
static status_t gpt_lookup(const char *name, uint64_t *off_out, uint64_t *size_out) {
    static uint8_t sec[4096] __attribute__((aligned(64)));
    if (ufs_read_aligned(4096, sizeof(sec), sec) != NO_ERROR)
        return ERR_NOT_FOUND;
    if (memcmp(sec, "EFI PART", 8) != 0)
        return ERR_NOT_FOUND;
    uint64_t entry_lba = rd64(sec + 72);
    uint32_t count = rd32(sec + 80);
    uint32_t esz = rd32(sec + 84);
    if (count == 0 || count > 256 || esz < 128 || esz > 512 || (4096 % esz))
        return ERR_NOT_FOUND;

    uint64_t cached_lba = UINT64_MAX;
    for (uint32_t i = 0; i < count; i++) {
        uint64_t lba = entry_lba + (uint64_t)i * esz / 4096u;
        if (lba != cached_lba) {
            if (ufs_read_aligned(lba * 4096u, sizeof(sec), sec) != NO_ERROR)
                return ERR_NOT_FOUND;
            cached_lba = lba;
        }
        const uint8_t *e = sec + ((uint64_t)i * esz % 4096u);
        if (e[0] == 0 && e[1] == 0 && e[2] == 0 && e[3] == 0)
            continue;   /* empty entry */
        const uint8_t *n = e + 56;   /* UTF-16LE, up to 36 code units */
        size_t k = 0;
        while (name[k] && k < 36) {
            if (n[k * 2] != (uint8_t)name[k] || n[k * 2 + 1] != 0)
                break;
            k++;
        }
        if (!name[k]) {
            *off_out = rd64(e + 32) * 4096u;
            *size_out = (rd64(e + 40) - rd64(e + 32)) * 4096u;
            return NO_ERROR;
        }
    }
    return ERR_NOT_FOUND;
}

/* Active slot from the Android boot control block. Returns 0 (slot a), 1
 * (slot b) or -1 when misc cannot be read or holds no valid BCB, in which case
 * the caller falls back to the build-time slot. Also reports the observed magic
 * and read status so the screen can show why misc was not used. */
static int misc_slot(uint64_t misc_off, uint32_t *magic_out, status_t *read_err_out) {
    static uint8_t bcb[4096] __attribute__((aligned(64)));
    status_t err = ufs_read_aligned(misc_off, sizeof(bcb), bcb);
    *read_err_out = err;
    *magic_out = 0;
    if (err != NO_ERROR)
        return -1;
    const uint8_t *ctrl = bcb + BCB_CTRL_OFF;
    uint32_t magic = rd32(ctrl + 4);
    *magic_out = magic;
    if (magic != BOOT_CTRL_MAGIC)
        return -1;
    const char *suffix = (const char *)ctrl;   /* "_a" / "_b", NUL terminated */
    if (*suffix == '_')
        suffix++;
    if (*suffix == 'a' || *suffix == 'A')
        return 0;
    if (*suffix == 'b' || *suffix == 'B')
        return 1;
    return -1;
}

/* Short state of a boot slot header for the two-slot status line: read error,
 * valid Android header, or the first four bytes actually found. */
static const char *slot_hdr_state(status_t err, const uint8_t *h) {
    static char buf[2][12];
    static int idx;
    char *s = buf[idx];
    idx ^= 1;
    if (err != NO_ERROR)
        snprintf(s, sizeof(buf[0]), "e%d", (int)err);
    else if (memcmp(h, "ANDROID!", 8) == 0)
        snprintf(s, sizeof(buf[0]), "OK");
    else
        snprintf(s, sizeof(buf[0]), "%02x%02x%02x%02x", h[0], h[1], h[2], h[3]);
    return s;
}

/* Append a length-capped command-line fragment, collapsing whitespace so a
 * tab in the DTB's stock bootargs cannot glue two tokens together. */
static size_t cmdline_append(char *dst, size_t cap, size_t used,
                             const char *src, size_t src_max) {
    if (!src || !src_max)
        return used;
    size_t n = 0;
    while (n < src_max && src[n] && src[n] != '\n')
        n++;
    while (n && (src[n - 1] == ' ' || src[n - 1] == '\t'))
        n--;
    if (!n)
        return used;
    if (used && dst[used - 1] != ' ' && used + 1 < cap)
        dst[used++] = ' ';
    for (size_t i = 0; i < n && used + 1 < cap; i++)
        dst[used++] = (src[i] == '\t' || src[i] == '\n') ? ' ' : src[i];
    dst[used] = '\0';
    return used;
}

/* Clean+invalidate a physical range: the kernel is entered with caches off and
 * reads the initrd straight from DRAM. */
/* The DT LK carries is the platform template. The stock LK always merges the
 * `dtbo` partition over it (68067 bytes in, 263702 bytes out) before handing
 * the blob to the kernel, and the overlay is what adds the panel, PMIC and
 * board GPIO nodes. Without it the kernel finds no display to put tty0 on and
 * stops in early probe with no console, which on the panel looks exactly like a
 * silent hang.
 *
 * DTBO image: header { magic, total_size, header_size, entry_size, entry_count,
 * entries_offset, page_size, version } then entries { dt_size, dt_offset, id,
 * rev, custom[4] }, where dt_offset is absolute from the magic. The partition
 * file is wrapped by mkimg, so the magic is searched for, not assumed at 0.
 *
 * Every field of the container header and of the entries is big-endian
 * (mkdtimg); only the FDT the entry points at is little-endian. Read them
 * through rd32be, never rd32. */
#define DTBO_MAGIC  0xd7b7ab1eu   /* bytes d7 b7 ab 1e; read with rd32be */
#define DTBO_MAX    0x00200000u

static uint32_t rd32be(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return ((uint32_t)b[0] << 24) | ((uint32_t)b[1] << 16) |
           ((uint32_t)b[2] << 8) | (uint32_t)b[3];
}

static int dtbo_apply(uint64_t part_off, void *base, unsigned *count_out) {
    static uint8_t scan[8192] __attribute__((aligned(64)));
    *count_out = 0;
    if (ufs_read_aligned(part_off, sizeof(scan), scan) != NO_ERROR)
        return -1;

    size_t at = SIZE_MAX;
    for (size_t i = 0; i + 32 <= sizeof(scan); i++) {
        if (rd32be(scan + i) == DTBO_MAGIC) {
            at = i;
            break;
        }
    }
    if (at == SIZE_MAX)
        return -2;

    const uint8_t *h = scan + at;
    uint32_t total = rd32be(h + 4), hsize = rd32be(h + 8), esz = rd32be(h + 12);
    uint32_t count = rd32be(h + 16), eoff = rd32be(h + 20);
    *count_out = count;
    if (total < hsize || total > DTBO_MAX || hsize < 32 || esz < 32 ||
        count == 0 || count > 16 || eoff < hsize || eoff + count * esz > total)
        return -3;

    /* The entry has to be resident to apply it, and the kernel staging buffer
     * is free by now: the compressed image was inflated out of it already.
     * fdt_check_header() rejects any FDT that is not 8-byte aligned, and the
     * container sits at `at` bytes into the partition, so shift the staging
     * base to land the container on an 8-byte boundary. */
    size_t need = (at + total + 4095) & ~(size_t)4095;
    size_t skew = (8 - (at & 7)) & 7;
    if (need + skew > 0x01000000)
        return -4;
    uint8_t *img = (uint8_t *)pa_to_kva(STAGING_PA) + skew;
    if (ufs_read_aligned(part_off, need, img) != NO_ERROR)
        return -5;

    const uint8_t *t = img + at;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *e = t + eoff + (size_t)i * esz;
        uint32_t dsize = rd32be(e), doff = rd32be(e + 4);
        if (dsize < 64 || doff < hsize || (uint64_t)doff + dsize > total)
            continue;
        void *ovl = (void *)(uintptr_t)(t + doff);
        if (fdt_check_header(ovl) != 0 || fdt_totalsize(ovl) > dsize)
            continue;
        int orc = fdt_overlay_apply(base, ovl);
        dprintf(CRITICAL, "boot: dtbo entry %u id=%u rev=%u size=%u -> %d\n",
                (unsigned)i, (unsigned)rd32be(e + 8), (unsigned)rd32be(e + 12),
                (unsigned)dsize, orc);
        if (orc == 0)
            return (int)i;
    }
    return -6;
}

static void flush_pa(uint64_t pa, size_t len) {
    if (!len)
        return;
    uint64_t va = (pa | 0xffff000000000000ULL) & ~0x3fULL;
    uint64_t end = ((pa + len + 0x3fULL) & ~0x3fULL) | 0xffff000000000000ULL;
    arch_clean_invalidate_cache_range((addr_t)va, (size_t)(end - va));
}

status_t kaiho_boot_linux_from_storage(void) {
    static uint8_t hdr[4096] __attribute__((aligned(64)));
    static uint8_t hdr_alt[4096] __attribute__((aligned(64)));
    static uint8_t vhdr[4096] __attribute__((aligned(64)));
    bool have_vhdr;
    size_t rd_len;
    status_t err;

    kaiho_status(1, "L boot: probing UFS...");
    /* The kernel has no console we can see (CONFIG_VT is off and the UART is
     * not wired out), so the previous boot's kernel log is read back from the
     * ramoops window and drawn under the status block. */
    mt_pstore_show_prev();
    {
        char jl[40];
        snprintf(jl, sizeof(jl), "L prv jump=%u", mt_pstore_get_jump_count());
        kaiho_status(19, jl);
    }
    /* What the previous boot did on its way into ATF: cp=6 means the SMC was
     * issued and never returned (ATF took the kernel, which reset us); cp=7
     * means ATF refused and arg carries the SIP return code. */
    {
        uint32_t pcp = 0, parg = 0;
        char pl[48];
        if (bc_handoff_get(&pcp, &parg))
            snprintf(pl, sizeof(pl), "L prv cp=%u arg=%x",
                     (unsigned)pcp, (unsigned)parg);
        else
            snprintf(pl, sizeof(pl), "L prv none");
        kaiho_status(10, pl);
    }
    err = mt_ufs_probe();
    if (err != NO_ERROR) {
        kaiho_status(2, "L UFS probe failed");
        return err;
    }
    err = mt_ufs_init();
    if (err != NO_ERROR) {
        /* A failed init can mean an inherited request remains outstanding or
         * cold initialization left the link down. Never ring a doorbell in
         * either state. */
        char line[48];
        snprintf(line, sizeof(line), "L UFS init stage=%u err=%d",
                 (unsigned)mt_ufs_init_stage(), (int)err);
        kaiho_status(3, line);
        dprintf(CRITICAL, "boot: UFS init stage=%u err=%d\n",
                (unsigned)mt_ufs_init_stage(), (int)err);
        mt_ufs_init_dump();
        return err;
    } else {
        kaiho_status(2, "L UFS ok");
    }

    /* A successful init only proves the register writes were accepted; ask the
     * device itself before the GPT or any partition read. If it does not
     * answer, rebuild the controller once and ask again. */
    {
        char line[56];
        uint32_t tur = mt_ufs_testcmd(UFS_LU2);
        snprintf(line, sizeof(line), "L link chk ocs=%x is=%x dbr=%x",
                 (unsigned)tur, (unsigned)mt_ufs_last_is(),
                 (unsigned)mt_ufs_last_dbr());
        kaiho_status(3, line);
        if (tur != 0) {
            int rrc = mt_ufs_recover();
            uint32_t tur2 = rrc == 0 ? mt_ufs_testcmd(UFS_LU2) : 0xffu;
            snprintf(line, sizeof(line), "L link rec rc=%d ocs=%x",
                     rrc, (unsigned)tur2);
            kaiho_status(4, line);
            if (tur2 != 0) {
                dprintf(CRITICAL, "boot: UFS device not ready after recovery\n");
                mt_ufs_init_dump();
                return ERR_NOT_READY;
            }
        } else {
            kaiho_status(4, "L link dev ready");
        }
    }

    /* The link came up in whatever mode the previous stage left it in. Measure
     * it and try to raise it to HS-G3 before the multi-MB partition reads. */
    mt_ufs_pwr_probe();

#if KAIHO_UFS_INIT_ONLY
    kaiho_status(3, "L UFS init-only: no UTP");
    mt_ufs_init_dump();
    return ERR_NOT_READY;
#endif

    /* ---- probe both boot slots, then pick one ---- */
    char line[48];
    /* The device GPT wins over the scatter template when it can be read. */
    uint64_t misc_off = MISC_OFF, boot_a_off = BOOT_A_OFF, boot_b_off = BOOT_B_OFF;
    uint64_t vboot_a_off = VBOOT_A_OFF, vboot_b_off = VBOOT_B_OFF;
    uint64_t dtbo_a_off = DTBO_A_OFF, dtbo_b_off = DTBO_B_OFF;
    uint64_t part_size = 0;
    bool have_gpt = true, gpt_partial = false;

    if (gpt_lookup("misc", &misc_off, &part_size) != NO_ERROR)
        have_gpt = false;
    if (gpt_lookup("boot_a", &boot_a_off, &part_size) != NO_ERROR)
        gpt_partial = true;
    if (gpt_lookup("boot_b", &boot_b_off, &part_size) != NO_ERROR)
        gpt_partial = true;
    if (gpt_lookup("vendor_boot_a", &vboot_a_off, &part_size) != NO_ERROR)
        gpt_partial = true;
    if (gpt_lookup("vendor_boot_b", &vboot_b_off, &part_size) != NO_ERROR)
        gpt_partial = true;
    if (gpt_lookup("dtbo_a", &dtbo_a_off, &part_size) != NO_ERROR)
        gpt_partial = true;
    if (gpt_lookup("dtbo_b", &dtbo_b_off, &part_size) != NO_ERROR)
        gpt_partial = true;

    uint32_t bcb_magic = 0;
    status_t bcb_err = NO_ERROR;
    int mslot = misc_slot(misc_off, &bcb_magic, &bcb_err);

    status_t err_a = ufs_read_aligned(boot_a_off, sizeof(hdr_alt), hdr_alt);
    bool ok_a = err_a == NO_ERROR && memcmp(hdr_alt, "ANDROID!", 8) == 0;
    status_t err_b = ufs_read_aligned(boot_b_off, sizeof(hdr), hdr);
    bool ok_b = err_b == NO_ERROR && memcmp(hdr, "ANDROID!", 8) == 0;

    /* The BCB is authoritative once valid; the build-time slot is a guess that
     * may be wrong, so it may fall over to the other slot. */
    int want = (mslot >= 0) ? mslot : (KAIHO_BOOT_SLOT ? 1 : 0);
    int chosen;
    if (want == 0)
        chosen = ok_a ? 0 : (mslot < 0 && ok_b ? 1 : -1);
    else
        chosen = ok_b ? 1 : (mslot < 0 && ok_a ? 0 : -1);

    snprintf(line, sizeof(line), "L hdr a=%s b=%s", slot_hdr_state(err_a, hdr_alt),
             slot_hdr_state(err_b, hdr));
    kaiho_status(1, line);
    if (!have_gpt) {
        snprintf(line, sizeof(line), "L no gpt, scatter offs");
        kaiho_status(3, line);
    } else if (gpt_partial) {
        snprintf(line, sizeof(line), "L gpt partial");
        kaiho_status(3, line);
    }
    if (mslot < 0) {
        snprintf(line, sizeof(line), "L misc: e=%d m=%08x", (int)bcb_err,
                 (unsigned)bcb_magic);
        kaiho_status(5, line);
    }

    if (chosen < 0) {
        dprintf(CRITICAL, "boot: slot %c unusable (a err=%d ok=%d, b err=%d ok=%d)\n",
                want ? 'b' : 'a', (int)err_a, ok_a, (int)err_b, ok_b);
        kaiho_status(0, mslot >= 0 ? "L slot: misc image unusable" :
                                   "L slot: no boot image");
        if (want == 0)
            return err_a != NO_ERROR ? err_a : ERR_NOT_FOUND;
        return err_b != NO_ERROR ? err_b : ERR_NOT_FOUND;
    }

    uint64_t boot_off = chosen ? boot_b_off : boot_a_off;
    uint64_t vboot_off = chosen ? vboot_b_off : vboot_a_off;
    uint64_t dtbo_off = chosen ? dtbo_b_off : dtbo_a_off;
    if (chosen == 0)
        memcpy(hdr, hdr_alt, sizeof(hdr));
    if (chosen != want)
        kaiho_status(7, chosen ? "L trying slot b" : "L trying slot a");

    uint32_t hver = rd32(hdr + 40);
    uint32_t page = (hver >= 3) ? 4096 : rd32(hdr + 36);
    if (!page)
        page = 4096;
    uint32_t kernel_size = rd32(hdr + 8);
    uint32_t ramdisk_size = rd32(hdr + 12);
    if (hver < 3)
        ramdisk_size = rd32(hdr + 16);
    dprintf(CRITICAL, "boot: ANDROID! slot=%c hver=%u page=%u kernel=%u ramdisk=%u\n",
            chosen ? 'b' : 'a', hver, page, kernel_size, ramdisk_size);
    kaiho_status(3, chosen ? "L boot_b parsed" : "L boot_a parsed");
    snprintf(line, sizeof(line), "L slot: misc=%s boot=%c",
             mslot < 0 ? "?" : (mslot ? "b" : "a"), chosen ? 'b' : 'a');
    kaiho_status(0, line);

    if (kernel_size == 0 || kernel_size > 0x04000000u) {
        kaiho_status(4, "L bad kernel size");
        return ERR_BAD_LEN;
    }

    /* ---- read the (possibly compressed) kernel into staging ---- */
    uint8_t *staging = (uint8_t *)pa_to_kva(STAGING_PA);
    kaiho_status(4, "L reading kernel...");
    err = ufs_read_aligned(boot_off + page, kernel_size, staging);
    if (err != NO_ERROR) {
        kaiho_status(5, "L kernel read failed");
        return err;
    }
    snprintf(line, sizeof(line), "L kernel read ok %llums n=%u",
             (unsigned long long)(mt_ufs_last_read_us() / 1000u),
             mt_ufs_last_read_cmds());
    kaiho_status(5, line);

    /* ---- decompress / copy to the load address ---- */
    uint8_t *kdst = (uint8_t *)pa_to_kva(KERNEL_PA);
    uint64_t text_offset = 0;
    size_t klen = 0;
    if (bootimg_is_gzip(staging, kernel_size)) {
        size_t out = 0;
        kaiho_status(6, "L inflating Image.gz...");
        int gerr = gz_inflate(staging, kernel_size, kdst, (size_t)KERNEL_MAX, &out);
        if (gerr != 0) {
            kaiho_status(7, "L inflate failed");
            dprintf(CRITICAL, "boot: gz_inflate -> %d\n", gerr);
            return ERR_IO;
        }
        dprintf(CRITICAL, "boot: inflated %u -> %zu bytes\n", kernel_size, out);
        kaiho_status(7, "L inflated ok");
        klen = out;
    } else if (bootimg_is_arm64_image(staging, kernel_size)) {
        memcpy(kdst, staging, kernel_size);
        kaiho_status(6, "L raw Image copied");
        klen = kernel_size;
    } else {
        /* Unknown container: copy as-is (may still be a valid Image). */
        memcpy(kdst, staging, kernel_size);
        kaiho_status(6, "L kernel copied (raw)");
        klen = kernel_size;
    }

    if (bootimg_is_arm64_image(kdst, 64))
        text_offset = rd64(kdst + 8);
    uint64_t entry = KERNEL_PA + text_offset;
    dprintf(CRITICAL, "boot: kernel entry=0x%llx (text_offset=0x%llx)\n",
            (unsigned long long)entry, (unsigned long long)text_offset);
    kaiho_status(8, "L entry ready");

    /* ---- build the initramfs: boot.img ramdisk, then the vendor ramdisk ----
     * Android's first-stage init lives in the boot.img ramdisk and the vendor
     * ramdisk carries the device modules and init hooks. The kernel takes both
     * as one initramfs, generic first so the vendor files layer on top. Stock
     * LK does exactly this; without it the kernel reaches user space with an
     * empty rootfs and panics before anything can be logged. */
    have_vhdr = ufs_read_aligned(vboot_off, sizeof(vhdr), vhdr) == NO_ERROR &&
                memcmp(vhdr, "VNDRBOOT", 8) == 0;
    uint8_t *rd = (uint8_t *)pa_to_kva(RAMDISK_PA);
    rd_len = 0;
    unsigned long long rd_us = 0;
    uint32_t rd_cmds = 0;
    if (ramdisk_size && ramdisk_size <= RAMDISK_MAX) {
        uint64_t koff = page + ((kernel_size + (uint64_t)page - 1) &
                                ~((uint64_t)page - 1));
        kaiho_status(4, "L reading initrd...");
        err = ufs_read_aligned(boot_off + koff, ramdisk_size, rd);
        if (err != NO_ERROR) {
            kaiho_status(4, "L initrd read failed");
            return err;
        }
        rd_len = ramdisk_size;
        rd_us += mt_ufs_last_read_us();
        rd_cmds += mt_ufs_last_read_cmds();
    }
    if (have_vhdr) {
        uint32_t vpage = rd32(vhdr + 12);
        uint32_t vrsize = rd32(vhdr + 24);
        size_t at = rd_len ? ((rd_len + 4095) & ~(size_t)4095) : 0;
        if (!vpage)
            vpage = 4096;
        if (vrsize && vrsize <= RAMDISK_MAX && at + vrsize <= RAMDISK_MAX) {
            err = ufs_read_aligned(vboot_off + vpage, vrsize, rd + at);
            if (err == NO_ERROR)
                rd_len = at + vrsize;
            else
                dprintf(CRITICAL, "boot: vendor ramdisk read -> %d\n", (int)err);
            rd_us += mt_ufs_last_read_us();
            rd_cmds += mt_ufs_last_read_cmds();
        }
    }
    dprintf(CRITICAL, "boot: initrd %zu bytes at 0x%llx (%llu ms, %u cmds)\n", rd_len,
            (unsigned long long)RAMDISK_PA, rd_us / 1000u, rd_cmds);
    if (rd_len) {
        snprintf(line, sizeof(line), "L initrd %uM ok %llums n=%u",
                 (unsigned)(rd_len >> 20), rd_us / 1000u, rd_cmds);
        kaiho_status(4, line);
    } else {
        kaiho_status(4, "L initrd none");
    }

    /* ---- read the DTB from vendor_boot_a ---- */
    uint8_t *ddst = (uint8_t *)pa_to_kva(DTB_PA);
    size_t dtb_copied = 0;
    int dtbo_rc = -1;
    unsigned dtbo_cnt = 0;
    {
        if (have_vhdr) {
            uint32_t vpage = rd32(vhdr + 12);
            uint32_t vrsize = rd32(vhdr + 24);
            uint32_t dtb_size = rd32(vhdr + 2100);
            if (!vpage)
                vpage = 4096;
            size_t dtb_off = (vpage + vrsize + vpage - 1) & ~(size_t)(vpage - 1);
            dprintf(CRITICAL, "boot: VNDRBOOT page=%u vr=%u dtb_size=%u dtb_off=0x%zx\n",
                    vpage, vrsize, dtb_size, dtb_off);
            if (dtb_size && dtb_size < 0x100000) {
                uint8_t *tmp = (uint8_t *)pa_to_kva(STAGING_PA);
                err = ufs_read_aligned(vboot_off + dtb_off, dtb_size, tmp);
                if (err == NO_ERROR) {
                    size_t ts = 0;
                    const void *fdt = bootimg_find_fdt(tmp, dtb_size, &ts);
                    if (fdt) {
                        memcpy(ddst, fdt, ts);
                        dtb_copied = ts;
                        dprintf(CRITICAL, "boot: FDT %zu bytes -> 0x%llx\n",
                                ts, (unsigned long long)DTB_PA);
                    }
                }
            }
        }
    }

    if (!dtb_copied) {
        /* Fallback: reuse whatever DTB the earlier stub found (x0 / probes). */
        extern const void *mt_dtb_get(void);
        extern size_t mt_dtb_size(void);
        const void *fdt = mt_dtb_get();
        size_t ts = mt_dtb_size();
        if (fdt && ts) {
            memcpy(ddst, fdt, ts);
            dtb_copied = ts;
            dprintf(CRITICAL, "boot: FDT from mt_dtb_get %zu bytes\n", ts);
        }
    }
    if (!dtb_copied) {
        kaiho_status(9, "L no DTB found");
        return ERR_NOT_FOUND;
    }
    /* ---- patch /chosen: kernel cmdline + initrd handoff ----
     * The kernel learns the initramfs only from these properties, and
     * first-stage init needs the slot suffix to pick system/vendor. The stock
     * DTB's bootargs are the LK defaults; the boot.img and vendor_boot
     * cmdlines are appended so their parameters win. */
    {
        char args[1024];
        char suffix[80];
        size_t used = 0;
        args[0] = '\0';
        int rc = fdt_open_into(ddst, ddst, DTB_BUF_MAX);
        if (rc != 0) {
            kaiho_status(6, "L dtb: no room");
        } else {
            /* Merge the board's dtbo overlay before anything is patched: the
             * stock flow always does, and the base DT alone has no panel or
             * regulator nodes for the kernel to boot with. */
            dtbo_rc = dtbo_apply(dtbo_off, ddst, &dtbo_cnt);
            dprintf(CRITICAL, "boot: dtbo off=0x%llx entries=%u -> %d (%u bytes)\n",
                    (unsigned long long)dtbo_off, dtbo_cnt, dtbo_rc,
                    (unsigned)fdt_totalsize(ddst));
            /* Give the kernel a ramoops backend before anything else: it is the
             * only channel that can carry the kernel's own log back to us. */
            {
                int prc = mt_pstore_add_dt(ddst);
                if (prc != 0)
                    dprintf(CRITICAL, "boot: ramoops node -> %d\n", (int)prc);
                kaiho_status(16, prc == 0 ? "L ramoops node ok" : "L ramoops node FAIL");
            }
            int choff = fdt_path_offset(ddst, "/chosen");
            if (choff < 0)
                choff = fdt_add_subnode(ddst, 0, "chosen");
            int blen = 0;
            const char *dtb_args = (choff >= 0) ?
                fdt_getprop(ddst, choff, "bootargs", &blen) : NULL;
            used = cmdline_append(args, sizeof(args), used, dtb_args,
                                  (dtb_args && blen > 0) ? (size_t)blen : 0);
            used = cmdline_append(args, sizeof(args), used,
                                  (const char *)(hdr + (hver >= 3 ? 44 : 64)),
                                  hver >= 3 ? 1536 : 512);
            if (have_vhdr)
                used = cmdline_append(args, sizeof(args), used,
                                      (const char *)(vhdr + 28), 2048);
            snprintf(suffix, sizeof(suffix),
                     "androidboot.slot_suffix=_%c androidboot.force_normal_boot=1",
                     chosen ? 'b' : 'a');
            used = cmdline_append(args, sizeof(args), used, suffix, sizeof(suffix));
            /* No display props: LK paints the panel but never runs the LCM init
             * sequence, so the shipped /chosen template (islcm_inited = 0) is
             * the truthful state and lets the MTK DRM driver do its own panel
             * bring-up. Overriding it made the kernel claim a panel it had not
             * programmed. There is also no console to gain: this kernel has no
             * VT and no fbdev at all (no fbcon, no simple-framebuffer, no
             * register_framebuffer), so a framebuffer console cannot exist.
             * Only /chosen properties are written here, and nothing adds a node
             * after choff is resolved: fdt_add_subnode() at the root shifts the
             * structure block and invalidates cached offsets. */
            rc = (choff >= 0) ? fdt_setprop_string(ddst, choff, "bootargs", args)
                              : -1;
            if (rc == 0 && rd_len) {
                rc = fdt_setprop_u64(ddst, choff, "linux,initrd-start", RAMDISK_PA);
                if (rc == 0)
                    rc = fdt_setprop_u64(ddst, choff, "linux,initrd-end",
                                         RAMDISK_PA + rd_len);
            }
            if (rc == 0)
                fdt_pack(ddst);
            dprintf(CRITICAL, "boot: fdt fixup rc=%d args='%s'\n", rc, args);
            kaiho_status(6, rc == 0 ? "L dtb args ok" : "L dtb args FAIL");
            /* The panel is the only console we can read back, so show where
             * the cmdline starts and ends: a blank screen after the handoff is
             * then either a kernel without a console or a kernel already gone. */
            {
                char al[48];
                size_t alen = strlen(args);
                snprintf(al, sizeof(al), "L argA %.36s", args);
                kaiho_status(17, al);
                snprintf(al, sizeof(al), "L argB ...%.32s",
                         alen > 32 ? args + alen - 32 : args);
                kaiho_status(18, al);
            }
        }
    }
    kaiho_status(9, "L DTB ready -> booting");

    /* ---- READ(10) chunk benchmark ----
     * The initrd read dominated the boot. Read the same 1 MiB twice, once with
     * 32-block (128 KiB) commands and once with 256-block (1 MiB) commands: if
     * the second is close to 8x faster the cost is per-command round trips, not
     * bandwidth. Staging is free here (the kernel is already inflated). */
    {
        uint8_t *bs = (uint8_t *)pa_to_kva(STAGING_PA);
        char bline[64];
        status_t e1 = mt_ufs_read_blocks(0, vboot_off / 4096u, 256u, bs, 32u);
        uint64_t t_small = mt_ufs_last_read_us();
        status_t e2 = mt_ufs_read_blocks(0, vboot_off / 4096u, 256u, bs, 256u);
        uint64_t t_big = mt_ufs_last_read_us();
        snprintf(bline, sizeof(bline), "L bnch 1M: 128K=%llums 1M=%llums%s",
                 (unsigned long long)(t_small / 1000u),
                 (unsigned long long)(t_big / 1000u),
                 (e1 || e2) ? " E" : "");
        kaiho_status(19, bline);
        dprintf(CRITICAL, "boot: chunk bench %llu/%llu us (%d/%d)\n",
                t_small, t_big, (int)e1, (int)e2);
    }

    /* One row of DT facts before the handoff: whether the merged tree still has
     * the memory and cpu nodes the kernel needs before any console exists, how
     * the dtbo merge went, and how big the blob is. */
    {
        char dline[64];
        int mem_n = fdt_path_offset(ddst, "/memory");
        int cpu_n = fdt_path_offset(ddst, "/cpus");
        unsigned kb = (unsigned)(fdt_totalsize(ddst) >> 10);
        if (dtbo_rc >= 0)
            snprintf(dline, sizeof(dline), "L dtb mem=%c cpu=%c dtbo=%u %uK",
                     mem_n >= 0 ? 'Y' : 'n', cpu_n >= 0 ? 'Y' : 'n',
                     (unsigned)dtbo_rc, kb);
        else
            snprintf(dline, sizeof(dline), "L dtb mem=%c cpu=%c dtbo=%d/%u %uK",
                     mem_n >= 0 ? 'Y' : 'n', cpu_n >= 0 ? 'Y' : 'n',
                     dtbo_rc, dtbo_cnt, kb);
        kaiho_status(17, dline);
    }

    /* The captured kernel log is already in DRAM (it came back from ramoops).
     * Put the whole thing into expdb before the link is restored to PWM, so it
     * can be pulled with `mtk r expdb` instead of being read off the panel. */
    {
        uint64_t exp_off = 0, exp_size = 0;
        if (gpt_lookup("expdb", &exp_off, &exp_size) == NO_ERROR)
            mt_pstore_dump_expdb(exp_off, exp_size);
        else
            kaiho_status(20, "L expdb: not in GPT");
    }

    /* All reads are done: hand the kernel the link state its own ufs-mtk driver
     * expects at probe, and say on screen whether the drop took. */
    mt_ufs_link_restore();

    /* ---- hand off to Linux via ATF ---- */
    /* kaiho_boot_linux_smc() flushes the Image and the DTB, but the direct
     * entry path (KAIHO_BOOT_DIRECT=1) never reaches it. The kernel is entered
     * with caches off, so everything we wrote through LK's D-cache must be
     * cleaned here for both paths or the kernel reads stale DRAM. */
    flush_pa(KERNEL_PA, klen);
    flush_pa(RAMDISK_PA, rd_len);
    flush_pa(DTB_PA, DTB_BUF_MAX);
    __asm__ volatile("dsb sy" ::: "memory");
    return kaiho_boot_linux(entry, DTB_PA);
}
