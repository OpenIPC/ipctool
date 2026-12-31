#include "hal/fh.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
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
static unsigned char gc_addrs[] = {0x6e, 0x52, 0};
// 0x80 (0x40 7-bit): the V100 SDK's JX-F22/F23/F37 and the JX-K05 on
// Ginzzu's FH8856V100 cameras (OpenIPC/firmware#3269)
static unsigned char soi_addrs[] = {0x80, 0};
// the CV2003 of FH8852V201 cameras (#333): 0x6a there, and their firmware's
// driver tries 0x6c after it
static unsigned char cvsens_addrs[] = {0x6a, 0x6c, 0};

static sensor_addr_t fh_possible_i2c_addrs[] = {{SENSOR_SONY, sony_addrs},
                                                {SENSOR_SMARTSENS, ssens_addrs},
                                                {SENSOR_ONSEMI, onsemi_addrs},
                                                {SENSOR_OMNIVISION, omni_addrs},
                                                {SENSOR_GALAXYCORE, gc_addrs},
                                                {SENSOR_SOI, soi_addrs},
                                                {SENSOR_CVSENS, cvsens_addrs},
                                                {0, NULL}};

bool fh_detect_cpu(char *chip_name) {

    char buf[256];
    uint32_t sysctrl, ipver, chipinfo = 0, reg;
    unsigned int chip_id = 0;

    if (!line_from_file("/proc/cpuinfo", "Hardware.+: ([a-zA-Z0-9-]+)", buf,
                        sizeof(buf)))
        return false;

    mem_reg(REG_PMU_SYS_CTRL, (uint32_t *)&sysctrl, OP_READ);
    mem_reg(REG_PMU_IP_VER, (uint32_t *)&ipver, OP_READ);
    if (mem_reg(REG_PMU_CHIP_ID, (uint32_t *)&reg, OP_READ)) {
        switch (reg) {
        case 0x19112201:
            switch (sysctrl & 0xffffff) {
            case 0x00000001:
                strcpy(chip_name, "FH8852V200");
                chip_generation = CHIP_FH8852V200;
                break;
            case 0x00100001:
                strcpy(chip_name, "FH8856V200");
                chip_generation = CHIP_FH8856V200;
                break;
            case 0x00410001:
                strcpy(chip_name, "FH8858V200");
                chip_generation = CHIP_FH8858V200;
                break;
            case 0x00000002:
                strcpy(chip_name, "FH8852V210");
                chip_generation = CHIP_FH8852V210;
                break;
            case 0x00100002:
                strcpy(chip_name, "FH8856V210");
                chip_generation = CHIP_FH8856V210;
                break;
            case 0x00410002:
                strcpy(chip_name, "FH8858V210");
                chip_generation = CHIP_FH8858V210;
                break;
            case 0x00200001:
                strcpy(chip_name, "FH8856V201");
                chip_generation = CHIP_FH8856V201;
                break;
            case 0x00300001:
                strcpy(chip_name, "FH8858V201");
                chip_generation = CHIP_FH8858V201;
                break;
            }
            break;
        case 0x17092901:
            switch (ipver & 0xf) {
            case 0xc:
                strcpy(chip_name, "FH8852V100");
                chip_generation = CHIP_FH8852V100;
                break;
            case 0xd:
                strcpy(chip_name, "FH8856V100");
                chip_generation = CHIP_FH8856V100;
                break;
            }
            break;
        case 0x18112301:
            strcpy(chip_name, "FH8626V100");
            break;
        case 0x46488302:
            switch (ipver & 0x3f) {
            case 0x37:
                strcpy(chip_name, "FH8632");
                break;
            case 0x7:
                strcpy(chip_name, "FH8632v2");
                break;
            }
            break;
        case 0x20102801:
            /* The Cortex-A7 die FH8626V200 and FT-C203 are also built on. A
             * stock FH8852V201 U-Boot's chip table: package 0x00000003 under
             * mask 0x00FFFFFF at PMU 0x33C (OpenIPC/ipctool#319). The other
             * packages keep the kernel's own name. */
            mem_reg(REG_PMU_CHIP_INFO, &chipinfo, OP_READ);
            if ((chipinfo & 0xffffff) == 0x000003) {
                strcpy(chip_name, "FH8852V201");
                chip_generation = CHIP_FH8852V201;
            } else {
                strcpy(chip_name, buf);
            }
            break;
        case 0x20031601:
            /* mach-fh/fh_chipid.c reads the FH865x package from CHIP_INFO */
            mem_reg(REG_PMU_CHIP_INFO, &chipinfo, OP_READ);
            switch (chipinfo & 0xc) {
            case 0xc:
                strcpy(chip_name, "FH8652");
                break;
            case 0x8:
                strcpy(chip_name, "FH8656");
                break;
            case 0x4:
                strcpy(chip_name, "FH8658");
                break;
            }
            break;
        default:
            strcpy(chip_name, buf);
            break;
        }
        return true;
    }
    return false;
}

/*
 * FY01 (MC6630, MC6830) of Molchip, a Fullhan company. None of the cameras'
 * registers are there, and nothing known tells the two parts apart: the
 * device tree's name for the SoC is what there is.
 */
bool fh_molchip_detect_cpu(char *chip_name) {
    char buf[256];

    /* "arm,molchip,fy01" in the vendor's kernel, "molchip,fy01" in mainline's */
    if (!line_from_file("/proc/device-tree/compatible",
                        "^arm,molchip,(fy[0-9a-z]+)", buf, sizeof(buf)) &&
        !line_from_file("/proc/device-tree/compatible",
                        "^molchip,(fy[0-9a-z]+)", buf, sizeof(buf)))
        return false;
    for (char *p = buf; *p; p++)
        *p = toupper((unsigned char)*p);
    strcpy(chip_name, buf);
    return true;
}

/* A recorder: no sensor to probe for */
static sensor_addr_t fh_molchip_i2c_addrs[] = {{0, NULL}};

void fh_molchip_setup_hal() { possible_i2c_addrs = fh_molchip_i2c_addrs; }

static unsigned long fh_media_mem() {
    char buf[256];

    if (!line_from_file("/proc/driver/vmm", "total.size=([0-9A-Fx]+)", buf,
                        sizeof(buf)))
        return 0;
    return strtoul(buf, NULL, 10) * 1024;
}

unsigned long fh_totalmem(unsigned long *media_mem) {
    *media_mem = fh_media_mem();
    return kernel_mem();
}

/* The temperature sensor inside the RTC core, read as the vendor's
 * fh_rtc_get_tsensor_data() does: command 3 converts, command 0x31 fetches the
 * code. The core runs on the board's 32.768 kHz crystal, and one without it
 * stays busy for ever. */
#define FH_PMU_GATE 0xF0000020 /* a set bit stops the clock */
#define FH_RTC_STS 0xF1500000
#define FH_RTC_STS_IDLE (1u << 5)
#define FH_RTC_STS_BUSY (1u << 8 | 1u << 16)
#define FH_RTC_CMD 0xF1500014
#define FH_RTC_RD_DATA 0xF1500018

/* What the core answered, or -1 if it did not. */
static int fh_rtc_cmd(uint32_t cmd) {
    uint32_t sts = reg_rd(FH_RTC_STS);

    if (!(sts & FH_RTC_STS_IDLE) && (sts & FH_RTC_STS_BUSY))
        return -1;
    reg_wr(FH_RTC_STS, sts & ~FH_RTC_STS_IDLE);
    reg_wr(FH_RTC_CMD, cmd);
    for (int i = 0; i < 40; i++) {
        usleep(1000);
        if (reg_rd(FH_RTC_STS) & FH_RTC_STS_IDLE)
            return reg_rd(FH_RTC_RD_DATA);
    }
    return -1;
}

static float fh_rtc_temp(void) {
    const uint32_t id = reg_rd(REG_PMU_CHIP_ID);
    uint32_t bit = 1u << 28;
    int cof = 58, offset = -1; /* lut_cof, lut_offset of the board files */

    if (id == 0x18112301) /* FH8626V100 */
        bit = 1u << 1;
    else if (id == 0x20102801) /* FH8852V201, FH8626V200 */
        cof = 69, offset = -8;
    else if (id != 0x19112201) /* FH885xV200, V201 */
        return NAN;
    else if ((reg_rd(REG_PMU_SYS_CTRL) & 0xf) == 2) /* V210 */
        cof = 71, offset = -10;

    const uint32_t gate = reg_rd(FH_PMU_GATE);
    if (gate & bit)
        reg_wr(FH_PMU_GATE, gate & ~bit);
    const int code = fh_rtc_cmd(0x3) < 0 ? -1 : fh_rtc_cmd(0x31);
    if (gate & bit) /* this bit alone: the others are the kernel's */
        reg_wr(FH_PMU_GATE, reg_rd(FH_PMU_GATE) | bit);

    if (code <= 0 || code >= 0x1000)
        return NAN;
    /* the vendor's own sum, in tenths */
    return ((code * cof * 10 / 4096 + offset * 10) * 170 / 47 - 500) / 10.0f;
}

static float fh_get_temp() {
    const float t = fh_rtc_temp();
    return isnan(t) ? thermal_zone_temp() : t;
}

void fh_setup_hal() {
    possible_i2c_addrs = fh_possible_i2c_addrs;
    hal_temperature = fh_get_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = fh_totalmem;
#endif
}
