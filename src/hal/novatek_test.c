/* The NA51055/NA51084/NA51089 direct temperature read, driven against a model
 * of the eFuse controller and the SAR ADC.
 *
 * The model answers the way the lab NT98566 did: the ADC gated and idle from
 * boot, its thermal average reading 0 until channel 3 is converting, and eFuse
 * row 6 holding 0x000080E4. Writes are checked as they happen, so a write that
 * could program a fuse, or one that takes away a clock or a converter someone
 * else started, names itself where it is made.
 *
 * CHECK rather than assert(), because the release flags carry -DNDEBUG and
 * would compile an assert-based test into one that passes unconditionally.
 *
 * novatek.c is included rather than linked, for the same reason
 * hal_hisi_test.c includes hal_hisi.c: the readers are file-statics, and a
 * seam on mem_reg() would cost an indirect call in every ipcinfo. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "hal/novatek.c"

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

/* ---- the model --------------------------------------------------------- */

static struct {
    uint32_t cg_en1, adc_ctrl;
    uint32_t efuse_mode, efuse_row, efuse_data, efuse_ctrl, efuse_sts;
    uint32_t fuse[32];
    uint32_t code; /* what channel 3 averages to once it converts */
    int pending;   /* STS reads until a triggered read completes */
    int reads_of_row6;
    uint32_t second_read; /* if set, what an interleaved second read sees */
    uint32_t top_sensor, top_s_gpio, s_gpio_dir, s_gpio_data, cg_en0;
} M;

static int efuse_writes, adc_writes, cg_writes, mmio_calls, top_writes;
static const char *illegal;
static bool mmio_fails;      /* /dev/mem withheld */
static const char *dt_model; /* line_from_file's answers */
static const char *pinmux_chip_id;
static struct {
    const char *type, *temp; /* NULL type: no such zone */
} zone[4];

static void fresh(void) {
    memset(&M, 0, sizeof M);
    /* the lab camera, nightly 2026-10-21, as found */
    M.cg_en1 = 0xB0440FF1;
    M.adc_ctrl = 0x5000F000;
    M.efuse_sts = 0x0000000C;
    M.fuse[6] = 0x000080E4;
    M.code = 265;
    efuse_writes = adc_writes = cg_writes = mmio_calls = 0;
    illegal = NULL;
    mmio_fails = false;
    dt_model = NULL;
    memset(zone, 0, sizeof zone);
    chip_generation = CHIP_NA51089;
    nvt_trim = -1;
    nvt_uid_proc = "/nonexistent";
}

static bool converting(void) {
    const uint32_t on = NVT_ADC_AIN3_MODE | NVT_ADC_EN;
    return (M.cg_en1 & NVT_CG_ADC) && (M.adc_ctrl & on) == on;
}

static void complete_read(void) {
    const uint32_t row = M.efuse_row & 0x1f;
    M.efuse_data = M.fuse[row];
    if (row == 6 && M.reads_of_row6++ && M.second_read)
        M.efuse_data = M.second_read;
    M.efuse_sts |= 2;
}

bool mem_reg(uint32_t addr, uint32_t *data, enum REG_OPS op) {
    mmio_calls++;
    if (mmio_fails)
        return false;
    if (op == OP_READ) {
        /* The read takes a few polls to land, as a real one does, so a
         * read-done bit already standing is not this read's. */
        if (addr == NVT_EFUSE + EFUSE_STS && M.pending && !--M.pending)
            complete_read();
        switch (addr) {
        case NVT_CG_CLK_EN1:
            *data = M.cg_en1;
            return true;
        case NVT_TOP_SENSOR:
            *data = M.top_sensor;
            return true;
        case NVT_TOP_S_GPIO:
            *data = M.top_s_gpio;
            return true;
        case NVT_S_GPIO_DIR:
            *data = M.s_gpio_dir;
            return true;
        case NVT_S_GPIO_DATA:
            *data = M.s_gpio_data;
            return true;
        case NVT_CG_CLK_EN0:
            *data = M.cg_en0;
            return true;
        case NVT_ADC_CTRL:
            *data = M.adc_ctrl;
            return true;
        case NVT_ADC_THERMAL:
            *data = 0x30 | (converting() ? M.code << 16 : 0);
            return true;
        case NVT_EFUSE + EFUSE_MODE:
            *data = M.efuse_mode;
            return true;
        case NVT_EFUSE + EFUSE_ROW:
            *data = M.efuse_row;
            return true;
        case NVT_EFUSE + EFUSE_DATA:
            *data = M.efuse_data;
            return true;
        case NVT_EFUSE + EFUSE_CTRL:
            *data = M.efuse_ctrl;
            return true;
        case NVT_EFUSE + EFUSE_STS:
            *data = M.efuse_sts;
            return true;
        }
        return false;
    }

    const uint32_t v = *data;
    switch (addr) {
    case NVT_TOP_SENSOR:
        top_writes++;
        M.top_sensor = v;
        return true;
    case NVT_TOP_S_GPIO:
        top_writes++;
        M.top_s_gpio = v;
        return true;
    case NVT_CG_CLK_EN1:
        cg_writes++;
        if (M.cg_en1 & ~v)
            illegal = "gated a clock that was running";
        M.cg_en1 = v;
        return true;
    case NVT_ADC_CTRL:
        adc_writes++;
        if (M.adc_ctrl & ~v)
            illegal = "cleared an ADC control bit that was set";
        M.adc_ctrl = v;
        return true;
    }

    efuse_writes++;
    switch (addr) {
    case NVT_EFUSE + EFUSE_MODE:
        /* efuse_open()'s first argument, bit 0, selects programming */
        if (v)
            illegal = "eFuse taken out of read mode";
        M.efuse_mode = v;
        return true;
    case NVT_EFUSE + EFUSE_ROW:
        if (v && (v & ~0x1fu) != (chip_generation == CHIP_NA51103 ? 0x1800 : 0))
            illegal = "eFuse row read in the wrong mode";
        M.efuse_row = v;
        return true;
    case NVT_EFUSE + EFUSE_CTRL:
        if ((v & 0x10) && !(M.efuse_ctrl & 1))
            illegal = "eFuse read triggered while closed";
        if ((v & 0x10) && M.efuse_mode)
            illegal = "eFuse triggered outside read mode";
        /* the trigger clears itself, which the SDK does not count on here */
        M.efuse_ctrl = chip_generation == CHIP_NA51103 ? v : v & ~0x10u;
        M.efuse_sts = (M.efuse_sts & ~1u) | (v & 1);
        if (v & 0x10)
            M.pending = 3;
        return true;
    case NVT_EFUSE + EFUSE_STS:
        M.efuse_sts &= ~(v & 2); /* write-one-to-clear */
        return true;
    }
    return false;
}

bool mem_reg_wide(uintptr_t addr, uint32_t *data, enum REG_OPS op) {
    const bool wide = (uint64_t)addr >> 32;
    if ((chip_generation == CHIP_NA51103) != wide)
        illegal = "another die's eFuse";
    return mem_reg(wide ? addr - 0x2F0630000 + NVT_EFUSE : addr, data,
                   op);
}

/* The rest of novatek.c's externals. disable_printk() is not optional: the
 * real one silences the host's kernel log if this ever runs as root. */
bool line_from_file(const char *filename, const char *re, char *buf, size_t n) {
    (void)re;
    const char *ans = NULL;
    int i;
    char leaf[8];
    if (!strcmp(filename, "/proc/device-tree/model"))
        ans = dt_model;
    else if (!strcmp(filename, "/proc/nvt_info/nvt_pinmux/chip_id"))
        ans = pinmux_chip_id;
    else if (sscanf(filename, "/sys/class/thermal/thermal_zone%d/%7s", &i,
                    leaf) == 2 &&
             i >= 0 && i < 4 && zone[i].type)
        ans = !strcmp(leaf, "type") ? zone[i].type : zone[i].temp;
    if (!ans)
        return false;
    snprintf(buf, n, "%s", ans);
    return true;
}
void disable_printk(void) {}
void restore_printk(void) {}
int chip_generation;
char chip_name[128];

static bool efuse_closed(void) {
    return !(M.efuse_ctrl & 0x11) && !(M.efuse_sts & 1) && M.efuse_row == 0;
}

/* ---- a device tree on disk, as /proc/device-tree exports one ---------- */

static char dt_root[64];

/* A property of big-endian cells, creating the node's directories. A
 * fixture that cannot be written is a failure, not a crash. */
static void dt_prop(const char *node, const char *prop, const uint32_t *cells,
                    int n) {
    char path[256];
    if (!dt_root[0]) {
        failures++;
        return;
    }
    snprintf(path, sizeof path, "%s/%s", dt_root, node);
    for (char *p = path + strlen(dt_root) + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            mkdir(path, 0755);
            *p = '/';
        }
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/%s/%s", dt_root, node, prop);
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "novatek_test: cannot write %s\n", path);
        failures++;
        return;
    }
    for (int i = 0; i < n; i++) {
        const unsigned char b[4] = {cells[i] >> 24, cells[i] >> 16,
                                    cells[i] >> 8, cells[i]};
        if (fwrite(b, 1, sizeof b, f) != sizeof b)
            failures++;
    }
    if (fclose(f))
        failures++;
}

/* Removes the tree, if one was made. */
static void dt_remove(void) {
    if (!dt_root[0])
        return;
    char cmd[96];
    snprintf(cmd, sizeof cmd, "rm -rf %s", dt_root);
    if (system(cmd))
        failures++;
    dt_root[0] = 0;
}

static void dt_fresh(void) {
    dt_remove();
    char tmpl[] = "/tmp/novatek_test.XXXXXX";
    if (!mkdtemp(tmpl)) {
        fprintf(stderr, "novatek_test: mkdtemp failed\n");
        failures++;
        nvt_dt = "/nonexistent";
        return;
    }
    snprintf(dt_root, sizeof dt_root, "%s", tmpl);
    nvt_dt = dt_root;
    nvt_mtd_dev = nvt_mtd_sys = "/nonexistent";
    const uint32_t one = 1;
    dt_prop(".", "#address-cells", &one, 1);
    dt_prop(".", "#size-cells", &one, 1);
}

/* The flash's partitions, as files under the tree: dt_root/mtd<N> for
 * /dev/mtd<N>, dt_root/sys/mtd<N>/offset for sysfs. */
static char mtd_dev[80], mtd_sys[80];

static void mtd_fixture(void) {
    snprintf(mtd_dev, sizeof mtd_dev, "%s/mtd", dt_root);
    snprintf(mtd_sys, sizeof mtd_sys, "%s/sys", dt_root);
    nvt_mtd_dev = mtd_dev;
    nvt_mtd_sys = mtd_sys;
}

/* Partition `n`'s image: zeros, and `banner` at `at` if given. Nothing is
 * written without a tree to write it in. */
static void mtd_file(int n, const char *banner, long at) {
    if (!dt_root[0]) {
        failures++;
        return;
    }
    mtd_fixture();
    char path[96];
    snprintf(path, sizeof path, "%s%d", mtd_dev, n);
    FILE *f = fopen(path, "wb");
    if (!f) {
        failures++;
        return;
    }
    static char zeros[128 * 1024];
    if (fwrite(zeros, 1, sizeof zeros, f) != sizeof zeros)
        failures++;
    if (banner && (fseek(f, at, SEEK_SET) ||
                   fwrite(banner, 1, strlen(banner), f) != strlen(banner)))
        failures++;
    if (fclose(f))
        failures++;
}

static void loader_file(const char *banner, long at) { mtd_file(0, banner, at); }

/* Partition `n`'s offset in sysfs. */
static void mtd_offset(int n, const char *offset) {
    if (!dt_root[0]) {
        failures++;
        return;
    }
    mtd_fixture();
    char path[128];
    snprintf(path, sizeof path, "%s", mtd_sys);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/mtd%d", mtd_sys, n);
    mkdir(path, 0755);
    snprintf(path, sizeof path, "%s/mtd%d/offset", mtd_sys, n);
    FILE *f = fopen(path, "w");
    if (!f || fputs(offset, f) < 0)
        failures++;
    if (f && fclose(f))
        failures++;
}

/* What the ID path names an NA51089 as, on the tree built so far. */
static const char *na51089_name(void) {
    pinmux_chip_id = "7021";
    chip_name[0] = 0;
    CHECK(nvt_get_chip_id());
    CHECK(chip_generation == CHIP_NA51089);
    pinmux_chip_id = NULL;
    return chip_name;
}

/* (code - trim) * 1.319 + 30, NA51084 and NA51089 */
static bool near(float t, int code, int trim) {
    return fabsf(t - ((code - trim) * 1.319f + 30)) < 0.01f;
}

/* (code - trim) * 1.3 + 30, NA51055 */
static bool near55(float t, int code, int trim) {
    return fabsf(t - ((code - trim) * 1.3f + 30)) < 0.01f;
}

/* The IPG-N2-WE2 as it was read with its first sensor streaming. */
static void two_lens(void) {
    fresh();
    M.top_sensor = 0x105;
    M.top_s_gpio = 0x1E7E;
    M.s_gpio_data = 0x1C0;
    M.cg_en0 = 0x04016296;
    top_writes = 0;
}

static void check_second_sensor_clock(void) {
    two_lens();
    CHECK(nvt_sn2_clock_on());
    CHECK(M.top_sensor == 0x00101105 && M.top_s_gpio == 0x1E7C);
    CHECK(nvt_sn2_clock_on() && top_writes == 2);
    nvt_hal_cleanup();
    CHECK(M.top_sensor == 0x105 && M.top_s_gpio == 0x1E7E);
    nvt_hal_cleanup();
    CHECK(top_writes == 4);

    /* S_GPIO1 driven, or high: a reset pin, left alone. */
    two_lens();
    M.s_gpio_dir = 2;
    CHECK(!nvt_sn2_clock_on() && !top_writes);
    two_lens();
    M.s_gpio_data |= 2;
    CHECK(!nvt_sn2_clock_on() && !top_writes);

    /* No first clock to pass on. */
    two_lens();
    M.top_sensor = 0;
    CHECK(!nvt_sn2_clock_on() && !top_writes);
    two_lens();
    M.cg_en0 &= ~NVT_CG_SIE_MCLK;
    CHECK(!nvt_sn2_clock_on() && !top_writes);

    /* The pad is another function's. */
    two_lens();
    M.top_s_gpio &= ~2u;
    CHECK(!nvt_sn2_clock_on() && !top_writes);

    /* The video pipeline's own clock is used, and kept. */
    two_lens();
    M.top_sensor = 0x00101105;
    M.top_s_gpio &= ~2u;
    CHECK(nvt_sn2_clock_on());
    nvt_hal_cleanup();
    CHECK(!top_writes);

    two_lens();
    mmio_fails = true;
    CHECK(!nvt_sn2_clock_on());
}

static bool die_id_is(const char *want) {
    char id[32] = "";
    const bool ok = novatek_get_die_id(id, sizeof id);
    return want ? ok && !strcmp(id, want) : !ok;
}

static void uid_file(const char *text) {
    static char path[96];
    snprintf(path, sizeof path, "%s/otp_trim", dt_root);
    FILE *f = fopen(path, "w");
    if (!f || fputs(text, f) < 0)
        failures++;
    if (f && fclose(f))
        failures++;
    nvt_uid_proc = path;
}

static void check_die_id(void) {
    /* The lab NT98566: lot 14 17 17 20 22 10, wafer 23, x 18, y 43. */
    static const uint32_t row0 = 0x9651144E, row1 = 0x002B2572;
    static const int dies[] = {CHIP_NA51055, CHIP_NA51084, CHIP_NA51089,
                               CHIP_NA51103};
    static const int others[] = {CHIP_NA51023, CHIP_NA51090, 0};

    for (int i = 0; i < 4; i++) {
        fresh();
        chip_generation = dies[i];
        M.fuse[0xA] = row0;
        M.fuse[0xB] = row1;
        CHECK(die_id_is("0000d82bce774382"));
        CHECK(efuse_closed() && !illegal);
    }
    for (int i = 0; i < 3; i++) {
        fresh();
        chip_generation = others[i];
        M.fuse[0xA] = row0;
        CHECK(die_id_is(NULL) && !mmio_calls);
    }

    fresh();
    CHECK(die_id_is(NULL));
    fresh();
    M.fuse[0xA] = row0;
    M.fuse[0xB] = row1;
    M.efuse_ctrl = 1;
    CHECK(die_id_is(NULL) && !efuse_writes);
    fresh();
    mmio_fails = true;
    CHECK(die_id_is(NULL));

    /* The kernel's file, where there is one, is the only answer. */
    dt_fresh();
    fresh();
    M.fuse[0xA] = row0;
    chip_generation = CHIP_NA51103;
    uid_file("0000d82bce774382\n");
    CHECK(die_id_is("0000d82bce774382"));
    char small[16];
    CHECK(!novatek_get_die_id(small, sizeof small));
    chip_generation = CHIP_NA51089;
    uid_file("0000000000000000\n");
    CHECK(die_id_is(NULL));
    uid_file("\nUsage\n\necho [command] > efuse_op\n");
    CHECK(die_id_is(NULL));
    uid_file("");
    CHECK(die_id_is(NULL));
    CHECK(!mmio_calls);
    dt_remove();
}

int main(void) {
    /* No test reads the host's own flash. */
    nvt_mtd_dev = nvt_mtd_sys = "/nonexistent";
    /* novatek_setup_hal() is what installs the reader, so go through it. */
    fresh();
    novatek_setup_hal();
    CHECK(hal_temperature == nvt_get_temp);
    CHECK(hal_sensor_buses == nvt_sensor_buses);
    check_second_sensor_clock();
    check_die_id();
    fresh();

    /* The lab camera: ADC gated and idle, trim 0xE4 fused. Started as the
     * RTOS side starts it, read, eFuse left closed: 78.80 degC. */
    float t = hal_temperature();
    CHECK(near(t, 265, 228));
    CHECK(M.cg_en1 == (0xB0440FF1 | NVT_CG_ADC));
    CHECK(M.adc_ctrl == 0x5080F008);
    CHECK(efuse_closed());
    CHECK(illegal == NULL);

    /* A second read touches neither the clock nor the ADC, and the trim is
     * not read again: every sequence is a window on the kernel's readers. */
    cg_writes = adc_writes = efuse_writes = 0;
    t = hal_temperature();
    CHECK(near(t, 265, 228));
    CHECK(cg_writes == 0 && adc_writes == 0 && efuse_writes == 0);

    /* An ADC someone else runs is read, not reconfigured: the vendor driver
     * leaves clkdiv 1 and all four channels continuous. */
    fresh();
    M.cg_en1 |= NVT_CG_ADC;
    M.adc_ctrl = 0x5080100F;
    t = nvt_get_temp();
    CHECK(near(t, 265, 228));
    CHECK(cg_writes == 0 && adc_writes == 0);
    CHECK(illegal == NULL);

    /* Converting but with channel 3 one-shot: only ain3_mode is added. */
    fresh();
    M.cg_en1 |= NVT_CG_ADC;
    M.adc_ctrl = 0x50801007;
    t = nvt_get_temp();
    CHECK(near(t, 265, 228));
    CHECK(M.adc_ctrl == 0x5080100F);
    CHECK(illegal == NULL);

    /* An unfused die gets nvt_adc's default. */
    fresh();
    M.fuse[6] = 0;
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));

    /* The first copy invalidated (bit 14): the second one is used. */
    fresh();
    M.fuse[6] = (0x80E0u << 16) | 0xC0E4;
    CHECK(near(nvt_get_temp(), 265, 0xE0));

    /* Neither copy good: the default, not a stray 14-bit value. */
    fresh();
    M.fuse[6] = (0xC0E0u << 16) | 0x40E4;
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));

    /* The kernel mid-sequence: the controller is left alone entirely, and
     * the reading falls back to the default trim rather than failing -- for
     * this call only. Once the kernel is done, the fused trim is read. */
    fresh();
    M.efuse_ctrl = 1;
    M.efuse_sts |= 1;
    t = nvt_get_temp();
    CHECK(near(t, 265, NVT_DEFAULT_TRIM));
    CHECK(efuse_writes == 0);
    M.efuse_ctrl = 0;
    M.efuse_sts &= ~1u;
    CHECK(near(nvt_get_temp(), 265, 228));

    /* A read-done bit someone left standing, with their row still in DATA:
     * that word is not row 6, and must not be taken for it. */
    fresh();
    M.efuse_sts |= 2;
    M.efuse_data = 0x00008007; /* row 7, IDDQ: a "valid" trim of 7 */
    CHECK(near(nvt_get_temp(), 265, 228));
    CHECK(illegal == NULL);

    /* Two reads that disagree are someone else's sequence interleaved with
     * ours: no calibration rather than the wrong one. */
    fresh();
    M.second_read = 0x000080F0;
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));
    CHECK(M.reads_of_row6 == 2);
    M.second_read = 0;
    CHECK(near(nvt_get_temp(), 265, 228));

    /* An unfused die is an answer, not a failure: kept like a fused one. */
    fresh();
    M.fuse[6] = 0;
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));
    efuse_writes = 0;
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));
    CHECK(efuse_writes == 0);

    /* The kernel carries nvt_adc (OpenIPC/firmware#2950, with the units of
     * OpenIPC/linux#323): its zone is read, and no register is touched. */
    fresh();
    zone[0].type = "nvt_thermal";
    zone[0].temp = "47147";
    CHECK(fabsf(nvt_get_temp() - 47.147f) < 0.001f);
    CHECK(mmio_calls == 0);

    /* The vendor's own kernel, in whole degrees. */
    zone[0].temp = "52";
    CHECK(nvt_get_temp() == 52.0f);
    CHECK(mmio_calls == 0);

    /* Below zero either way: nvt_adc's millidegrees nearest 0 on NA51089
     * are -337 and 982, both outside the whole-degree window. */
    zone[0].temp = "-337";
    CHECK(fabsf(nvt_get_temp() + 0.337f) < 0.001f);
    zone[0].temp = "-12";
    CHECK(nvt_get_temp() == -12.0f);

    /* A gap in the numbering: a driver that unregistered its zone. */
    fresh();
    zone[1].type = "nvt_thermal";
    zone[1].temp = "45828";
    CHECK(fabsf(nvt_get_temp() - 45.828f) < 0.001f);
    CHECK(mmio_calls == 0);

    /* Found by type, not by number. */
    fresh();
    zone[0].type = "cpu_thermal";
    zone[0].temp = "99000";
    zone[1].type = "nvt_thermal";
    zone[1].temp = "45828";
    CHECK(fabsf(nvt_get_temp() - 45.828f) < 0.001f);
    CHECK(mmio_calls == 0);

    /* The zone is there but will not read: no reading, and still no
     * register -- the ADC and the eFuse are the kernel's. */
    fresh();
    zone[0].type = "nvt_thermal";
    CHECK(isnan(nvt_get_temp()));
    CHECK(mmio_calls == 0);

    /* Some other zone only: the registers, as with none. */
    fresh();
    zone[0].type = "cpu_thermal";
    zone[0].temp = "99000";
    CHECK(near(nvt_get_temp(), 265, 228));

    /* /dev/mem withheld and no nvt_adc: some other zone if there is one,
     * else no reading. */
    fresh();
    mmio_fails = true;
    zone[0].type = "cpu_thermal";
    zone[0].temp = "66000";
    CHECK(nvt_get_temp() == 66.0f);
    zone[0].type = NULL;
    CHECK(isnan(nvt_get_temp()));

    /* A kernel without nvt_pinmux: the device tree names the die, and that
     * is enough to install the direct reader. */
    fresh();
    chip_generation = 0;
    dt_model = "NA51089";
    char name[128] = "";
    CHECK(novatek_detect_cpu(name));
    CHECK(!strcmp(name, "NA51089"));
    CHECK(chip_generation == CHIP_NA51089);
    hal_temperature = NULL;
    novatek_setup_hal();
    CHECK(hal_temperature == nvt_get_temp);

    /* A converter that never produces a sample is no reading. */
    fresh();
    M.code = 0;
    CHECK(isnan(nvt_get_temp()));

    /* NA51084 shares NA51089's formula and default; the SDK's default trim
     * is even named for the NT98528. */
    fresh();
    chip_generation = CHIP_NA51084;
    hal_temperature = NULL;
    novatek_setup_hal();
    CHECK(hal_temperature == nvt_get_temp);
    CHECK(near(hal_temperature(), 265, 228));
    M.fuse[6] = 0;
    nvt_trim = -1; /* another die, so another process */
    CHECK(near(nvt_get_temp(), 265, NVT_DEFAULT_TRIM));

    /* NA51055 has its own slope and default: 1.3 degC per code, trim 259. */
    fresh();
    chip_generation = CHIP_NA51055;
    hal_temperature = NULL;
    novatek_setup_hal();
    CHECK(hal_temperature == nvt_get_temp);
    CHECK(near55(hal_temperature(), 265, 228));
    M.fuse[6] = 0;
    nvt_trim = -1;
    CHECK(near55(nvt_get_temp(), 265, NA51055_DEFAULT_TRIM));
    CHECK(illegal == NULL);

    /* Their device-tree names set the ID as NA51089's does. */
    fresh();
    chip_generation = 0;
    dt_model = "NA51084";
    CHECK(novatek_detect_cpu(name));
    CHECK(chip_generation == CHIP_NA51084);
    fresh();
    chip_generation = 0;
    dt_model = "NA51055";
    CHECK(novatek_detect_cpu(name));
    CHECK(chip_generation == CHIP_NA51055);

    /* Every other die keeps the sysfs reader, if the host even has a
     * thermal zone: NA51090's peripherals sit at 0x2F0000000 (novatek.h),
     * NA51023's TOP at 0xC0000000, and NA51103 is in no SDK we have. */
    const int others[] = {CHIP_NA51090, CHIP_NA51103, CHIP_NA51023};
    for (unsigned i = 0; i < sizeof others / sizeof *others; i++) {
        fresh();
        chip_generation = others[i];
        hal_temperature = NULL;
        novatek_setup_hal();
        CHECK(hal_temperature != nvt_get_temp);
    }

    /* Their zone is read in whichever unit its driver uses. */
    fresh();
    zone[0].type = "thermal";
    zone[0].temp = "66";
    CHECK(novatek_get_temp() == 66.0f);
    zone[0].temp = "45000";
    CHECK(novatek_get_temp() == 45.0f);
    zone[0].type = NULL;
    CHECK(isnan(novatek_get_temp()));

    /* NT98562 against NT98566: the same die, told apart by the DRAM in the
     * package. The trees below are the vendor's, as the owners' flash dumps
     * carry them. */
    const uint32_t one = 1, two = 2;

    /* The Tapo C320WS's NT98562MOG and a Xiongmai NT98562: U-Boot's table
     * says 64 MB, the kernel has 32 of it and HDAL the rest. */
    dt_fresh();
    dt_prop("nvt_memory_cfg", "#address-cells", &one, 1);
    dt_prop("nvt_memory_cfg", "#size-cells", &one, 1);
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x4000000}, 2);
    dt_prop("memory", "reg", (uint32_t[]){0, 0x2000000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98562"));

    /* A 128 MB NT98566 (a Dahua's: the kernel 71 MB of it), and a board
     * whose table says 256 MB. */
    dt_fresh();
    dt_prop("nvt_memory_cfg", "#address-cells", &one, 1);
    dt_prop("nvt_memory_cfg", "#size-cells", &one, 1);
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x8000000}, 2);
    dt_prop("memory", "reg", (uint32_t[]){0, 0x4700000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98566"));
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x10000000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98566"));

    /* No U-Boot table: Linux's part and HDAL's pool are not added up -- a
     * range listed twice or one missing would name the wrong part -- so the
     * name stays NT98566. */
    dt_fresh();
    dt_prop("memory", "reg", (uint32_t[]){0, 0x2000000}, 2);
    dt_prop("hdal-memory", "#address-cells", &one, 1);
    dt_prop("hdal-memory", "#size-cells", &one, 1);
    dt_prop("hdal-memory/media", "reg", (uint32_t[]){0x2000000, 0x2000000},
            2);
    CHECK(!strcmp(na51089_name(), "NT98566"));

    /* A table with no cell counts of its own takes the root's, as Linux
     * reads it: one address cell and one size cell here. */
    dt_fresh();
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x4000000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98562"));

    /* Two-cell addresses and sizes, four banks: 4 x 16 MB is 64 MB, the
     * longest table read (64 bytes), whole. */
    dt_fresh();
    dt_prop("nvt_memory_cfg", "#address-cells", &two, 1);
    dt_prop("nvt_memory_cfg", "#size-cells", &two, 1);
    dt_prop("nvt_memory_cfg/dram", "reg",
            (uint32_t[]){0, 0, 0, 0x1000000, 0, 0x1000000, 0, 0x1000000, 0,
                         0x2000000, 0, 0x1000000, 0, 0x3000000, 0, 0x1000000},
            16);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    /* A fifth bank is past what is read: no size, not a partial one. */
    dt_prop("nvt_memory_cfg/dram", "reg",
            (uint32_t[]){0, 0, 0, 0x1000000, 0, 0x1000000, 0, 0x1000000, 0,
                         0x2000000, 0, 0x1000000, 0, 0x3000000, 0, 0x1000000,
                         0, 0x4000000, 0, 0x100000},
            20);
    CHECK(!strcmp(na51089_name(), "NT98566"));
    /* A size cell above 4 GB is not mistaken for a small one. */
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0, 1, 0x2000000},
            4);
    CHECK(!strcmp(na51089_name(), "NT98566"));

    /* The kernel's part alone is not the package: 32 MB of a 128 MB one is
     * what an NT98566 hands Linux. With no size, the name stays NT98566. */
    dt_fresh();
    dt_prop("memory", "reg", (uint32_t[]){0, 0x2000000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98566"));
    /* A reg that is not whole entries is no size either. */
    dt_prop("nvt_memory_cfg", "#address-cells", &one, 1);
    dt_prop("nvt_memory_cfg", "#size-cells", &one, 1);
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0x4000000}, 1);
    CHECK(!strcmp(na51089_name(), "NT98566"));
    nvt_dt = "/nonexistent";
    CHECK(!strcmp(na51089_name(), "NT98566"));

    /* The loader's banner names the part, whatever the DRAM says: an
     * NT98560's DRAM is outside the package, 256 MB on a Zenotech board
     * (and could be 64), and only the banner tells it from the others. */
    dt_fresh();
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x10000000}, 2);
    loader_file("\x01" "560_DRAM1_933_2048Mb", 29407);
    CHECK(!strcmp(na51089_name(), "NT98560"));
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x4000000}, 2);
    CHECK(!strcmp(na51089_name(), "NT98560"));
    loader_file("562_DRAM1_666_512Mb", 26262);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    loader_file("566_DRAM1_933_1024Mb", 0);
    CHECK(!strcmp(na51089_name(), "NT98566"));
    /* Past the 64 KB read, another number, or none: the DRAM decides. */
    loader_file("560_DRAM1_933_2048Mb", 70000);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    loader_file("528_DRAM1_933_1024Mb", 100);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    loader_file(NULL, 0);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    /* A fragment is no banner; the whole one after it is. */
    loader_file("560_DRAM", 100);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    mtd_file(0, "560_DRAM1_9", 100);
    CHECK(!strcmp(na51089_name(), "NT98562"));
    mtd_file(0, "560_DRAM....566_DRAM1_933_1024Mb", 100);
    CHECK(!strcmp(na51089_name(), "NT98566"));

    /* The loader is the partition at offset 0, whatever its number: here
     * mtd0 is a partition further in and mtd1 starts the flash. */
    loader_file(NULL, 0);
    mtd_file(1, "560_DRAM1_933_2048Mb", 27905);
    mtd_offset(0, "262144\n");
    mtd_offset(1, "0\n");
    CHECK(!strcmp(na51089_name(), "NT98560"));

    /* A kernel with no nvt_pinmux names the die in its model; the loader
     * still names the part. */
    dt_model = "NA51089";
    chip_name[0] = 0;
    CHECK(novatek_detect_cpu(chip_name) && !strcmp(chip_name, "NT98560"));
    CHECK(chip_generation == CHIP_NA51089);
    nvt_mtd_dev = nvt_mtd_sys = "/nonexistent";
    chip_name[0] = 0;
    CHECK(novatek_detect_cpu(chip_name) && !strcmp(chip_name, "NA51089"));
    dt_model = NULL;

    /* The other dies keep their names whatever the DRAM. */
    pinmux_chip_id = "5021";
    nvt_dt = dt_root;
    dt_prop("nvt_memory_cfg/dram", "reg", (uint32_t[]){0, 0x4000000}, 2);
    CHECK(nvt_get_chip_id() && !strcmp(chip_name, "NT98528"));
    pinmux_chip_id = NULL;
    dt_remove();

    if (failures)
        fprintf(stderr, "novatek_test: %d failure(s)\n", failures);
    else
        printf("novatek_test: ok\n");
    return failures ? 1 : 0;
}
