/* The die IDs read from plain registers, answered here: Axera and Allwinner. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal/allwinner.c"
#include "hal/axera.h"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

int chip_generation;
char chip_name[128];
static uint32_t base, words[4];

bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)filename, (void)re, (void)buf, (void)n;
    return false;
}

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    if (op != OP_READ || !base || addr < base || addr > base + 12)
        return false;
    *data = words[(addr - base) / 4];
    return true;
}

void disable_printk(void) {}
void restore_printk(void) {}

static bool is(void (*setup)(), const char *want) {
    char id[64];
    setup();
    const bool ok = hal_die_id(id, sizeof(id));
    return want ? ok && !strcmp(id, want) : !ok;
}

int main(void) {
    char small[16];

    chip_generation = AXERA_AX620E;
    CHECK(is(axera_setup_hal, NULL));
    base = 0x02200058;
    words[0] = 0x89abcdef;
    words[1] = 0x01234567;
    CHECK(is(axera_setup_hal, "0123456789abcdef"));
    CHECK(!hal_die_id(small, sizeof(small)));
    chip_generation = AXERA_AX620U;
    CHECK(is(axera_setup_hal, NULL));
    chip_generation = AXERA_AX620E;
    words[0] = words[1] = 0;
    CHECK(is(axera_setup_hal, NULL));

    words[0] = 0x00000019;
    words[1] = 0x55556666;
    words[2] = 0x33334444;
    words[3] = 0x11112222;
    base = 0x01c23800;
    strcpy(chip_name, "s3");
    CHECK(is(allwinner_setup_hal, "11112222333344440000555500000000"));
    base = 0x03006200;
    CHECK(is(allwinner_setup_hal, NULL));
    strcpy(chip_name, "V83x");
    CHECK(is(allwinner_setup_hal, "11112222333344440000555500000000"));
    strcpy(chip_name, "sun8iw21p1");
    CHECK(is(allwinner_setup_hal, "11112222333344440000555500000000"));
    CHECK(!hal_die_id(small, sizeof(small)));
    strcpy(chip_name, "sun50iw9p1");
    CHECK(is(allwinner_setup_hal, NULL));
    strcpy(chip_name, "V83x");
    memset(words, 0, sizeof(words));
    CHECK(is(allwinner_setup_hal, NULL));
    base = 0;
    CHECK(is(allwinner_setup_hal, NULL));

    if (failures)
        fprintf(stderr, "die_id_test: %d failure(s)\n", failures);
    else
        printf("die_id_test: ok\n");
    return failures ? 1 : 0;
}
