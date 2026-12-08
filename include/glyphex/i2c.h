/*
 * GlyphexOS - I2C master (i.MX I2C1..I2C3), polled.
 */
#ifndef GLYPHEX_I2C_H
#define GLYPHEX_I2C_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

struct i2c_bus;

/* Buses on the Clara HD: 1 = front light, 2 = touch + EPD PMIC, 3 = main PMIC. */
struct i2c_bus *i2c_get(int n);
int  i2c_init(int n, uint32_t hz);

/* Write wlen bytes then (repeated start) read rlen bytes. 0 or -errno. */
int  i2c_transfer(struct i2c_bus *b, uint8_t addr, const void *w, size_t wlen, void *r, size_t rlen);
int  i2c_write(struct i2c_bus *b, uint8_t addr, const void *w, size_t wlen);
int  i2c_read_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t *val);
int  i2c_write_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t val);
int  i2c_read_regs(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t *buf, size_t n);
int  i2c_update_reg(struct i2c_bus *b, uint8_t addr, uint8_t reg, uint8_t mask, uint8_t val);
bool i2c_probe(struct i2c_bus *b, uint8_t addr);
int  i2c_recover(struct i2c_bus *b);                     /* reset the controller */
void i2c_get_stats(struct i2c_bus *b, uint32_t *xfers, uint32_t *nacks, uint32_t *timeouts);
int  i2c_scan(int n, uint8_t *found, int max);          /* logs and returns count */
const char *i2c_name(struct i2c_bus *b);

#endif
