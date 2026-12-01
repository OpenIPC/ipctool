/* decoders.c off a camera: the identification table, a probe through a
 * scripted bus, and the bit-banged bus through a model of the Hi3520DV200's
 * GPIO1 registers with an I2C slave on the lines. Same CHECK macro as the
 * other tests: the release flags carry -DNDEBUG. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "decoders.c"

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
const char *getchipname(void) { return chip_name; }

/* ---- a decoder: banked 1-byte registers -------------------------------- */

typedef struct {
    uint8_t addr;
    uint8_t page;
    uint8_t bank[2][256];
    int reg16_reads; /* 2-byte addresses it was sent */
    uint16_t id16;   /* answers 0x0200/0x0201 with this, if set */
    int fail_rd;     /* a register whose read fails, or -1 */
    int fail_wr_val; /* a value whose write fails, or -1 */
    int writes;
} chipmodel_t;

static uint8_t *chip_reg(chipmodel_t *c, uint8_t reg) {
    return reg == 0xff ? &c->page : &c->bank[c->page & 1][reg];
}

static void nvp6134c(chipmodel_t *c, uint8_t addr, uint8_t loss) {
    memset(c, 0, sizeof *c);
    c->addr = addr;
    c->fail_rd = c->fail_wr_val = -1;
    c->page = 0x05; /* not 0 or 1: a probe must put it back */
    c->bank[0][0xf4] = 0x90;
    c->bank[0][0xf5] = 0x01;
    c->bank[0][0xa8] = loss;
    c->bank[1][0xf4] = 0x13; /* nothing the bank-1 rules know */
}

/* ---- a scripted bus ---------------------------------------------------- */

static chipmodel_t *on_bus;

static int fake_rd(dbus_t *b, uint8_t addr, const uint8_t *reg, int reglen,
                   uint8_t *val) {
    if (!on_bus || addr != on_bus->addr) {
        if (b->tells_nack)
            return -1;
        *val = 0xff; /* gpioi2c: an absent chip reads 0xff */
        return 0;
    }
    if (reglen != 1) {
        on_bus->reg16_reads++;
        if (on_bus->fail_rd == 0x200 + reg[1])
            return -1;
        if (!on_bus->id16 || reg[0] != 0x02 || reg[1] > 1)
            return -1;
        *val = reg[1] ? on_bus->id16 >> 8 : on_bus->id16 & 0xff;
        return 0;
    }
    if (reg[0] == on_bus->fail_rd)
        return -1;
    *val = *chip_reg(on_bus, reg[0]);
    return 0;
}

static int fake_wr(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t val) {
    (void)b;
    if (!on_bus || addr != on_bus->addr || val == on_bus->fail_wr_val)
        return -1;
    on_bus->writes++;
    *chip_reg(on_bus, reg) = val;
    return 0;
}

static dbus_t fake_bus(bool tells_nack) {
    dbus_t b = {.fd = 3,
                .tells_nack = tells_nack,
                .reg16 = tells_nack,
                .rd = fake_rd,
                .wr = fake_wr};
    snprintf(b.name, sizeof b.name, tells_nack ? "i2c-0" : "gpioi2c");
    return b;
}

static const char *str(cJSON *o, const char *k) {
    cJSON *v = cJSON_GetObjectItem(o, k);
    return v && cJSON_IsString(v) ? v->valuestring : "";
}

static void test_table(void) {
    puts("Nextchip identification");
    int bank;
    CHECK(!strcmp(nvp_model(0x90, 0x01, 0, 0, &bank), "NVP6134C") && !bank);
    CHECK(!strcmp(nvp_model(0x90, 0x00, 0, 0, &bank), "NVP6134B"));
    CHECK(!strcmp(nvp_model(0x91, 0x00, 0, 0, &bank), "NVP6134"));
    CHECK(!strcmp(nvp_model(0x84, 0, 0, 0, &bank), "NVP6124"));
    CHECK(!strcmp(nvp_model(0x85, 0, 0, 0, &bank), "NVP6114A"));
    CHECK(!strcmp(nvp_model(0x86, 0, 0, 0, &bank), "NVP6124B"));
    CHECK(!strcmp(nvp_model(0xa0, 0, 0, 0, &bank), "NVP6158C"));
    CHECK(!strcmp(nvp_model(0xa1, 0, 0, 0, &bank), "NVP6158"));
    CHECK(!strcmp(nvp_model(0, 0, 0x80, 0x80, &bank), "NVP1918") && bank);
    CHECK(!strcmp(nvp_model(0, 0, 0x81, 0x40, &bank), "NVP1118"));
    CHECK(!strcmp(nvp_model(0, 0, 0x82, 0x00, &bank), "NVP1918C"));
    CHECK(!strcmp(nvp_model(0, 0, 0x83, 0x01, &bank), "NVP6114"));
    CHECK(!strcmp(nvp_model(0, 0, 0x83, 0x00, &bank), "NVP1914C"));
    /* 0x80 with 0x40: not an NVP1918; falls through to bank 0 */
    CHECK(!strcmp(nvp_model(0x84, 0, 0x80, 0x40, &bank), "NVP6124"));
    CHECK(nvp_model(0x12, 0x34, 0x56, 0x78, &bank) == NULL);
}

static char modules_file[] = "/tmp/decoders_test_modulesXXXXXX";

static void set_modules(const char *text) {
    FILE *f = fopen(modules_file, "w");
    fputs(text, f);
    fclose(f);
}

static void test_probe(void) {
    puts("probe through a scripted bus");
    writes_ok = true; /* `ipctool decoder` */
    set_modules("");
    chipmodel_t c;
    nvp6134c(&c, 0x60, 0x0e); /* input 1 has a camera */
    on_bus = &c;
    dbus_t b = fake_bus(false);
    cJSON *chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(cJSON_GetArraySize(chips) == 1);
    cJSON *e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "vendor"), "Nextchip"));
    CHECK(!strcmp(str(e, "model"), "NVP6134C"));
    CHECK(!strcmp(str(e, "id"), "0x90"));
    cJSON *ctl = cJSON_GetObjectItem(e, "control");
    CHECK(!strcmp(str(ctl, "bus"), "gpioi2c"));
    CHECK(!strcmp(str(ctl, "addr"), "0x60"));
    cJSON *sig = cJSON_GetObjectItem(e, "inputs_with_signal");
    CHECK(cJSON_GetArraySize(sig) == 1 &&
          cJSON_GetArrayItem(sig, 0)->valueint == 1);
    CHECK(c.page == 0x05); /* the page register put back */
    CHECK(b.answered == 1);
    cJSON_Delete(chips);

    puts("every input lost: not reported as no signal");
    nvp6134c(&c, 0x60, 0x0f);
    b = fake_bus(false);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(cJSON_IsString(cJSON_GetObjectItem(e, "inputs_with_signal")));
    CHECK(cJSON_GetObjectItem(e, "needs_adc_clock_mhz")->valueint == 27);
    cJSON_Delete(chips);

    puts("an empty gpioi2c bus: nothing, and silent");
    on_bus = NULL;
    b = fake_bus(false);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(cJSON_GetArraySize(chips) == 0 && b.answered == 0);
    cJSON_Delete(chips);

    puts("an unknown chip at 0x60 is reported, not dropped");
    nvp6134c(&c, 0x62, 0);
    c.bank[0][0xf4] = 0x42;
    on_bus = &c;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(cJSON_GetArraySize(chips) == 1);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "unknown"));
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "bank0_bank1_f4_f5"),
                  "0x42 0x01 / 0x13 0x00"));
    cJSON_Delete(chips);

    puts("TechPoint TP2823");
    chipmodel_t tp;
    memset(&tp, 0, sizeof tp);
    tp.addr = 0x88;
    tp.bank[0][0xfe] = tp.bank[1][0xfe] = 0x28;
    on_bus = &tp;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    tp.page = 0x23; /* TechPoint has no page register: 0xff is its ID */
    probe_bus(&b, chips);
    CHECK(cJSON_GetArraySize(chips) == 1);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "TP2823"));
    CHECK(tp.reg16_reads == 0); /* no CX probe at a TechPoint */
    cJSON_Delete(chips);

    puts("an NVP61xx left on bank 0: identified without a write");
    nvp6134c(&c, 0x60, 0x0e);
    c.page = 0;
    on_bus = &c;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "NVP6134C"));
    CHECK(c.writes == 0);
    cJSON_Delete(chips);

    puts("a page write that fails: no IDs read from the wrong bank");
    nvp6134c(&c, 0x60, 0x0e);
    c.page = 0x90; /* reads like an NVP6134 ID, were it taken for one */
    c.bank[1][0xf4] = 0x90;
    c.fail_wr_val = 0; /* bank 0 cannot be selected */
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "bank0_bank1_f4_f5"), "0xff 0xff / 0x90 0x00"));
    cJSON_Delete(chips);

    puts("a page that cannot be put back is said so");
    nvp6134c(&c, 0x60, 0x0e);
    c.fail_wr_val = 0x05;
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "NVP6134C"));
    CHECK(!strcmp(str(e, "page_not_restored"), "0x05"));
    cJSON_Delete(chips);

    puts("a video-loss read that fails lists no inputs");
    nvp6134c(&c, 0x60, 0x00);
    c.fail_rd = 0xa8;
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(cJSON_IsString(cJSON_GetObjectItem(e, "inputs_with_signal")));
    cJSON_Delete(chips);

    puts("something else at 0x88 is not a TechPoint");
    memset(&tp, 0, sizeof tp);
    tp.addr = 0x88;
    tp.fail_rd = tp.fail_wr_val = -1;
    tp.bank[0][0xfe] = 0x12;
    tp.page = 0x34;
    on_bus = &tp;
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(cJSON_GetArraySize(chips) == 1);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "reg_fe_ff"), "0x12 0x34"));
    CHECK(tp.reg16_reads == 2 || tp.reg16_reads == 1); /* CX tried */
    cJSON_Delete(chips);

    puts("a Conexant ID, and an unknown one at 0x8e");
    tp.addr = 0x8e;
    tp.id16 = 0x6848;
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "CX2684x"));
    cJSON_Delete(chips);
    tp.id16 = 0x1234;
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "reg_0200_0201"), "0x1234"));
    cJSON_Delete(chips);

    puts("a Conexant whose second ID read fails still answered");
    tp.fail_rd = 0x201;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(b.answered == 1);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "reg_0200_0201"), "0x34, 0x0201 unreadable"));
    cJSON_Delete(chips);

    puts("a TechPoint whose 0xff read fails still answered");
    memset(&tp, 0, sizeof tp);
    tp.addr = 0x8a;
    tp.fail_wr_val = -1;
    tp.fail_rd = 0xff;
    tp.bank[0][0xfe] = 0x28;
    on_bus = &tp;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(b.answered == 1);
    CHECK(cJSON_GetArraySize(chips) == 1);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "reg_fe_ff"), "0x28, 0xff unreadable"));
    cJSON_Delete(chips);
    on_bus = NULL;
}

/* ---- the report: reads only -------------------------------------------- */

static void test_report_reads_only(void) {
    puts("report: an NVP on another page is listed, not paged");
    writes_ok = false;
    chipmodel_t c;
    nvp6134c(&c, 0x60, 0x0e); /* page 0x05 */
    on_bus = &c;
    dbus_t b = fake_bus(true);
    cJSON *chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(c.writes == 0 && c.reg16_reads == 0);
    CHECK(c.page == 0x05);
    CHECK(b.answered == 1);
    cJSON *e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "unknown"));
    CHECK(!strcmp(str(e, "page"), "0x05"));
    CHECK(*str(e, "identify_with") != '\0');
    cJSON_Delete(chips);

    puts("report: the same on gpioi2c, where an absent chip reads 0xff");
    b = fake_bus(false);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(c.writes == 0 && b.answered == 1);
    cJSON_Delete(chips);

    puts("report: an NVP61xx on bank 0 is still named");
    nvp6134c(&c, 0x60, 0x0e);
    c.page = 0;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    e = cJSON_GetArrayItem(chips, 0);
    CHECK(!strcmp(str(e, "model"), "NVP6134C"));
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(e, "inputs_with_signal")) ==
          1);
    CHECK(c.writes == 0 && c.reg16_reads == 0);
    cJSON_Delete(chips);

    puts("report: an NVP1918 left on bank 1 is named");
    nvp6134c(&c, 0x62, 0);
    c.page = 1;
    c.bank[1][0xf4] = 0x80;
    c.bank[1][0xf5] = 0x80;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "NVP1918"));
    CHECK(c.writes == 0);
    cJSON_Delete(chips);

    puts("report: no 2-byte register address, even to an unknown at 0x88");
    chipmodel_t tp;
    memset(&tp, 0, sizeof tp);
    tp.addr = 0x88;
    tp.fail_rd = tp.fail_wr_val = -1;
    tp.bank[0][0xfe] = 0x12;
    tp.page = 0x34;
    tp.id16 = 0x6848;
    on_bus = &tp;
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(tp.reg16_reads == 0 && tp.writes == 0);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "reg_fe_ff"), "0x12 0x34"));
    cJSON_Delete(chips);
    tp.addr = 0x8e; /* a CX2684x is left to `ipctool decoder` */
    b = fake_bus(true);
    chips = cJSON_CreateArray();
    probe_bus(&b, chips);
    CHECK(tp.reg16_reads == 0 && cJSON_GetArraySize(chips) == 0);
    cJSON_Delete(chips);
    on_bus = NULL;
}

/* ---- the bit-banged bus: GPIO1 registers, open-drain lines, a slave ---- */

static uint32_t gpio_dir, gpio_data, mux_sda, mux_scl, mux48, crg11;
static int mem_writes;         /* every register write, for the report checks */
static int mem_denied;         /* /dev/mem refused: every access fails */
static int mem_write_denied;   /* reads work, writes fail */
static uint32_t mem_deny_from; /* with mem_denied: only from this address */
static chipmodel_t *slave_chip;
static int reset_gated; /* the slave answers only with GPIO1_2 driven high */

static chipmodel_t *slave(void) {
    if (reset_gated && !(mux48 == 0 && (gpio_dir & 0x04) && (gpio_data & 0x04)))
        return NULL;
    return slave_chip;
}

static struct {
    int sda_low;  /* the slave pulls SDA low */
    int sda, scl; /* the lines as last seen */
    int bit;      /* bits clocked in this byte; 9 = the acknowledge */
    uint8_t shift;
    int byte; /* bytes since START */
    int addressed, reading, tx_bit;
    uint8_t ptr, txbyte;
} sl;

/* A driven line has the master's level; a released one the pull-up's,
 * unless the slave holds SDA low. */
static int line(uint32_t bit) {
    if (gpio_dir & bit)
        return !!(gpio_data & bit);
    if (bit == BB_SDA && sl.sda_low)
        return 0;
    return 1;
}

static void slave_edge(void) {
    int sda = line(BB_SDA), scl = line(BB_SCL);
    if (sl.scl && scl && sl.sda && !sda) { /* START */
        sl.bit = 0, sl.byte = 0, sl.shift = 0, sl.reading = 0;
        sl.addressed = 0, sl.sda_low = 0;
    } else if (sl.scl && scl && !sl.sda && sda) { /* STOP */
        sl.addressed = 0, sl.reading = 0, sl.sda_low = 0;
    } else if (!sl.scl && scl) { /* rising: sample */
        if (!sl.reading && sl.bit < 8)
            sl.shift = (uint8_t)(sl.shift << 1 | sda), sl.bit++;
    } else if (sl.scl && !scl && slave()) { /* falling: drive */
        chipmodel_t *chip = slave();
        if (sl.reading) {
            sl.tx_bit++;
            if (sl.tx_bit < 8)
                sl.sda_low = !(sl.txbyte >> (7 - sl.tx_bit) & 1);
            else
                sl.sda_low = 0; /* master's acknowledge */
        } else if (sl.bit == 8) {
            if (sl.byte == 0) {
                sl.addressed = (sl.shift & 0xfe) == chip->addr;
                sl.reading = sl.addressed && (sl.shift & 1);
            } else if (sl.addressed && sl.byte == 1) {
                sl.ptr = sl.shift;
            } else if (sl.addressed) {
                *chip_reg(chip, sl.ptr++) = sl.shift;
            }
            sl.sda_low = sl.addressed;
            sl.bit = 9;
            sl.byte++;
            if (sl.reading) { /* after the acknowledge, the first bit */
                sl.txbyte = *chip_reg(chip, sl.ptr);
                sl.tx_bit = -1;
            }
        } else if (sl.bit == 9) {
            sl.sda_low = 0;
            sl.bit = 0, sl.shift = 0;
        }
        if (sl.reading && sl.tx_bit == -1 && !sl.sda_low) {
            sl.tx_bit = 0;
            sl.sda_low = !(sl.txbyte >> 7 & 1);
        }
    }
    sl.sda = line(BB_SDA), sl.scl = line(BB_SCL);
}

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    uint32_t *r = NULL;
    if (mem_denied && addr >= mem_deny_from)
        return false;
    if (op == OP_WRITE && mem_write_denied)
        return false;
    if (op == OP_WRITE)
        mem_writes++;
    if (addr == H3520D_GPIO_DIR)
        r = &gpio_dir;
    else if (addr == H3520D_MUX_SDA)
        r = &mux_sda;
    else if (addr == H3520D_MUX_SCL)
        r = &mux_scl;
    else if (addr == H3520D_MUX_GPIO1_2)
        r = &mux48;
    else if (addr == H3520D_PERI_CRG11)
        r = &crg11;
    if (r) {
        if (op == OP_READ)
            *data = *r;
        else
            *r = *data;
        slave_edge();
        return true;
    }
    if (addr >= H3520D_GPIO1 && addr < H3520D_GPIO1 + 0x400) {
        uint32_t mask = (addr - H3520D_GPIO1) >> 2;
        if (op == OP_READ) {
            uint32_t v = 0;
            for (int i = 0; i < 8; i++)
                if (mask & 1u << i) {
                    uint32_t pin = 1u << i;
                    int lvl = pin & (BB_SDA | BB_SCL) ? line(pin)
                                                      : !!(gpio_data & pin);
                    v |= (uint32_t)lvl << i;
                }
            *data = v;
        } else {
            /* as on the board: a data write to an input pin is dropped */
            mask &= gpio_dir;
            gpio_data = (gpio_data & ~mask) | (*data & mask);
        }
        slave_edge();
        return true;
    }
    return false;
}

static int bb_only(dbus_t *buses) {
    buses[0] = (dbus_t){.fd = -1};
    return bb_open(&buses[0]) ? 1 : 0;
}

static void test_bitbang(void) {
    puts("bit-banged GPIO1_6/GPIO1_7, an NVP6134C on the lines");
    writes_ok = true; /* `ipctool decoder` */
    chip_generation = HISI_3520D;
    gpio_dir = 0x04; /* GPIO1_2 an output, the I2C pins inputs */
    gpio_data = 0;
    memset(&sl, 0, sizeof sl);
    sl.sda = sl.scl = 1;
    chipmodel_t c;
    nvp6134c(&c, 0x60, 0x0e);
    slave_chip = &c;
    open_buses_fn = bb_only;

    cJSON *chips = cJSON_CreateArray(), *buses = cJSON_CreateArray();
    CHECK(scan(chips, buses) == 1);
    CHECK(!strcmp(str(cJSON_GetArrayItem(chips, 0), "model"), "NVP6134C"));
    CHECK(!strcmp(
        str(cJSON_GetObjectItem(cJSON_GetArrayItem(chips, 0), "control"),
            "bus"),
        "gpio GPIO1_6/GPIO1_7"));
    CHECK(c.page == 0x05);
    CHECK(gpio_dir == 0x04); /* the I2C pins inputs again */
    cJSON_Delete(chips);
    cJSON_Delete(buses);

    puts("a gpioi2c driver owns the pins: no bit-banging, and it is named");
    set_modules("open_gpioi2c 3878 0 - Live 0xbf09e000\n");
    chips = cJSON_CreateArray(), buses = cJSON_CreateArray();
    CHECK(scan(chips, buses) == 0 && cJSON_GetArraySize(buses) == 0);
    cJSON_Delete(chips);
    cJSON_Delete(buses);
    cJSON *hints = cJSON_CreateObject();
    board_hints(hints);
    cJSON *drv = cJSON_GetObjectItem(hints, "drivers");
    CHECK(cJSON_GetArraySize(drv) == 1 &&
          !strcmp(cJSON_GetArrayItem(drv, 0)->valuestring, "open_gpioi2c"));
    cJSON_Delete(hints);
    set_modules("");

    puts("hardware I2C on those pads: no bit-banging");
    mux_sda = 1;
    chips = cJSON_CreateArray(), buses = cJSON_CreateArray();
    CHECK(scan(chips, buses) == 0 && cJSON_GetArraySize(buses) == 0);
    cJSON_Delete(chips);
    cJSON_Delete(buses);
    mux_sda = 0;

    puts("--release-reset leaves the pin alone when something answered");
    nvp6134c(&c, 0x60, 0);
    c.bank[0][0xf4] = 0x42; /* not a known ID */
    slave_chip = &c;
    mux48 = 1, gpio_dir = 0x04, gpio_data = 0;
    cJSON *r0 = run(true, true);
    CHECK(!strcmp(
        str(cJSON_GetArrayItem(cJSON_GetObjectItem(r0, "chips"), 0), "model"),
        "unknown"));
    CHECK(cJSON_GetObjectItem(r0, "reset_released") == NULL);
    CHECK(mux48 == 1 && !(gpio_data & 0x04));
    cJSON_Delete(r0);

    puts("--release-reset with nothing behind it puts GPIO1_2 back");
    slave_chip = NULL;
    mux48 = 1;       /* TEMPER_DQ */
    gpio_dir = 0x04; /* an output */
    gpio_data = 0;   /* driven low */
    cJSON *root = run(true, true);
    CHECK(root != NULL);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(root, "chips")) == 0);
    CHECK(mux48 == 1 && (gpio_dir & 0x04) && !(gpio_data & 0x04));
    cJSON *bl = cJSON_GetObjectItem(root, "buses");
    CHECK(strstr(str(cJSON_GetArrayItem(bl, 0), "state"), "silent") != NULL);
    cJSON *rst = cJSON_GetObjectItem(root, "xiongmai_reset");
    CHECK(!strcmp(str(rst, "function"), "TEMPER_DQ") &&
          !strcmp(str(rst, "level"), "low"));
    CHECK(cJSON_GetObjectItem(root, "vi_adc_clock_mhz")->valueint == 54);
    cJSON_Delete(root);

    puts("a decoder held in reset: silent by default, found with "
         "--release-reset, and left released");
    nvp6134c(&c, 0x60, 0x0e);
    slave_chip = &c;
    reset_gated = 1;
    mux48 = 1, gpio_dir = 0, gpio_data = 0; /* TEMPER_DQ, an input, low */
    root = run(true, false);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(root, "chips")) == 0);
    CHECK(mux48 == 1 && gpio_dir == 0); /* the default run touches nothing */
    cJSON_Delete(root);
    crg11 = 1u << 18; /* 27 MHz */
    root = run(true, true);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItem(root, "chips")) == 1);
    CHECK(cJSON_GetObjectItem(root, "reset_released") != NULL);
    CHECK(mux48 == 0 && (gpio_dir & 0x04) && (gpio_data & 0x04));
    CHECK(cJSON_GetObjectItem(root, "vi_adc_clock_mhz")->valueint == 27);
    cJSON_Delete(root);
    reset_gated = 0;
    open_buses_fn = open_buses;
}

/* the bit-banged bus and a scripted i2c-dev bus, as the report sees them */
static chipmodel_t *i2c_chip;
static int bb_and_i2c(dbus_t *buses) {
    int n = 0;
    on_bus = i2c_chip;
    buses[n++] = fake_bus(true);
    buses[n] = (dbus_t){.fd = -1};
    if (bb_open(&buses[n]))
        n++;
    return n;
}

static void test_report_touches_nothing(void) {
    puts("the report on a Hi3520DV200: no register, GPIO or I2C write");
    chip_generation = HISI_3520D;
    set_modules("");
    memset(&sl, 0, sizeof sl);
    sl.sda = sl.scl = 1;
    chipmodel_t bbchip, i2c;
    nvp6134c(&bbchip, 0x60, 0x0e); /* on the GPIO lines */
    slave_chip = &bbchip;
    nvp6134c(&i2c, 0x62, 0x0e); /* on i2c-0, page 0x05 */
    i2c_chip = &i2c;
    open_buses_fn = bb_and_i2c;
    mux48 = 1, gpio_dir = 0, gpio_data = 0, crg11 = 0;
    mem_writes = 0;
    cJSON *root = detect_video_decoders();
    CHECK(root != NULL);
    CHECK(mem_writes == 0);
    CHECK(i2c.writes == 0 && i2c.reg16_reads == 0 && i2c.page == 0x05);
    CHECK(bbchip.writes == 0 && bbchip.page == 0x05);
    CHECK(mux48 == 1 && gpio_dir == 0 && gpio_data == 0);
    cJSON *bl = cJSON_GetObjectItem(root, "buses");
    CHECK(cJSON_GetArraySize(bl) == 2);
    CHECK(strstr(str(cJSON_GetArrayItem(bl, 1), "state"), "not probed") !=
          NULL);
    CHECK(cJSON_GetObjectItem(root, "reset_released") == NULL);
    cJSON_Delete(root);

    puts("`ipctool decoder` on the same board does probe the GPIO lines");
    root = run(true, false);
    CHECK(mem_writes > 0);
    CHECK(gpio_dir == 0 && mux48 == 1); /* and puts them back */
    cJSON_Delete(root);

    puts("/dev/mem refused: no invented clock or reset state, no silent bus");
    mem_denied = 1, mem_deny_from = 0;
    root = detect_video_decoders();
    CHECK(cJSON_GetObjectItem(root, "vi_adc_clock_mhz") == NULL);
    cJSON *rst = cJSON_GetObjectItem(root, "xiongmai_reset");
    CHECK(cJSON_GetObjectItem(rst, "level") == NULL &&
          cJSON_GetObjectItem(rst, "function") == NULL);
    CHECK(strstr(str(rst, "state"), "not readable") != NULL);
    bl = cJSON_GetObjectItem(root, "buses");
    CHECK(strstr(str(cJSON_GetArrayItem(bl, 1), "state"), "not readable") !=
          NULL);
    cJSON_Delete(root);

    puts("GPIO1 refused, the pad mux readable: listed as not probed");
    mem_deny_from = H3520D_GPIO1; /* the mux and CRG lie below it */
    root = run(true, false);
    bl = cJSON_GetObjectItem(root, "buses");
    CHECK(strstr(str(cJSON_GetArrayItem(bl, 1), "state"), "GPIO1 not "
                                                          "readable") != NULL);
    CHECK(cJSON_GetObjectItem(root, "vi_adc_clock_mhz") != NULL);
    cJSON_Delete(root);
    mem_denied = 0;

    puts("--release-reset whose writes are refused claims nothing");
    i2c_chip = NULL;
    slave_chip = &bbchip;
    nvp6134c(&bbchip, 0x60, 0x0e);
    reset_gated = 1;
    mux48 = 1, gpio_dir = 0, gpio_data = 0;
    /* a bus with no bit-banging: the GPIO lines cannot be driven either */
    mem_write_denied = 1;
    root = run(true, true);
    CHECK(cJSON_GetObjectItem(root, "reset_released") == NULL);
    CHECK(cJSON_GetObjectItem(root, "reset_release_failed") != NULL);
    CHECK(mux48 == 1 && gpio_dir == 0 && gpio_data == 0);
    cJSON_Delete(root);
    mem_write_denied = 0;

    puts("--release-reset with GPIO1 unreadable changes nothing");
    mem_denied = 1, mem_deny_from = H3520D_GPIO1;
    mem_writes = 0;
    root = run(true, true);
    CHECK(cJSON_GetObjectItem(root, "reset_released") == NULL);
    CHECK(strstr(str(root, "reset_release_failed"), "nothing changed") != NULL);
    CHECK(mem_writes == 0 && mux48 == 1);
    cJSON_Delete(root);
    mem_denied = 0;
    reset_gated = 0;
    slave_chip = NULL;
    open_buses_fn = open_buses;
}

int main(void) {
    int fd = mkstemp(modules_file);
    if (fd < 0)
        return EXIT_FAILURE;
    close(fd);
    proc_modules = modules_file;
    test_table();
    test_probe();
    test_report_reads_only();
    test_bitbang();
    test_report_touches_nothing();
    unlink(modules_file);
    if (failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return EXIT_FAILURE;
    }
    puts("all decoder checks passed");
    return EXIT_SUCCESS;
}
