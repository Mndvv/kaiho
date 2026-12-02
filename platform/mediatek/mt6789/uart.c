/*
 * Copyright (c) 2015 MediaTek Inc.
 *
 * Use of this source code is governed by a MIT-style
 * license that can be found in the LICENSE file or at
 * https://opensource.org/licenses/MIT
 */
#include <lk/debug.h>
#include <lk/reg.h>
#include <dev/uart.h>
#include <string.h>

#include <platform/mt_typedefs.h>
#include <platform/mt_reg_base.h>
#include <platform/mt_uart.h>
#include <sync_write64.h>

// output uart port. Default to UART1 (AP_UART0, 0x11002000) so that putc works
// even before uart_init_early(): the port is already programmed by preloader,
// and a zero g_uart would make uart_putc() hit unmapped MMIO (0x14) and could
// itself data-abort. Static initializer => lives in .data, survives bss clear.
static volatile unsigned int g_uart = UART1;
// output uart baudrate
static unsigned int g_brg;

static void uart_setbrg(void) {
    unsigned int byte,speed;
    unsigned int highspeed;
    unsigned int quot, divisor, remainder;
    unsigned int uartclk;
    unsigned short data, high_speed_div, sample_count, sample_point;
    unsigned int tmp_div;

    speed = g_brg;
    uartclk = UART_SRC_CLK;

    if (speed <= 115200 ) {
        highspeed = 0;
        quot = 16;
    } else {
        highspeed = 3;
        quot = 1;
    }

    if (highspeed < 3) { /*0~2*/
        /* Set divisor DLL and DLH  */
        divisor   =  uartclk / (quot * speed);
        remainder =  uartclk % (quot * speed);

        if (remainder >= (quot / 2) * speed)
            divisor += 1;

        mt_reg_sync_writew(highspeed, UART_HIGHSPEED(g_uart));
        byte = DRV_Reg32(UART_LCR(g_uart));   /* DLAB start */
        mt_reg_sync_writel((byte | UART_LCR_DLAB), UART_LCR(g_uart));
        mt_reg_sync_writel((divisor & 0x00ff), UART_DLL(g_uart));
        mt_reg_sync_writel(((divisor >> 8)&0x00ff), UART_DLH(g_uart));
        mt_reg_sync_writel(byte, UART_LCR(g_uart));   /* DLAB end */
    } else {
        data=(unsigned short)(uartclk/speed);
        high_speed_div = (data>>8) + 1; // divided by 256

        tmp_div=uartclk/(speed*high_speed_div);
        divisor =  (unsigned short)tmp_div;

        remainder = (uartclk)%(high_speed_div*speed);
        /*get (sample_count+1)*/
        if (remainder >= ((speed)*(high_speed_div))>>1)
            divisor =  (unsigned short)(tmp_div+1);
        else
            divisor =  (unsigned short)tmp_div;

        sample_count=divisor-1;

        /*get the sample point*/
        sample_point=(sample_count-1)>>1;

        /*configure register*/
        mt_reg_sync_writel(highspeed, UART_HIGHSPEED(g_uart));

        byte = DRV_Reg32(UART_LCR(g_uart));    /* DLAB start */
        mt_reg_sync_writel((byte | UART_LCR_DLAB), UART_LCR(g_uart));
        mt_reg_sync_writel((high_speed_div & 0x00ff), UART_DLL(g_uart));
        mt_reg_sync_writel(((high_speed_div >> 8)&0x00ff), UART_DLH(g_uart));
        mt_reg_sync_writel(sample_count, UART_SAMPLE_COUNT(g_uart));
        mt_reg_sync_writel(sample_point, UART_SAMPLE_POINT(g_uart));
        mt_reg_sync_writel(byte, UART_LCR(g_uart));   /* DLAB end */
    }
}

void mtk_set_current_uart(MTK_UART uart_base) {
    g_uart = uart_base;
}

int mtk_get_current_uart(void) {
    return g_uart;
}

void uart_init_early(void) {
    mtk_set_current_uart(UART1);

    /*
     * Do not re-initialize the UART hardware because Preloader/GenieZone
     * has already set it up. Re-initializing it causes dropped characters
     * in the FIFO, missing our early HELLO WORLD payload.
     *
     * DRV_SetReg32(UART_FCR(g_uart), UART_FCR_FIFO_INIT);
     * mt_reg_sync_writew(UART_NONE_PARITY | UART_WLS_8 | UART_1_STOP, UART_LCR(g_uart));
     * g_brg = CONFIG_BAUDRATE;
     * uart_setbrg();
     */
}

void uart_init(void) {
}

void uart_flush_tx(int port) {
}

void uart_flush_rx(int port) {
}

void uart_init_port(int port, uint baud) {
}

int uart_putc(int port, char c) {
    if (port == 0) port = g_uart;

    while (!(DRV_Reg32(UART_LSR(port)) & UART_LSR_THRE));

    if (c == '\n')
        mt_reg_sync_writel((unsigned int)'\r', UART_THR(port));

    mt_reg_sync_writel((unsigned int)c, UART_THR(port));

    return 0;
}

int uart_getc(int port, bool wait) {
    if (port == 0) port = g_uart;

    while (!(DRV_Reg32(UART_LSR(port)) & UART_LSR_DR));
    return (int)DRV_Reg32(UART_RBR(port));
}
