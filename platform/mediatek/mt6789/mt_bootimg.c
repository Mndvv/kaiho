/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Android boot image / vendor_boot parser — T2.3b.
 *
 * Header layouts implemented per the Android boot image spec:
 *   v0-v2: magic "ANDROID!", page_size @0x24, hdr_version @0x28
 *   v3-v4: magic "ANDROID!", page_size fixed 4096, hdr_version @0x28
 *   vendor_boot v3/v4: magic "VNDRBOOT", page_size @0x0c, dtb_size @0x834
 */
#include <lk/debug.h>
#include <lk/err.h>
#include <string.h>
#include <platform/mt_typedefs.h>
#include <platform/mt_bootimg.h>

#define BOOT_MAGIC_ANDROID "ANDROID!"
#define BOOT_MAGIC_VENDOR  "VNDRBOOT"

/* dt_table_header magic used by the vendor_boot dtb section on this device. */
#define DT_TABLE_MAGIC 0xd7b7ab1e

static inline uint32_t rd32(const void *p) {
    const uint8_t *b = (const uint8_t *)p;
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}
static inline uint64_t rd64(const void *p) {
    return (uint64_t)rd32(p) | ((uint64_t)rd32((const uint8_t *)p + 4) << 32);
}

static size_t align_up(size_t v, size_t a) {
    return (v + a - 1) & ~(a - 1);
}

bool bootimg_is_gzip(const void *buf, size_t len) {
    if (len < 2)
        return false;
    const uint8_t *b = (const uint8_t *)buf;
    return b[0] == 0x1f && b[1] == 0x8b;
}

bool bootimg_is_arm64_image(const void *buf, size_t len) {
    if (len < 64)
        return false;
    const uint8_t *b = (const uint8_t *)buf;
    return b[56] == 'A' && b[57] == 'R' && b[58] == 'M' && b[59] == 0x64;
}

const void *bootimg_find_fdt(const void *buf, size_t len, size_t *size_out) {
    const uint8_t *b = (const uint8_t *)buf;
    for (size_t i = 0; i + 8 <= len; i += 4) {
        if (b[i] == 0xd0 && b[i + 1] == 0x0d && b[i + 2] == 0xfe && b[i + 3] == 0xed) {
            uint32_t ts = ((uint32_t)b[i + 4] << 24) | ((uint32_t)b[i + 5] << 16) |
                          ((uint32_t)b[i + 6] << 8) | b[i + 7];
            if (ts >= 0x100 && ts <= 0x200000 && i + ts <= len) {
                if (size_out)
                    *size_out = ts;
                return b + i;
            }
        }
    }
    return NULL;
}

static void copy_cmdline(char *dst, const void *src, size_t n) {
    if (n >= BOOTIMG_MAX_CMDLINE)
        n = BOOTIMG_MAX_CMDLINE - 1;
    memcpy(dst, src, n);
    dst[n] = 0;
}

status_t bootimg_parse(const void *buf, size_t len, bootimg_t *out) {
    if (!buf || !out || len < 4096)
        return ERR_INVALID_ARGS;
    const uint8_t *b = (const uint8_t *)buf;
    if (memcmp(b, BOOT_MAGIC_ANDROID, 8) != 0)
        return ERR_NOT_FOUND;

    memset(out, 0, sizeof(*out));
    uint32_t hver = rd32(b + 40);
    out->header_version = hver;

    if (hver >= 3) {
        out->page_size = 4096;
        out->kernel_size = rd32(b + 8);
        out->ramdisk_size = rd32(b + 12);
        copy_cmdline(out->cmdline, b + 44, 1536);
        out->kernel_addr = 0x40000000; /* MTK default; vendor_boot carries the real one */
    } else {
        out->page_size = rd32(b + 36);
        if (out->page_size < 512 || out->page_size > 65536 || (out->page_size & (out->page_size - 1)))
            return ERR_INVALID_ARGS;
        out->kernel_size = rd32(b + 8);
        out->kernel_addr = rd32(b + 12);
        out->ramdisk_size = rd32(b + 16);
        out->ramdisk_addr = rd32(b + 20);
        out->second_size = rd32(b + 24);
        out->tags_addr = rd32(b + 32);
        copy_cmdline(out->cmdline, b + 64, 512);
        /* extra_cmdline (v1+) */
        if (hver >= 1 && out->cmdline[0] == 0)
            copy_cmdline(out->cmdline, b + 608, 1024);
    }

    size_t off = out->page_size;
    if (off + out->kernel_size > len)
        return ERR_BAD_LEN;
    out->kernel = b + off;

    off = align_up(off + out->kernel_size, out->page_size);
    if (out->ramdisk_size) {
        if (off + out->ramdisk_size > len)
            return ERR_BAD_LEN;
        out->ramdisk = b + off;
        off = align_up(off + out->ramdisk_size, out->page_size);
    }
    if (out->second_size) {
        if (off + out->second_size > len)
            return ERR_BAD_LEN;
        out->second = b + off;
    }

    /* A DTB is sometimes appended to the kernel (MTK) — try to find one. */
    size_t ts = 0;
    const void *fdt = bootimg_find_fdt(out->kernel, out->kernel_size, &ts);
    if (fdt) {
        out->dtb = fdt;
        out->dtb_size = ts;
    }

    dprintf(INFO, "bootimg: hver=%u page=%u ksize=%zu rsize=%zu cmdline='%s'\n",
            hver, out->page_size, out->kernel_size, out->ramdisk_size, out->cmdline);
    return NO_ERROR;
}

status_t vendor_bootimg_parse(const void *buf, size_t len, bootimg_t *out) {
    if (!buf || !out || len < 4096)
        return ERR_INVALID_ARGS;
    const uint8_t *b = (const uint8_t *)buf;
    if (memcmp(b, BOOT_MAGIC_VENDOR, 8) != 0)
        return ERR_NOT_FOUND;

    memset(out, 0, sizeof(*out));
    uint32_t hver = rd32(b + 8);
    uint32_t page = rd32(b + 12);
    out->header_version = hver;
    out->page_size = page ? page : 4096;
    out->kernel_addr = rd32(b + 16);
    out->ramdisk_addr = rd32(b + 20);
    out->ramdisk_size = rd32(b + 24);
    copy_cmdline(out->cmdline, b + 28, 2048);
    out->tags_addr = rd32(b + 2076);
    uint32_t dtb_size = rd32(b + 2100);
    out->dtb_size = dtb_size;

    size_t off = out->page_size; /* vendor ramdisk */
    if (out->ramdisk_size) {
        if (off + out->ramdisk_size > len)
            return ERR_BAD_LEN;
        out->ramdisk = b + off;
    }

    size_t dtb_off = align_up(off + out->ramdisk_size, out->page_size);
    if (dtb_off + dtb_size <= len && dtb_size) {
        const void *dtb = b + dtb_off;
        /* The vendor dtb section is a dt_table on this device. */
        if (rd32(dtb) == DT_TABLE_MAGIC) {
            uint32_t count = rd32((const uint8_t *)dtb + 8);
            uint32_t esz = rd32((const uint8_t *)dtb + 12);
            if (count && esz >= 16) {
                uint32_t e_off = rd32((const uint8_t *)dtb + 32 + 4);
                if (e_off + 8 <= dtb_size) {
                    const void *fdt = (const uint8_t *)dtb + e_off;
                    size_t ts = 0;
                    const void *found = bootimg_find_fdt(fdt, dtb_size - e_off, &ts);
                    if (found) {
                        out->dtb = found;
                        out->dtb_size = ts;
                    }
                }
            }
        }
        if (!out->dtb) {
            size_t ts = 0;
            const void *found = bootimg_find_fdt(dtb, dtb_size, &ts);
            if (found) {
                out->dtb = found;
                out->dtb_size = ts;
            }
        }
    }

    dprintf(INFO, "vendor_boot: hver=%u page=%u rsize=%zu dtb=%p dtb_size=%zu tags=0x%x\n",
            hver, out->page_size, out->ramdisk_size, out->dtb, out->dtb_size, out->tags_addr);
    return NO_ERROR;
}
