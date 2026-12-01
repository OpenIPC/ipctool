#ifndef BITBANG_I2C_H
#define BITBANG_I2C_H

#include <stdint.h>

/* An I2C master on two GPIO lines. The line operations are the caller's,
 * so the same protocol runs on a SoC's GPIO registers and on a test's model
 * of a slave. sda()/scl() set a line's level: open-drain (high = released to
 * a pull-up) or, as the vendors' gpio_i2c drivers do on boards with no
 * pull-ups, push-pull. Either way SDA is let go with sda_release() before
 * the slave's acknowledge or data are read: driven, it would read back the
 * master's own level. Addresses are 8-bit (7-bit << 1), as the rest of
 * ipctool writes them. */
typedef struct {
    void *ctx;
    void (*sda)(void *ctx, int high);
    void (*scl)(void *ctx, int high);
    void (*sda_release)(void *ctx);
    int (*sda_get)(void *ctx);
    void (*delay)(void *ctx); /* a quarter of a bit */
} bb_i2c_t;

/* One register read: reglen register-address bytes (1 or 2, most
 * significant first), a repeated start, one data byte. 0 with *val set, or
 * -1 when the device did not acknowledge. */
int bb_i2c_read(const bb_i2c_t *b, uint8_t addr, const uint8_t *reg,
                int reglen, uint8_t *val);

/* One register write. 0, or -1 on a missing acknowledge. */
int bb_i2c_write(const bb_i2c_t *b, uint8_t addr, const uint8_t *reg,
                 int reglen, uint8_t val);

#endif /* BITBANG_I2C_H */
