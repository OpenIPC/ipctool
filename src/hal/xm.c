#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/ioctl.h>
#include <unistd.h>

#include "chipid.h"
#include "hal/common.h"
#include "hal/xm.h"
#include "ram.h"
#include "tools.h"

static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char soi_addrs[] = {0x60, 0x80, 0};
static unsigned char onsemi_addrs[] = {0x20, 0};
static unsigned char ssens_addrs[] = {0x60, 0};
static unsigned char omni_addrs[] = {0x6c, 0};
// ImageDesign MIS2003/MIS2006, which libsns_X123_XM530 probes at 0x30
static unsigned char imagedesign_addrs[] = {0x60, 0};
// only for reference, used in XM510
static unsigned char bg_addrs[] = {0x64, 0};

static sensor_addr_t xm_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},       {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs},   {SENSOR_SOI, soi_addrs},
    {SENSOR_OMNIVISION, omni_addrs}, {SENSOR_IMAGEDESIGN, imagedesign_addrs},
    {SENSOR_BRIGATES, bg_addrs},     {0, NULL}};

int xm_open_sensor_fd() { return universal_open_sensor_fd("/dev/xm_i2c"); }

/* The V200 series (XM530V200, XM533, XM535D1/D2/W1): the same i2c.ko ioctls,
 * its buses /dev/i2c0..2 (/dev/xm_i2c, xm_i2c1, xm_i2c2 on the XM533). Bus 0
 * carries a sensor on every board seen, and the addresses are the ones those
 * chips' isp daemons probe: SmartSens at 0x30 and 0x32, and SC202CS at 0x10;
 * SOI at 0x40, 0x42 and 0x44; MIS at 0x30 and 0x31; GalaxyCore at 0x37;
 * OV2735 (the SuperPix probe's) at 0x3c. */
static unsigned char v200_ssens_addrs[] = {0x60, 0x64, 0x20, 0};
static unsigned char v200_soi_addrs[] = {0x80, 0x84, 0x88, 0};
static unsigned char v200_sp_addrs[] = {0x78, 0};
static unsigned char v200_imagedesign_addrs[] = {0x60, 0x62, 0};
static unsigned char v200_gc_addrs[] = {0x6e, 0};

static sensor_addr_t xm_v200_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},
    {SENSOR_SMARTSENS, v200_ssens_addrs},
    {SENSOR_SOI, v200_soi_addrs},
    {SENSOR_SUPERPIX, v200_sp_addrs},
    {SENSOR_IMAGEDESIGN, v200_imagedesign_addrs},
    {SENSOR_GALAXYCORE, v200_gc_addrs},
    {0, NULL}};

/* Two sensors on bus 0, the boards with two lenses (X6C-WEQ, X2-WQ2, X6E-WEQ:
 * SC2336 or SC2336P at 0x30 and 0x32, as libxmv200's layouts set them up).
 * The bus cannot tell them apart, so the address does: port 1 is the sensor
 * at 0x32, port 0 whatever answers anywhere else, so a lone sensor is never
 * counted on both. */
static const int xm_v200_sensor_buses[] = {0, 0, -1};
static const sensor_port_addr_t xm_v200_sensor_port_addrs[] = {
    {.skip = 0x64}, {.only = 0x64}};

/* Bus n: /dev/i2cN, or the XM533's /dev/xm_i2c (bus 0) and /dev/xm_i2cN. */
static int xm_v200_open_sensor_fd(int adapter_nr) {
    char name[16];

    if (adapter_nr < 0 || adapter_nr > 2)
        return -1;
    snprintf(name, sizeof(name), "/dev/i2c%d", adapter_nr);
    if (!access(name, F_OK)) {
        int fd = universal_open_sensor_fd(name);
        if (fd >= 0)
            return fd;
    }
    if (adapter_nr)
        snprintf(name, sizeof(name), "/dev/xm_i2c%d", adapter_nr);
    else
        snprintf(name, sizeof(name), "/dev/xm_i2c");
    return universal_open_sensor_fd(name);
}

/* The names a V200 kernel gives its machine: OpenIPC's xm530v200, xm533,
 * xm535d1, xm535d2 and xm535w1, the vendor's xm530v200 and xm535 (the
 * XM535D1, D2 and W1 alike) and qiandaohu, its XM533. */
static bool xm_is_v200(const char *name) {
    return !strncmp(name, "XM530V200", 9) || !strncmp(name, "XM533", 5) ||
           !strncmp(name, "XM535", 5);
}

int xm_sensor_read_register(int fd, unsigned char i2c_addr,
                            unsigned int reg_addr, unsigned int reg_width,
                            unsigned int data_width) {
    int ret;
    I2C_DATA_S i2c_data;

    i2c_data.dev_addr = i2c_addr >> 1;
    i2c_data.reg_addr = reg_addr;
    i2c_data.addr_byte_num = reg_width;
    i2c_data.data_byte_num = data_width;

    ret = ioctl(fd, CMD_I2C_READ, &i2c_data);
    if (ret) {
        /* a probe expects most addresses not to answer, and stdout is the
         * report */
#ifndef NDEBUG
        fprintf(stderr, "xm_i2c read failed!\n");
#endif
        return -1;
    }

    return i2c_data.data;
}

int xm_sensor_write_register(int fd, unsigned char i2c_addr,
                             unsigned int reg_addr, unsigned int reg_width,
                             unsigned int data, unsigned int data_width) {
    int ret;
    I2C_DATA_S i2c_data;

    i2c_data.dev_addr = i2c_addr >> 1;
    i2c_data.reg_addr = reg_addr;
    i2c_data.addr_byte_num = reg_width;
    i2c_data.data = data;
    i2c_data.data_byte_num = data_width;

    ret = ioctl(fd, CMD_I2C_WRITE, &i2c_data);

    if (ret) {
#ifndef NDEBUG
        fprintf(stderr, "xm_i2c write failed!\n");
#endif
        return -1;
    }

    return 0;
}

/* The XM530V200's sensor clocks (the XM550V200 is the same die and kernel).
 * Nothing starts them before the ISP does: the vendor's ISP daemon muxes the
 * MCLK pads and runs the sensor PLL just before its first probe, and OpenIPC's
 * U-Boot and module loader leave both off, so an unclocked sensor answers no
 * address on any bus. Measured on an XM550V200 board with two SC2336s: the
 * PLL, its divider (low half MCLK0, high half MCLK1) and each sensor's pad are
 * all needed. The values are the vendor's probe-time ones (the SC2336 tuning's
 * first PLL program).
 *
 * Ownership: a running PLL belongs to whoever started it, and nothing is
 * touched then. Otherwise every register written is remembered with what it
 * held and what was left in it, and cleanup puts back only a register that
 * still reads what was left -- one changed since has another owner. */
#define XM_V200_SYS 0x20000000     /* bit 0 unlocks the clock registers */
#define XM_V200_SNS_PLL 0x20000010 /* bits 31 and 24: running */
#define XM_V200_PLL_ON 0x81000000

/* In order. A nonzero left is a first write, remembered with what the register
 * held; zero is a step of the PLL's staged start. */
typedef struct {
    uint32_t addr, val, left;
} xm_clk_t;
static const xm_clk_t xm_v200_clk[] = {
    {XM_V200_SNS_PLL, 0x010a8000, 0x810a8000},
    {0x20000014, 0x20b60000, 0x20b60000},
    {0x20000044, 0x0d620d62, 0x0d620d62}, /* low half MCLK0, high MCLK1 */
    {XM_V200_SNS_PLL, 0x800a8000, 0},
    {XM_V200_SNS_PLL, 0x810a8000, 0},
    {0x10020094, 0x82, 0x82},             /* GPIO37: MCLK0, the sensor at 0x60 */
    {0x100203b0, 0x88, 0x88},             /* GPIO236: MCLK1, at 0x64 */
};

/* The XM535's: what the vendor's ISP daemon writes before its first probe, by
 * the traces of its D1 (X6E-WEQ), D2 (X9-WE2Q) and W1 (X2W-WNG) firmware in
 * qemu-bench. Which of the dividers the sensor itself needs is not known, so
 * all are set but +0x50, the ISP's: isp.ko changes it all the time, so it
 * could not be put back. The D2's three other pads are its other lenses'. */
#define XM_MCLK_PAD 0x10020094     /* GPIO37 */
#define XM_V200_SNS_DIV 0x20000044
static const xm_clk_t xm535_clk[] = {
    {XM_MCLK_PAD, 0x82, 0x82},
    {XM_V200_SNS_PLL, 0x01016063, 0x81016063},
    {XM_V200_SNS_DIV, 0x0d2b0d2b, 0x0d2b0d2b},
    {0x20000048, 0x050f050f, 0x050f050f},
    {0x20000054, 0x05070505, 0x05070505},
    {0x1002008c, 0x82, 0x82}, /* from here on the D2 only */
    {0x10020084, 0x02, 0x02},
    {0x10020090, 0x02, 0x02},
};
static const xm_clk_t xm535w1_clk[] = {
    {XM_MCLK_PAD, 0x82, 0x82},
    {XM_V200_SNS_PLL, 0x01016063, 0x81016063},
    {0x20000014, 0x53000000, 0x53000000},
    {XM_V200_SNS_DIV, 0x0d2b0d2b, 0x0d2b0d2b},
    {0x20000048, 0x050f050f, 0x050f050f},
    {0x20000054, 0x05070503, 0x05070503},
};
static const xm_clk_t *xm_clk; /* the chip's */
static uint32_t xm_was[ARRCNT(xm535_clk)];
static unsigned xm_done; /* entries applied */

/* One write; the system controller's go through its lock, which is put back
 * as it was found. */
static bool xm_v200_write(uint32_t addr, uint32_t val) {
    uint32_t lock, unlock = 1;
    bool ok;

    if ((addr & 0xfff00000) != XM_V200_SYS)
        return mem_reg(addr, &val, OP_WRITE);
    if (!mem_reg(XM_V200_SYS, &lock, OP_READ))
        return false;
    ok = mem_reg(XM_V200_SYS, &unlock, OP_WRITE) &&
         mem_reg(addr, &val, OP_WRITE);
    mem_reg(XM_V200_SYS, &lock, OP_WRITE);
    return ok;
}

/* Put back what was changed. Unless setup failed half way (all), only while
 * every register still holds what was left in it: a streamer that started
 * meanwhile muxes the pad to the same value, and shows in the PLL or a
 * divider, so one register that differs means the clock is its. */
static void xm_v200_undo(bool all) {
    uint32_t now;

    for (unsigned i = 0; !all && i < xm_done; i++)
        if (xm_clk[i].left && (!mem_reg(xm_clk[i].addr, &now, OP_READ) ||
                               now != xm_clk[i].left))
            xm_done = 0;
    while (xm_done) {
        unsigned i = --xm_done;

        if (xm_clk[i].left)
            xm_v200_write(xm_clk[i].addr, xm_was[i]);
    }
}

static void xm_v200_enable_sensor_clock() {
    uint32_t pll, div, pad;
    unsigned n = 5; /* xm535_clk's without the D2's pads */
    bool v200 = !strcmp(chip_name, "XM530V200");

    if (xm_done || !mem_reg(XM_V200_SNS_PLL, &pll, OP_READ) ||
        !mem_reg(XM_V200_SNS_DIV, &div, OP_READ))
        return;
    /* only OpenIPC's kernels tell the XM535s apart; the vendor's says XM535,
     * and is left alone */
    xm_clk = xm535_clk;
    if (v200) {
        if ((pll & XM_V200_PLL_ON) == XM_V200_PLL_ON)
            return; /* clocked by another owner */
        xm_clk = xm_v200_clk;
        n = ARRCNT(xm_v200_clk);
    } else if (!strcmp(chip_name, "XM535W1")) {
        xm_clk = xm535w1_clk;
        n = ARRCNT(xm535w1_clk);
    } else if (!strcmp(chip_name, "XM535D2")) {
        n = ARRCNT(xm535_clk);
    } else if (strcmp(chip_name, "XM535D1")) {
        return;
    }
    /* Clocked by another owner: on the XM535 the PLL does not tell, as the
     * kernel starts it, a stopped streamer leaves it on, and the W1 streams
     * on a program with bit 24 clear. The divider with any lens' pad does. */
    for (unsigned i = 0; !v200 && div && i < n; i++)
        if ((xm_clk[i].addr & 0xfff00000) != XM_V200_SYS &&
            (!mem_reg(xm_clk[i].addr, &pad, OP_READ) || pad == xm_clk[i].val))
            return;

    /* A clock started for a bus that will not open is stopped by
     * getsensorid() on its way out. */
    int fd = open_i2c_sensor_fd(i2c_adapter_nr);
    if (fd < 0)
        return;
    close_sensor_fd(fd);

    while (xm_done < n) {
        unsigned i = xm_done;

        if ((xm_clk[i].left &&
             !mem_reg(xm_clk[i].addr, &xm_was[i], OP_READ)) ||
            !xm_v200_write(xm_clk[i].addr, xm_clk[i].val)) {
            xm_v200_undo(true);
            return;
        }
        xm_done++;
    }
    usleep(20000);
}

static void xm_hal_cleanup() {
    xm_v200_undo(false);
    restore_printk();
}

void setup_hal_xm() {
    open_i2c_sensor_fd = xm_open_sensor_fd;
    i2c_change_addr = dummy_sensor_i2c_change_addr;
    i2c_read_register = xm_sensor_read_register;
    i2c_write_register = xm_sensor_write_register;
    possible_i2c_addrs = xm_possible_i2c_addrs;
    if (xm_is_v200(chip_name)) {
        open_i2c_sensor_fd = xm_v200_open_sensor_fd;
        possible_i2c_addrs = xm_v200_possible_i2c_addrs;
        hal_sensor_buses = xm_v200_sensor_buses;
        hal_sensor_port_addrs = xm_v200_sensor_port_addrs;
        hal_enable_sensor_clock = xm_v200_enable_sensor_clock;
    }
    hal_cleanup = xm_hal_cleanup;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = xm_totalmem;
#endif
}

static unsigned long xm_media_mem() {
    FILE *f = fopen("/proc/umap/mmz", "r");
    if (!f)
        return 0;

    unsigned long mmem = 0;
    regex_t regex;
    regmatch_t matches[3];
    if (!regex_compile(&regex, "\\[(0x[0-9a-f]+)-+(0x[0-9a-f]+)\\]"))
        goto exit;

    char *line = NULL;
    size_t len = 0;
    ssize_t read;

    while ((read = getline(&line, &len, f)) != -1) {
        if (regexec(&regex, line, sizeof(matches) / sizeof(matches[0]),
                    (regmatch_t *)&matches, 0) == 0) {
            regoff_t start = matches[1].rm_so;
            regoff_t end = matches[1].rm_eo;
            line[end] = 0;
            unsigned long memstart = strtoul(line + start, NULL, 16);

            start = matches[2].rm_so;
            end = matches[2].rm_eo;
            line[end] = 0;
            unsigned long memend = strtoul(line + start, NULL, 16);

            mmem = (memend - memstart) / 1024;
            break;
        }
    }
    if (line)
        free(line);

exit:
    regfree(&regex);
    fclose(f);
    return mmem;
}

unsigned long xm_totalmem(unsigned long *media_mem) {
    *media_mem = xm_media_mem();
    return *media_mem + kernel_mem();
}

bool xm_detect_cpu(char *chip_name, uint32_t base) {
    char buf[256];
    (void)base;

    bool res =
        line_from_file("/proc/cpuinfo", "^Hardware.+(xm.+)", buf, sizeof(buf));
    if (!res) {
        // the vendor's XM533 kernel calls its machine qiandaohu
        if (!line_from_file("/proc/cpuinfo", "^Hardware.+(qiandaohu)", buf,
                            sizeof(buf)))
            return false;
        strcpy(buf, "xm533");
    }
    strcpy(chip_name, buf);
    char *ptr = chip_name;
    while (*ptr) {
        *ptr = toupper(*ptr);
        ptr++;
    }
    /* Only the two layouts hal/xm_padmux.c knows. Any other name keeps
     * generation 0, and pad mux answers that it has no table rather than
     * reading registers on a layout nobody checked. */
    if (!strcmp(chip_name, "XM510"))
        chip_generation = CHIP_XM510;
    if (!strcmp(chip_name, "XM530")) {
        chip_generation = CHIP_XM530; /* XM550 is the same die */
        uint32_t reg;
        if (mem_reg(0x100B001C, (uint32_t *)&reg, OP_READ)) {
            // bank_size, 0x2 for 512M and 0x3 for 1024M
            if (reg == 3)
                strcpy(chip_name, "XM550");
        }
    }

    return true;
}
