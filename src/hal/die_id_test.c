/* The die IDs that come from a vendor kernel's file or, without it, from
 * registers: Axera and Allwinner, with both answered here. */
#include <regex.h>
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
static const char *path, *text;
static uint32_t base, words[4];

bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    regex_t regex;
    regmatch_t m[2];
    if (!path || strcmp(filename, path) ||
        regcomp(&regex, re, REG_EXTENDED | REG_NEWLINE))
        return false;
    const bool hit = !regexec(&regex, text, 2, m, 0);
    regfree(&regex);
    if (hit)
        snprintf(buf, n, "%.*s", (int)(m[1].rm_eo - m[1].rm_so),
                 text + m[1].rm_so);
    return hit;
}

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    if (op != OP_READ || !base || addr < base || addr > base + 12)
        return false;
    *data = words[(addr - base) / 4];
    return true;
}

void disable_printk(void) {}
void restore_printk(void) {}

static bool is(bool (*get)(char *, size_t), const char *want) {
    char id[64];
    const bool ok = get(id, sizeof(id));
    return want ? ok && !strcmp(id, want) : !ok;
}

int main(void) {
    char small[16];

    path = "/proc/ax_proc/uid";
    text = "ax_uid: 0x0123456789abcdef\n";
    chip_generation = AXERA_AX620U;
    CHECK(is(axera_get_die_id, "0123456789abcdef"));
    CHECK(!axera_get_die_id(small, sizeof(small)));
    text = "ax_uid: 0x0000000000000000\n";
    CHECK(is(axera_get_die_id, NULL));
    path = NULL;
    base = 0x02200058;
    words[0] = 0x89abcdef;
    words[1] = 0x01234567;
    CHECK(is(axera_get_die_id, NULL));
    chip_generation = AXERA_AX620E;
    CHECK(is(axera_get_die_id, "0123456789abcdef"));
    words[0] = words[1] = 0;
    CHECK(is(axera_get_die_id, NULL));
    base = 0;
    CHECK(is(axera_get_die_id, NULL));

    path = "/sys/class/sunxi_info/sys_info";
    text = "sunxi_secure      : normal\n"
           "sunxi_serial      : 11112222333344440000555500000000\n";
    strcpy(chip_name, "s3");
    CHECK(is(allwinner_get_die_id, "11112222333344440000555500000000"));
    path = NULL;
    base = 0x03006200;
    words[0] = 0x00000019;
    words[1] = 0x55556666;
    words[2] = 0x33334444;
    words[3] = 0x11112222;
    CHECK(is(allwinner_get_die_id, NULL));
    strcpy(chip_name, "V83x");
    CHECK(is(allwinner_get_die_id, "11112222333344440000555500000000"));
    strcpy(chip_name, "sun8iw21p1");
    CHECK(is(allwinner_get_die_id, "11112222333344440000555500000000"));
    CHECK(!allwinner_get_die_id(small, sizeof(small)));
    strcpy(chip_name, "sun50iw9p1");
    CHECK(is(allwinner_get_die_id, NULL));
    base = 0x01c23800;
    strcpy(chip_name, "s3");
    CHECK(is(allwinner_get_die_id, "11112222333344440000555500000000"));
    memset(words, 0, sizeof(words));
    CHECK(is(allwinner_get_die_id, NULL));
    base = 0;
    CHECK(is(allwinner_get_die_id, NULL));

    if (failures)
        fprintf(stderr, "die_id_test: %d failure(s)\n", failures);
    else
        printf("die_id_test: ok\n");
    return failures ? 1 : 0;
}
