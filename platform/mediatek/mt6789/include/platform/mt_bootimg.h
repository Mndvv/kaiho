/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 * Android boot image / vendor_boot parser — T2.3b.
 *
 * Supports:
 *   - "ANDROID!" boot images, header_version 0..4
 *   - "VNDRBOOT" vendor boot images, header_version 3..4
 *
 * All returned pointers alias into the caller-provided buffer, so the buffer
 * must stay valid for the lifetime of the bootimg_t. Sizes/offsets are taken
 * from the real device images (boot_a / vendor_boot_a on UFS LU2).
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include <lk/err.h>

#define BOOTIMG_MAX_CMDLINE 2048

typedef struct {
    uint32_t header_version;
    uint32_t page_size;

    const void *kernel;
    size_t kernel_size;

    const void *ramdisk;
    size_t ramdisk_size;

    const void *dtb;      /* raw FDT (d00dfeed) if found */
    size_t dtb_size;

    const void *second;   /* boot v0-2 only */
    size_t second_size;

    uint32_t kernel_addr;
    uint32_t ramdisk_addr;
    uint32_t tags_addr;

    char cmdline[BOOTIMG_MAX_CMDLINE];
} bootimg_t;

/* Parse an Android boot image ("ANDROID!"). Fills kernel/ramdisk/cmdline. */
status_t bootimg_parse(const void *buf, size_t len, bootimg_t *out);

/* Parse a vendor_boot image ("VNDRBOOT"). Fills ramdisk + dtb (the vendor
 * dtb section is a dt_table; the first raw FDT inside it is returned). */
status_t vendor_bootimg_parse(const void *buf, size_t len, bootimg_t *out);

/* Scan a buffer for the first raw FDT (0xd00dfeed) and validate its totalsize.
 * Useful as a fallback when the container layout is unknown. */
const void *bootimg_find_fdt(const void *buf, size_t len, size_t *size_out);

/* True if the buffer starts with the gzip magic. */
bool bootimg_is_gzip(const void *buf, size_t len);

/* True if the buffer looks like a raw arm64 Linux Image ("ARM\x64" @ 0x38). */
bool bootimg_is_arm64_image(const void *buf, size_t len);
