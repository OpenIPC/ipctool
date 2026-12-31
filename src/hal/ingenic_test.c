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

static uint32_t words[3];
static int readable; /* how many of the words answer */

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    if (op != OP_READ || addr < INGENIC_CHIP_ID || addr % 4)
        return false;
    uint32_t i = (addr - INGENIC_CHIP_ID) / 4;
    if (i >= (uint32_t)readable)
        return false;
    *data = words[i];
    return true;
}

/* The rest of ingenic.c's externals. */
int chip_generation;
char chip_name[128];
bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)filename, (void)re, (void)buf, (void)n;
    return false;
}

static bool prints(int generation, const char *id) {
    chip_generation = generation;
    cJSON *chip = cJSON_CreateObject();
    ingenic_chip_properties(chip);
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(chip, "id");
    bool ok = id ? cJSON_IsString(v) && !strcmp(v->valuestring, id) : !v;
    cJSON_Delete(chip);
    return ok;
}

int main(void) {
    static const int with_id[] = {T21, T23, T31, T40, T41};
    static const int without[] = {0, T10, T20, T30};

    words[0] = 0xEBD9102F;
    words[1] = 0x3A922801;
    words[2] = 0x00001456;
    readable = 3;
    for (size_t i = 0; i < sizeof(with_id) / sizeof(*with_id); i++)
        CHECK(prints(with_id[i], "2f10d9eb0128923a56140000"));
    for (size_t i = 0; i < sizeof(without) / sizeof(*without); i++)
        CHECK(prints(without[i], NULL));

    /* Leading zeros stay: every ID has 24 digits. */
    words[0] = 0x00000001;
    words[1] = 0;
    CHECK(prints(T31, "010000000000000056140000"));

    /* No room for all of it: nothing, not a part. */
    char small[24] = "untouched";
    CHECK(!ingenic_get_chip_id(small, sizeof(small)));
    CHECK(!strcmp(small, "untouched"));

    /* Never written, or a word that cannot be read. */
    memset(words, 0, sizeof(words));
    CHECK(prints(T31, NULL));
    words[0] = words[1] = words[2] = 1;
    readable = 2;
    CHECK(prints(T31, NULL));

    if (failures)
        fprintf(stderr, "ingenic_test: %d failure(s)\n", failures);
    else
        printf("ingenic_test: ok\n");
    return failures ? 1 : 0;
}
