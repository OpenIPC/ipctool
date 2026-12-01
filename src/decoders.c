/* Analog video decoders on DVR boards.
 *
 * A DVR's cameras reach the SoC through a decoder chip: Nextchip's NVP61xx
 * and NVP1918 family, TechPoint's TP28xx, Conexant's CX2684x. Finding one is
 * not the image-sensor probe (sensors.c): these chips take 1-byte register
 * addresses behind a page register, sit at their own addresses (0x60-0x66,
 * 0x88-0x8e), and on many boards hang off a GPIO bit-banged bus that no
 * kernel i2c adapter covers.
 *
 * "Nothing answered" is reported as what it is. On the Xiongmai Hi3520DV200
 * DVR that taught us this, every address read 0xff because the board held
 * the decoder in reset on GPIO1_2 until the vendor driver released it, and
 * the decoder, once found, saw no camera because the SoC clocked it at
 * 54 MHz instead of 27. Both are reported as hints; releasing the reset is
 * `ipctool decoder --release-reset`, never part of the default report.
 *
 * The identification follows how the Xiongmai DVR application tells the
 * chips apart: the same addresses, ID registers and values, in its order.
 */

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#include "bitbang_i2c.h"
#include "chipid.h"
#include "cjson/cYAML.h"
#include "decoders.h"
#include "hal/hisi/hal_hisi.h"
#include "tools.h"

/* ---- buses ----------------------------------------------------------- */

typedef struct dbus dbus_t;
struct dbus {
    char name[48];
    int fd;
    /* A missing acknowledge is seen (i2c-dev, our own bit-banging); the
     * gpioi2c driver instead reads an absent chip as 0xff. */
    bool tells_nack;
    bool reg16; /* 2-byte register addresses can be sent */
    int (*rd)(dbus_t *b, uint8_t addr, const uint8_t *reg, int reglen,
              uint8_t *val);
    int (*wr)(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t val);
    bb_i2c_t bb;
    int answered; /* addresses that gave anything back */
};

static int i2cdev_rd(dbus_t *b, uint8_t addr, const uint8_t *reg, int reglen,
                     uint8_t *val) {
    uint8_t r[2] = {reg[0], reglen > 1 ? reg[1] : 0};
    struct i2c_msg m[2] = {
        {.addr = addr >> 1, .flags = 0, .len = (uint16_t)reglen, .buf = r},
        {.addr = addr >> 1, .flags = I2C_M_RD, .len = 1, .buf = val},
    };
    struct i2c_rdwr_ioctl_data d = {.msgs = m, .nmsgs = 2};
    return ioctl(b->fd, I2C_RDWR, &d) == 2 ? 0 : -1;
}

static int i2cdev_wr(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t val) {
    uint8_t w[2] = {reg, val};
    struct i2c_msg m = {.addr = addr >> 1, .flags = 0, .len = 2, .buf = w};
    struct i2c_rdwr_ioctl_data d = {.msgs = &m, .nmsgs = 1};
    return ioctl(b->fd, I2C_RDWR, &d) == 1 ? 0 : -1;
}

/* The SDK's and OpenIPC's gpio_i2c driver (OpenIPC/openhisilicon
 * kernel/gpio_i2c): device, register and value packed into one int. */
#define GPIOI2C_DEV "/dev/gpioi2c"
#define GPIOI2C_READ _IOR('I', 0x01, int)
#define GPIOI2C_WRITE _IOW('I', 0x02, int)

static int gpioi2c_rd(dbus_t *b, uint8_t addr, const uint8_t *reg, int reglen,
                      uint8_t *val) {
    if (reglen != 1)
        return -1;
    unsigned v = (unsigned)addr << 24 | (unsigned)reg[0] << 16;
    if (ioctl(b->fd, GPIOI2C_READ, &v) < 0)
        return -1;
    *val = v & 0xff;
    return 0;
}

static int gpioi2c_wr(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t val) {
    unsigned v = (unsigned)addr << 24 | (unsigned)reg << 16 | val;
    return ioctl(b->fd, GPIOI2C_WRITE, &v) < 0 ? -1 : 0;
}

/* Bit-banged on the Hi3520DV200's GPIO1, the pins the SDK's gpio_i2c drives
 * (SDA GPIO1_6, SCL GPIO1_7; PL061: direction at 0x400, data at
 * base + (mask << 2)). Used only where no driver owns them. Push-pull, as
 * that driver does: the Xiongmai board has no pull-ups on these lines, and
 * a released line there never reads as an acknowledge. SDA is an input only
 * while the slave answers. */
#define H3520D_GPIO1 0x20160000
#define H3520D_GPIO_DIR (H3520D_GPIO1 + 0x400)
#define H3520D_MUX_SDA 0x200F0044 /* muxctrl_reg17: 0 GPIO1_6, 1 I2C_SDA */
#define H3520D_MUX_SCL 0x200F0048 /* muxctrl_reg18: 0 GPIO1_7, 1 I2C_SCL */
#define BB_SDA (1u << 6)
#define BB_SCL (1u << 7)

/* Direction first, then level: this GPIO drops a data write to a pin that
 * is an input, and the pin would come out at its stale level. That cost
 * the first bit after every acknowledge (bit 7 of a written value always
 * arrived as 1). */
static void pl061_line(uint32_t bit, int high) {
    uint32_t dir = 0, v = high ? bit : 0;
    mem_reg(H3520D_GPIO_DIR, &dir, OP_READ);
    if (!(dir & bit)) {
        dir |= bit;
        mem_reg(H3520D_GPIO_DIR, &dir, OP_WRITE);
    }
    mem_reg(H3520D_GPIO1 + (bit << 2), &v, OP_WRITE);
}

static void bb_sda(void *c, int high) { (void)c, pl061_line(BB_SDA, high); }
static void bb_scl(void *c, int high) { (void)c, pl061_line(BB_SCL, high); }

static void bb_sda_release(void *c) {
    (void)c;
    uint32_t dir = 0;
    mem_reg(H3520D_GPIO_DIR, &dir, OP_READ);
    dir &= ~BB_SDA;
    mem_reg(H3520D_GPIO_DIR, &dir, OP_WRITE);
}

static int bb_sda_get(void *c) {
    (void)c;
    uint32_t v = 0;
    mem_reg(H3520D_GPIO1 + (BB_SDA << 2), &v, OP_READ);
    return v != 0;
}

/* A busy wait: a sleep would last a scheduler tick on these kernels. */
static void bb_delay(void *c) {
    (void)c;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    do
        clock_gettime(CLOCK_MONOTONIC, &t);
    while ((t.tv_sec - t0.tv_sec) * 1000000000L + (t.tv_nsec - t0.tv_nsec) <
           25000);
}

static int bb_rd(dbus_t *b, uint8_t addr, const uint8_t *reg, int reglen,
                 uint8_t *val) {
    return bb_i2c_read(&b->bb, addr, reg, reglen, val);
}

static int bb_wr(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t val) {
    return bb_i2c_write(&b->bb, addr, &reg, 1, val);
}

static uint32_t bb_saved_dir, bb_saved_data;

static const char *proc_modules = "/proc/modules"; /* a test's own file */

static bool module_loaded(const char *needle) {
    FILE *f = fopen(proc_modules, "r");
    if (!f)
        return false;
    char line[256];
    bool found = false;
    while (!found && fgets(line, sizeof line, f))
        found = strstr(line, needle) != NULL;
    fclose(f);
    return found;
}

static bool bb_open(dbus_t *b) {
    if (chip_generation != HISI_3520D || !access(GPIOI2C_DEV, F_OK) ||
        module_loaded("gpioi2c"))
        return false;
    uint32_t sda = 1, scl = 1;
    mem_reg(H3520D_MUX_SDA, &sda, OP_READ);
    mem_reg(H3520D_MUX_SCL, &scl, OP_READ);
    if ((sda & 3) || (scl & 3)) /* hardware I2C there: an i2c-dev bus */
        return false;
    mem_reg(H3520D_GPIO_DIR, &bb_saved_dir, OP_READ);
    mem_reg(H3520D_GPIO1 + ((BB_SDA | BB_SCL) << 2), &bb_saved_data, OP_READ);
    snprintf(b->name, sizeof b->name, "gpio GPIO1_6/GPIO1_7");
    b->tells_nack = b->reg16 = true;
    b->rd = bb_rd;
    b->wr = bb_wr;
    b->bb = (bb_i2c_t){NULL, bb_sda, bb_scl, bb_sda_release, bb_sda_get,
                       bb_delay};
    return true;
}

static void bb_close(void) {
    uint32_t dir = 0;
    mem_reg(H3520D_GPIO_DIR, &dir, OP_READ);
    dir = (dir & ~(BB_SDA | BB_SCL)) | (bb_saved_dir & (BB_SDA | BB_SCL));
    mem_reg(H3520D_GPIO_DIR, &dir, OP_WRITE);
    /* after the direction: only an output keeps a written level */
    mem_reg(H3520D_GPIO1 + ((BB_SDA | BB_SCL) << 2), &bb_saved_data,
            OP_WRITE);
}

/* ---- identification ---------------------------------------------------- */

static int rd8(dbus_t *b, uint8_t addr, uint8_t reg, uint8_t *val) {
    return b->rd(b, addr, &reg, 1, val);
}

/* The chip ID is 0xF4 and the revision 0xF5, in bank 0 for the NVP61xx and
 * bank 1 for the NVP1918 family and the NVP6114; banks are selected by
 * writing 0xFF. Checked in the order the vendor application checks them. */
static const char *nvp_model(int id0, int rev0, int id1, int rev1,
                             int *bank) {
    *bank = 1;
    if (id1 == 0x80 && (rev1 == 0x00 || rev1 == 0x80))
        return "NVP1918";
    if (id1 == 0x81 && rev1 == 0x00)
        return "NVP1918";
    if (id1 == 0x81 && rev1 == 0x40)
        return "NVP1118";
    if (id1 == 0x82)
        return "NVP1918C";
    *bank = 0;
    switch (id0) {
    case 0x84:
        return "NVP6124";
    case 0x85:
        return "NVP6114A";
    case 0x86:
        return "NVP6124B";
    case 0x90: /* the B and C share the ID */
        return rev0 == 1 ? "NVP6134C" : rev0 == 0 ? "NVP6134B" : "NVP6134B/C";
    case 0x91:
        return "NVP6134";
    case 0xa0:
        return "NVP6158C";
    case 0xa1:
        return "NVP6158";
    }
    *bank = 1;
    if (id1 == 0x83)
        return rev1 ? "NVP6114" : "NVP1914C";
    return NULL;
}

static cJSON *chip_entry(const char *vendor, const char *model, dbus_t *b,
                         uint8_t addr) {
    cJSON *j_inner = cJSON_CreateObject();
    ADD_PARAM("vendor", vendor);
    ADD_PARAM("model", model);
    cJSON *j_chip = j_inner;
    j_inner = cJSON_CreateObject();
    ADD_PARAM("bus", b->name);
    ADD_PARAM_FMT("addr", "0x%x", addr);
    cJSON_AddItemToObject(j_chip, "control", j_inner);
    return j_chip;
}

/* An address that answered with IDs no table knows: reported with its raw
 * bytes rather than dropped. */
static void unknown_entry(dbus_t *b, uint8_t a, cJSON *chips, const char *what,
                          const char *bytes) {
    cJSON *j_inner = chip_entry("unknown", "unknown", b, a);
    ADD_PARAM(what, bytes);
    cJSON_AddItemToArray(chips, j_inner);
}

static bool probe_nvp(dbus_t *b, uint8_t a, cJSON *chips) {
    uint8_t page, id0 = 0xff, rev0 = 0xff, id1 = 0xff, rev1 = 0xff, loss = 0xff;
    if (rd8(b, a, 0xff, &page))
        return false;
    int bank;
    const char *model = NULL;
    bool restored = true;
    /* Already on bank 0 with an ID there (as a driver leaves an NVP61xx):
     * identified without writing anything. */
    if (page == 0 && !rd8(b, a, 0xf4, &id0) && !rd8(b, a, 0xf5, &rev0)) {
        model = nvp_model(id0, rev0, -1, -1, &bank);
        if (!model)
            id0 = rev0 = 0xff;
    }
    if (!model) {
        /* A failed page write leaves that bank's IDs unread (0xff), so
         * nothing is read from a bank that was not selected. */
        if (!b->wr(b, a, 0xff, 1) && rd8(b, a, 0xf4, &id1) == 0)
            rd8(b, a, 0xf5, &rev1);
        if (!b->wr(b, a, 0xff, 0) && rd8(b, a, 0xf4, &id0) == 0)
            rd8(b, a, 0xf5, &rev0);
        model = nvp_model(id0, rev0, id1, rev1, &bank);
    }
    bool nvp6134 = model && !bank && (id0 == 0x90 || id0 == 0x91);
    bool loss_read = false;
    if (nvp6134) /* bank 0 is selected: either path above ends there */
        loss_read = !rd8(b, a, 0xa8, &loss); /* video loss, a bit per input */
    if (page != 0)
        restored = !b->wr(b, a, 0xff, page);

    bool blank = id0 == 0xff && rev0 == 0xff && id1 == 0xff && rev1 == 0xff;
    if (blank && !b->tells_nack)
        return false; /* gpioi2c: nothing there */
    b->answered++;
    if (!model) {
        char raw[64];
        snprintf(raw, sizeof raw, "0x%02x 0x%02x / 0x%02x 0x%02x", id0, rev0,
                 id1, rev1);
        unknown_entry(b, a, chips, "bank0_bank1_f4_f5", raw);
        return true;
    }
    cJSON *j_inner = chip_entry("Nextchip", model, b, a);
    ADD_PARAM_FMT("id", "0x%02x", bank ? id1 : id0);
    ADD_PARAM_NUM("rev", bank ? rev1 : rev0);
    if (!restored)
        ADD_PARAM_FMT("page_not_restored", "0x%02x", page);
    /* At 54 MHz the NVP6134C answered on I2C and its driver loaded, but
     * every input reported video loss. */
    if (nvp6134)
        ADD_PARAM_NUM("needs_adc_clock_mhz", 27);
    /* Only a clear video-loss bit is evidence: an input reads as lost,
     * camera or not, until it has been configured (seen with the driver
     * loaded and a camera on input 1, until SET_CHNMODE). */
    if (nvp6134 && !loss_read)
        ADD_PARAM("inputs_with_signal", "unknown (video loss not read)");
    else if (nvp6134 && (loss & 0xf) == 0xf)
        ADD_PARAM("inputs_with_signal",
                  "none seen (an input reads as lost until configured)");
    else if (nvp6134) {
        cJSON *sig = cJSON_CreateArray();
        for (int ch = 0; ch < 4; ch++)
            if (!(loss & 1 << ch))
                cJSON_AddItemToArray(sig, cJSON_CreateNumber(ch + 1));
        cJSON_AddItemToObject(j_inner, "inputs_with_signal", sig);
    }
    cJSON_AddItemToArray(chips, j_inner);
    return true;
}

/* TechPoint keeps its part number in 0xFE/0xFF: 0x28 0x23 is a TP2823.
 * 1: a TechPoint; 0: something else answered, its bytes in raw; -1: no
 * answer. */
static int probe_techpoint(dbus_t *b, uint8_t a, cJSON *chips,
                           uint8_t raw[2]) {
    uint8_t rev = 0;
    raw[0] = raw[1] = 0xff;
    if (rd8(b, a, 0xfe, &raw[0]) || rd8(b, a, 0xff, &raw[1]))
        return -1;
    if (raw[0] != 0x28)
        return 0;
    rd8(b, a, 0xfd, &rev);
    b->answered++;
    char model[16];
    snprintf(model, sizeof model, "TP%02x%02x", raw[0], raw[1]);
    cJSON *j_inner = chip_entry("TechPoint", model, b, a);
    ADD_PARAM_NUM("rev", rev);
    cJSON_AddItemToArray(chips, j_inner);
    return 1;
}

/* Conexant's CX2684x: 2-byte register addresses, ID in 0x0200/0x0201. Only
 * tried where a missing acknowledge is seen, so that the 2-byte address is
 * never written to whatever else might sit there unannounced. */
static bool probe_cx2684x(dbus_t *b, uint8_t a, cJSON *chips) {
    if (!b->tells_nack || !b->reg16)
        return false;
    uint8_t r0[2] = {0x02, 0x00}, r1[2] = {0x02, 0x01}, lo, hi;
    if (b->rd(b, a, r0, 2, &lo) || b->rd(b, a, r1, 2, &hi))
        return false;
    unsigned id = (unsigned)hi << 8 | lo;
    b->answered++;
    if (id != 0x6844 && id != 0x6848) {
        char raw[16];
        snprintf(raw, sizeof raw, "0x%04x", id);
        unknown_entry(b, a, chips, "reg_0200_0201", raw);
        return true;
    }
    cJSON *j_inner = chip_entry("Conexant", "CX2684x", b, a);
    ADD_PARAM_FMT("id", "0x%04x", id);
    cJSON_AddItemToArray(chips, j_inner);
    return true;
}

static void probe_bus(dbus_t *b, cJSON *chips) {
    static const uint8_t nvp[] = {0x60, 0x62, 0x64, 0x66};
    static const uint8_t tp[] = {0x88, 0x8a};
    for (size_t i = 0; i < ARRCNT(nvp); i++)
        probe_nvp(b, nvp[i], chips);
    for (size_t i = 0; i < ARRCNT(tp); i++) {
        uint8_t raw[2];
        int tp_found = probe_techpoint(b, tp[i], chips, raw);
        if (tp_found == 1)
            continue;
        /* CX reports what answers it, recognised or not */
        if (tp[i] == 0x88 && probe_cx2684x(b, tp[i], chips))
            continue;
        /* gpioi2c reads an absent chip as 0xff */
        bool blank = raw[0] == 0xff && raw[1] == 0xff;
        if (tp_found == 0 && (b->tells_nack || !blank)) {
            char bytes[16];
            snprintf(bytes, sizeof bytes, "0x%02x 0x%02x", raw[0], raw[1]);
            b->answered++;
            unknown_entry(b, tp[i], chips, "reg_fe_ff", bytes);
        }
    }
    probe_cx2684x(b, 0x8e, chips);
}

/* ---- what may keep a decoder silent ------------------------------------ */

#define H3520D_PERI_CRG11 0x2003002C /* bits 19:18: VI_ADC_CLK 54/27/24 MHz */
/* muxctrl_reg48: 0 GPIO1_2, 1 TEMPER_DQ */
#define H3520D_MUX_GPIO1_2 0x200F00C0
#define XM_RESET_BIT (1u << 2)        /* GPIO1_2 */

static void board_hints(cJSON *root) {
    if (chip_generation == HISI_3520D) {
        uint32_t crg = 0, mux = 0, dir = 0, lvl = 0;
        mem_reg(H3520D_PERI_CRG11, &crg, OP_READ);
        unsigned sel = crg >> 18 & 3;
        cJSON *j_inner = root;
        ADD_PARAM_NUM("vi_adc_clock_mhz", sel == 0 ? 54 : sel == 1 ? 27 : 24);
        mem_reg(H3520D_MUX_GPIO1_2, &mux, OP_READ);
        mem_reg(H3520D_GPIO_DIR, &dir, OP_READ);
        mem_reg(H3520D_GPIO1 + (XM_RESET_BIT << 2), &lvl, OP_READ);
        j_inner = cJSON_CreateObject();
        ADD_PARAM("pin", "GPIO1_2");
        ADD_PARAM("function", mux & 1 ? "TEMPER_DQ" : "GPIO");
        ADD_PARAM("direction", dir & XM_RESET_BIT ? "out" : "in");
        ADD_PARAM("level", lvl ? "high" : "low");
        cJSON_AddItemToObject(root, "xiongmai_reset", j_inner);
    }
    FILE *f = fopen(proc_modules, "r");
    if (!f)
        return;
    cJSON *mods = cJSON_CreateArray();
    char line[256];
    static const char *const known[] = {"nvp", "tp28", "tw28", "cx2",
                                        "gpioi2c", "fvideo"};
    while (fgets(line, sizeof line, f)) {
        char name[64];
        if (sscanf(line, "%63s", name) != 1)
            continue;
        for (size_t i = 0; i < ARRCNT(known); i++)
            if (strstr(name, known[i])) {
                cJSON_AddItemToArray(mods, cJSON_CreateString(name));
                break;
            }
    }
    fclose(f);
    if (cJSON_GetArraySize(mods))
        cJSON_AddItemToObject(root, "drivers", mods);
    else
        cJSON_Delete(mods);
}

/* ---- the scan ---------------------------------------------------------- */

#define MAX_BUSES 8

static int open_buses(dbus_t *buses) {
    int n = 0;
    for (int i = 0; i < 6 && n < MAX_BUSES; i++) {
        char dev[16];
        snprintf(dev, sizeof dev, "/dev/i2c-%d", i);
        int fd = open(dev, O_RDWR);
        if (fd < 0)
            continue;
        buses[n] = (dbus_t){.fd = fd, .tells_nack = true, .reg16 = true,
                            .rd = i2cdev_rd, .wr = i2cdev_wr};
        snprintf(buses[n].name, sizeof buses[n].name, "i2c-%d", i);
        n++;
    }
    int fd = open(GPIOI2C_DEV, O_RDWR);
    if (fd >= 0 && n < MAX_BUSES) {
        buses[n] = (dbus_t){.fd = fd, .rd = gpioi2c_rd, .wr = gpioi2c_wr};
        snprintf(buses[n].name, sizeof buses[n].name, "gpioi2c");
        n++;
    }
    if (n < MAX_BUSES) {
        buses[n] = (dbus_t){.fd = -1};
        if (bb_open(&buses[n]))
            n++;
    }
    return n;
}

/* The buses a scan opens; a test puts in its own. */
static int (*open_buses_fn)(dbus_t *buses) = open_buses;

static void close_buses(dbus_t *buses, int n) {
    for (int i = 0; i < n; i++)
        if (buses[i].fd >= 0)
            close(buses[i].fd);
        else
            bb_close();
}

/* The number of buses on which anything answered, recognised or not. */
static int scan(cJSON *chips, cJSON *bus_list) {
    dbus_t buses[MAX_BUSES];
    int n = open_buses_fn(buses), answered = 0;
    for (int i = 0; i < n; i++) {
        probe_bus(&buses[i], chips);
        cJSON *j_inner = cJSON_CreateObject();
        ADD_PARAM("name", buses[i].name);
        if (!buses[i].answered)
            ADD_PARAM("state", "silent: nothing answered at 0x60-0x66, "
                               "0x88-0x8e");
        else
            answered++;
        cJSON_AddItemToArray(bus_list, j_inner);
    }
    close_buses(buses, n);
    return answered;
}

/* Release the reset a Xiongmai Hi3520DV200 board holds its decoder in, as
 * its vendor driver does at load. When nothing answers then either, the pin
 * gets back its level, direction and function, in that order. */
static bool release_reset_and_scan(cJSON *chips, cJSON *bus_list,
                                   cJSON *root) {
    if (chip_generation != HISI_3520D)
        return false;
    uint32_t mux = 0, dir = 0, lvl = 0, v;
    mem_reg(H3520D_MUX_GPIO1_2, &mux, OP_READ);
    mem_reg(H3520D_GPIO_DIR, &dir, OP_READ);
    mem_reg(H3520D_GPIO1 + (XM_RESET_BIT << 2), &lvl, OP_READ);
    v = 0;
    mem_reg(H3520D_MUX_GPIO1_2, &v, OP_WRITE);
    v = dir | XM_RESET_BIT; /* an output first: see pl061_line() */
    mem_reg(H3520D_GPIO_DIR, &v, OP_WRITE);
    v = 0xff;
    mem_reg(H3520D_GPIO1 + (XM_RESET_BIT << 2), &v, OP_WRITE);
    usleep(200 * 1000);

    cJSON_DeleteItemFromObject(root, "buses");
    bus_list = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "buses", bus_list);
    if (scan(chips, bus_list)) {
        cJSON *j_inner = root;
        ADD_PARAM("reset_released", "GPIO1_2 by ipctool");
        return true;
    }
    mem_reg(H3520D_GPIO1 + (XM_RESET_BIT << 2), &lvl, OP_WRITE);
    mem_reg(H3520D_GPIO_DIR, &dir, OP_WRITE);
    mem_reg(H3520D_MUX_GPIO1_2, &mux, OP_WRITE);
    return false;
}

bool soc_has_analog_vi(void) {
    if (!getchipname())
        return false;
    if (chip_generation == HISI_3520D)
        return true;
    /* DVR dies ipctool names without a generation: their kernel and
     * gpioi2c buses can still be read. */
    static const char *const dvr[] = {"3521V100", "3521DV100", "3520DV400",
                                      "3521AV100"};
    for (size_t i = 0; i < ARRCNT(dvr); i++)
        if (strstr(chip_name, dvr[i]))
            return true;
    return false;
}

static cJSON *run(bool release) {
    cJSON *root = cJSON_CreateObject();
    cJSON *chips = cJSON_CreateArray(), *bus_list = cJSON_CreateArray();
    cJSON_AddItemToObject(root, "chips", chips);
    cJSON_AddItemToObject(root, "buses", bus_list);
    if (!scan(chips, bus_list) && release)
        release_reset_and_scan(chips, bus_list, root);
    board_hints(root);
    if (!cJSON_GetArraySize(chips) && !cJSON_GetArraySize(bus_list) &&
        !cJSON_GetObjectItem(root, "vi_adc_clock_mhz")) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

cJSON *detect_video_decoders(void) {
    if (!soc_has_analog_vi())
        return NULL;
    return run(false);
}

int decoder_cmd(int argc, char **argv) {
    bool release = false, json = false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--release-reset"))
            release = true;
        else if (!strcmp(argv[i], "--json"))
            json = true;
        else {
            fprintf(stderr,
                    "Usage: ipctool decoder [--release-reset] [--json]\n"
                    "  Find the analog video decoders of a DVR board.\n"
                    "  --release-reset  on a Xiongmai Hi3520DV200 board, "
                    "release the decoder's\n"
                    "                   reset (GPIO1_2) when nothing answers; "
                    "put back if still silent\n");
            return EXIT_FAILURE;
        }
    }
    if (!getchipname()) {
        fprintf(stderr, "Unknown SoC\n");
        return EXIT_FAILURE;
    }
    cJSON *root = run(release);
    if (!root) {
        puts("no decoder bus found");
        return EXIT_SUCCESS;
    }
    char *out = json ? cJSON_Print(root) : cYAML_Print(root);
    puts(out);
    free(out);
    cJSON_Delete(root);
    return EXIT_SUCCESS;
}
