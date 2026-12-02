/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Boot flow orchestration — T2.3b.
 *
 *   UFS LU2 -> boot_a/boot_b (Android boot image)   -> gzip Image -> decompress
 *   UFS LU2 -> vendor_boot_a/b (VNDRBOOT)           -> dt_table  -> raw FDT
 *   hand off to Linux via ATF MTK_SIP_KERNEL_BOOT_AARCH64 (see mt_boot.c).
 *
 * The slot is chosen by KAIHO_BOOT_SLOT (0 = a, 1 = b) and falls back to the
 * other slot when the preferred one has no valid Android boot image.
 *
 * Partition byte offsets are taken from MT6789_Android_scatter.xml (UFS_LU2):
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
#include <platform/mt_typedefs.h>
#include <platform/mt_ufs.h>
#include <platform/mt_boot.h>
#include <platform/mt_bootimg.h>
#include <platform/mt_gzip.h>

#if KAIHO_UFS_INIT_ONLY && !KAIHO_UFS_STOCK_INIT
#error "KAIHO_UFS_INIT_ONLY requires KAIHO_UFS_STOCK_INIT=1"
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

/* 0 = prefer slot a, 1 = prefer slot b. If the preferred slot has no valid
 * Android boot image, the other slot is tried, so a wrong guess cannot pick
 * an empty partition. */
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

status_t kaiho_boot_linux_from_storage(void) {
    static uint8_t hdr[4096] __attribute__((aligned(64)));
    status_t err;

    kaiho_status(1, "L boot: probing UFS...");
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

#if KAIHO_UFS_INIT_ONLY
    kaiho_status(3, "L UFS init-only: no UTP");
    mt_ufs_init_dump();
    return ERR_NOT_READY;
#endif

    /* ---- pick the boot slot and read its header ---- */
    uint64_t boot_off = KAIHO_BOOT_SLOT ? BOOT_B_OFF : BOOT_A_OFF;
    uint64_t vboot_off = KAIHO_BOOT_SLOT ? VBOOT_B_OFF : VBOOT_A_OFF;
    int tried_alt = 0;
    for (;;) {
        err = ufs_read_aligned(boot_off, sizeof(hdr), hdr);
        if (err == NO_ERROR && memcmp(hdr, "ANDROID!", 8) == 0)
            break;
        if (tried_alt) {
            if (err != NO_ERROR)
                return err;
            kaiho_status(3, "L no Android boot image");
            dprintf(CRITICAL, "boot: no ANDROID! in slot a or b\n");
            return ERR_NOT_FOUND;
        }
        if (err != NO_ERROR) {
            char line[48];
            snprintf(line, sizeof(line), "L hdr err=%d ocs=%x rsp=%02x hcs=%x d=%x",
                     (int)err, (unsigned)mt_ufs_last_ocs(),
                     (unsigned)mt_ufs_last_rsp(), (unsigned)mt_ufs_last_hcs(),
                     (unsigned)mt_ufs_last_diag());
            kaiho_status(3, "L boot hdr read failed");
            kaiho_status(4, line);

            /* Diagnose: zero-data TEST UNIT READY separates the command path
             * from the data path, then retry the read once. */
            (void)mt_ufs_testcmd(UFS_LU2);
            snprintf(line, sizeof(line), "L tur ocs=%x rsp=%02x",
                     (unsigned)mt_ufs_last_tur_ocs(), (unsigned)mt_ufs_last_tur_rsp());
            kaiho_status(5, line);

            err = ufs_read_aligned(boot_off, sizeof(hdr), hdr);
            if (err == NO_ERROR && memcmp(hdr, "ANDROID!", 8) == 0)
                break;
            kaiho_status(5, "L retry read failed");
        }
        /* The preferred slot is empty or unreadable: use the other one so a
         * wrong slot guess cannot pick an empty partition. */
        boot_off = (boot_off == BOOT_A_OFF) ? BOOT_B_OFF : BOOT_A_OFF;
        vboot_off = (vboot_off == VBOOT_A_OFF) ? VBOOT_B_OFF : VBOOT_A_OFF;
        tried_alt = 1;
        kaiho_status(6, boot_off == BOOT_B_OFF ? "L trying slot b" : "L trying slot a");
    }

    uint32_t hver = rd32(hdr + 40);
    uint32_t page = (hver >= 3) ? 4096 : rd32(hdr + 36);
    uint32_t kernel_size = rd32(hdr + 8);
    uint32_t ramdisk_size = rd32(hdr + 12);
    if (hver < 3)
        ramdisk_size = rd32(hdr + 16);
    dprintf(CRITICAL, "boot: ANDROID! slot=%c hver=%u page=%u kernel=%u ramdisk=%u\n",
            boot_off == BOOT_B_OFF ? 'b' : 'a', hver, page, kernel_size, ramdisk_size);
    kaiho_status(3, boot_off == BOOT_B_OFF ? "L boot_b parsed" : "L boot_a parsed");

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
    kaiho_status(5, "L kernel read ok");

    /* ---- decompress / copy to the load address ---- */
    uint8_t *kdst = (uint8_t *)pa_to_kva(KERNEL_PA);
    uint64_t text_offset = 0;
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
    } else if (bootimg_is_arm64_image(staging, kernel_size)) {
        memcpy(kdst, staging, kernel_size);
        kaiho_status(6, "L raw Image copied");
    } else {
        /* Unknown container: copy as-is (may still be a valid Image). */
        memcpy(kdst, staging, kernel_size);
        kaiho_status(6, "L kernel copied (raw)");
    }

    if (bootimg_is_arm64_image(kdst, 64))
        text_offset = rd64(kdst + 8);
    uint64_t entry = KERNEL_PA + text_offset;
    dprintf(CRITICAL, "boot: kernel entry=0x%llx (text_offset=0x%llx)\n",
            (unsigned long long)entry, (unsigned long long)text_offset);
    kaiho_status(8, "L entry ready");

    /* ---- read the DTB from vendor_boot_a ---- */
    uint8_t *ddst = (uint8_t *)pa_to_kva(DTB_PA);
    size_t dtb_copied = 0;
    {
        static uint8_t vhdr[4096] __attribute__((aligned(64)));
        err = ufs_read_aligned(vboot_off, sizeof(vhdr), vhdr);
        if (err == NO_ERROR && memcmp(vhdr, "VNDRBOOT", 8) == 0) {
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
    kaiho_status(9, "L DTB ready -> booting");

    /* ---- hand off to Linux via ATF ---- */
    return kaiho_boot_linux(entry, DTB_PA);
}
