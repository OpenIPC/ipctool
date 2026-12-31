/* Fullhan's temperature, against a model of the RTC core it is read through.
 * fh.c is included, as sstar.c is in sstar_test. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal/fh.c"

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
static uint32_t chip_id, sysctrl, gate, clock_bit, sts, data, code;
static bool crystal, converted;
static uint32_t other_gate; /* a clock the kernel stops meanwhile */
static int writes, refuse; /* idle checks that find the core busy */
static const char *zone;

bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)filename, (void)re;
    if (zone)
        snprintf(buf, n, "%s", zone);
    return zone;
}

bool mem_reg(uint32_t addr, uint32_t *val, enum REG_OPS op) {
    const bool rd = op == OP_READ;
    writes += !rd;
    switch (addr) {
    case REG_PMU_CHIP_ID:
        *val = chip_id;
        return rd;
    case REG_PMU_SYS_CTRL:
        *val = sysctrl;
        return rd;
    case FH_PMU_GATE:
        if (rd)
            *val = gate;
        else
            gate = *val;
        return true;
    case FH_RTC_STS:
        CHECK(!(gate & clock_bit));
        if (rd && refuse) {
            refuse--;
            *val = 1u << 8;
        } else if (rd)
            *val = sts;
        else
            sts = (sts & ~FH_RTC_STS_IDLE) | (*val & FH_RTC_STS_IDLE);
        return true;
    case FH_RTC_CMD:
        CHECK(!rd && !(sts & FH_RTC_STS_IDLE));
        CHECK(*val == 0x3 || *val == 0x31);
        if (!crystal) {
            sts |= 1u << 8;
            return true;
        }
        if (*val == 0x3)
            converted = true, gate |= other_gate;
        else
            data = converted ? code : 0;
        sts |= FH_RTC_STS_IDLE;
        return true;
    case FH_RTC_RD_DATA:
        *val = data;
        return rd;
    }
    return false;
}

static void fresh(uint32_t id, uint32_t bit, uint32_t raw) {
    chip_id = id;
    sysctrl = 1;
    clock_bit = bit;
    gate = 0x200;
    sts = FH_RTC_STS_IDLE;
    data = 0;
    code = raw;
    crystal = true;
    converted = false;
    writes = refuse = 0;
    zone = NULL;
}

static bool near(float t, float want) { return fabsf(t - want) < 0.01f; }

int main(void) {
    /* The vendor's nominal code for each die is about 70 degC. */
    fresh(0x18112301, 1u << 1, 0x993);
    fh_setup_hal();
    CHECK(near(hal_temperature(), 71.8f));
    CHECK(gate == 0x200);
    fresh(0x19112201, 1u << 28, 0x993);
    CHECK(near(hal_temperature(), 71.8f));
    fresh(0x19112201, 1u << 28, 0x9cc);
    sysctrl = 0x00410002;
    CHECK(near(hal_temperature(), 70.8f));
    fresh(0x20102801, 1u << 28, 0x9aa);
    CHECK(near(hal_temperature(), 71.5f));

    /* A clock found off is opened for the read, and put back. */
    fresh(0x18112301, 1u << 1, 0x993);
    gate = 0x202;
    CHECK(near(hal_temperature(), 71.8f) && gate == 0x202);

    /* Another clock's bit that changes meanwhile is not taken back. */
    fresh(0x18112301, 1u << 1, 0x993);
    gate = 0x202;
    other_gate = 0x1000;
    CHECK(near(hal_temperature(), 71.8f) && gate == 0x1202);
    other_gate = 0;

    /* A core busy at the conversion and idle after it still holds the last
     * one's code, which is not read. */
    fresh(0x18112301, 1u << 1, 0x993);
    converted = true;
    refuse = 1;
    CHECK(isnan(hal_temperature()) && !data);

    /* No crystal, as on the lab FH8626V100: no reading, clock put back, and
     * the next call finds the core busy and sends it nothing. */
    fresh(0x18112301, 1u << 1, 0x993);
    gate = 0x202;
    crystal = false;
    CHECK(isnan(hal_temperature()) && gate == 0x202);
    writes = 0;
    CHECK(isnan(hal_temperature()) && gate == 0x202 && writes == 2);

    /* The kernel's zone is the fallback, on a die with no recipe too. */
    zone = "45000";
    CHECK(near(hal_temperature(), 45.0f));
    fresh(0x46488302, 0, 0x993);
    CHECK(isnan(hal_temperature()) && writes == 0);
    zone = "45000";
    CHECK(near(hal_temperature(), 45.0f));

    if (failures)
        fprintf(stderr, "fh_test: %d failure(s)\n", failures);
    else
        printf("fh_test: ok\n");
    return failures ? 1 : 0;
}
