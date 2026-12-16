/* Axera AX620E family: the pad-mux backend. One register per pad at
 * 0x02300000 + offset, selector in bits 16..18; tables from
 * tools/gen_axera_padmux.py, mechanism in docs/padmux.md. */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "chipid.h"
#include "hal/axera.h"
#include "hal/axera_gpio.h"
#include "hal/axera_padmux.h"
#include "padmux.h"

#define AX_PAD_BASE 0x02300000u
#define AX_SEL_SHIFT 16
#define AX_SEL_MASK (0x7u << AX_SEL_SHIFT)

typedef struct {
    const ax_pad_t *pads;
    int npads;
    const ax_func_t *rows;
    int n;
} ax_table_t;

#define AX_TABLE(p, f)                                                         \
    ((ax_table_t){p, (int)(sizeof(p) / sizeof(*(p))), f,                       \
                  (int)(sizeof(f) / sizeof(*(f)))})

static ax_table_t table(void) {
    if (chip_generation == AXERA_AX620E)
        return AX_TABLE(AX_AX620E_pads, AX_AX620E_funcs);
    return (ax_table_t){NULL, 0, NULL, 0};
}

static uint32_t reg_addr(ax_table_t t, const ax_func_t *f) {
    return AX_PAD_BASE + t.pads[f->pad].offset;
}

static int gpio_of(ax_table_t t, const ax_func_t *f) {
    return t.pads[f->pad].gpio;
}

static void pad_span(ax_table_t t, int i, int *first, int *end) {
    int a = i, b = i;
    while (a > 0 && t.rows[a - 1].pad == t.rows[i].pad)
        a--;
    while (b < t.n && t.rows[b].pad == t.rows[i].pad)
        b++;
    *first = a;
    *end = b;
}

/* The GPIO row of the pad row `i` belongs to: GPIO<bank>_A<line>, or -1. */
static int gpio_row_of(ax_table_t t, int i) {
    const int gpio = gpio_of(t, &t.rows[i]);
    if (gpio < 0)
        return -1;
    char want[16];
    snprintf(want, sizeof want, "GPIO%d_A%d", gpio / 32, gpio % 32);
    int first, end;
    pad_span(t, i, &first, &end);
    for (int k = first; k < end; k++)
        if (!strcmp(padmux_name(t.rows[k].name), want))
            return k;
    return -1;
}

static ipchw_padmux_t row(ax_table_t t, int i) {
    const ax_func_t *f = &t.rows[i];
    const int g = gpio_row_of(t, i);
    return (ipchw_padmux_t){
        .address = reg_addr(t, f),
        .func_mask = AX_SEL_MASK,
        .func = (int)((uint32_t)f->sel << AX_SEL_SHIFT),
        .func_name = padmux_name(f->name),
        .gpio_name = g >= 0 ? padmux_name(t.rows[g].name) : NULL,
        .gpio_pad = g >= 0 ? gpio_of(t, f) : -1,
        .gpio_func =
            g >= 0 ? (int)((uint32_t)t.rows[g].sel << AX_SEL_SHIFT) : -1,
        .flags = IPCHW_PADMUX_F_RMW | IPCHW_PADMUX_F_SHARED_REG |
                 (g == i ? IPCHW_PADMUX_F_GPIO : 0),
    };
}

static int find_pad(ax_table_t t, int gpio) {
    if (gpio < 0)
        return -1;
    for (int i = 0; i < t.n; i++)
        if (gpio_of(t, &t.rows[i]) == gpio)
            return i;
    return -1;
}

static int ax_walk(padmux_match_fn match, const void *arg, int pad,
                   ipchw_padmux_t *out, int max) {
    ax_table_t t = table();
    if (t.n == 0)
        return IPCHW_PADMUX_NO_TABLE;

    int found = 0;
    for (int i = 0; i < t.n; i++) {
        if (pad >= 0 && gpio_of(t, &t.rows[i]) != pad)
            continue;
        ipchw_padmux_t r = row(t, i);
        if (match != NULL && !match(r.func_name, arg))
            continue;
        if (found < max)
            out[found] = r;
        found++;
    }
    return found;
}

static int ax_get(int pad, ipchw_padmux_t *out, const padmux_io_t *io) {
    ax_table_t t = table();
    if (t.n == 0)
        return IPCHW_PADMUX_NO_TABLE;
    int i = find_pad(t, pad);
    if (i < 0)
        return IPCHW_PADMUX_NO_PAD;

    uint32_t v;
    if (!io->read(reg_addr(t, &t.rows[i]), &v, 32))
        return IPCHW_PADMUX_IO;

    const unsigned sel = (v & AX_SEL_MASK) >> AX_SEL_SHIFT;
    int first, end;
    pad_span(t, i, &first, &end);
    for (int k = first; k < end; k++) {
        if (t.rows[k].sel == sel) {
            *out = row(t, k);
            return 1;
        }
    }
    return 0;
}

static int ax_set(int pad, const char *func_name, const padmux_io_t *io) {
    ax_table_t t = table();
    if (t.n == 0)
        return IPCHW_PADMUX_NO_TABLE;
    int i = find_pad(t, pad);
    if (i < 0)
        return IPCHW_PADMUX_NO_PAD;

    int first, end, want = -1;
    pad_span(t, i, &first, &end);
    if (!strcmp(func_name, IPCHW_PADMUX_GPIO))
        want = gpio_row_of(t, i);
    for (int k = first; k < end && want < 0; k++)
        if (!strcmp(func_name, padmux_name(t.rows[k].name)))
            want = k;
    if (want < 0)
        return IPCHW_PADMUX_NO_FUNC;

    const ipchw_padmux_t r = row(t, want);
    uint32_t v;
    if (!io->read(r.address, &v, 32))
        return IPCHW_PADMUX_IO;
    v = (v & ~r.func_mask) | (uint32_t)r.func;
    if (!io->write(r.address, v, 32))
        return IPCHW_PADMUX_IO;
    return 0;
}

/* Boot flash, network, console, sensor bus and clock, SD card and SDIO. */
static const char *const AX_LIVE[] = {
    "SFC_",  "EMMC_", "RGMII_", "EPHY_", "EMAC_", "UART0_",
    "I2C6_", "MCLK0", "VI_",    "CDRX_", "SD_",   "SDIO_",
};

static bool ax_in_use(int pad, const padmux_io_t *io) {
    ipchw_padmux_t now;
    int got = ax_get(pad, &now, io);
    char who[64];
    if (got == 0)
        return true;
    if (got != 1)
        return false;
    for (size_t k = 0; k < sizeof AX_LIVE / sizeof *AX_LIVE; k++)
        if (!strncmp(now.func_name, AX_LIVE[k], strlen(AX_LIVE[k])))
            return true;
    return axera_gpio_owner(pad, who, sizeof who);
}

/* "38", or the vendor's "GPIO1_A6". HiSilicon's "5_2" is refused. */
static int ax_parse_pad(const char *spec) {
    const char *s = spec;
    char *tail;
    long bank = -1, line;
    errno = 0;
    if (!strncmp(s, "GPIO", 4)) {
        bank = strtol(s + 4, &tail, 10);
        if (tail == s + 4 || strncmp(tail, "_A", 2) || bank < 0 || bank > 3)
            return -1;
        s = tail + 2;
    }
    line = strtol(s, &tail, 10);
    if (tail == s || *tail != '\0' || errno || line < 0 ||
        line > (bank < 0 ? INT8_MAX : 31))
        return -1;
    const int gpio = (int)((bank < 0 ? 0 : bank) * 32 + line);
    return find_pad(table(), gpio) >= 0 ? gpio : -1;
}

static int ax_func_number(const ipchw_padmux_t *r) {
    return (int)(((uint32_t)r->func & AX_SEL_MASK) >> AX_SEL_SHIFT);
}

const padmux_ops_t PADMUX_OPS_AXERA = {
    .name = "axera",
    .walk = ax_walk,
    .get = ax_get,
    .set = ax_set,
    .parse_pad = ax_parse_pad,
    .in_use = ax_in_use,
    .func_number = ax_func_number,
};
