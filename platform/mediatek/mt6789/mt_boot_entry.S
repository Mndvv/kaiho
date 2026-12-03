/*
 * Copyright (c) 2026 MediaTek MT6789 Rock-Kaiho
 *
 * Physical entry trampoline for the Linux handoff.
 *
 * This ATF answers SMC_UNK for every SIP/PSCI id kaiho has probed, so it cannot
 * be asked to enter the kernel. kaiho has to do it itself, and the kernel must
 * be entered with the MMU off, at its physical address. kaiho runs at a high
 * virtual alias (0xffff0000_xxxxxxxx), so the instruction that clears
 * SCTLR_EL1.M cannot be followed by another fetch from that alias: translation
 * is gone and the fetch aborts. That abort is the handoff point. arch/arm64/
 * start.S:arm64_enable_mmu uses the same mechanism in the other direction.
 *
 * The abort is an SError on this core unless it is a synchronous abort, so
 * mt_boot.c leaves PSTATE.A clear before dropping the MMU: with SError masked
 * the CPU has nowhere to deliver it and wedges silently.
 *
 * So this 2 KiB blob is copied to a fixed DRAM address (page aligned),
 * installed in VBAR_EL1 as a *physical* address, and the MMU is cleared: the
 * abort lands here with translation off, where the kernel entry and the DTB
 * physical addresses are loaded and branched to.
 *
 * It also paints a band in the live scanout buffers first, because there is no
 * console on this board: a green band means the CPU reached this handoff, a
 * red band means the kernel was entered and faulted straight back into this
 * vector, and no band at all means the abort was never delivered. Both of those
 * write straight to DRAM (no caches), so they are visible immediately.
 *
 * Everything below is PC-relative, so it works at whatever physical address it
 * was copied to. The two .quad literals at kaiho_entry_trampoline_lit are
 * patched by mt_boot.c.
 */

.section .text
.balign 2048
.global kaiho_entry_trampoline
.type kaiho_entry_trampoline, %function
kaiho_entry_trampoline:
    /* All 16 vector slots take the same path: only "current EL, SPx" is
     * expected here, but nothing else must spin if the CPU picks another. */
    .rept 16
    b       .Ltakeover
    .space  124
    .endr

.Ltakeover:
    ldr     x9, .Lctr_pa
    ldr     w10, [x9]
    ldr     w12, .Lctr_magic
    cmp     w10, w12
    b.eq    .Lagain

    /* First time here in this boot: green band, then the kernel. */
    str     w12, [x9]
    ldr     w11, .Lcolour_ok
    bl      .Lpaint

    ldr     x1, .Lentry_pa
    ldr     x0, .Ldtb_pa
    mov     x2, xzr
    mov     x3, xzr
    br      x1

.Lagain:
    /* The kernel faulted back into our vectors before taking over: red band
     * and stay put, so the screen says what happened. */
    ldr     w11, .Lcolour_fault
    bl      .Lpaint
.Lhalt:
    wfi
    b       .Lhalt

/* x11 = colour. Fills one band in each scanout buffer, uncached. */
.Lpaint:
    ldr     x13, .Lfb_a_pa
    ldr     x14, .Lfb_b_pa
    ldr     x15, .Lband_off
    ldr     x16, .Lband_len
    add     x13, x13, x15
    add     x14, x14, x15
    mov     x17, xzr
1:  str     w11, [x13, x17]
    str     w11, [x14, x17]
    add     x17, x17, #4
    cmp     x17, x16
    b.lo    1b
    ret

.balign 8
.global kaiho_entry_trampoline_lit
kaiho_entry_trampoline_lit:
.Lentry_pa:
    .quad   0
.Ldtb_pa:
    .quad   0
.Lctr_pa:
    .quad   0x48001000              /* DRAM scratch, above the DTB */
.Lctr_magic:
    .word   0x4b414948              /* "HIAK" */
.Lcolour_ok:
    .word   0xff00c000              /* 0xAARRGGBB green */
.Lcolour_fault:
    .word   0xffff0000              /* 0xAARRGGBB red */
.balign 8
.Lfb_a_pa:
    .quad   0x00000000fe06c000      /* kaiho's main scanout buffer */
.Lfb_b_pa:
    .quad   0x000000013e5e7000      /* boot logo decode buffer (also live) */
.Lband_off:
    .quad   0x5cf800                /* row 1400 * 4352 B, below the text */
.Lband_len:
    .quad   0x3fc00                 /* 60 rows * 4352 B */
.global kaiho_entry_trampoline_end
kaiho_entry_trampoline_end:
