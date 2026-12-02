#pragma once

// ARM64 barrier
#define dsb() __asm__ volatile("dsb sy" ::: "memory")

#define mt_reg_sync_writel(v, a) \
    do { \
        *(volatile unsigned int *)((unsigned long)(a) | 0xffff000000000000ULL) = (v); \
        dsb(); \
    } while (0)

#define mt_reg_sync_writew(v, a) \
    do { \
        *(volatile unsigned short *)((unsigned long)(a) | 0xffff000000000000ULL) = (v); \
        dsb(); \
    } while (0)

#define mt_reg_sync_writeb(v, a) \
    do { \
        *(volatile unsigned char *)((unsigned long)(a) | 0xffff000000000000ULL) = (v); \
        dsb(); \
    } while (0)