#include "hal/ingenic.h"

#include <math.h>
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
static unsigned char gc_addrs[] = {0x6e, 0x52, 0x42, 0};
static unsigned char soi_addrs[] = {0x60, 0x80, 0};
static unsigned char superpix_addrs[] = {0x78, 0};
/* MIS parts sit at 0x30 (7-bit), like SmartSens: openingenic carries mis2003
 * for T21, mis2006/2008/4001/5001 for T31 and mis4001 for T41, all probed
 * there by their 0x3000/0x3001 ID. */
static unsigned char imagedesign_addrs[] = {0x60, 0};

static sensor_addr_t ingenic_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},
    {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs},
    {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, gc_addrs},
    {SENSOR_SOI, soi_addrs},
    {SENSOR_SUPERPIX, superpix_addrs},
    {SENSOR_IMAGEDESIGN, imagedesign_addrs},
    {0, NULL}};

typedef unsigned char uint8;
typedef unsigned short uint16;

#define _BYTE uint8
#define _WORD uint16

#define HIWORD(x) (*((_WORD *)&(x) + 1))
#define BYTEn(x, n) (*((_BYTE *)&(x) + n))
#define BYTE2(x) BYTEn(x, 2)

static int get_cpu_id() {
    uint32_t soc_id = 0, cppsr = 0;
    uint32_t subsoctype = 0, subremark = 0, subsoctypet40 = 0, subsoctypet41 = 0;

    if (!mem_reg(0x1300002C, &soc_id, OP_READ))
        return -1;
    if (!mem_reg(0x10000034, &cppsr, OP_READ))
        return -1;
    if (!mem_reg(0x13540238, &subsoctype, OP_READ))
        return -1;
    if (!mem_reg(0x13540231, &subremark, OP_READ))
        return -1;
    if (soc_id >> 28 != 1)
        return -1;
    switch ((soc_id << 4) >>
            0x10) { // T10/T20 have different calculation method
    case 5:
        chip_generation = 0x10;
        switch ((uint8_t)cppsr) {
        case 0:
            return 1;
        case 1:
            return 0;
        case 0x10:
            return 2;
        default:
            return -1;
        }
    case 0x2000:
        chip_generation = 0x20;
        switch ((uint8_t)cppsr) {
        case 1:
            return 3;
        case 16:
            return 4;
        default:
            return -1;
        }
    }
    switch ((soc_id >> 12) & 0xff) {
    case 0x30:
        chip_generation = 0x30;
        if ((uint8_t)cppsr == 1) {
            switch (HIWORD(subsoctype)) {
            case 0x1111:
                return 7;
            case 0x3333:
                return 7;
            case 0x2222:
                return 8;
            case 0x4444:
                return 9;
            case 0x5555:
                return 10;
            default:
                return 8;
            }
        } else {
            if ((uint8_t)cppsr == 0x10)
                return 6;
            return -1;
        }
    case 0x21:
        chip_generation = 0x21;
        if ((uint8_t)cppsr == 1) {
            if (HIWORD(subsoctype) != 0x3333) {
                if (HIWORD(subsoctype) != 0x1111) {
                    if (HIWORD(subsoctype) == 0x5555)
                        return 14;
                    return 13;
                }
                return 12;
            }
            return 11;
        } else if ((uint8_t)cppsr != 0x10) {
            return -1;
        }
        return 11;
    case 0x23:
        chip_generation = 0x23;
        switch (HIWORD(subsoctype)) {
        case 0x1111:
            return 36;
        case 0x2222:
            return 37;
        default:
            return -1;
        }
    case 0x31:
        chip_generation = 0x31;
        if ((uint8_t)cppsr == 1) {
            if (BYTE2(subremark)) {
                if (BYTE2(subremark) != (uint8_t)cppsr) {
                    if (BYTE2(subremark) != 3) {
                        if (BYTE2(subremark) != 7) {
                            if (BYTE2(subremark) != 0xF)
                                return -1;
                            return 15;
                        }
                        return 16;
                    }
                    return 15;
                }
                return 16;
            } else {
                switch (HIWORD(subsoctype)) {
                case 0x1111:
                    return 16;
                case 0x2222:
                    return 17;
                case 0x3333:
                    return 15;
                case 0x4444:
                    return 18;
                case 0x5555:
                    return 20;
                case 0x6666:
                    return 23;
                case 0xcccc:
                    return 19;
                case 0xdddd:
                    return 21;
                case 0xeeee:
                    return 22;
                default:
                    return 16;
                }
            }
        } else if ((uint8_t)cppsr != 0x10) {
            return -1;
        }
        return 15;
    case 0x40:
        chip_generation = 0x40;
        if (!mem_reg(0x13540250, &subsoctypet40, OP_READ))
            return -1;
        switch (HIWORD(subsoctypet40)) {
        case 0x1111:
            return 24;
        case 0x8888:
            return 25;
        case 0x7777:
            return 26;
        case 0x4444:
            return 27;
        case 0xAAAA:
            /* A T41NQ that reports the T40 family's SoC ID (0x10040003),
             * measured on an owner's camera (OpenIPC/majestic#376); no T40
             * grade uses this code.
             *
             * chip_generation 0x41 is what gives it T41's pad table. Before,
             * it came out "unknown" with chip_generation still 0x40, and pad
             * lookups quietly used T40's table: a pin muxed by name would
             * have been set from T40's function list on a T41. */
            chip_generation = 0x41;
            return 34;
        case 0x9999:
            /* The same for a T41LQ: SoC ID 0x10040003 (family 0x40),
             * subtype 0x9999, the code the 0x41 branch gives the T41LQ.
             * Measured on a VStarcam Q07, whose stock SPL prints "Board
             * info: T41LQ". Before, it came out "unknown" and ipcinfo -f
             * said "t40", so OpenIPC's load_ingenic asked for tx-isp-t40
             * and the camera had no video. */
            chip_generation = 0x41;
            return 31;
        default:
            return -1;
        }
    case 0x41:
        chip_generation = 0x41;
        if (!mem_reg(0x13540250, &subsoctypet41, OP_READ))
            return -1;
        switch (HIWORD(subsoctypet41)) {
        case 0x3333:
            return 28;
        case 0x5555:
            return 29;
        case 0x8888:
            return 30;
        case 0x9999:
            return 31;
        case 0x1111:
            return 32;
        case 0x7777:
            return 33;
        case 0xAAAA:
            return 34;
        /* 0x6666 and 0x4444 as the T41 SDK's own SPL names them (Ingenic
         * SDK 1.2.0, u-boot common/spl/spl.c), and as OpenIPC/u-boot's
         * openipc-ingenic SPL prints them. The SDK gives the T41XQ no
         * code of its own; its U-Boot is the T41ZX's. */
        case 0x6666:
            return 35;
        case 0x4444:
            return 38;
        default:
            return -1;
        }
    default:
        return -1;
    }
}

static const char *ingenic_cpu_name() {
    switch (get_cpu_id()) {
    case 0:
        return "T10";
    case 1:
    case 2:
        return "T10L";
    case 3:
        return "T20";
    case 4:
        return "T20L";
    case 5:
        return "T20X";
    case 6:
        return "T30L";
    case 7:
        return "T30N";
    case 8:
        return "T30X";
    case 9:
        return "T30A";
    case 10:
        return "T30Z";
    case 11:
        return "T21L";
    case 12:
        return "T21N";
    case 13:
        return "T21X";
    case 14:
        return "T21Z";
    case 15:
        return "T31L";
    case 16:
        return "T31N";
    case 17:
        return "T31X";
    case 18:
        return "T31A";
    case 19:
        return "T31AL";
    case 20:
        return "T31ZL";
    case 21:
        return "T31ZC";
    case 22:
        return "T31LC";
    case 23:
        return "T31ZX";
    case 24:
        return "T40N";
    case 25:
        return "T40NN";
    case 26:
        return "T40XP";
    case 27:
        return "T40A";
    case 28:
        return "T41L";
    case 29:
        return "T41ZL";
    case 30:
        return "T41LC";
    case 31:
        return "T41LQ";
    case 32:
        return "T41N";
    case 33:
        return "T41ZN";
    case 34:
        return "T41NQ";
    case 35:
        return "T41ZX";
    case 36:
        return "T23N";
    case 37:
        return "T23X";
    case 38:
        return "T41A";
    }
    return "unknown";
}

bool ingenic_detect_cpu(char *chip_name) {
    strcpy(chip_name, ingenic_cpu_name());
    return true;
}

#ifndef STANDALONE_LIBRARY
#define INGENIC_CHIP_ID 0x13540200
#define INGENIC_CHIP_ID_OLD 0x1354023C

/* The number each chip is given at the factory: the first 12 bytes of the
 * eFuse on every T series SoC, which is also where the efuse driver of
 * Ingenic's kernels takes its efuse_chip_id from. Printed low byte first, as
 * that driver does:
 *
 * 0x13540200: 0xEBD9102F
 * 0x13540204: 0x3A922801
 * 0x13540208: 0x00001456
 * result: 2f10d9eb0128923a56140000
 *
 * On a T20L these 12 bytes are blank, and the only number that is not the
 * grade is the word after it, 0x1354023C. So T10, T20 and T30 fall back to
 * that one, as 8 digits. */
bool ingenic_get_chip_id(char *buf, size_t len) {
    uint32_t val[3];

    if (len < 3 * 8 + 1)
        return false;

    for (int i = 0; i < 3; i++) {
        if (!mem_reg(INGENIC_CHIP_ID + 4 * i, &val[i], OP_READ))
            return false;
    }
    if (!(val[0] | val[1] | val[2])) {
        if (chip_generation != T10 && chip_generation != T20 &&
            chip_generation != T30)
            return false;
        if (!mem_reg(INGENIC_CHIP_ID_OLD, &val[0], OP_READ) || !val[0])
            return false;
        snprintf(buf, len, "%08x", __builtin_bswap32(val[0]));
        return true;
    }

    snprintf(buf, len, "%08x%08x%08x", __builtin_bswap32(val[0]),
             __builtin_bswap32(val[1]), __builtin_bswap32(val[2]));
    return true;
}

static void ingenic_chip_properties(cJSON *j_inner) {
    char buf[32];

    if (ingenic_get_chip_id(buf, sizeof(buf)))
        ADD_PARAM("id", buf);
}
#endif

static unsigned long ingenic_media_mem() {
    char buf[256];

    if (!line_from_file("/proc/cmdline", "rmem=([0-9x]+)", buf, sizeof(buf)))
        return 0;
    return strtoul(buf, NULL, 10);
}

unsigned long ingenic_totalmem(unsigned long *media_mem) {
    *media_mem = (ingenic_media_mem() < 1024) ? ingenic_media_mem() * 1024
                                              : ingenic_media_mem();
    return kernel_mem();
}

float ingenic_get_temp() {
    char buf[16];
    if (!line_from_file("/sys/class/thermal/thermal_zone0/temp", "(.+)", buf,
                        sizeof(buf)))
        return NAN;
    /* Millidegrees, like everything under /sys/class/thermal. Returning the
     * raw value would have reported a 45 C chip as 45000. */
    return strtof(buf, NULL) / 1000;
}

/* Honours the adapter number instead of re-deriving it from the chip name on
 * every call. The per-chip default now lands in i2c_adapter_nr at setup, which
 * is both what the report prints as the bus and what the fall-through sweep in
 * getsensorid() varies -- the sweep re-opened the same node every iteration
 * while this function ignored its argument. */
static int ingenic_open_i2c_fd(int adapter_nr) {
    char adapter_name[FILENAME_MAX];

    snprintf(adapter_name, sizeof(adapter_name), "/dev/i2c-%d", adapter_nr);

    return universal_open_sensor_fd(adapter_name);
}

static void ingenic_enable_sensor_clock() {
    FILE *f;
    char buf[16];

    if (line_from_file("/proc/jz/clock/cgu_cim/enable", "(.+)", buf,
                       sizeof(buf))) {
        if (!strcmp(buf, "disabled")) {
            f = fopen("/proc/jz/clock/cgu_cim/enable", "w");
            /* The file is readable at 0600 and we may not be root, or the
             * kernel may not offer it for writing at all. Unchecked, this was
             * a null fprintf() -- a segfault where the honest outcome is a
             * probe that finds no sensor. It matters more since the probe path
             * began re-arming the clock before every attempt rather than once
             * per run: the same null is now reached up to seven times. */
            if (!f)
                return;
            fprintf(f, "%s", "1");
            uint32_t direct;
            mem_reg(0x10010030, &direct, OP_READ);
            direct &= ~(1 << 18);
            mem_reg(0x10010030, &direct, OP_WRITE);
            mem_reg(0x10010040, &direct, OP_READ);
            direct |= 1 << 18;
            mem_reg(0x10010040, &direct, OP_WRITE);
            fclose(f);
        }
    }
}

void setup_hal_ingenic() {
    ingenic_enable_sensor_clock();
    possible_i2c_addrs = ingenic_possible_i2c_addrs;
    i2c_adapter_nr = !strncmp(chip_name, "T40", 3) ? 1 : 0;
    open_i2c_sensor_fd = ingenic_open_i2c_fd;
    /* Dropped by accident in 6e697a7, whose subject was the sensor clock. No
     * Ingenic SoC up to and including T40 has a die temperature sensor, so no
     * Ingenic kernel registers a thermal zone and the guard leaves
     * hal_temperature NULL -- which is why nothing noticed. Kept in the shape
     * the other sysfs-reading HALs use so that a kernel which ever grows a
     * zone needs no change here, and so -t keeps answering honestly rather
     * than through a function no caller can reach. */
    if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = ingenic_get_temp;
    /* Also as a hook, because the call above only ever runs once: getchipname()
     * caches the chip id and returns before ever reaching here again. Anything
     * that gates the clock off afterwards — the vendor SDK does, on the way
     * down — would otherwise leave every later probe reading an unclocked
     * sensor and reporting that there is none. */
    hal_enable_sensor_clock = ingenic_enable_sensor_clock;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = ingenic_totalmem;
    hal_chip_properties = ingenic_chip_properties;
#endif
}
