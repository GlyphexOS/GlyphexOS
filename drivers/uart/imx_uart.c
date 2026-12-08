/*
 * GlyphexOS - i.MX UART1 console (115200 8N1, polled transmit).
 *
 * U-Boot has already configured UART1 at 115200 baud; the baud registers are
 * only programmed if they look unconfigured (e.g. under QEMU).
 */
#include <glyphex/uart.h>
#include <glyphex/imx6sll.h>
#include <glyphex/io.h>
#include <glyphex/ccm.h>

#define URXD  0x00
#define UTXD  0x40
#define UCR1  0x80
#define UCR2  0x84
#define UCR3  0x88
#define UCR4  0x8C
#define UFCR  0x90
#define USR1  0x94
#define USR2  0x98
#define UBIR  0xA4
#define UBMR  0xA8
#define UTS   0xB4

#define UCR1_UARTEN  (1u << 0)
#define UCR2_SRST    (1u << 0)
#define UCR2_RXEN    (1u << 1)
#define UCR2_TXEN    (1u << 2)
#define UCR2_WS      (1u << 5)
#define UCR2_IRTS    (1u << 14)
#define UCR3_RXDMUXSEL (1u << 2)
#define UTS_TXFULL   (1u << 4)
#define UTS_TXEMPTY  (1u << 6)
#define USR2_RDR     (1u << 0)

void uart_init(void)
{
    ccm_gate(GATE_UART1, true);
    uintptr_t b = UART1_BASE;
    if (readl(b + UBMR) == 0 || !(readl(b + UCR1) & UCR1_UARTEN)) {
        /* Unconfigured: reference clock = uart_clk_root / 1 (RFDIV = 101). */
        uint32_t ref = ccm_uart_hz();
        if (ref == 0)
            ref = 80000000u;
        writel((5u << 7) | (2u << 10) | 1u, b + UFCR);      /* RFDIV=/1, TXTL=2, RXTL=1 */
        writel(15, b + UBIR);
        writel(ref / (115200u) - 1, b + UBMR);               /* (UBMR+1)/(UBIR+1) = ref/16/baud */
    }
    writel(UCR2_SRST | UCR2_RXEN | UCR2_TXEN | UCR2_WS | UCR2_IRTS, b + UCR2);
    setbits32(b + UCR3, UCR3_RXDMUXSEL);
    setbits32(b + UCR1, UCR1_UARTEN);
}

void uart_putc(char c)
{
    for (int i = 0; i < 200000 && (readl(UART1_BASE + UTS) & UTS_TXFULL); i++)
        ;
    writel((uint8_t)c, UART1_BASE + UTXD);
}

void uart_flush(void)
{
    for (int i = 0; i < 2000000 && !(readl(UART1_BASE + UTS) & UTS_TXEMPTY); i++)
        ;
}

int uart_getc(void)
{
    if (readl(UART1_BASE + USR2) & USR2_RDR)
        return (int)(readl(UART1_BASE + URXD) & 0xFF);
    return -1;
}
