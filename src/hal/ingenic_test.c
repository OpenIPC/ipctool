/* The chip ID the report prints for Ingenic, built from three eFuse words.
 * ingenic.c is included rather than linked, for the same reason sstar_test.c
 * includes sstar.c: the register read is mem_reg(), answered here. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal/ingenic.c"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static uint32_t words[4];
static int readable; /* how many of the words answer */

/* The addresses are spelled out, so that a wrong one in ingenic.c fails. */
bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    static const uint32_t at[4] = {0x13540200, 0x13540204, 0x13540208,
                                   0x1354023C};

    for (int i = 0; op == OP_READ && i < readable; i++) {
        if (addr == at[i]) {
            *data = words[i];
            return true;
        }
    }
    return false;
}

/* The rest of ingenic.c's externals. */
int chip_generation;
char chip_name[128];
bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)filename, (void)re, (void)buf, (void)n;
    return false;
}

static bool prints(const char *id) {
    cJSON *chip = cJSON_CreateObject();
    ingenic_chip_properties(chip);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(chip, "id");
    bool ok = id ? cJSON_IsString(v) && !strcmp(v->valuestring, id) : !v;
    cJSON_Delete(chip);
    return ok;
}

int main(void) {
    words[0] = 0xEBD9102F;
    words[1] = 0x3A922801;
    words[2] = 0x00001456;
    words[3] = 0x11223344;
    readable = 4;
    chip_generation = T31;
    CHECK(prints("2f10d9eb0128923a56140000"));

    chip_generation = T20;
    CHECK(prints("2f10d9eb0128923a56140000"));

    /* Leading zeros stay: every ID has 24 digits. */
    words[0] = 0x00000001;
    words[1] = 0;
    CHECK(prints("010000000000000056140000"));

    /* No room for all of it: nothing, not a part. */
    char small[24] = "untouched";
    CHECK(!ingenic_get_chip_id(small, sizeof(small)));
    CHECK(!strcmp(small, "untouched"));

    /* The 12 bytes never written: T10, T20 and T30 have another word. */
    static const int old[] = {T10, T20, T30};
    static const int newer[] = {T21, T23, T31, T40, T41};
    memset(words, 0, 3 * sizeof(*words));
    for (size_t i = 0; i < sizeof(old) / sizeof(*old); i++) {
        chip_generation = old[i];
        CHECK(prints("44332211"));
    }
    for (size_t i = 0; i < sizeof(newer) / sizeof(*newer); i++) {
        chip_generation = newer[i];
        CHECK(prints(NULL));
    }

    /* That one blank or unreadable as well, or one of the first three. */
    chip_generation = T20;
    readable = 3;
    CHECK(prints(NULL));
    readable = 4;
    words[3] = 0;
    CHECK(prints(NULL));
    words[0] = words[1] = words[2] = 1;
    readable = 2;
    CHECK(prints(NULL));

    if (failures)
        fprintf(stderr, "ingenic_test: %d failure(s)\n", failures);
    else
        printf("ingenic_test: ok\n");
    return failures ? 1 : 0;
}
