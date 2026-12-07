#include "bitbang_i2c.h"

static void d(const bb_i2c_t *b) { b->delay(b->ctx); }

static void start(const bb_i2c_t *b) {
    b->sda(b->ctx, 1);
    b->scl(b->ctx, 1);
    d(b);
    b->sda(b->ctx, 0);
    d(b);
    b->scl(b->ctx, 0);
    d(b);
}

static void stop(const bb_i2c_t *b) {
    b->sda(b->ctx, 0);
    d(b);
    b->scl(b->ctx, 1);
    d(b);
    b->sda(b->ctx, 1);
    d(b);
}

static void put_bit(const bb_i2c_t *b, int bit) {
    b->sda(b->ctx, bit);
    d(b);
    b->scl(b->ctx, 1);
    d(b);
    d(b);
    b->scl(b->ctx, 0);
    d(b);
}

static int get_bit(const bb_i2c_t *b) {
    b->sda_release(b->ctx);
    d(b);
    b->scl(b->ctx, 1);
    d(b);
    int bit = b->sda_get(b->ctx) ? 1 : 0;
    d(b);
    b->scl(b->ctx, 0);
    d(b);
    return bit;
}

/* 0 when the slave acknowledged. */
static int put_byte(const bb_i2c_t *b, uint8_t v) {
    for (int i = 7; i >= 0; i--)
        put_bit(b, (v >> i) & 1);
    return get_bit(b);
}

static uint8_t get_byte(const bb_i2c_t *b, int ack) {
    uint8_t v = 0;
    for (int i = 0; i < 8; i++)
        v = (uint8_t)(v << 1 | get_bit(b));
    put_bit(b, ack ? 0 : 1);
    return v;
}

static int put_reg(const bb_i2c_t *b, uint8_t addr, const uint8_t *reg,
                   int reglen) {
    start(b);
    if (put_byte(b, addr & 0xfe))
        return -1;
    for (int i = 0; i < reglen; i++)
        if (put_byte(b, reg[i]))
            return -1;
    return 0;
}

int bb_i2c_read(const bb_i2c_t *b, uint8_t addr, const uint8_t *reg,
                int reglen, uint8_t *val) {
    if (put_reg(b, addr, reg, reglen)) {
        stop(b);
        return -1;
    }
    start(b); /* repeated start */
    if (put_byte(b, addr | 1)) {
        stop(b);
        return -1;
    }
    *val = get_byte(b, 0);
    stop(b);
    return 0;
}

int bb_i2c_write(const bb_i2c_t *b, uint8_t addr, const uint8_t *reg,
                 int reglen, uint8_t val) {
    int rc = put_reg(b, addr, reg, reglen);
    if (!rc && put_byte(b, val))
        rc = -1;
    stop(b);
    return rc;
}
