/* A behavioural fingerprint of the i2c sensor probes, taken off a mock bus.
 *
 * The probes decide which driver every camera loads, and almost none of the
 * parts they name are on anyone's desk -- the lab covers Sony and SmartSens
 * and nothing else. So the guard against a refactor changing an answer cannot
 * be hardware, and it cannot be a table written out by hand either: that is
 * transcribed from the same source the refactor edits, and an error copies
 * straight across.
 *
 * Instead this sweeps every value the ID registers can hold, 0x0000 to 0xffff,
 * through the real probe, and prints each one that yields a name. The unit is
 * an identification path rather than a family: several probes try a second set
 * of registers, at a different address width, when the first set says nothing,
 * and a sweep that scripted only the primary path would leave every part
 * reached through the fallback outside the fingerprint. The output is
 * committed as sensors_golden.txt. Regenerate it with
 *
 *     ./build/sensors_test --dump > src/sensors_golden.txt
 *
 * and a diff of that file is exactly the set of parts whose identification
 * changed. An empty diff is the whole point: it says a rewrite named every
 * sensor the old code named, and named nothing new.
 *
 * CHECK rather than assert(), matching reginfo_test.c and longse_test.c: the
 * release flags carry -DNDEBUG, which compiles assert() out entirely. */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The probes are static, and driving them through getsensorid() would mean
 * mocking /dev/i2c-N and the bus sweep as well. Including the translation
 * unit reaches them directly and keeps the mock to the register read. */
#include "sensors.c"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/* ---- the mock bus ------------------------------------------------------ */

/* A scripted device. Registers not in the map read as -1, which is what a
 * probe sees when a slave does not answer, and every probe already has to
 * cope with that. Individual sweeps override the default where a family
 * needs unmapped registers to read as something else. */
#define MAX_REGS 16
static struct {
    uint32_t reg;
    unsigned int reg_width;
    unsigned int data_width;
    int val;
} mock_regs[MAX_REGS];
static int mock_nregs;
static int mock_default = -1;
static unsigned char mock_addr = 0x60;

static void mock_clear(void) {
    mock_nregs = 0;
    mock_default = -1;
}

/* A scripted transaction, not a scripted register: the widths are part of the
 * match. A real bus builds the address from reg_width and decodes the value
 * by data_width, so a probe that asked for the same register with a different
 * shape would be talking to different silicon. Ignoring them let a refactor
 * change either one and keep the fingerprint -- and the probes genuinely
 * differ, from SOI's one-byte address to OnSemi's two-byte value. */
static void mock_set(uint32_t reg, unsigned int reg_width,
                     unsigned int data_width, int val) {
    CHECK(mock_nregs < MAX_REGS);
    if (mock_nregs >= MAX_REGS)
        return;
    mock_regs[mock_nregs].reg = reg;
    mock_regs[mock_nregs].reg_width = reg_width;
    mock_regs[mock_nregs].data_width = data_width;
    mock_regs[mock_nregs].val = val;
    mock_nregs++;
}

static int mock_read(int fd, unsigned char addr, uint32_t reg,
                     unsigned int reg_width, unsigned int data_width) {
    (void)fd;

    if (addr != mock_addr)
        return -1;
    for (int i = 0; i < mock_nregs; i++)
        if (mock_regs[i].reg == reg && mock_regs[i].reg_width == reg_width &&
            mock_regs[i].data_width == data_width)
            return mock_regs[i].val;
    return mock_default;
}

static int mock_write(int fd, unsigned char addr, uint32_t reg,
                      unsigned int reg_width, uint32_t data,
                      unsigned int data_width) {
    (void)fd;
    (void)addr;
    (void)reg;
    (void)reg_width;
    (void)data;
    (void)data_width;

    return 0;
}

static int mock_change_addr(int fd, unsigned char addr) {
    (void)fd;

    return addr == mock_addr ? 0 : -1;
}

/* sensors.c reaches for these two in detect_smartsens_sensor(), where a pair
 * of IDs name a different part depending on the SoC. chipid.c would drag
 * every vendor HAL in behind it, so the vendor is a knob here instead -- which
 * is also the only way to exercise both sides of those two branches. */
static const char *mock_vendor = "HiSilicon";
const char *getchipvendor() { return mock_vendor; }
const char *getchipname() { return "mock"; }
/* chipid.c defines it, and is left out for the reason above. 0 is no
 * generation in particular, so every probe takes its common path unless a
 * check sets one. */
int chip_generation;

/* ---- one scenario per identification path ------------------------------ */

/* A family is not one path. Several probes try a second set of registers, at a
 * different address width, when the first set says nothing -- and a sweep that
 * only scripts the primary path leaves every part reached through the fallback
 * outside the fingerprint, free to change unnoticed. So the unit here is the
 * path, not the family, and each one scripts whatever it takes to get there. */
struct scenario {
    const char *name;
    int (*probe)(sensor_ctx_t *ctx, int fd, unsigned char i2c_addr);
    void (*script)(uint32_t id);
};

static void sc_smartsens(uint32_t id) {
    mock_set(0x3107, 2, 1, id >> 8);
    mock_set(0x3108, 2, 1, id & 0xff);
}
/* SC1135 has no ID in 0x3107/0x3108: they read empty, and 0x3008/0x3005
 * name it. */
static void sc_smartsens_sc1135(uint32_t id) {
    mock_set(0x3107, 2, 1, 0x00);
    mock_set(0x3108, 2, 1, 0x00);
    mock_set(0x3008, 2, 1, id >> 8);
    mock_set(0x3005, 2, 1, id & 0xff);
}
static void sc_soi(uint32_t id) {
    mock_set(0x0a, 1, 1, id >> 8);
    mock_set(0x0b, 1, 1, id & 0xff);
}
static void sc_onsemi(uint32_t id) { mock_set(0x3000, 2, 2, id); }

static void sc_omni(uint32_t id) {
    mock_set(0x300A, 2, 1, id >> 8);
    mock_set(0x300B, 2, 1, id & 0xff);
}
/* The manufacturer-gated path: the wide read has to say something the first
 * switch does not know, then 0x301C/0x301D have to be OmniVision's 0x7f 0xa2
 * before the product registers are read again a byte-address at a time. */
static void sc_omni_mfg(uint32_t id) {
    mock_set(0x300A, 2, 1, 0x00);
    mock_set(0x300B, 2, 1, 0x00);
    mock_set(0x301C, 1, 1, 0x7f);
    mock_set(0x301D, 1, 1, 0xa2);
    mock_set(0x300A, 1, 1, id >> 8);
    mock_set(0x300B, 1, 1, id & 0xff);
}

static void sc_galaxycore(uint32_t id) {
    mock_set(0x3f0, 2, 1, id >> 8);
    mock_set(0x3f1, 2, 1, id & 0xff);
}
/* Leaving the wide registers unanswered is what sends the probe to the legacy
 * pair, and that route reaches both of its switches rather than just the
 * first. */
static void sc_galaxycore_legacy(uint32_t id) {
    mock_set(0xf0, 1, 1, id >> 8);
    mock_set(0xf1, 1, 1, id & 0xff);
}

static void sc_superpix(uint32_t id) {
    mock_set(0xFD, 1, 1, 0x00);
    mock_set(0x02, 1, 1, id >> 8);
    mock_set(0x03, 1, 1, id & 0xff);
    mock_set(0x04, 1, 1, 0x00);
}
/* 0x04 is the third byte of the wider signature one part is known by, and it
 * is only consulted once the two-byte switch has declined. */
static void sc_superpix_mod(uint32_t id) {
    mock_set(0xFD, 1, 1, 0x00);
    mock_set(0x02, 1, 1, id >> 8);
    mock_set(0x03, 1, 1, id & 0xff);
    mock_set(0x04, 1, 1, 0x44);
}
/* OS04L10 is the 4-byte paged ID 0x53044c10 at 0x02..0x05. */
static void sc_superpix_os04l10(uint32_t id) {
    mock_set(0xFD, 1, 1, 0x00);
    mock_set(0x02, 1, 1, id >> 8);
    mock_set(0x03, 1, 1, id & 0xff);
    mock_set(0x04, 1, 1, 0x4c);
    mock_set(0x05, 1, 1, 0x10);
}

/* And the second ID location, reached by answering the first with something
 * non-zero that matches nothing. */
static void sc_superpix_alt(uint32_t id) {
    mock_set(0xFD, 1, 1, 0x00);
    mock_set(0x02, 1, 1, 0x00);
    mock_set(0x03, 1, 1, 0x01);
    mock_set(0x04, 1, 1, 0x00);
    mock_set(0xfa, 1, 1, id >> 8);
    mock_set(0xfb, 1, 1, id & 0xff);
}

static void sc_imagedesign(uint32_t id) {
    mock_set(0x3000, 2, 1, id >> 8);
    mock_set(0x3001, 2, 1, id & 0xff);
}
/* The second ID location, reached by answering 0x3000 with nothing known. */
static void sc_imagedesign_alt(uint32_t id) {
    mock_set(0x3000, 2, 1, 0x00);
    mock_set(0x3001, 2, 1, 0x00);
    mock_set(0x541d, 2, 1, id >> 8);
    mock_set(0x541e, 2, 1, id & 0xff);
}
static void sc_visemi(uint32_t id) { mock_set(0x3000, 2, 2, id); }
static void sc_cvsens(uint32_t id) {
    mock_set(0x3003, 2, 1, id >> 8);
    mock_set(0x3002, 2, 1, id & 0xff);
}
static void sc_techpoint(uint32_t id) {
    mock_set(0xfe, 1, 1, id >> 8);
    mock_set(0xff, 1, 1, id & 0xff);
}

static const struct scenario scenarios[] = {
    {"smartsens", detect_smartsens_sensor, sc_smartsens},
    {"smartsens-sc1135", detect_smartsens_sensor, sc_smartsens_sc1135},
    {"soi", detect_soi_sensor, sc_soi},
    {"onsemi", detect_onsemi_sensor, sc_onsemi},
    {"omni", detect_omni_sensor, sc_omni},
    {"omni-mfg", detect_omni_sensor, sc_omni_mfg},
    {"galaxycore", detect_galaxycore_sensor, sc_galaxycore},
    {"galaxycore-legacy", detect_galaxycore_sensor, sc_galaxycore_legacy},
    {"superpix", detect_superpix_sensor, sc_superpix},
    {"superpix-mod", detect_superpix_sensor, sc_superpix_mod},
    {"superpix-alt", detect_superpix_sensor, sc_superpix_alt},
    {"superpix-os04l10", detect_superpix_sensor, sc_superpix_os04l10},
    {"imagedesign", detect_imagedesign_sensor, sc_imagedesign},
    {"imagedesign-alt", detect_imagedesign_sensor, sc_imagedesign_alt},
    {"visemi", detect_visemi_sensor, sc_visemi},
    {"cvsens", detect_cvsens_sensor, sc_cvsens},
};

/* Run one probe against one ID. Returns the name it produced, or NULL if it
 * declined. The context is scrubbed first: getsensorid() hands the probes an
 * uninitialised one, so anything the probe does not write is a reading of the
 * previous call, and that is exactly the kind of bug this should surface. */
static const char *probe_once(const struct scenario *sc, uint32_t id) {
    static sensor_ctx_t ctx;

    memset(&ctx, 0xa5, sizeof(ctx));
    ctx.sensor_id[0] = '\0';
    ctx.vendor[0] = '\0';
    ctx.reg_width = 2;
    ctx.data_width = 1;

    mock_clear();
    sc->script(id);

    if (!sc->probe(&ctx, 0, mock_addr))
        return NULL;

    /* A probe that reports success has to have written a name. Reading back
     * the scrub pattern means it did not -- two SmartSens arms used to do
     * exactly that. */
    ctx.sensor_id[sizeof(ctx.sensor_id) - 1] = '\0';
    if (!ctx.sensor_id[0] || strchr(ctx.sensor_id, (char)0xa5))
        return "<uninitialised>";
    return ctx.sensor_id;
}

static void sweep(const struct scenario *sc, FILE *out) {
    for (uint32_t id = 0; id <= 0xffff; id++) {
        const char *name = probe_once(sc, id);
        if (name)
            fprintf(out, "%s %04x %s\n", sc->name, id, name);
    }
}

/* ---- comparing against the committed fingerprint ----------------------- */

static void compare(FILE *golden) {
    char want[256];

    for (size_t i = 0; i < ARRCNT(scenarios); i++) {
        const struct scenario *sc = &scenarios[i];
        for (uint32_t id = 0; id <= 0xffff; id++) {
            const char *name = probe_once(sc, id);
            if (!name)
                continue;

            char got[256];
            snprintf(got, sizeof(got), "%s %04x %s\n", sc->name, id, name);
            if (!fgets(want, sizeof(want), golden)) {
                fprintf(stderr, "  FAIL extra line, not in the fingerprint: %s",
                        got);
                failures++;
                return;
            }
            if (strcmp(got, want)) {
                fprintf(stderr, "  FAIL wanted: %s        got: %s", want, got);
                failures++;
            }
        }
    }
    if (fgets(want, sizeof(want), golden)) {
        fprintf(stderr, "  FAIL a sensor stopped being identified: %s", want);
        failures++;
    }
}

/* ---- the parts the sweep cannot reach ---------------------------------- */

static void check_sony(void) {
    sensor_ctx_t ctx;

    mock_addr = 0x34;
    static const struct {
        unsigned reg;
        int lo, hi, mask;
        const char *name;
    } ids[] = {
        {0x5a1d, 0x59, 2, 3, "IMX585"},  {0x4d1c, 0x96, 2, 3, "IMX662"},
        {0x4d1c, 0x98, 2, 3, "IMX664"},  {0x4d1c, 0xa6, 2, 3, "IMX678"},
        {0x4d1c, 0x40, 3, 3, "IMX832"},  {0x4d12, 0x76, 5, 15, "IMX675"},
        {0x4d12, 0x76, 6, 15, "IMX676"},
    };
    for (size_t i = 0; i < ARRCNT(ids); i++) {
        unsigned reg = ids[i].reg;
        for (int hi = -1; hi <= 0xff; hi++) {
            memset(&ctx, 0, sizeof(ctx));
            mock_clear();
            mock_set(reg, 2, 1, ids[i].lo);
            mock_set(reg + 1, 2, 1, hi);
            bool match = detect_sony_sensor(&ctx, 0, mock_addr);
            CHECK((match && !strcmp(ctx.sensor_id, ids[i].name)) ==
                  (hi >= 0 && (hi & ids[i].mask) == ids[i].hi));
        }
        mock_clear();
        mock_set(reg + 1, 2, 1, ids[i].hi);
        CHECK(!detect_sony_sensor(&ctx, 0, mock_addr));
        mock_set(reg, 2, 1, ids[i].lo ^ 1);
        CHECK(!detect_sony_sensor(&ctx, 0, mock_addr));
        mock_clear();
        mock_set(reg, 2, 1, ids[i].lo);
        mock_set(reg + 1, 2, 1, ids[i].hi);
        mock_addr = 0; /* SPI */
        CHECK(!detect_sony_sensor(&ctx, 0, mock_addr));
        mock_addr = 0x34;
        mock_set(0x3057, 2, 1, 0x06); /* IMX347 fallback */
        CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
        CHECK(!strcmp(ctx.sensor_id, ids[i].name));
    }
    mock_clear();
    mock_set(0x5a1d, 2, 1, 0x59);
    mock_set(0x5a1e, 2, 1, 0x01);
    mock_set(0x316a, 2, 1, 0x00);
    CHECK(!detect_sony_sensor(&ctx, 0, mock_addr)); /* unreadable 0x31dc */
    mock_set(0x30a4, 2, 1, 0xa0);
    CHECK(!detect_sony_sensor(&ctx, 0, mock_addr)); /* missing 0x3c44 */

    /* Keep the IMX664 fallback, but let a known chip ID win. */
    static const struct {
        int lo, hi;
        const char *name;
    } fallback[] = {
        {-1, -1, "IMX664"},  {0x98, -1, "IMX664"}, {0, 0, "IMX664"},
        {0x98, 1, "IMX664"}, {0x96, 2, "IMX662"},
    };
    for (size_t i = 0; i < ARRCNT(fallback); i++) {
        memset(&ctx, 0, sizeof(ctx));
        mock_clear();
        mock_set(0x316a, 2, 1, 0);
        mock_set(0x30a4, 2, 1, 0xaa);
        mock_set(0x3c44, 2, 1, 0x06);
        mock_set(0x4d1c, 2, 1, fallback[i].lo);
        mock_set(0x4d1d, 2, 1, fallback[i].hi);
        CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
        CHECK(!strcmp(ctx.sensor_id, fallback[i].name));
    }
    mock_addr = 0x60;

    /* #157: 0x3057 is host-writable, so an IMX335 that has been through a WDR
     * crop reads 0x06 there and used to come back IMX347. The OB cropping
     * defaults are what separate them. */
    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x3057, 2, 1, 0x06);
    mock_set(0x3072, 2, 1, 0x28);
    mock_set(0x3074, 2, 1, 0xb0);
    mock_set(0x316a, 2, 1, 0x7e);
    mock_set(0x3b00, 2, 1, 0x2e);
    mock_set(0x300b, 2, 1, 0x00);
    sensor_read_register = mock_read;
    CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
    CHECK(!strcmp(ctx.sensor_id, "IMX335"));
    if (strcmp(ctx.sensor_id, "IMX335"))
        fprintf(stderr, "    (#157 IMX335 vs IMX347: got \"%s\")\n",
                ctx.sensor_id);

    /* The same IMX335 in 2592x1520 line WDR, as read on a GK7205V300: the crop
     * start at 0x3074 is 0x50, and 0x70 with the picture flipped. */
    static const int crop_start[] = {0x50, 0x70};
    for (size_t i = 0; i < ARRCNT(crop_start); i++) {
        memset(&ctx, 0, sizeof(ctx));
        mock_clear();
        mock_set(0x3057, 2, 1, 0x06);
        mock_set(0x3072, 2, 1, 0x28);
        mock_set(0x3074, 2, 1, crop_start[i]);
        mock_set(0x316a, 2, 1, 0x7e);
        mock_set(0x3b00, 2, 1, 0x00);
        mock_set(0x300b, 2, 1, 0x00);
        CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
        CHECK(!strcmp(ctx.sensor_id, "IMX335"));
    }

    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x3057, 2, 1, 0x06);
    mock_set(0x3072, 2, 1, 0x14);
    mock_set(0x3074, 2, 1, 0x3c);
    CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
    CHECK(!strcmp(ctx.sensor_id, "IMX347"));

    /* #179: an IMX415 brought up with the IMX335 driver reads 0x7e at 0x316a
     * just as an IMX335 does, and the misdetection latches until it loses
     * power. 0x3b00 and 0x300b are what rule it out. */
    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x316a, 2, 1, 0x7e);
    mock_set(0x3b00, 2, 1, 0x2e);
    mock_set(0x300b, 2, 1, 0xa0);
    CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
    CHECK(!strcmp(ctx.sensor_id, "IMX415"));
    if (strcmp(ctx.sensor_id, "IMX415"))
        fprintf(stderr, "    (#179 IMX415 vs IMX335: got \"%s\")\n",
                ctx.sensor_id);

    /* A failed read must not pass for "not an IMX415": that is what re-armed
     * the latch. -1 at either register means give up, not guess. */
    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x316a, 2, 1, 0x7e);
    mock_set(0x3b00, 2, 1, -1);
    CHECK(!detect_sony_sensor(&ctx, 0, mock_addr));

    /* IMX662 (Starvis 2): 0x3b00 is 0x41 at power-on reset -- what boot-time
     * auto-detection sees -- and the standard init sets it to 0x39; both are
     * distinct from IMX415's 0x2e/0x28. 0x341c=0x01 (IMX334 reads 0x47)
     * confirms, and 0x316a=0x00 keeps the IMX335 path from firing. */
    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x316a, 2, 1, 0x00);
    mock_set(0x3b00, 2, 1, 0x41);
    mock_set(0x341c, 2, 1, 0x01);
    CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
    CHECK(!strcmp(ctx.sensor_id, "IMX662"));
    if (strcmp(ctx.sensor_id, "IMX662"))
        fprintf(stderr, "    (IMX662 reset default: got \"%s\")\n",
                ctx.sensor_id);

    memset(&ctx, 0, sizeof(ctx));
    mock_clear();
    mock_set(0x316a, 2, 1, 0x00);
    mock_set(0x3b00, 2, 1, 0x39);
    mock_set(0x341c, 2, 1, 0x01);
    CHECK(detect_sony_sensor(&ctx, 0, mock_addr));
    CHECK(!strcmp(ctx.sensor_id, "IMX662"));
}

/* TechPoint is a rule, not a table: it whitelists nothing and turns any
 * non-zero ID into TP%04x. Sweeping it would put 65535 near-identical lines in
 * the fingerprint and bury every other family, so the rule is checked here
 * instead -- including the zero that has to be refused, which is the only
 * thing separating "an ADC answered" from "nothing on the bus". */
static void check_techpoint(void) {
    static const struct scenario techpoint = {"techpoint", detect_techpoint_adc,
                                              sc_techpoint};
    static const uint32_t ids[] = {0x0001, 0x2802, 0x2855, 0x9930, 0xffff};

    for (size_t i = 0; i < ARRCNT(ids); i++) {
        char want[16];
        snprintf(want, sizeof(want), "TP%04x", ids[i]);
        const char *got = probe_once(&techpoint, ids[i]);
        CHECK(got && !strcmp(got, want));
        if (!got || strcmp(got, want))
            fprintf(stderr,
                    "    (techpoint %#06x: wanted \"%s\", got \"%s\")\n",
                    ids[i], want, got ? got : "(none)");
    }
    CHECK(probe_once(&techpoint, 0) == NULL);
}

/* Two SmartSens IDs are shared by a pair of parts that a register outside
 * the ID tells apart: 0x801b on 0xcb3e (SC223A / SC223AP) and 0x801e's low
 * nibble on 0x9b3a (SC2336P / SC2337P), as the Xiongmai V200 isp daemons
 * read them. The sweep leaves those registers unanswered, which is the
 * first part's answer; these are the second. */
static uint32_t variant_reg, variant_val;

static void sc_smartsens_variant(uint32_t id) {
    sc_smartsens(id);
    mock_set(variant_reg, 2, 1, variant_val);
}

static void check_smartsens_variants(void) {
    static const struct scenario variant = {
        "smartsens-variant", detect_smartsens_sensor, sc_smartsens_variant};
    static const struct {
        uint32_t id, reg, val;
        const char *want;
    } cases[] = {
        {0xcb3e, 0x801b, 0x00, "SC223A"},  {0xcb3e, 0x801b, 0x01, "SC223AP"},
        {0x9b3a, 0x801e, 0x00, "SC2336P"}, {0x9b3a, 0x801e, 0x10, "SC2336P"},
        {0x9b3a, 0x801e, 0x01, "SC2337P"},
    };

    for (size_t i = 0; i < ARRCNT(cases); i++) {
        variant_reg = cases[i].reg;
        variant_val = cases[i].val;
        const char *got = probe_once(&variant, cases[i].id);
        CHECK(got && !strcmp(got, cases[i].want));
        if (!got || strcmp(got, cases[i].want))
            fprintf(
                stderr,
                "    (%#06x with %#06x = %#04x: wanted \"%s\", got \"%s\")\n",
                cases[i].id, cases[i].reg, cases[i].val, cases[i].want,
                got ? got : "(none)");
    }
}

/* GalaxyCore parts are named either through one-byte register addresses or
 * through two-byte ones, and the width a caller then talks to the part with
 * has to be the one that named it. */
static void check_galaxycore_reg_width(void) {
    static const struct {
        void (*script)(uint32_t id);
        uint32_t id;
        unsigned int want;
    } cases[] = {
        {sc_galaxycore_legacy, 0x2053, 1},
        {sc_galaxycore, 0x4653, 2},
        {sc_galaxycore, 0x1084, 2},
    };
    sensor_ctx_t ctx;

    for (size_t i = 0; i < ARRCNT(cases); i++) {
        memset(&ctx, 0, sizeof(ctx));
        ctx.reg_width = 0xa5;
        mock_clear();
        cases[i].script(cases[i].id);
        CHECK(detect_galaxycore_sensor(&ctx, 0, mock_addr));
        CHECK(ctx.reg_width == cases[i].want);
        if (ctx.reg_width != cases[i].want)
            fprintf(stderr, "    (GC%04x: reg_width %u, wanted %u)\n",
                    cases[i].id, ctx.reg_width, cases[i].want);
    }
}

/* A GC8613's ID is in 0x3f0 and 0x3f2, at an address of its own. */
static void check_gc8613(void) {
    static const struct {
        unsigned char addr;
        uint32_t low;
        bool found;
    } cases[] = {{0x62, 0x13, true}, {0x20, 0x13, true}, {0x62, 0x23, false}};
    unsigned char saved = mock_addr;

    for (size_t i = 0; i < ARRCNT(cases); i++) {
        sensor_ctx_t ctx = {0};
        mock_clear();
        mock_addr = cases[i].addr;
        mock_set(0x3f0, 2, 1, 0x86);
        mock_set(0x3f1, 2, 1, cases[i].low);
        bool ok = detect_galaxycore_sensor(&ctx, 0, cases[i].addr);
        CHECK(ok == cases[i].found);
        if (ok)
            CHECK(!strcmp(ctx.sensor_id, "GC8613") && ctx.reg_width == 2);
    }
    mock_addr = saved;
}

/* ---- a GC4653 on a Hi3516CV610 ---------------------------------------- */

/* On that SoC the register read is one transfer, the address and then a
 * repeated start, and a one-byte address sent that way to a GC4653 wedges it:
 * nothing on the bus answers again until the sensor is reset. The byte-address
 * ID has to reach it as a write ending in a stop and a separate read, which it
 * survives, and the two-byte ID then names it. A part with one-byte addresses,
 * the GC2063 of the same boards, is still named without a two-byte address
 * reaching it -- the SP2305 check below is the reason that matters. */
static bool ot_gc_wide;    /* the part takes two-byte addresses */
static bool ot_gc_wedged;
static int ot_gc_wide_reads;
static int ot_gc_split_reads;

static int ot_gc_read(int fd, unsigned char addr, uint32_t reg,
                      unsigned int reg_width, unsigned int data_width) {
    (void)fd;
    (void)data_width;
    if (addr != mock_addr || ot_gc_wedged)
        return -1;
    if (reg_width == 2)
        ot_gc_wide_reads++;
    if (ot_gc_wide) {
        if (reg_width == 1) {
            ot_gc_wedged = true;
            return -1;
        }
        return reg == 0x3f0 ? 0x46 : reg == 0x3f1 ? 0x53 : 0x00;
    }
    if (reg_width == 2)
        return 0x00; /* a write to registers 0x03 and 0x04, as far as it knows */
    return reg == 0xf0 ? 0x20 : reg == 0xf1 ? 0x63 : 0x00;
}

/* What the separate write and read return: a GC4653 was left with half an
 * address, and answers with whatever its pointer holds. */
static int ot_gc_split(int fd, unsigned char addr, uint32_t reg,
                       unsigned int reg_width, unsigned int data_width) {
    (void)fd;
    (void)reg_width;
    (void)data_width;
    if (addr != mock_addr || ot_gc_wedged)
        return -1;
    ot_gc_split_reads++;
    if (ot_gc_wide)
        return 0x00;
    return reg == 0xf0 ? 0x20 : reg == 0xf1 ? 0x63 : 0x00;
}

static void check_galaxycore_on_cv610(void) {
    static const struct {
        int generation;
        bool wide;
        const char *want;
        unsigned int want_width;
        bool split;
    } cases[] = {
        {HISI_OT, true, "GC4653", 2, true},
        {HISI_OT, false, "GC2063", 1, true},
        /* Elsewhere the read stays one transfer: the wedge is the part's
         * answer to this SoC's back-end, and nothing says other buses want
         * anything different. */
        {HISI_V4, false, "GC2063", 1, false},
    };
    sensor_ctx_t ctx;

    i2c_read_register = ot_gc_read;
    galaxycore_split_read = ot_gc_split;
    for (size_t i = 0; i < ARRCNT(cases); i++) {
        chip_generation = cases[i].generation;
        ot_gc_wide = cases[i].wide;
        ot_gc_wedged = false;
        ot_gc_wide_reads = ot_gc_split_reads = 0;
        memset(&ctx, 0, sizeof(ctx));

        bool found = detect_galaxycore_sensor(&ctx, 0, mock_addr);
        CHECK(found);
        CHECK(!strcmp(ctx.sensor_id, cases[i].want));
        CHECK(ctx.reg_width == cases[i].want_width);
        CHECK(!ot_gc_wedged);
        CHECK((ot_gc_split_reads > 0) == cases[i].split);
        if (!cases[i].wide)
            CHECK(ot_gc_wide_reads == 0);
        if (!found || strcmp(ctx.sensor_id, cases[i].want) || ot_gc_wedged)
            fprintf(stderr, "    (%s on %#x: got \"%s\", %s)\n",
                    cases[i].want, cases[i].generation, ctx.sensor_id,
                    ot_gc_wedged ? "bus wedged" : "bus fine");
    }
    chip_generation = 0;
    galaxycore_split_read = universal_i2c_read_register;
    i2c_read_register = mock_read;
}

/* The split read goes past the reader a bus sweep installs, and has to keep
 * its count anyway: a swept bus that keeps timing out is left alone, and the
 * GalaxyCore probe's four addresses must not each wait out the timeout again. */
static int ot_timeout_calls;

static int ot_timeout_split(int fd, unsigned char addr, uint32_t reg,
                            unsigned int reg_width, unsigned int data_width) {
    (void)fd;
    (void)addr;
    (void)reg;
    (void)reg_width;
    (void)data_width;
    ot_timeout_calls++;
    errno = ETIMEDOUT;
    return -1;
}

static void check_galaxycore_split_read_keeps_sweep_cutoff(void) {
    chip_generation = HISI_OT;
    galaxycore_split_read = ot_timeout_split;
    sweep_bus_read = mock_read;
    i2c_read_register = sweep_read_register;
    sweep_timeouts = 0;
    ot_timeout_calls = 0;

    for (int i = 0; i < 4; i++)
        CHECK(galaxycore_narrow_read(0, mock_addr, 0xf0) == -1);
    CHECK(ot_timeout_calls == SWEEP_BUS_TIMEOUTS);
    CHECK(sweep_timeouts == SWEEP_BUS_TIMEOUTS);

    chip_generation = 0;
    galaxycore_split_read = universal_i2c_read_register;
    i2c_read_register = mock_read;
    sweep_timeouts = 0;
}

/* The two IDs SmartSens gives to different parts depending on the SoC. */
static void check_vendor_dependent(void) {
    static const struct {
        uint32_t id;
        const char *vendor;
        const char *want;
    } cases[] = {
        {0xcb17, "Ingenic", "SC2332"},
        {0xcb17, "HiSilicon", "SC2232"},
        {0xcb1c, "SigmaStar", "SC200AI"},
        {0xcb1c, "HiSilicon", "SC337H"},
    };
    static const struct scenario smartsens = {
        "smartsens", detect_smartsens_sensor, sc_smartsens};

    for (size_t i = 0; i < ARRCNT(cases); i++) {
        mock_vendor = cases[i].vendor;
        const char *got = probe_once(&smartsens, cases[i].id);
        CHECK(got && !strcmp(got, cases[i].want));
        if (!got || strcmp(got, cases[i].want))
            fprintf(stderr, "    (%#06x on %s: wanted \"%s\", got \"%s\")\n",
                    cases[i].id, cases[i].vendor, cases[i].want,
                    got ? got : "(none)");
    }
    mock_vendor = "HiSilicon";
}

/* 0x3109 tells the two parts that share chip ID 0x2232 apart. */
static int sc2232_revision;
static int sc2232_read(int fd, unsigned char i2c_addr, unsigned int reg,
                       unsigned int reg_width, unsigned int data_width) {
    switch (reg) {
    case 0x3107:
        return 0x22;
    case 0x3108:
        return 0x32;
    case 0x3109:
        return sc2232_revision;
    default:
        return 0;
    }
}

static void check_sc2232(void) {
    static const struct {
        int revision;
        const char *want;
    } cases[] = {{0x01, "SC2232"}, {0x00, "SC2232"}, {0x20, "SC2235E"}};
    read_register_t saved = i2c_read_register;

    i2c_read_register = sc2232_read;
    for (size_t i = 0; i < ARRCNT(cases); i++) {
        sensor_ctx_t ctx = {0};
        sc2232_revision = cases[i].revision;
        CHECK(detect_smartsens_sensor(&ctx, 0, 0x60));
        CHECK(!strcmp(ctx.sensor_id, cases[i].want));
    }
    i2c_read_register = saved;
}

/* ---- the console a probe borrows --------------------------------------- */

/* A HAL whose driver logs every failed transfer quietens the kernel console
 * for a probe. It used to do that when the HAL was set up, which every
 * getchipname() caller does, and give it back only from hal_cleanup(), which
 * most never reach: majestic on a gk7205v510 ran with the console at 0 from
 * its first second, so a kernel panic printed nothing at all. The probe owns
 * the quiet now, from its first descriptor to its last return. Driven through
 * the real sweep, with the fallback HAL's cleanup -- which restores nothing --
 * so what puts the console back is getsensorid() itself. */
static int quiet_seen;

static void printk_put(const char *s) {
    FILE *f = fopen(PRINTK_FILE, "w");
    CHECK(f != NULL);
    if (f) {
        fputs(s, f);
        fclose(f);
    }
}

static void printk_get(char *buf, size_t n) {
    *buf = '\0';
    FILE *f = fopen(PRINTK_FILE, "r");
    if (f) {
        if (!fgets(buf, n, f))
            *buf = '\0';
        fclose(f);
    }
}

static int quiet_open(int adapter_nr) {
    (void)adapter_nr;
    return universal_open_sensor_fd("/dev/null");
}

static int quiet_read(int fd, unsigned char addr, uint32_t reg,
                      unsigned int reg_width, unsigned int data_width) {
    (void)fd;
    (void)addr;
    (void)reg;
    (void)reg_width;
    (void)data_width;

    char now[16];
    printk_get(now, sizeof(now));
    if (!strcmp(now, "0 0 0 0\n"))
        quiet_seen++;
    return -1;
}

static void check_probe_restores_console(void) {
    /* mock_addr: the one address the mock bus answers on. */
    static unsigned char addrs[] = {0x60, 0};
    static sensor_addr_t table[] = {{SENSOR_SONY, addrs}, {0, NULL}};
    sensor_ctx_t ctx;

    setup_hal_fallback();
    open_i2c_sensor_fd = quiet_open;
    i2c_read_register = quiet_read;
    i2c_change_addr = mock_change_addr;
    possible_i2c_addrs = table;

    printk_put("7 4 1 7\n");
    /* Twice: the first restore used to leave the saved level behind, and the
     * second probe in a long-lived process then ran with the console on. */
    for (int round = 0; round < 2; round++) {
        memset(&ctx, 0, sizeof(ctx));
        quiet_seen = 0;
        CHECK(!getsensorid(&ctx));
        CHECK(quiet_seen > 0);

        char after[16];
        printk_get(after, sizeof(after));
        CHECK(!strcmp(after, "7 4 1 7\n"));
    }

    /* Setting a HAL up is not a probe. */
    printk_put("7 4 1 7\n");
    setup_hal_fallback();
    char after[16];
    printk_get(after, sizeof(after));
    CHECK(!strcmp(after, "7 4 1 7\n"));

    possible_i2c_addrs = NULL;
    i2c_read_register = mock_read;
}

/* ---- a streaming SP2305 shares its address with a GalaxyCore probe ------ */

/* On HiSilicon the GalaxyCore probe runs at 0x78 and the SuperPix one at 0x79:
 * one 7-bit address, so both reach an SP2305 / OV2735. That part has one-byte
 * register addresses, and a two-byte address is a write as far as it is
 * concerned -- the GalaxyCore read of 0x3f0 stored 0xf0 in its register 0x03,
 * which is the exposure, and a camera streaming at the time went white until
 * its streamer restarted. So: named without a single two-byte address reaching
 * it, and left on the register page it was found on. */
static int sp_page;
static int sp_wide;
static int sp_wide_writes;
static int sp_bad_page_writes;

static int sp_read(int fd, unsigned char addr, uint32_t reg,
                   unsigned int reg_width, unsigned int data_width) {
    (void)fd;
    (void)data_width;
    if (addr != mock_addr)
        return -1;
    if (reg_width != 1) {
        sp_wide++;
        return -1;
    }
    if (reg == 0xFD)
        return sp_page;
    if (sp_page == 0 && reg == 0x02)
        return 0x27;
    if (sp_page == 0 && reg == 0x03)
        return 0x35;
    return 0x40; /* what this part answers at 0xf0/0xf1 on page 1 */
}

static int sp_write(int fd, unsigned char addr, uint32_t reg,
                    unsigned int reg_width, uint32_t data,
                    unsigned int data_width) {
    (void)fd;
    if (addr != mock_addr)
        return -1;
    if (reg_width != 1)
        sp_wide_writes++;
    if (reg == 0xFD) {
        if (data_width != 1)
            sp_bad_page_writes++;
        sp_page = (int)data;
    }
    return 0;
}

static void check_superpix_spared_by_galaxycore(void) {
    static unsigned char addrs[] = {0x60, 0};
    static sensor_addr_t table[] = {{SENSOR_GALAXYCORE, addrs},
                                    {SENSOR_SUPERPIX, addrs},
                                    {0, NULL}};
    sensor_ctx_t ctx;

    setup_hal_fallback();
    open_i2c_sensor_fd = quiet_open;
    i2c_read_register = sp_read;
    i2c_write_register = sp_write;
    i2c_change_addr = mock_change_addr;
    possible_i2c_addrs = table;

    memset(&ctx, 0, sizeof(ctx));
    sp_page = 1; /* where the streamer keeps it */
    sp_wide = sp_wide_writes = sp_bad_page_writes = 0;
    CHECK(getsensorid(&ctx));
    CHECK(!strcmp(ctx.sensor_id, "OV2735"));
    CHECK(sp_wide == 0);
    CHECK(sp_wide_writes == 0);
    CHECK(sp_bad_page_writes == 0);
    CHECK(sp_page == 1);
    if (strcmp(ctx.sensor_id, "OV2735") || sp_wide || sp_page != 1)
        fprintf(stderr,
                "    (SP2305 at a GalaxyCore address: got \"%s\", %d two-byte "
                "reads, left on page %d)\n",
                ctx.sensor_id, sp_wide, sp_page);

    possible_i2c_addrs = NULL;
    i2c_read_register = mock_read;
    i2c_write_register = mock_write;
}

/* ---- the bus sweep ----------------------------------------------------- */

/* Buses 0..4 exist and 5 opens bus 0 again, as Novatek's opener has it. A
 * descriptor says which bus it is on, through the same seam the probe uses. */
static int sweep_fd_bus[1024];
static int sweep_reads[5];
static int sweep_err[5];   /* errno of every read there, 0: an IMX415 answers */
static int sweep_flaky;    /* bus 2: a NACK between two timeouts, repeating */
static int sweep_anonymous;
static long long sweep_now;
static int sweep_took[5];  /* ms every read there takes */

static long long sweep_clock_mock(void) {
    return sweep_now;
}

static int sweep_open(int nr) {
    int fd = universal_open_sensor_fd("/dev/null");
    sweep_fd_bus[fd] = nr > 4 ? 0 : nr;
    return fd;
}

static dev_t sweep_adapter(int fd) {
    return sweep_anonymous ? 0 : makedev(I2C_DEV_MAJOR, sweep_fd_bus[fd]);
}

static int sweep_bus_read_mock(int fd, unsigned char addr, uint32_t reg,
                               unsigned int reg_width,
                               unsigned int data_width) {
    (void)addr;
    (void)reg_width;
    (void)data_width;
    int bus = sweep_fd_bus[fd];
    int n = sweep_reads[bus]++;

    sweep_now += sweep_took[bus];
    errno = sweep_err[bus];
    if (bus == 2 && sweep_flaky)
        errno = n % 2 ? EREMOTEIO : ETIMEDOUT;
    if (errno)
        return -1;
    return reg == 0x3b00 ? 0x28 : reg == 0x300b ? 0xa0 : 0;
}

static bool sweep_run(sensor_ctx_t *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    memset(sweep_reads, 0, sizeof(sweep_reads));
    return getsensorid(ctx);
}

static void check_bus_sweep(void) {
    static unsigned char addrs[] = {0x60, 0};
    /* Several families, so a probe in full is far more than two reads. */
    static sensor_addr_t table[] = {
        {SENSOR_SONY, addrs},       {SENSOR_SMARTSENS, addrs},
        {SENSOR_ONSEMI, addrs},     {SENSOR_OMNIVISION, addrs},
        {SENSOR_GALAXYCORE, addrs}, {SENSOR_TECHPOINT, addrs},
        {0, NULL}};
    sensor_ctx_t ctx;

    setup_hal_fallback();
    open_i2c_sensor_fd = sweep_open;
    i2c_read_register = sweep_bus_read_mock;
    i2c_change_addr = mock_change_addr;
    i2c_fd_adapter = sweep_adapter;
    sweep_clock_ms = sweep_clock_mock;
    possible_i2c_addrs = table;

    /* Nothing anywhere, every bus says so at once: all probed alike, and bus 0
     * once although number 5 opens it too. */
    for (int i = 0; i < 5; i++)
        sweep_err[i] = EREMOTEIO;
    CHECK(!sweep_run(&ctx));
    const int full = sweep_reads[0];
    CHECK(full > SWEEP_BUS_TIMEOUTS);
    for (int i = 1; i < 5; i++)
        CHECK(sweep_reads[i] == full);
    CHECK(i2c_adapter_nr == 0);

    /* Descriptors whose adapter is not known are never taken for one bus. */
    sweep_anonymous = 1;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[0] == 2 * full);
    sweep_anonymous = 0;

    /* The dead buses are left after two timeouts, the others are not. */
    sweep_err[2] = sweep_err[3] = ETIMEDOUT;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[2] == SWEEP_BUS_TIMEOUTS);
    CHECK(sweep_reads[3] == SWEEP_BUS_TIMEOUTS);
    CHECK(sweep_reads[0] == full && sweep_reads[1] == full);
    CHECK(sweep_reads[4] == full);

    /* Timeouts that do not follow one another do not add up. */
    sweep_err[2] = EREMOTEIO;
    sweep_flaky = 1;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[2] == full);
    sweep_flaky = 0;

    /* SigmaStar: EPERM for a NACK and for a timeout, 10 s apart. */
    sweep_err[1] = sweep_err[2] = EPERM;
    sweep_took[1] = 1;
    sweep_took[2] = 10240;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[1] == full);
    CHECK(sweep_reads[2] == 1);
    CHECK(sweep_reads[3] == SWEEP_BUS_TIMEOUTS && sweep_reads[4] == full);

    /* A slow NACK, 20 ms of bus recovery before it, is still a NACK. */
    sweep_took[2] = 21;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[2] == full);

    /* A slow bus that answers is not left. */
    sweep_took[2] = 600;
    sweep_err[2] = 0;
    CHECK(sweep_run(&ctx));
    CHECK(!strcmp(ctx.sensor_id, "IMX415") && i2c_adapter_nr == 2);
    i2c_adapter_nr = 0;
    memset(sweep_took, 0, sizeof(sweep_took));
    sweep_err[1] = sweep_err[2] = EREMOTEIO;

    /* The bus the HAL nominated is probed in full whatever it does. */
    sweep_err[0] = ETIMEDOUT;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[0] == full);

    /* Bus zero is just the default if no sensor port uses it. */
    static const int other_ports[] = {4, 3, -1};
    static const int includes_zero[] = {4, 0, -1};
    hal_sensor_buses = other_ports;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[0] == SWEEP_BUS_TIMEOUTS);
    hal_sensor_buses = includes_zero;
    CHECK(!sweep_run(&ctx));
    CHECK(sweep_reads[0] == full);
    hal_sensor_buses = NULL;

    /* The HAL's reader is back in place once the sweep is over. */
    CHECK(i2c_read_register == sweep_bus_read_mock);
    CHECK(sensor_read_register == sweep_bus_read_mock);

    /* A sensor behind a dead bus is still found. */
    sweep_err[2] = ETIMEDOUT;
    sweep_err[4] = 0;
    CHECK(sweep_run(&ctx));
    CHECK(!strcmp(ctx.sensor_id, "IMX415"));
    CHECK(sweep_reads[2] == SWEEP_BUS_TIMEOUTS);
    CHECK(i2c_adapter_nr == 4);
    CHECK(i2c_read_register == sweep_bus_read_mock);

    /* Another thread is mid-sweep, with the reader borrowed: it is not taken
     * for the HAL's own, which would recurse until the stack ran out. */
    i2c_read_register = sweep_read_register;
    i2c_adapter_nr = 1;
    sweep_err[1] = EREMOTEIO;
    memset(&ctx, 0, sizeof(ctx));
    CHECK(!get_sensor_id_on_swept_bus(&ctx));
    CHECK(i2c_read_register == sweep_bus_read_mock);

    i2c_adapter_nr = 0;
    i2c_fd_adapter = i2c_adapter_of_fd;
    sweep_clock_ms = monotonic_ms;
    possible_i2c_addrs = NULL;
    i2c_read_register = mock_read;
}

/* ---- one connector at a time ------------------------------------------- */

/* A board with two connectors and the sensor fitted to the second one only:
 * asking the first must not answer with the second's sensor, as getsensorid()
 * would after its sweep, and a port the board does not have is refused. The
 * bus each probe opened is recorded, because the openers take no argument and
 * read the process-global adapter number. */
static int ports_sensor_bus;
static int ports_opened[8];
static int ports_nopened;

static int ports_open(int adapter_nr) {
    if (ports_nopened < (int)ARRCNT(ports_opened))
        ports_opened[ports_nopened++] = adapter_nr;
    if (adapter_nr != 3 && adapter_nr != 4 && adapter_nr != 5)
        return -1;
    return universal_open_sensor_fd("/dev/null");
}

/* A cleanup with no arm before it spends a restore somebody else is owed --
 * the HAL's own setup ungates the sensor clock -- so it is counted. */
static int ports_cleanups;
static void ports_cleanup(void) { ports_cleanups++; }

static int ports_read(int fd, unsigned char addr, uint32_t reg,
                      unsigned int reg_width, unsigned int data_width) {
    if (i2c_adapter_nr != ports_sensor_bus)
        return -1;
    return mock_read(fd, addr, reg, reg_width, data_width);
}

static bool port_clock;
static bool port_clock_on(void) { return port_clock; }

static void check_sensor_ports(void) {
    static unsigned char addrs[] = {0x60, 0};
    static sensor_addr_t table[] = {{SENSOR_OMNIVISION, addrs}, {0, NULL}};
    /* Bus 6 has no adapter: the third connector's open fails. */
    static const int buses[] = {4, 5, 6, -1};
    ipchw_sensor_t s;

    setup_hal_fallback();
    CHECK(ipchw_sensor_ports() == 0);
    CHECK(ipchw_sensor_probe(0, &s) == -1);

    hal_sensor_buses = buses;
    hal_cleanup = ports_cleanup;
    open_i2c_sensor_fd = ports_open;
    i2c_read_register = ports_read;
    i2c_change_addr = mock_change_addr;
    possible_i2c_addrs = table;
    mock_clear();
    mock_set(0x300A, 2, 1, 0x53);
    mock_set(0x300B, 2, 1, 0x08);
    i2c_adapter_nr = 0;

    CHECK(ipchw_sensor_ports() == 3);

    ports_sensor_bus = 5;
    ports_nopened = 0;
    CHECK(ipchw_sensor_probe(0, &s) == 0);
    CHECK(s.bus == 4 && !s.model[0] && !s.twin[0]);
    for (int i = 0; i < ports_nopened; i++)
        CHECK(ports_opened[i] == 4);

    CHECK(ipchw_sensor_probe(1, &s) == 1);
    CHECK(s.bus == 5);
    CHECK(!strcmp(s.model, "os08a10"));
    CHECK(!strcmp(s.twin, "os08a20"));
    if (strcmp(s.model, "os08a10") || strcmp(s.twin, "os08a20"))
        fprintf(stderr, "    (port 1: got \"%s\" / \"%s\")\n", s.model, s.twin);

    /* Connector 2's bus does not open: nothing armed, so nothing undone. */
    ports_cleanups = 0;
    CHECK(ipchw_sensor_probe(2, &s) == 0);
    CHECK(s.bus == 6 && !s.model[0]);
    CHECK(ports_cleanups == 0);
    /* An armed probe is undone, found or not. */
    CHECK(ipchw_sensor_probe(0, &s) == 0);
    CHECK(ports_cleanups > 0);

    CHECK(ipchw_sensor_probe(3, &s) == -1);
    CHECK(ipchw_sensor_probe(-1, &s) == -1);
    CHECK(ipchw_sensor_probe(0, NULL) == -1);
    /* The global is put back for `ipctool i2cget` and friends. */
    CHECK(i2c_adapter_nr == 0);

    /* Two ports on one bus, told apart by address, as on the Xiongmai V200's
     * two-lens boards: port 1 is held to 0x64 and port 0 leaves it alone, so
     * a lone sensor is named on its own port only. */
    static const sensor_port_addr_t port_addrs[] = {{.skip = 0x64},
                                                    {.only = 0x64}};
    static const int same_bus[] = {5, 5, -1};
    static unsigned char ssens_addrs[] = {0x60, 0x64, 0};
    static sensor_addr_t ssens[] = {{SENSOR_SMARTSENS, ssens_addrs},
                                    {0, NULL}};
    hal_sensor_buses = same_bus;
    hal_sensor_port_addrs = port_addrs;
    possible_i2c_addrs = ssens;
    ports_sensor_bus = 5;
    mock_clear();
    mock_set(0x3107, 2, 1, 0xcb);
    mock_set(0x3108, 2, 1, 0x3a);

    mock_addr = 0x64;
    CHECK(ipchw_sensor_probe(0, &s) == 0);
    CHECK(ipchw_sensor_probe(1, &s) == 1);
    CHECK(s.bus == 5 && !strcmp(s.model, "sc2336"));
    CHECK(ipchw_sensor_probe(2, &s) == -1);

    mock_addr = 0x60;
    CHECK(ipchw_sensor_probe(0, &s) == 1);
    CHECK(s.bus == 5 && !strcmp(s.model, "sc2336"));
    CHECK(ipchw_sensor_probe(1, &s) == 0);
    /* and an ordinary probe afterwards is held to no port */
    CHECK(!port_addr.only && !port_addr.skip);

    /* A port with its own addresses, not probed without its clock. */
    static sensor_addr_t plain[] = {{SENSOR_SMARTSENS, addrs}, {0, NULL}};
    static const sensor_port_addr_t own_addrs[] = {
        {.skip = 0x64},
        {.only = 0x64, .addrs = ssens, .clock_on = port_clock_on}};
    hal_sensor_port_addrs = own_addrs;
    possible_i2c_addrs = plain;
    mock_addr = 0x64;
    port_clock = false;
    CHECK(ipchw_sensor_probe(1, &s) == 0);
    port_clock = true;
    CHECK(ipchw_sensor_probe(1, &s) == 1);
    CHECK(!strcmp(s.model, "sc2336"));
    CHECK(ipchw_sensor_probe(0, &s) == 0);
    CHECK(!port_addr.addrs && !port_addr.clock_on);
    mock_addr = 0x60;
    hal_sensor_port_addrs = NULL;

    /* DV500 port 2 is I2C3. */
    static const int dv500_buses[] = {4, 5, 3, 6, -1};
    static unsigned char sony_addrs[] = {0x34, 0};
    static sensor_addr_t sony[] = {{SENSOR_SONY, sony_addrs}, {0, NULL}};
    hal_sensor_buses = dv500_buses;
    possible_i2c_addrs = sony;
    ports_sensor_bus = 3;
    mock_addr = 0x34;
    mock_clear();
    mock_set(0x5a1d, 2, 1, 0x59);
    mock_set(0x5a1e, 2, 1, 0x02);
    CHECK(ipchw_sensor_probe(0, &s) == 0);
    CHECK(ipchw_sensor_probe(1, &s) == 0);
    CHECK(ipchw_sensor_probe(2, &s) == 1);
    CHECK(s.bus == 3 && !strcmp(s.model, "imx585") && !s.twin[0]);
    CHECK(i2c_adapter_nr == 0);
    /* ipcinfo --short-sensor */
    const char *short_name = getsensorshort();
    CHECK(short_name && !strcmp(short_name, "imx585"));
    CHECK(i2c_adapter_nr == 3);
    i2c_adapter_nr = 0;
    mock_addr = 0x60;

    hal_sensor_buses = NULL;
    hal_cleanup = NULL;
    possible_i2c_addrs = NULL;
    i2c_read_register = mock_read;
    mock_clear();
}

int main(int argc, char **argv) {
    i2c_read_register = mock_read;
    i2c_write_register = mock_write;
    i2c_change_addr = mock_change_addr;
    sensor_read_register = mock_read;
    sensor_write_register = mock_write;

    if (argc > 1 && !strcmp(argv[1], "--dump")) {
        for (size_t i = 0; i < ARRCNT(scenarios); i++)
            sweep(&scenarios[i], stdout);
        return 0;
    }

    const char *path = argc > 1 ? argv[1] : "src/sensors_golden.txt";
    FILE *golden = fopen(path, "r");
    if (!golden) {
        fprintf(stderr, "cannot read the fingerprint at %s\n", path);
        return 2;
    }
    compare(golden);
    fclose(golden);

    check_sony();
    check_techpoint();
    check_vendor_dependent();
    check_sc2232();
    check_smartsens_variants();
    check_galaxycore_reg_width();
    check_gc8613();
    check_galaxycore_on_cv610();
    check_galaxycore_split_read_keeps_sweep_cutoff();
    check_probe_restores_console();
    check_superpix_spared_by_galaxycore();
    check_sensor_ports();
    check_bus_sweep();

    if (failures)
        fprintf(stderr, "sensors_test: %d failure(s)\n", failures);
    else
        printf("sensors_test: sensor identification unchanged\n");
    return failures ? 1 : 0;
}
