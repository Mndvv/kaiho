#pragma once

#include <sys/types.h>

/*
 * On-screen framebuffer text for kaiho bring-up (see kaiho_text.c).
 *
 * kaiho_fb_text(row, fg, bg, s): draw string `s` on text row `row` (0-based,
 * 24 px tall, top-left anchored) on the live scanout buffer, clearing the row
 * to bg first. fg/bg are 0xAARRGGBB. Safe post-MMU (fb mapped DEVICE); lines
 * appear on screen and survive a WDT reboot without any host tooling.
 */
void kaiho_fb_text(uint32_t row, uint32_t fg, uint32_t bg, const char *s);

/* Same, but at an absolute pixel `y` with a caller-chosen cell `scale`
 * (8x8 px * scale). A smaller scale fits more columns of the 1088 px panel;
 * the column count is taken from the panel width, not hard-coded. */
void kaiho_fb_text_px(uint32_t y, uint32_t scale, uint32_t fg, uint32_t bg, const char *s);

/*
 * Stride calibration screen (see kaiho_text.c): draws a solid 300x300 square
 * at stride 4320 plus the same test string at three candidate strides, each
 * in a distinct colour. Use it once to learn the true panel stride; then set
 * FB_ROW_PX accordingly. Call from platform code.
 */
void kaiho_fb_calib(void);

/*
 * Display orientation: the panel scans the fb rotated vs our native writes, so
 * text came out mirrored. Bits: bit0 = mirror X, bit1 = mirror Y (0 normal,
 * 1 hmirror, 2 vflip, 3 = 180). Set once the on-screen self-test shows which
 * orientation reads correctly.
 */
void kaiho_fb_set_orient(int o);

/* Draw the letter "F" four times (normal, mirror-X, mirror-Y, 180) at row 60 so
 * the correct orientation can be identified from a photo. */
void kaiho_fb_orient_selftest(void);
