#include "hal/novatek.h"

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "chipid.h"
#include "hal/common.h"
#include "tools.h"

static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char ssens_addrs[] = {0x60, 0};
static unsigned char omni_addrs[] = {0x6c, 0};
static unsigned char onsemi_addrs[] = {0x20, 0};
static unsigned char gc_addrs[] = {0x6e, 0};
static unsigned char tp_addrs[] = {0x88, 0};

static sensor_addr_t novatek_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},     {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs}, {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, gc_addrs}, {SENSOR_TECHPOINT, tp_addrs},
    {0, NULL}};

/* Where the device tree is read from; the test points it at a tree of its
 * own. */
static const char *nvt_dt = "/proc/device-tree";

/* A big-endian device-tree cell. */
static uint32_t nvt_be32(const unsigned char *b) {
    return (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
}

/* All the DRAM in the package, in bytes, or 0 if the device tree does not
 * say. MemTotal is no measure of it: the kernel is given only part, 25 to
 * 86 MB of a 128 MB package, and HDAL's pool is outside it. The vendor
 * U-Boot's memory table, nvt_memory_cfg/dram, holds the whole of it, and is
 * what OpenIPC's load_novatek reads to tell 64 MB from 128 MB. Only that
 * table is taken: adding up the kernel's memory nodes and HDAL's pool
 * instead could count a range twice or miss one, and a wrong total is worse
 * than none. Its cells are counted as nvt_memory_cfg says, or else its
 * parent, the root, as Linux reads them (the spec's 2 and 1 when neither
 * does), and every entry's size is added. */
static uint64_t nvt_dram_bytes(void) {
    unsigned cells[2] = {2, 1};
    static const char *const names[2] = {"#address-cells", "#size-cells"};
    char path[256];
    unsigned char reg[4 * 16 + 1]; /* four 2+2-cell entries, and one byte to
                                      tell a longer property */
    for (int i = 0; i < 2; i++)
        for (int up = 0; up < 2; up++) {
            snprintf(path, sizeof(path), "%s/%s%s", nvt_dt,
                     up ? "" : "nvt_memory_cfg/", names[i]);
            FILE *f = fopen(path, "rb");
            if (!f)
                continue;
            const bool got = fread(reg, 1, 4, f) == 4;
            fclose(f);
            if (got) {
                cells[i] = nvt_be32(reg);
                break;
            }
        }
    const unsigned ac = cells[0], sc = cells[1];
    if (ac > 2 || sc < 1 || sc > 2)
        return 0;
    snprintf(path, sizeof(path), "%s/nvt_memory_cfg/dram/reg", nvt_dt);
    FILE *f = fopen(path, "rb");
    if (!f)
        return 0;
    const size_t n = fread(reg, 1, sizeof(reg), f);
    fclose(f);
    const size_t entry = (ac + sc) * 4;
    if (!n || n == sizeof(reg) || n % entry)
        return 0;
    uint64_t sum = 0;
    for (const unsigned char *p = reg; p < reg + n; p += entry) {
        uint64_t size = 0;
        for (const unsigned char *c = p + ac * 4; c < p + entry; c += 4)
            size = size << 32 | nvt_be32(c);
        sum += size;
    }
    return sum;
}

/* Where the flash's partitions are found; the test points them at files
 * of its own. */
static const char *nvt_mtd_sys = "/sys/class/mtd", *nvt_mtd_dev = "/dev/mtd";

/* The MTD partition that starts the flash, where the loader is: by its
 * offset, since a partition's number says nothing of where it lies (a
 * layout may list another first). mtd0 when sysfs gives no offsets. */
static int nvt_loader_mtd(void) {
    for (int i = 0; i < 16; i++) {
        char path[96], line[24];
        snprintf(path, sizeof(path), "%s/mtd%d/offset", nvt_mtd_sys, i);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        const bool start = fgets(line, sizeof(line), f) && line[0] == '0' &&
                           !strtoull(line, NULL, 0);
        fclose(f);
        if (start)
            return i;
    }
    return 0;
}

/* The part the Novatek loader at the start of the flash was built for, as
 * its banner names it, or NULL. The loader brings the DRAM up and is built
 * per part: "560_DRAM1_933_2048Mb", "562_DRAM1_666_512Mb",
 * "566_DRAM1_933_1024Mb", some 26 to 30 KB in, in vendor flash and in
 * OpenIPC's own u-boot-nt9856x images alike. It is the one place that
 * names NT98560, whose DRAM is outside the package and any size. Only the
 * whole form is taken -- 56N_DRAM<d>_<clock>_<size>Mb -- so a fragment of
 * one is passed over. */
static const char *nvt_loader_part(void) {
    enum { SPAN = 64 * 1024 };
    char path[96];
    snprintf(path, sizeof(path), "%s%d", nvt_mtd_dev, nvt_loader_mtd());
    const int fd = open(path, O_RDONLY);
    if (fd < 0)
        return NULL;
    char *buf = malloc(SPAN + 1);
    ssize_t n = 0;
    while (buf && n < SPAN) {
        const ssize_t r = read(fd, buf + n, SPAN - n);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0)
            break;
        n += r;
    }
    close(fd);
    const char *part = NULL;
    if (buf)
        buf[n] = 0;
    for (ssize_t i = 0; buf && i + 8 <= n && !part; i++) {
        unsigned clock, mbit;
        char d, mb[3];
        if (buf[i] != '5' || buf[i + 1] != '6' ||
            sscanf(buf + i + 3, "_DRAM%c_%u_%u%2[Mb]", &d, &clock, &mbit,
                   mb) != 4 ||
            d < '0' || d > '9' || strcmp(mb, "Mb"))
            continue;
        switch (buf[i + 2]) {
        case '0':
            part = "NT98560";
            break;
        case '2':
            part = "NT98562";
            break;
        case '6':
            part = "NT98566";
            break;
        }
    }
    free(buf);
    return part;
}

static bool nvt_get_chip_id() {
    char buf[8];

    /* The TOP block's chip-ID word, which is what tells the pad-mux table and
     * the GPIO controller which SoC this is. Set for every ID the kernel hands
     * over, named or not: a part with no table gets no table, which
     * padmux_ops() says rather than guessing one. */
    if (line_from_file("/proc/nvt_info/nvt_pinmux/chip_id", "(.+)", buf,
                       sizeof(buf))) {
        chip_generation = (uint16_t)strtol(buf, NULL, 16);
    } else {
#if defined(__mips__)
        /* NA51023's 4.1 kernel predates nvt_pinmux. Its TOP block is
         * NA51089's at 0xC0000000 instead of 0xF0000000, and the vendor
         * firmware's drv_init() aborts unless TOP+0xF0 [31:16] is 0x6E19.
         * Only that value is taken: this is a refinement, the device-tree
         * model below still names the die on a kernel that withholds
         * /dev/mem. */
        uint32_t reg;
        if (!mem_reg(0xC0010000 + TOP_VERSION_REG_OFS, &reg, OP_READ) ||
            (reg >> 16) != CHIP_NA51023)
            return false;
        chip_generation = CHIP_NA51023;
#else
        return false;
#endif
    }

    /* The ID names the die, not the part. The dies with no name below
     * (NA51055, NA51090) are named by the device tree. */
    const char *name;
    switch (chip_generation) {
    case CHIP_NA51023:
        /* One ID for the NT96672 dashcam part and the NT9851x camera parts;
         * nothing in the BSP tells them apart, so the die is the name. */
        name = "NA51023";
        break;
    case CHIP_NA51084:
        /* u-boot's NA51084 code drives the "_528_" clock registers and allows
         * 1200 MHz only on an NT98529, told apart by OTP. */
        name = "NT98528";
        break;
    case CHIP_NA51089: {
        /* NT98560, NT98562 and NT98566 are all NA51089 and differ in an
         * eFuse package word whose decoding is not in the SDK. The loader's
         * banner names the part. Without it, the DRAM inside the package
         * does for two of them, 64 MB of DDR2 against 128 MB of DDR3 (an
         * NT98560's is outside and could be either). When neither says,
         * the name stays NT98566, what ipctool has always said, rather than
         * a guess from MemTotal. */
        name = nvt_loader_part();
        if (!name) {
            const uint64_t dram = nvt_dram_bytes();
            name = dram && dram <= 64 << 20 ? "NT98562" : "NT98566";
        }
        break;
    }
    case CHIP_NA51103:
        name = "NT98332G";
        break;
    default:
        return false;
    }
    strcpy(chip_name, name);
    return true;
}

bool novatek_detect_cpu(char *chip_name) {
    char buf[256];

    if(nvt_get_chip_id())
        return true;

    if (!line_from_file("/proc/device-tree/model", "Novatek ([A-Z]+[0-9]+)",
                        buf, sizeof(buf))) {
        /* NA51055 has a pad table and no part name the ID can give; with
         * no device-tree model either, the die is the name. */
        if (chip_generation != CHIP_NA51055)
            return false;
        strcpy(buf, "NA51055");
    }
    /* A kernel with no nvt_pinmux still names the die in its model, and the
     * temperature reader keys on the ID. */
    if (!strcmp(buf, "NA51089")) {
        chip_generation = CHIP_NA51089;
        /* The die is all the model says; the loader can name the part. */
        const char *part = nvt_loader_part();
        if (part)
            strcpy(buf, part);
    }
    else if (!strcmp(buf, "NA51084"))
        chip_generation = CHIP_NA51084;
    else if (!strcmp(buf, "NA51055"))
        chip_generation = CHIP_NA51055;

    strcpy(chip_name, buf);

    return true;
}

static unsigned long novatek_media_mem() {
    char buf[256];

    if (!line_from_file("/proc/hdal/comm/info",
                        "DDR[0-9]:.+size = ([0-9A-Fx]+)", buf, sizeof(buf)))
        return 0;
    return strtoul(buf, NULL, 16) / 1024;
}

unsigned long novatek_totalmem(unsigned long *media_mem) {
    *media_mem = novatek_media_mem();
    return *media_mem + kernel_mem();
}

/* A thermal zone in either unit. The vendor nvt_adc driver reports whole
 * degrees; OpenIPC's reports the millidegrees the sysfs ABI promises
 * (OpenIPC/linux#323). A die reads -40..125 degC, so whole degrees stay inside
 * [-100, 200], and nvt_adc's millidegrees -- 30000 + k * 1319, or k * 1300 on
 * NA51055 -- land in there only at 100: an NA51055 at 0.1 degC. */
static float zone_celsius(const char *path) {
    char buf[16], *end;
    if (!line_from_file(path, "(-?[0-9]+)", buf, sizeof(buf)))
        return NAN;
    const long v = strtol(buf, &end, 10);
    if (end == buf)
        return NAN;
    return v < -100 || v > 200 ? v / 1000.0f : v;
}

float novatek_get_temp() {
    return zone_celsius("/sys/class/thermal/thermal_zone0/temp");
}

/* nvt_adc's own zone, by type rather than by number. Where the kernel has
 * it, the ADC and the eFuse are the kernel's: it read the trim once, at
 * probe, under the semaphore that also orders the encoder's eFuse check
 * (kdrv_h26x calls it from kdrv_videoenc_set), and the register path below
 * cannot take that semaphore. So with the zone there, no register is read.
 * The scan steps over missing numbers: a driver that unregisters its zone
 * leaves a gap. */
static bool nvt_zone_temp(float *t) {
    char path[64], type[32];
    for (int i = 0; i < 16; i++) {
        snprintf(path, sizeof(path), "/sys/class/thermal/thermal_zone%d/type",
                 i);
        if (!line_from_file(path, "([a-z0-9_]+)", type, sizeof(type)))
            continue;
        if (!strcmp(type, "nvt_thermal")) {
            snprintf(path, sizeof(path),
                     "/sys/class/thermal/thermal_zone%d/temp", i);
            *t = zone_celsius(path);
            return true;
        }
    }
    return false;
}

/* The die thermometer of NA51055, NA51084 and NA51089 -- one SAR ADC, clock
 * gate and eFuse block at the same addresses on all three, per the SDK's
 * plat-na51055 (which serves NA51055 and NA51084) and plat-na51089 -- is
 * channel 3 of the ADC, averaged by the ADC into its own register. A kernel
 * without nvt_adc (OpenIPC's, until OpenIPC/firmware#2950) leaves the ADC
 * gated and idle, so it is started here the way the RTOS side's
 * thermal_channel_init() does: clock on, channel 3 continuous, converter on.
 * Both are left running, as the vendor driver leaves them; turning a clock off
 * is how a probe takes a peripheral away from its owner
 * (OpenIPC/firmware#2439). */
#define NVT_CG_CLK_EN1 0xF0020074
#define NVT_CG_ADC (1u << 13)
#define NVT_ADC_CTRL 0xF0260000
#define NVT_ADC_AIN3_MODE (1u << 3)
#define NVT_ADC_EN (1u << 23)
#define NVT_ADC_THERMAL 0xF0260040 /* bits [24:16], the average */

/* The per-die calibration is eFuse row 6 (EFUSE_THERMAL_TRIM_DATA). Its read
 * sequence lives only in the SDK's binary otp_protected.o_shipped, one per
 * platform; this is efuse_open(0, 0, 0) / efuse_read() / efuse_close(), the
 * same register for register in both, read mode throughout, so nothing here
 * can program a fuse. */
#define NVT_EFUSE 0xF0660000
#define NVT_EFUSE_NA51103 0x2F0630000
#define EFUSE_MODE 0x00
#define EFUSE_ROW 0x04
#define EFUSE_DATA 0x08
#define EFUSE_CTRL 0x20 /* bit 0 open, bit 4 read */
#define EFUSE_STS 0x30  /* bit 0 opened, bit 1 read done */
#define NVT_THERMAL_TRIM_ROW 6
/* nvt_adc's defaults for a die with no trim fused: DEFAULT_THERMAL_LEVEL for
 * NA51055, DEFAULT_THERMAL_528_LEVEL (the NT98528, an NA51084) for the rest */
#define NA51055_DEFAULT_TRIM 259
#define NVT_DEFAULT_TRIM 231

/* A failed read reads as 0, which no wait below accepts and no trim
 * decodes, so the eFuse path needs no error handling of its own. */
static uint32_t nvt_rd(uintptr_t addr) {
    uint32_t val = 0;
    mem_reg_wide(addr, &val, OP_READ);
    return val;
}

static void nvt_wr(uintptr_t addr, uint32_t val) {
    mem_reg_wide(addr, &val, OP_WRITE);
}

static bool nvt_wait(uintptr_t addr, uint32_t mask, uint32_t want) {
    for (int i = 0; i < 1000; i++)
        if ((nvt_rd(addr) & mask) == want)
            return true;
    return false;
}

/* NA51103's block is above 4 GiB, and its rows are read in double-bit mode. */
static uintptr_t nvt_efuse_base(void) {
#if UINTPTR_MAX > 0xffffffff
    if (chip_generation == CHIP_NA51103)
        return NVT_EFUSE_NA51103;
#endif
    return NVT_EFUSE;
}

static uint32_t nvt_efuse_row_bits(void) {
    return chip_generation == CHIP_NA51103 ? 3 << 11 : 0;
}

static bool nvt_efuse_row(uint32_t row, uint32_t *data) {
    /* The kernel serialises this block with a semaphore we cannot take. If
     * it is open, someone is mid-sequence: leave it to them. */
    const uintptr_t base = nvt_efuse_base();
    const uint32_t ctrl = nvt_rd(base + EFUSE_CTRL);
    if (ctrl & 1)
        return false;
    nvt_wr(base + EFUSE_CTRL, ctrl | 1);

    bool ok = false;
    if (nvt_wait(base + EFUSE_STS, 1, 1)) {
        nvt_wr(base + EFUSE_MODE, 0);
        nvt_wr(base + EFUSE_ROW, row | nvt_efuse_row_bits());
        /* A read-done left by the last reader would pass the wait below
         * while DATA still holds that reader's row. Write one to clear. */
        nvt_wr(base + EFUSE_STS, 2);
        if (nvt_wait(base + EFUSE_STS, 2, 0)) {
            nvt_wr(base + EFUSE_CTRL, nvt_rd(base + EFUSE_CTRL) | 0x10);
            /* the SDK does not wait for NA51103's read bit to clear itself */
            if ((chip_generation == CHIP_NA51103 ||
                 nvt_wait(base + EFUSE_CTRL, 0x10, 0)) &&
                nvt_wait(base + EFUSE_STS, 2, 2)) {
                nvt_wr(base + EFUSE_STS, 2);
                *data = nvt_rd(base + EFUSE_DATA);
                ok = true;
            }
        }
    }

    nvt_wr(base + EFUSE_ROW, 0);
    nvt_wr(base + EFUSE_CTRL, nvt_rd(base + EFUSE_CTRL) & ~0x11u);
    nvt_wait(base + EFUSE_STS, 1, 0);
    return ok;
}

/* A row holds two copies, as efuse_readParamOps() reads them: bits [15:0]
 * first, then [31:16]. In each, bit 15 says programmed and bit 14 says
 * invalidated; the trim is the low 14 bits of the first good one.
 *
 * The row is read twice and taken only if both agree. Nothing here can lock
 * out the kernel or a second ipctool, and a sequence one of them interleaved
 * with comes back as a different word, which costs us the calibration. It can
 * also hand the kernel's reader our row, which is why the result is kept: a
 * fuse does not change, and a libipchw consumer such as a metrics exporter
 * may ask for the temperature every few seconds. A read that did not complete
 * is not kept, so the next call tries again rather than living with the
 * default. */
static int nvt_trim = -1;

static int nvt_thermal_trim() {
    if (nvt_trim >= 0)
        return nvt_trim;
    const int dflt = chip_generation == CHIP_NA51055 ? NA51055_DEFAULT_TRIM
                                                     : NVT_DEFAULT_TRIM;
    uint32_t row, again;
    if (!nvt_efuse_row(NVT_THERMAL_TRIM_ROW, &row) ||
        !nvt_efuse_row(NVT_THERMAL_TRIM_ROW, &again) || row != again)
        return dflt;
    int trim = dflt;
    for (int half = 0; half < 2; half++) {
        const uint32_t w = (row >> (16 * half)) & 0xffff;
        if ((w & 0xc000) == 0x8000) {
            trim = w & 0x3fff;
            break;
        }
    }
    nvt_trim = trim; /* stored once, never half-decided */
    return trim;
}

#define NVT_DIE_ID_ROW 0xA

static const char *nvt_uid_proc = "/proc/nvt_otp_op/otp_trim";

/* The SDK's efuse_get_unique_id(): the lot's six base-36 characters, the wafer
 * and the die's place on it, packed as the vendor kernel prints them. */
static uint64_t nvt_pack_die_id(uint32_t row0, uint32_t row1) {
    uint64_t lot = 0;
    const uint32_t last = (row0 >> 30) | ((row1 & 0xf) << 2);
    for (int i = 5; i >= 0; i--)
        lot = lot * 36 + (i == 5 ? last : (row0 >> (6 * i)) & 0x3f);
    lot += ((row1 >> 4) & 0x1f) * 2176782336ULL;
    const uint32_t xy = ((row1 >> 9) & 0x7f) + ((row1 >> 16) & 0x7f) * 80;
    const uint32_t high = (((lot >> 32) & 0xf) | (xy << 4)) & 0x1ffff;
    return (uint64_t)high << 32 | (uint32_t)lot;
}

static bool nvt_die_id_regs(uint64_t *id) {
    uint32_t row[2], again[2];

    switch (chip_generation) {
    case CHIP_NA51055:
    case CHIP_NA51084:
    case CHIP_NA51089:
#if UINTPTR_MAX > 0xffffffff
    case CHIP_NA51103:
#endif
        break;
    default:
        return false;
    }
    for (int i = 0; i < 2; i++)
        if (!nvt_efuse_row(NVT_DIE_ID_ROW + i, &row[i]))
            return false;
    for (int i = 0; i < 2; i++)
        if (!nvt_efuse_row(NVT_DIE_ID_ROW + i, &again[i]) || row[i] != again[i])
            return false;
    *id = nvt_pack_die_id(row[0], row[1]);
    return true;
}

bool novatek_get_die_id(char *buf, size_t len) {
    uint64_t id = 0;
    const int fd = open(nvt_uid_proc, O_RDONLY);

    if (fd >= 0) {
        /* Not stdio: the driver writes its 17 bytes whatever size is asked. */
        char line[64], *end;
        const ssize_t n = read(fd, line, sizeof(line) - 1);
        close(fd);
        if (n < 16)
            return false;
        line[n] = 0;
        id = strtoull(line, &end, 16);
        if (end != line + 16)
            return false;
    } else if (errno != ENOENT || !nvt_die_id_regs(&id)) {
        return false;
    }
    if (!id)
        return false;
    const int n = snprintf(buf, len, "%016llx", (unsigned long long)id);
    return n > 0 && (size_t)n < len;
}

#ifndef STANDALONE_LIBRARY
static void novatek_chip_properties(cJSON *j_inner) {
    char buf[32];

    if (novatek_get_die_id(buf, sizeof(buf)))
        ADD_PARAM("id", buf);
}
#endif

static float nvt_read_temp() {
    uint32_t val;

    /* The one checked read: it tells a kernel that withholds /dev/mem from
     * an ADC that is merely idle. A write that fails after it leaves the
     * average at 0, which the poll below turns into no reading. */
    if (!mem_reg(NVT_CG_CLK_EN1, &val, OP_READ))
        return NAN;
    if (!(val & NVT_CG_ADC))
        nvt_wr(NVT_CG_CLK_EN1, val | NVT_CG_ADC);

    /* adc_en alone converts nothing: channel 3 must be in continuous mode. */
    const uint32_t on = NVT_ADC_AIN3_MODE | NVT_ADC_EN;
    val = nvt_rd(NVT_ADC_CTRL);
    if ((val & on) != on)
        nvt_wr(NVT_ADC_CTRL, val | on);

    /* The average reads 0 until the first conversion, well under 1 ms. */
    uint32_t code = 0;
    for (int i = 0; i < 50 && !code; i++) {
        code = (nvt_rd(NVT_ADC_THERMAL) >> 16) & 0x1ff;
        if (!code)
            usleep(1000);
    }
    if (!code)
        return NAN;

    /* nvt_adc's thermal_get_temp(): 1.3 degC per code on NA51055, 1.319 on
     * every later die */
    const float slope = chip_generation == CHIP_NA51055 ? 1.3f : 1.319f;
    return ((int)code - nvt_thermal_trim()) * slope + 30;
}

static float nvt_get_temp() {
    float t;
    if (nvt_zone_temp(&t))
        return t;
    t = nvt_read_temp();
    /* A kernel that withholds /dev/mem may still have a zone of its own. */
    return isnan(t) ? novatek_get_temp() : t;
}

static int novatek_open_i2c_fd(int i2c_adapter_nr) {
    if (i2c_adapter_nr<0 || i2c_adapter_nr>4)
        i2c_adapter_nr=0;
    /* NA51103 by its ID: the ID path names it NT98332G, which a name test
     * for "NA51103" never matched. */
    if (chip_generation == CHIP_NA51103 || !strncmp(chip_name, "NA51068", 7) ||
        !strncmp(chip_name, "NA51090", 7))
        i2c_adapter_nr = 1;
    char adapter_name[FILENAME_MAX];

    snprintf(adapter_name, sizeof(adapter_name), "/dev/i2c-%d", i2c_adapter_nr);

    return universal_open_sensor_fd(adapter_name);
}

/* The NA51089's second sensor: 0x32 on bus 0, its clock on S_GPIO1. */
#define NVT_TOP_SENSOR 0xF001000C
#define NVT_SN_MCLK (3u << 8)       /* the first sensor's clock on S_GPIO0 */
#define NVT_SN2_MCLK (3u << 12)     /* the second's on S_GPIO1 */
#define NVT_SN2_MCLK_ON 0x00101000u /* that, taken from the first's */
#define NVT_TOP_S_GPIO 0xF00100B0   /* 1: the pad is a GPIO */
#define NVT_S_GPIO_DATA 0xF0070008
#define NVT_S_GPIO_DIR 0xF0070028 /* 1: output */
#define NVT_S_GPIO1 (1u << 1)
#define NVT_CG_CLK_EN0 0xF0020070
#define NVT_CG_SIE_MCLK (1u << 2)

static bool nvt_sn2_on;

/* S_GPIO1 is a reset pin on other boards: taken only undriven and low. */
static bool nvt_sn2_clock_on(void) {
    uint32_t top, gate, dir, data, clk;

    if (nvt_sn2_on)
        return true;
    if (!mem_reg(NVT_TOP_SENSOR, &top, OP_READ) ||
        !mem_reg(NVT_TOP_S_GPIO, &gate, OP_READ) ||
        !mem_reg(NVT_CG_CLK_EN0, &clk, OP_READ))
        return false;
    if (!(gate & NVT_S_GPIO1))
        return (top & NVT_SN2_MCLK) != 0;
    if ((top & (NVT_SN2_MCLK | NVT_SN2_MCLK_ON)) || !(top & NVT_SN_MCLK) ||
        !(clk & NVT_CG_SIE_MCLK) || !mem_reg(NVT_S_GPIO_DIR, &dir, OP_READ) ||
        !mem_reg(NVT_S_GPIO_DATA, &data, OP_READ) ||
        ((dir | data) & NVT_S_GPIO1))
        return false;

    const uint32_t was = top;
    top |= NVT_SN2_MCLK_ON;
    if (!mem_reg(NVT_TOP_SENSOR, &top, OP_WRITE))
        return false;
    gate &= ~NVT_S_GPIO1;
    if (!mem_reg(NVT_TOP_S_GPIO, &gate, OP_WRITE)) {
        top = was;
        mem_reg(NVT_TOP_SENSOR, &top, OP_WRITE);
        return false;
    }
    nvt_sn2_on = true;
    usleep(20000);
    return true;
}

static void nvt_sn2_clock_off(void) {
    uint32_t val;

    if (!nvt_sn2_on)
        return;
    nvt_sn2_on = false;
    if (mem_reg(NVT_TOP_S_GPIO, &val, OP_READ)) {
        val |= NVT_S_GPIO1;
        mem_reg(NVT_TOP_S_GPIO, &val, OP_WRITE);
    }
    if (mem_reg(NVT_TOP_SENSOR, &val, OP_READ)) {
        val &= ~NVT_SN2_MCLK_ON;
        mem_reg(NVT_TOP_SENSOR, &val, OP_WRITE);
    }
}

static void nvt_hal_cleanup(void) {
    nvt_sn2_clock_off();
    restore_printk();
}

/* 0x32 is asked on port 1 only: elsewhere it may be a clock chip's. */
static unsigned char nvt_sn2_ssens_addrs[] = {0x64, 0};
static sensor_addr_t nvt_sn2_i2c_addrs[] = {
    {SENSOR_SMARTSENS, nvt_sn2_ssens_addrs}, {0, NULL}};
static const int nvt_sensor_buses[] = {0, 0, -1};
static const sensor_port_addr_t nvt_sensor_port_addrs[] = {
    {.skip = 0x64},
    {.only = 0x64, .addrs = nvt_sn2_i2c_addrs, .clock_on = nvt_sn2_clock_on}};

void novatek_setup_hal() {
    hal_die_id = novatek_get_die_id;
    possible_i2c_addrs = novatek_possible_i2c_addrs;
    i2c_change_addr = i2c_changenshift_addr;
    open_i2c_sensor_fd = novatek_open_i2c_fd;
    if (chip_generation == CHIP_NA51089) {
        hal_sensor_buses = nvt_sensor_buses;
        hal_sensor_port_addrs = nvt_sensor_port_addrs;
        hal_cleanup = nvt_hal_cleanup;
    }
    if (chip_generation == CHIP_NA51055 || chip_generation == CHIP_NA51084 ||
        chip_generation == CHIP_NA51089)
        hal_temperature = nvt_get_temp;
    else if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = novatek_get_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = novatek_totalmem;
    hal_chip_properties = novatek_chip_properties;
#endif
}
