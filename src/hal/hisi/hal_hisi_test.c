/* The sensor-clock entitlement in hal_hisi.c, driven against a fake register
 * file.
 *
 * What this is here to stop coming back: a probe that finds the sensor clock
 * already running must leave it running, however many arm/restore pairs
 * getsensorid()'s bus sweep performs, and whatever an earlier probe in the
 * same process found. It did not. On a streaming hi3516ev300 + IMX335 the
 * cleanup at the end of a routine six-hourly probe wrote back a word saved
 * before the pipeline existed, gating the clock off and leaving the kernel
 * sensor driver unable to reach the sensor at all -- 908 consecutive
 * `i2c_master_send error, ret=-5` and a frozen picture (OpenIPC/firmware#2439).
 *
 * The invariant is asserted inside the fake's WRITE path rather than by
 * inspecting the register afterwards, so an illegal write is caught where it
 * happens and names itself.
 *
 * CHECK rather than assert(), because the release flags carry -DNDEBUG and
 * would compile an assert-based test into one that passes unconditionally.
 *
 * hal_hisi.c is included rather than linked: the state under test is three
 * file-statics that libipchw deliberately does not expose, and putting a seam
 * on mem_reg() to reach them would cost an indirect call in every ipcinfo on
 * every camera. src/sensors_test.c reaches its statics the same way. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal/hisi/hal_hisi.c"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/* ---- the fake register file -------------------------------------------- */

#define SLOTS 8

static struct {
    uint32_t addr;
    uint32_t val;
    bool used;
} REGS[SLOTS];

static int reads, writes;
static bool read_fails, write_fails;
static const char *illegal; /* set by the write checker */

/* What a legal undo looks like at the moment it is attempted: the register
 * still holds the word our own ungate left there, and we are putting back the
 * word that ungate found. Armed by the fake when it sees an ungating write,
 * spent by the undo. */
static struct {
    uint32_t addr, wrote, found;
    bool armed;
} UNDO[SLOTS]; /* per register: OT entitles two of them independently */

static int slot(uint32_t addr) {
    for (int i = 0; i < SLOTS; i++)
        if (REGS[i].used && REGS[i].addr == addr)
            return i;
    return -1;
}

static void seed(uint32_t addr, uint32_t val) {
    for (int i = 0; i < SLOTS; i++)
        if (!REGS[i].used) {
            REGS[i] = (typeof(REGS[0])){addr, val, true};
            return;
        }
}

/* "The consumer did this" -- the vendor SDK bringing a pipeline up, hours
 * after a probe. Bypasses the checker, because it is not us. */
static void poke(uint32_t addr, uint32_t val) {
    const int i = slot(addr);
    if (i >= 0)
        REGS[i].val = val;
}

static uint32_t peek(uint32_t addr) {
    const int i = slot(addr);
    return i >= 0 ? REGS[i].val : 0xdeadbeefu;
}

static void reset_counters(void) {
    reads = writes = 0;
    illegal = NULL;
}

/* The one rule, enforced where it is broken: never gate a running clock,
 * unless this is the undo of an ungate we ourselves performed and the
 * register still stands exactly as we left it. */
static void check_write(uint32_t addr, uint32_t val) {
    const uint32_t cur = peek(addr);
    const uint32_t cken = addr == EV300_PERI_CRG60_ADDR
        ? EV300_PERI_CRG60_SENSOR0_CKEN
        : CV610_PERI_CRG_SENSOR0_CKEN;

    if (!(cur & cken))
        return; /* clock already off; nothing to take away */
    if (val & cken)
        return; /* still on afterwards; not a gating write */

    for (int u = 0; u < SLOTS; u++)
        if (UNDO[u].armed && UNDO[u].addr == addr && cur == UNDO[u].wrote
            && val == UNDO[u].found) {
            UNDO[u].armed = false; /* the legal undo, spent */
            return;
        }
    illegal = "gated a running sensor clock that was not ours to gate";
}

static uint32_t rtc_code; /* what the RTC's sensor answers */

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    if (op == OP_READ) {
        reads++;
        if (read_fails)
            return false;
        const int i = slot(addr);
        if (i < 0)
            return false;
        *data = REGS[i].val;
        return true;
    }

    writes++;
    if (write_fails)
        return false;
    const int i = slot(addr);
    if (i < 0)
        return false;

    check_write(addr, *data);

    const uint32_t cken = addr == EV300_PERI_CRG60_ADDR
        ? EV300_PERI_CRG60_SENSOR0_CKEN
        : CV610_PERI_CRG_SENSOR0_CKEN;
    if (!(REGS[i].val & cken) && (*data & cken))
        UNDO[i] = (typeof(UNDO[0])){addr, *data, REGS[i].val, true};

    REGS[i].val = *data;
    if (addr == HISI_RTC_SPI_RW && *data == HISI_RTC_READ_TEMP)
        REGS[i].val |= rtc_code << 8;
    return true;
}

/* The rest of hal_hisi.c's externals. None of them belongs in a unit test,
 * and disable_printk() is not optional: the real one silences the host's
 * kernel log if this ever runs as root. */
bool hisi_get_die_id(char *buf, size_t len) {
    (void)buf, (void)len;
    return false;
}
bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)filename;
    (void)re;
    (void)buf;
    (void)n;
    return false;
}
void disable_printk(void) {}
void restore_printk(void) {}

/* chipid.c's, normally. Naming it here is what keeps chipid.c and every other
 * vendor HAL out of the link. */
int chip_generation;
char chip_name[128];

/* ---- helpers ----------------------------------------------------------- */

static void fresh(uint32_t addr, uint32_t val, int gen) {
    memset(REGS, 0, sizeof REGS);
    memset(&UNDO, 0, sizeof UNDO);
    memset(&v4_crg, 0, sizeof v4_crg);
    memset(ot_crg, 0, sizeof ot_crg);
    memset(dv500_i2c5, 0, sizeof dv500_i2c5);
    hal_sensor_buses = NULL;
    strcpy(chip_name, gen == HISI_OT ? "3516CV610" : "");
    chip_generation = gen;
    seed(addr, val);
    if (addr == CV610_PERI_CRG8464_ADDR)
        seed(CV610_PERI_CRG8472_ADDR, val);
    reset_counters();
}

/* getsensorid()'s shape, arm for arm: bus 0 probed (sensors.c:1291 + the
 * cleanup at :1177), SPI armed with no cleanup of its own (:1299), then the
 * fall-through sweep over the remaining adapters (:1322). This mirrors the
 * real caller, which is the test's one piece of hand-copied knowledge. */
static void sweep(void) {
    hal_enable_sensor_clock();
    hal_cleanup();
    hal_enable_sensor_clock();
    for (int bus = 1; bus < 6; bus++) {
        hal_enable_sensor_clock();
        hal_cleanup();
    }
}

#define V4 EV300_PERI_CRG60_ADDR
#define OT CV610_PERI_CRG8464_ADDR

static void test_part(void) {
    static const struct {
        const char *name;
        uint32_t addr, val;
        const char *part;
    } T[] = {
        {"3516CV610", 0x101E010C, 0x240100, NULL},
        {"3516CV610", 0x101E010C, 0x240101, "-10b"},
        {"3516CV610", 0x101E010C, 0x240102, NULL},
        {"3516CV610", 0x101E010C, 0x240104, "-20s"},
        {"3516CV610", 0x101E010C, 0x240105, "-20g"},
        {"3516CV610", 0x101E010C, 0x240107, "-00s"},
        {"3516CV610", 0x101E010C, 0x240108, "-00g"},
        {"3516CV610", 0x101E010C, 0x240109, NULL},
        {"3516CV610", 4, 0x240107, NULL},
        {"3518EV200", 0x20111050, 0x15, ""},
        {"3518EV200", 0x20111050, 0x16, "-ddr3"},
        {"3518EV200", 0x20111050, 0, NULL},
        {"3518EV200", 4, 0x15, NULL},
        {"3516EV300", 4, 0, ""},
    };
    for (size_t i = 0; i < ARRCNT(T); i++) {
        memset(REGS, 0, sizeof(REGS));
        strcpy(chip_name, T[i].name);
        seed(T[i].addr, T[i].val);
        const char *got = hisi_part();
        CHECK(got && T[i].part ? !strcmp(got, T[i].part) : got == T[i].part);
    }
    memset(REGS, 0, sizeof(REGS));
}

int main(void) {
    test_part();

    /* The chip ID an 00S reads (OpenIPC/defib#148) is a CV610 like the
     * family's own. */
    chip_generation = 0;
    CHECK(strcmp(get_hisi_chip_id(0x3516C616, 0), "3516CV610") == 0);
    CHECK(chip_generation == HISI_OT);
    chip_generation = 0;
    CHECK(strcmp(get_hisi_chip_id(0x3516C610, 0), "3516CV610") == 0);
    CHECK(chip_generation == HISI_OT);

    /* setup_hal_hisi() is what installs the two hooks, so driving the tests
     * through them proves that wiring as well. */

    /* A gated clock is ungated, exactly: clock on, reset clear, and the clock
     * select the board was using left alone. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* And put back when the probe that ungated it finishes. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();
    hal_cleanup();
    CHECK(peek(V4) == 0x10);
    CHECK(illegal == NULL);
    /* One arm entitles one undo; a second cleanup writes nothing. */
    int before = writes;
    hal_cleanup();
    CHECK(writes == before);

    /* A second arm drops what the first held, and the clock is LEFT RUNNING.
     * Pinned as the deliberate trade it is, not left to drift: keeping the
     * entitlement across arms so the restore still fires is what reopened the
     * field bug, because our own ungate and the consumer's are the same word.
     * A clock left on costs microamps; one taken away costs the picture. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();          /* arm 1: 0x10 -> 0x11, entitled */
    hal_enable_sensor_clock(); /* arm 2: already fit, disowns */
    hal_cleanup();
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* Same on both OT registers. */
    fresh(OT, 0x00, HISI_OT);
    setup_hal_hisi();
    hal_enable_sensor_clock();
    hal_cleanup();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) & CV610_PERI_CRG_SENSOR0_CKEN);
    CHECK(peek(CV610_PERI_CRG8472_ADDR) & CV610_PERI_CRG_SENSOR0_CKEN);

    /* Qodo #1: a read we could not make must not leave an entitlement from an
     * earlier arm lying about for the cleanup to spend. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();          /* entitled, wrote 0x11 */
    read_fails = true;
    hal_enable_sensor_clock(); /* learns nothing */
    read_fails = false;
    poke(V4, 0x11);            /* the consumer, writing the same word */
    reset_counters();
    hal_cleanup();
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* A clock that was already running is not ours, however hard the sweep
     * arms and cleans up around it. */
    fresh(V4, 0x11, HISI_V4);
    setup_hal_hisi();
    reset_counters();
    sweep();
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* THE REGRESSION. A probe at boot finds the clock gated and ungates it;
     * the consumer then brings a pipeline up hours later; the next probe must
     * not hand the register back to the state the first one found. Before the
     * entitlement rules this wrote 0x11 -> 0x10 and took the camera off the
     * air. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();
    sweep();
    poke(V4, 0x11); /* the SDK starts streaming */
    reset_counters();
    sweep();
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* THE FIELD CASE, and the one that matters most: an arm happens while the
     * clock is gated and no probe follows it, the consumer then starts its
     * pipeline and writes the very same word we did, and a probe arrives half
     * an hour later. The entitlement from that first arm must not still be
     * live, or the cleanup hands the consumer's running clock back to the
     * gated state. Reported from the field after an earlier fix to the
     * mid-sweep case made the entitlement outlive the probe it belonged to. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();          /* boot-time arm: 0x10 -> 0x11, entitled */
    poke(V4, 0x11);            /* the SDK brings the pipeline up: same word */
    reset_counters();
    sweep();                   /* the telemetry probe, 30 minutes later */
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x11);
    CHECK(illegal == NULL);

    /* A register somebody else reprogrammed between our ungate and our undo
     * is theirs now. */
    fresh(V4, 0x10, HISI_V4);
    setup_hal_hisi();
    poke(V4, 0x1d); /* a different clock select, clock still on */
    reset_counters();
    hal_cleanup();
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x1d);

    /* A read we could not make teaches nothing and entitles nothing. */
    fresh(V4, 0x10, HISI_V4);
    read_fails = true;
    setup_hal_hisi();
    read_fails = false;
    reset_counters();
    hal_cleanup();
    CHECK(writes == 0);
    CHECK(peek(V4) == 0x10);

    /* Nor does a write that failed. */
    fresh(V4, 0x10, HISI_V4);
    write_fails = true;
    setup_hal_hisi();
    write_fails = false;
    reset_counters();
    hal_cleanup();
    CHECK(writes == 0);

    /* OT carries two registers and entitles them separately. */
    fresh(OT, 0x00, HISI_OT);
    setup_hal_hisi();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) & CV610_PERI_CRG_SENSOR0_CKEN);
    CHECK(peek(CV610_PERI_CRG8472_ADDR) & CV610_PERI_CRG_SENSOR0_CKEN);
    hal_cleanup();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) == 0x00);
    CHECK(peek(CV610_PERI_CRG8472_ADDR) == 0x00);
    CHECK(illegal == NULL);

    /* Same regression, OT side. */
    fresh(OT, 0x00, HISI_OT);
    setup_hal_hisi();
    sweep();
    poke(CV610_PERI_CRG8464_ADDR, CV610_PERI_CRG_SENSOR0_CKEN);
    poke(CV610_PERI_CRG8472_ADDR, CV610_PERI_CRG_SENSOR0_CKEN);
    reset_counters();
    sweep();
    CHECK(writes == 0);
    CHECK(illegal == NULL);

    /* An OT register with the clock on but reset asserted is still unfit for
     * a probe, so it is taken over -- and given back. */
    fresh(OT, CV610_PERI_CRG_SENSOR0_CKEN | CV610_PERI_CRG_SENSOR0_SRST,
        HISI_OT);
    setup_hal_hisi();
    CHECK(!(peek(CV610_PERI_CRG8464_ADDR) & CV610_PERI_CRG_SENSOR0_SRST));
    hal_cleanup();
    CHECK(peek(CV610_PERI_CRG8464_ADDR)
        == (CV610_PERI_CRG_SENSOR0_CKEN | CV610_PERI_CRG_SENSOR0_SRST));

    /* ---- OT: the clock select a gated clock is given --------------------
     * PERI_CRG8464/8472 reset to 0x3: cksel 0 = 74.25 MHz, above what an
     * OS08A/OS04A takes. A clock we ungate from that state gets 24 MHz; the
     * cleanup puts the reset value back. */
    fresh(OT, 0x3, HISI_OT);
    setup_hal_hisi();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) == 0x4012);
    CHECK(peek(CV610_PERI_CRG8472_ADDR) == 0x4012);
    hal_cleanup();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) == 0x3);
    CHECK(peek(CV610_PERI_CRG8472_ADDR) == 0x3);
    CHECK(illegal == NULL);

    /* A gated clock whose select somebody already chose keeps it. */
    fresh(OT, 0xA003, HISI_OT);
    setup_hal_hisi();
    CHECK(peek(CV610_PERI_CRG8464_ADDR) == 0xA012);

    /* A running clock, even at 74.25 MHz, is somebody's: untouched. */
    fresh(OT, 0x0012, HISI_OT);
    setup_hal_hisi();
    reset_counters();
    sweep();
    CHECK(writes == 0);
    CHECK(peek(CV610_PERI_CRG8464_ADDR) == 0x0012);

    /* ---- DV500: the I2C5 pads of the SENSOR1 bus ------------------------ */
#define SCLK DV500_IOCFG_SPI1_SCLK
#define SDO DV500_IOCFG_SPI1_SDO
#define DIR DV500_GPIO1_DIR
    /* Setup alone -- a chip-name or clocks query, which never reaches a
     * cleanup -- leaves the pads alone; only a probe's arm switches them.
     * Stock sys_config leaves them GPIO inputs (0x1300): switched to I2C5,
     * function bits only, and put back by the cleanup. */
    fresh(OT, 0x4012, HISI_OT);
    strcpy(chip_name, "3519DV500");
    seed(SCLK, 0x1300);
    seed(SDO, 0x1300);
    seed(DIR, 0x0);
    setup_hal_hisi();
    CHECK(peek(SCLK) == 0x1300);
    CHECK(peek(SDO) == 0x1300);
    CHECK(hal_sensor_buses && hal_sensor_buses[0] == 4 &&
          hal_sensor_buses[1] == 5);
    hal_enable_sensor_clock();
    CHECK(peek(SCLK) == 0x1302);
    CHECK(peek(SDO) == 0x1302);
    hal_cleanup();
    CHECK(peek(SCLK) == 0x1300);
    CHECK(peek(SDO) == 0x1300);

    /* The whole sweep, SPI arm included (no cleanup of its own): the pads
     * still end where they started. */
    hal_enable_sensor_clock();
    hal_cleanup();
    sweep();
    CHECK(peek(SCLK) == 0x1300);
    CHECK(peek(SDO) == 0x1300);

    /* In SPI1 mode they are the SPI controller's: neither pad is touched. */
    fresh(OT, 0x4012, HISI_OT);
    strcpy(chip_name, "3519DV500");
    seed(SCLK, 0x1301);
    seed(SDO, 0x1300);
    seed(DIR, 0x0);
    setup_hal_hisi();
    hal_enable_sensor_clock();
    CHECK(peek(SCLK) == 0x1301);
    CHECK(peek(SDO) == 0x1300);

    /* A GPIO the board drives (an IR-cut, a LED) is not ours either. */
    fresh(OT, 0x4012, HISI_OT);
    strcpy(chip_name, "3519DV500");
    seed(SCLK, 0x1300);
    seed(SDO, 0x1300);
    seed(DIR, 0x2); /* GPIO1_1 is an output */
    setup_hal_hisi();
    hal_enable_sensor_clock();
    CHECK(peek(SCLK) == 0x1300);
    CHECK(peek(SDO) == 0x1300);

    /* Already I2C5 (the board's rcS did it): no write at all, and the
     * cleanup does not "restore" anything. */
    fresh(OT, 0x4012, HISI_OT);
    strcpy(chip_name, "3519DV500");
    seed(SCLK, 0x1752);
    seed(SDO, 0x1752);
    seed(DIR, 0x0);
    reset_counters();
    setup_hal_hisi();
    sweep();
    CHECK(writes == 0);
    CHECK(peek(SCLK) == 0x1752);

    /* Re-muxed by somebody else between our arm and our cleanup: theirs. */
    fresh(OT, 0x4012, HISI_OT);
    strcpy(chip_name, "3519DV500");
    seed(SCLK, 0x1300);
    seed(SDO, 0x1300);
    seed(DIR, 0x0);
    setup_hal_hisi();
    hal_enable_sensor_clock();
    poke(SCLK, 0x1752);
    hal_cleanup();
    CHECK(peek(SCLK) == 0x1752);
    CHECK(peek(SDO) == 0x1300);

    /* Not a DV500: the pads are not even looked at, and the report stays
     * single-sensor. */
    fresh(OT, 0x4012, HISI_OT);
    seed(SCLK, 0x1300);
    seed(SDO, 0x1300);
    seed(DIR, 0x0);
    setup_hal_hisi();
    sweep();
    CHECK(peek(SCLK) == 0x1300);
    CHECK(hal_sensor_buses == NULL);
#undef SCLK
#undef SDO
#undef DIR

    /* V3 ungates without ever restoring, which is exactly why it cannot
     * suffer this. A guard, so it does not grow a restore by symmetry. */
    fresh(CV300_PERI_CRG11_ADDR, 0, HISI_V3);
    seed(CV300_MUX30_ADDR, 0);
    seed(CV300_MUX2C_ADDR, 0);
    setup_hal_hisi();
    reset_counters();
    hal_cleanup();
    CHECK(writes == 0);

    /* Every interleaving of what we do and what the consumer does, six deep.
     * The checker inside the fake polices each one; nothing here has to
     * predict the right answer. It cannot catch the one race the fix does not
     * close -- the consumer re-enabling to the identical word between our arm
     * and our undo -- and that is stated in hal_hisi.c rather than tested. */
    static const int DEPTH = 6;
    const uint32_t seeds[] = {0x00, 0x10, 0x11, 0x13, 0x15};
    int explored = 0;
    for (size_t s = 0; s < ARRCNT(seeds); s++) {
        for (long path = 0; path < 4096; path++) {
            fresh(V4, seeds[s], HISI_V4);
            setup_hal_hisi();
            long p = path;
            for (int step = 0; step < DEPTH; step++, p /= 4) {
                switch (p % 4) {
                case 0: hal_enable_sensor_clock(); break;
                case 1: hal_cleanup(); break;
                case 2: poke(V4, peek(V4) | 0x1); break;
                case 3: poke(V4, peek(V4) & ~0x1u); break;
                }
            }
            explored++;
            if (illegal) {
                fprintf(stderr, "  FAIL seed %#x path %ld: %s\n",
                    (unsigned)seeds[s], path, illegal);
                failures++;
                path = 4096; /* one report per seed is enough */
            }
        }
    }
    CHECK(explored == (int)ARRCNT(seeds) * 4096);

    /* GK7206: the record and calibration come from the block one word above
     * EV300's, and a sensor found disabled is enabled the way the vendor
     * driver leaves it. Unfused OTP means the driver's defaults: code 512 is
     * exactly T0, 47.64 degC. */
    fresh(GK7206_TSENSOR_CTRL, 0, GOKE_7206);
    seed(GK7206_OTP_TSENSOR, 0);
    seed(GK7206_TSENSOR_RECORD, 512);
    float t = hisi_get_temp();
    CHECK(fabsf(t - 47.64f) < 0.01f);
    CHECK(peek(GK7206_TSENSOR_CTRL) == GK7206_TSENSOR_CFG);

    /* A fused die uses its own Y0/T0, and a running sensor is not touched:
     * (600 - 500) * 1241/4096 + 40.00 = 70.30. */
    fresh(GK7206_TSENSOR_CTRL, 0xE0100000, GOKE_7206);
    seed(GK7206_OTP_TSENSOR, (500 << 12) | 4000);
    seed(GK7206_TSENSOR_RECORD, 0xfffffc00u | 600); /* only [9:0] count */
    reset_counters();
    t = hisi_get_temp();
    CHECK(fabsf(t - 70.30f) < 0.01f);
    CHECK(writes == 0);

    /* A record that never becomes ready is no reading, not -107 degC. */
    fresh(GK7206_TSENSOR_CTRL, 0xE0100000, GOKE_7206);
    seed(GK7206_TSENSOR_RECORD, 0);
    CHECK(isnan(hisi_get_temp()));

    /* The sensor inside the RTC: 128 is 50 degC, 0 is no reading, and a port
     * that stays busy is given up on. The model keeps what was written, so the
     * code is seeded in the command's own reply bits. */
    static const int rtc_gens[] = {HISI_V1, HISI_V2A, HISI_3520D};
    for (size_t i = 0; i < ARRCNT(rtc_gens); i++) {
        fresh(HISI_RTC_SPI_RW, 0, rtc_gens[i]);
        rtc_code = 128;
        CHECK(fabsf(hisi_get_temp() - 50.0f) < 0.01f);
        rtc_code = 0;
        CHECK(isnan(hisi_get_temp()));
        poke(HISI_RTC_SPI_RW, HISI_RTC_BUSY);
        reset_counters();
        CHECK(isnan(hisi_get_temp()) && writes == 0);
    }

    /* The recorders go by name. Theirs is started if it is off, and left as
     * it was set up if it is on. */
    fresh(HI3536_PERI_PMC68, 0, 0);
    strcpy(chip_name, "3521AV100");
    seed(0x120E0114, 0xffffff00u | 128);
    CHECK(fabsf(hisi_get_temp() - 50.0f) < 0.01f);
    CHECK(peek(HI3536_PERI_PMC68) == 0x6032FF00);
    poke(HI3536_PERI_PMC68, 0x40001234);
    reset_counters();
    CHECK(fabsf(hisi_get_temp() - 50.0f) < 0.01f && writes == 0);

    static const struct {
        const char *name;
        uint32_t gate;
    } pmc[] = {{"3521DV100", 0x12040164},
               {"3520DV400", 0x12040164},
               {"3536V100", 0x120401E4}};
    for (size_t i = 0; i < ARRCNT(pmc); i++) {
        fresh(HI3536_PERI_PMC68, 0, 0);
        strcpy(chip_name, pmc[i].name);
        seed(pmc[i].gate, 2);
        seed(0x120E0118, 528); /* half way: 42.5 degC */
        CHECK(fabsf(hisi_get_temp() - 42.5f) < 0.01f);
        CHECK(peek(HI3536_PERI_PMC68) == 0x60320000);
        poke(0x120E0118, 100);
        CHECK(isnan(hisi_get_temp()));
        poke(0x120E0118, 528);
        poke(pmc[i].gate, 0); /* no clock: not touched */
        reset_counters();
        CHECK(isnan(hisi_get_temp()) && writes == 0 && reads == 1);
    }
    fresh(HISI_RTC_SPI_RW, 0, 0);
    strcpy(chip_name, "3520DV200");
    rtc_code = 128;
    CHECK(fabsf(hisi_get_temp() - 50.0f) < 0.01f);
    rtc_code = 0;
    strcpy(chip_name, "3531AV100");
    CHECK(isnan(hisi_get_temp()));
    chip_name[0] = 0;

    /* GK7206 variants by the eFuse model code. The eFuse clock is turned on
     * to read it and off again if it was off. */
    fresh(GK7206_CRG_OTP, 0x284, GOKE_7206);
    seed(GK7206_EFUSE_MODEL, 0x474B00CA);
    CHECK(strcmp(get_hisi_chip_id(0x72060110, 0), "7206V11A") == 0);
    CHECK(peek(GK7206_CRG_OTP) == 0x284);
    CHECK(illegal == NULL);

    fresh(GK7206_CRG_OTP, 0x286, GOKE_7206); /* clock already on: left on */
    seed(GK7206_EFUSE_MODEL, 0x474B00CA);
    CHECK(strcmp(get_hisi_chip_id(0x72060110, 0), "7206V11A") == 0);
    CHECK(peek(GK7206_CRG_OTP) == 0x286);
    CHECK(writes == 0);

    /* The DVR/NVR dies named without a generation: no register is read. */
    CHECK(strcmp(get_hisi_chip_id(0x3521A100, 0), "3521AV100") == 0);
    CHECK(strcmp(get_hisi_chip_id(0x3531A100, 0), "3531AV100") == 0);
    CHECK(strcmp(get_hisi_chip_id(0x35350100, 0), "3535V100") == 0);
    CHECK(strcmp(get_hisi_chip_id(0x35360100, 0), "3536V100") == 0);

    static const struct {
        uint32_t chip_id, efuse;
        const char *model;
    } gk7206[] = {
        {0x72060110, 0x474B00B7, "7206V10"},   /* guessed codes */
        {0x72060110, 0x474B00BC, "7206V10B"},
        {0x72060110, 0x474B00C7, "7206V11"},
        {0x72060110, 0x474B00CC, "7206V11AT"},
        {0x72060120, 0x474B00DA, "7206V12A"},
        {0x72060110, 0x474B00DD, "7206V12A"},
        {0x72060110, 0x474B00BB, "7206V11"},   /* 3840x3840 class: chip ID */
        {0x72060100, 0x474B00C8, "7206V10"},
        {0x72060120, 0x2, "7206V12"},          /* gated read, no "GK" */
    };
    for (size_t i = 0; i < ARRCNT(gk7206); i++) {
        fresh(GK7206_CRG_OTP, 0x284, GOKE_7206);
        seed(GK7206_EFUSE_MODEL, gk7206[i].efuse);
        CHECK(strcmp(get_hisi_chip_id(gk7206[i].chip_id, 0),
                     gk7206[i].model) == 0);
        CHECK(peek(GK7206_CRG_OTP) == 0x284);
    }

    if (failures)
        fprintf(stderr, "hal_hisi_test: %d failure(s)\n", failures);
    else
        printf("hal_hisi_test: ok\n");
    return failures ? 1 : 0;
}
