/* The SigmaStar generation register as sstar_detect_cpu() names it.
 *
 * Each generation's name is pinned here: dropping or renaming a case puts that
 * generation back to "unknown" in every report, which is what Infinity2M
 * (0xF0) did until it had one (an SSR621Q in a Jooan JA-8108 NVR, BROM tag
 * ...I2m_ROM...). Infinity2M's parts are named by their bond strap.
 *
 * CHECK rather than assert(), because the release flags carry -DNDEBUG and
 * would compile an assert-based test into one that passes unconditionally.
 *
 * sstar.c is included rather than linked, for the same reason novatek_test.c
 * includes novatek.c: the register read is mem_reg(), answered here. */
#include <regex.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal/sstar.c"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static uint32_t generation_reg; /* what SSTAR_ADDR reads */
static uint32_t bond_reg;       /* what SSTAR_BOND_ADDR reads */
static bool bond_fails;         /* the strap alone unreadable */
static bool mmio_fails;         /* /dev/mem withheld */
static uint32_t die_words[3], otp2_words[4];
static uint32_t efuse_bank; /* what CHIP_ADDR2_BANK holds */
static uint32_t efuse_low[3], efuse_high[3];
static int efuse_writes;

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    if (!mmio_fails && op == OP_WRITE_16 && addr == CHIP_ADDR2_BANK) {
        efuse_bank = *data;
        efuse_writes++;
        return true;
    }
    if (mmio_fails || op != OP_READ)
        return false;
    if (addr == CHIP_ADDR2_BANK) {
        *data = efuse_bank;
        return true;
    }
    if (addr == SSTAR_ADDR) {
        *data = generation_reg;
        return true;
    }
    if (addr >= CHIP_ADDR3 && addr <= CHIP_ADDR3 + 8) {
        *data = die_words[(addr - CHIP_ADDR3) / 4];
        return true;
    }
    if (addr >= 0x1F203FF0 && addr <= 0x1F203FFC) {
        *data = otp2_words[(addr - 0x1F203FF0) / 4];
        return true;
    }
    if (addr >= CHIP_ADDR2 && addr <= CHIP_ADDR2 + 8) {
        *data = (efuse_bank & CHIP_ADDR2_BANK_HIGH
                     ? efuse_high
                     : efuse_low)[(addr - CHIP_ADDR2) / 4];
        return true;
    }
    if (addr == SSTAR_BOND_ADDR && !bond_fails) {
        *data = bond_reg;
        return true;
    }
    return false;
}

/* The rest of sstar.c's externals. The kernel's command line is the only file
 * read below, matched as tools.c does it. */
static const char *cmdline;
bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    regex_t regex;
    regmatch_t m[2];

    if (strcmp(filename, CMD_PATH) || regcomp(&regex, re, REG_EXTENDED))
        return false;
    bool res = !regexec(&regex, cmdline, 2, m, 0);
    if (res)
        snprintf(buf, n, "%.*s", (int)(m[1].rm_eo - m[1].rm_so),
                 cmdline + m[1].rm_so);
    regfree(&regex);
    return res;
}
void disable_printk(void) {}
void restore_printk(void) {}
int chip_generation;
char chip_name[128];

static bool detects(uint32_t reg, const char *want) {
    generation_reg = reg;
    chip_generation = 0;
    strcpy(chip_name, "unknown");
    char name[128] = "unknown";
    bool ok = sstar_detect_cpu(name);
    if (!ok || strcmp(name, want) || chip_generation != (int)reg) {
        fprintf(stderr, "  0x%02X: %s (%d), want %s\n", reg, name, ok, want);
        return false;
    }
    return true;
}

/* An Infinity2M part by its bond strap. */
static bool i2m_detects(uint32_t bond, const char *want) {
    bond_reg = bond;
    bool ok = detects(INFINITY2M, want);
    if (!ok)
        fprintf(stderr, "  bond 0x%X\n", bond);
    bond_reg = 0;
    return ok;
}

static unsigned long media_kb(const char *args) {
    cmdline = args;
    return sstar_media_mem();
}

static void check_media_mem(void) {
    /* OpenIPC on Ifado: another sz= comes after the heap's, or before it. */
    CHECK(media_kb("console=ttyS0,115200 LX_MEM=0x4000000 "
                   "mma_heap=mma_heap_name0,miu=0,sz=0x2000000 "
                   "mma_memblock_remove=1 cma=2M "
                   "mmap_reserved=bootcount,miu=0,sz=0xa000,"
                   "max_start_off=0x3ff6000,max_end_off=0x4000000") == 32768);
    CHECK(media_kb("console=ttyS0,115200 LX_MEM=0x4000000 "
                   "mmap_reserved=bootcount,miu=0,sz=0xa000,"
                   "max_start_off=0x3ff6000,max_end_off=0x4000000 "
                   "mma_heap=mma_heap_name0,miu=0,sz=0x2000000 "
                   "mma_memblock_remove=1 cma=2M") == 32768);
    /* A vendor's. */
    CHECK(media_kb("console=ttyS0,115200 root=/dev/mtdblock3 "
                   "LX_MEM=0x4000000 "
                   "mma_heap=mma_heap_name0,miu=0,sz=0x1600000 "
                   "mma_memblock_remove=1 cma=2M "
                   "mtdparts=nor0:256K(boot),-(rest)") == 22528);
    /* No heap: another argument's sz= is not one. */
    CHECK(media_kb("LX_MEM=0x4000000 "
                   "mmap_reserved=bootcount,miu=0,sz=0xa000") == 0);
    CHECK(media_kb("mma_heap=mma_heap_name0,miu=0 "
                   "mmap_reserved=bootcount,miu=0,sz=0xa000") == 0);
}

/* A GC8613 answers at 0x62. */
static bool probes_gc(unsigned char addr) {
    for (sensor_addr_t *s = sstar_possible_i2c_addrs; s->sensor_type; s++)
        if (s->sensor_type == SENSOR_GALAXYCORE)
            return strchr((char *)s->addrs, addr) != NULL;
    return false;
}

int main(void) {
    check_media_mem();
    CHECK(probes_gc(0x62));

    /* The packages the IPLs name a DDR setting for, by the low byte the
     * IPL reads; the rest of the register is ignored, as there. */
    CHECK(i2m_detects(0x1B, "SSR621Q"));
    CHECK(i2m_detects(0x1D, "SSD201"));
    CHECK(i2m_detects(0x1E, "SSD202D"));
    CHECK(i2m_detects(0x11B, "SSR621Q"));
    /* 0x1F has a DDR setting but no known part; anything else is not a
     * package: the group's name. */
    CHECK(i2m_detects(0x1F, "SSD20X"));
    CHECK(i2m_detects(0x00, "SSD20X"));
    CHECK(i2m_detects(0x3B, "SSD20X"));
    /* The strap unreadable: still the generation, by the group's name. */
    bond_fails = true;
    CHECK(i2m_detects(0x1B, "SSD20X"));
    bond_fails = false;

    CHECK(detects(INFINITY5, "SSC32X"));
    CHECK(detects(INFINITY6, "SSC32X"));
    CHECK(detects(INFINITY6B, "SSC33X"));
    CHECK(detects(INFINITY6E, "SSC33X"));
    CHECK(detects(MERCURY6, "SSC35X"));
    CHECK(detects(INFINITY6C, "SSC37X"));
    CHECK(detects(INFINITY6F, "SSC37X"));
    CHECK(detects(IFADO, "SSC37X"));
    CHECK(detects(0xFFFF, "unknown"));
    CHECK(detects(0xFFFFFFFF, "unknown"));

    die_words[0] = 0x7D7D;
    die_words[1] = 0x7E7E;
    die_words[2] = 0x0F7F;
    char die[32];
    chip_generation = IFADO;
    CHECK(sstar_get_die_id(die, sizeof(die)) && !strcmp(die, "0F7F7E7E7D7D"));
    /* An SSC359G's words, which leaves the fourth blank. */
    otp2_words[0] = 0x8D58;
    otp2_words[1] = 0xE99C;
    otp2_words[2] = 0x011A;
    chip_generation = MERCURY6;
    CHECK(sstar_get_die_id(die, sizeof(die)) && !strcmp(die, "011AE99C8D58"));
    chip_generation = INFINITY6C;
    otp2_words[3] = 0x0102;
    CHECK(sstar_get_die_id(die, sizeof(die)) &&
          !strcmp(die, "0102011AE99C8D58"));
    CHECK(!sstar_get_die_id(die, 16) && sstar_get_die_id(die, 17));
    chip_generation = IFLIEGEN;
    CHECK(sstar_get_die_id(die, sizeof(die)) &&
          !strcmp(die, "0102011AE99C8D58"));
    memset(otp2_words, 0, sizeof(otp2_words));
    CHECK(!sstar_get_die_id(die, sizeof(die)));
    chip_generation = INFINITY6B;
    CHECK(!sstar_get_die_id(die, sizeof(die)));
    /* An SSR621Q boots with the eFuse's other half selected, where the third
     * word alone is set. The ID is in the first half, and the selection is
     * left as it was found. */
    efuse_low[0] = 0x3C4D;
    efuse_low[1] = 0x1A2B;
    efuse_low[2] = 0x0E5F;
    efuse_high[2] = 0x1979;
    chip_generation = INFINITY2M;
    efuse_bank = 0x0101;
    efuse_writes = 0;
    CHECK(sstar_get_die_id(die, sizeof(die)) && !strcmp(die, "0E5F1A2B3C4D"));
    CHECK(efuse_bank == 0x0101 && efuse_writes == 2);
    /* Already the right half: nothing is written. */
    efuse_bank = 0;
    efuse_writes = 0;
    CHECK(sstar_get_die_id(die, sizeof(die)) && !strcmp(die, "0E5F1A2B3C4D"));
    CHECK(!efuse_writes);
    /* The half with the ID blank: no ID, not the other half's word. */
    memset(efuse_low, 0, sizeof(efuse_low));
    efuse_bank = CHIP_ADDR2_BANK_HIGH;
    CHECK(!sstar_get_die_id(die, sizeof(die)) &&
          efuse_bank == CHIP_ADDR2_BANK_HIGH);

    /* Ifliegen has its own ID, and its kernel says "SGS". */
    {
        char name[128] = "unknown";
        generation_reg = IFLIEGEN;
        chip_generation = 0;
        CHECK(sgs_detect_cpu(name) && !strcmp(name, "SSC38X"));
        CHECK(chip_generation == IFLIEGEN);
        generation_reg = INFINITY6C;
        CHECK(!sgs_detect_cpu(name));
    }

    /* A generation with no case is still SigmaStar's, just unnamed. */
    CHECK(detects(PIONEER3, "unknown"));

    /* No /dev/mem: not detected at all. */
    mmio_fails = true;
    char name[128] = "unknown";
    CHECK(!sstar_detect_cpu(name));
    mmio_fails = false;

    if (failures)
        fprintf(stderr, "sstar_test: %d failure(s)\n", failures);
    else
        printf("sstar_test: ok\n");
    return failures ? 1 : 0;
}
