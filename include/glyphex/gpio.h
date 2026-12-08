/*
 * GlyphexOS - GPIO (i.MX6 GPIO1..GPIO6, 32 pins each).
 *
 * Pins are named GPIO(bank, pin), e.g. GPIO(5, 8) for GPIO5_IO08.
 */
#ifndef GLYPHEX_GPIO_H
#define GLYPHEX_GPIO_H

#include <stdint.h>
#include <stdbool.h>

#define GPIO(bank, pin)  (((bank) << 5) | (pin))
#define GPIO_BANK(g)     ((g) >> 5)
#define GPIO_PIN(g)      ((g) & 31)

enum gpio_irq_type {
    GPIO_IRQ_LOW = 0, GPIO_IRQ_HIGH = 1, GPIO_IRQ_RISING = 2, GPIO_IRQ_FALLING = 3,
    GPIO_IRQ_BOTH = 4,
};

void gpio_init(void);
void gpio_direction_output(unsigned gpio, int value);
void gpio_direction_input(unsigned gpio);
void gpio_set(unsigned gpio, int value);
int  gpio_get(unsigned gpio);               /* pad level (PSR) */
bool gpio_is_output(unsigned gpio);

typedef void (*gpio_irq_fn)(unsigned gpio, void *arg);
int  gpio_irq_request(unsigned gpio, enum gpio_irq_type type, gpio_irq_fn fn, void *arg);
void gpio_irq_enable(unsigned gpio, bool on);

/* Board pins (Kobo Clara HD, from the stock device tree). */
#define PIN_LED            GPIO(5, 7)     /* active low */
#define PIN_POWER_KEY      GPIO(5, 8)     /* active low */
#define PIN_HALL           GPIO(5, 12)    /* active low = cover closed */
#define PIN_TOUCH_IRQ      GPIO(5, 6)
#define PIN_TOUCH_RST      GPIO(5, 13)    /* active low */
#define PIN_RICOH_IRQ      GPIO(5, 11)    /* active low */
#define PIN_RICOH_CHG      GPIO(5, 15)
#define PIN_RICOH_BATLOW   GPIO(3, 28)
#define PIN_FL_HWEN        GPIO(2, 10)    /* LM3630A enable */
#define PIN_EPD_PWRALL     GPIO(2, 14)    /* TPS65185 input supply switch */
#define PIN_EPD_VCOM_CTRL  GPIO(2, 3)
#define PIN_EPD_WAKEUP     GPIO(2, 7)
#define PIN_EPD_PWRUP      GPIO(2, 8)
#define PIN_EPD_INT        GPIO(2, 9)     /* active low */
#define PIN_EPD_PWRGOOD    GPIO(2, 13)
#define PIN_WIFI_PWR       GPIO(4, 29)    /* active high */
#define PIN_WIFI_RST       GPIO(5, 0)     /* active low */
#define PIN_WIFI_INT       GPIO(4, 31)

#endif
