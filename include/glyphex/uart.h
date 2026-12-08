#ifndef GLYPHEX_UART_H
#define GLYPHEX_UART_H

void uart_init(void);
void uart_putc(char c);
void uart_flush(void);
int  uart_getc(void);          /* -1 if nothing received */

#endif
