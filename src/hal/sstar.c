#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <linux/i2c-dev.h>
#include <sys/ioctl.h>

#include "chipid.h"
#include "hal/common.h"
#include "hal/sstar.h"
#include "tools.h"

static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char gc_addrs[] = {0x42, 0x52, 0x62, 0x6E, 0};
static unsigned char ssens_addrs[] = {0x60, 0};
static unsigned char superpix_addrs[] = {0x78, 0};
static unsigned char omni_addrs[] = {0x6C, 0};
static unsigned char onsemi_addrs[] = {0x20, 0};
static unsigned char soi_addrs[] = {0x80, 0};
static unsigned char cvsens_addrs[] = {0x6A, 0};

static sensor_addr_t sstar_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},
    {SENSOR_GALAXYCORE, gc_addrs},
    {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_SUPERPIX, superpix_addrs},
    {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_ONSEMI, onsemi_addrs},
    {SENSOR_SOI, soi_addrs},
    {SENSOR_CVSENS, cvsens_addrs},
    {0, NULL},
};

static unsigned char ifliegen_gc_addrs[] = {0x20, 0x42, 0x52, 0x62, 0x6E, 0};

static sensor_addr_t ifliegen_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},
    {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, ifliegen_gc_addrs},
    {SENSOR_SUPERPIX, superpix_addrs},
    {SENSOR_ONSEMI, onsemi_addrs},
    {SENSOR_SOI, soi_addrs},
    {0, NULL},
};

bool mstar_detect_cpu(char *chip_name) {
    uint32_t val = 0;

    if (mem_reg(MSTAR_ADDR, &val, OP_READ)) {
        switch (val & 0xF000) {
        case 0x6000:
            strcpy(chip_name, "MSC313E");
            break;
        case 0x7000:
            strcpy(chip_name, "MSC316DC");
            break;
        case 0x8000:
            strcpy(chip_name, "MSC318");
            break;
        }
        return true;
    }

    return false;
}

bool sstar_detect_cpu(char *chip_name) {
    uint32_t val = 0;

    if (mem_reg(SSTAR_ADDR, &val, OP_READ)) {
        chip_generation = val;

        switch (val) {
        case IFADO:
            strcpy(chip_name, "SSC37X");
            break;
        case INFINITY2M:
            /* SSD201/SSD202 and the SSR62x NVR parts are one generation;
             * the bond strap tells the package. The IPL reads its low byte
             * and prints it after "D-": an SSR621Q (Xiongmai NBD80S16S)
             * prints "D-1b"; 0x1D and 0x1E are the SSD201's and SSD202D's.
             * Any other package, or a strap that cannot be read, keeps the
             * group's name, as for the other generations. An SSR621Q (Jooan
             * JA-8108 NVR) with the BROM tag ...I2m_ROM... was reported as
             * "unknown" before this case. */
            strcpy(chip_name, "SSD20X");
            if (mem_reg(SSTAR_BOND_ADDR, &val, OP_READ)) {
                switch (val & 0xFF) {
                case I2M_BOND_SSR621Q:
                    strcpy(chip_name, "SSR621Q");
                    break;
                case I2M_BOND_SSD201:
                    strcpy(chip_name, "SSD201");
                    break;
                case I2M_BOND_SSD202D:
                    strcpy(chip_name, "SSD202D");
                    break;
                }
            }
            break;
        case INFINITY5:
            strcpy(chip_name, "SSC32X");
            break;
        case INFINITY6:
            strcpy(chip_name, "SSC32X");
            break;
        case INFINITY6B:
            strcpy(chip_name, "SSC33X");
            break;
        case INFINITY6E:
            strcpy(chip_name, "SSC33X");
            break;
        case MERCURY6:
            strcpy(chip_name, "SSC35X");
            break;
        case INFINITY6C:
            strcpy(chip_name, "SSC37X");
            break;
        case INFINITY6F:
            strcpy(chip_name, "SSC37X");
            break;
        }
        return true;
    }

    return false;
}

bool sgs_detect_cpu(char *chip_name) {
    uint32_t val = 0;

    if (!mem_reg(SSTAR_ADDR, &val, OP_READ) || (val & 0xFF) != IFLIEGEN)
        return false;
    chip_generation = IFLIEGEN;
    strcpy(chip_name, "SSC38X");
    return true;
}

static bool sstar_read_die_id(char *buf, size_t len, uint32_t base, int words) {
    uint32_t val = 0, any = 0;

    for (uint32_t addr = base + 4 * (words - 1); addr >= base; addr -= 4) {
        if (!mem_reg(addr, &val, OP_READ)) {
            return false;
        }
        any |= val;
        int outsz = snprintf(buf, len, "%04X", val);
        buf += outsz;
        len -= outsz;
    }

    return any != 0;
}

bool sstar_get_die_id(char *buf, size_t len) {
    uint32_t base = 0, bank = 0;
    int words = 3;

    if (!chip_generation) {
        return false;
    }

    if (chip_generation == INFINITY6E) {
        base = CHIP_ADDR1;
    } else if (chip_generation == IFADO) {
        base = CHIP_ADDR3;
    } else if (chip_generation == INFINITY6C || chip_generation == IFLIEGEN) {
        base = CHIP_ADDR4;
        words = 4;
    } else if (chip_generation == MERCURY6) {
        base = CHIP_ADDR4;
    } else {
        base = CHIP_ADDR2;
    }
    if (len < 4 * (size_t)words + 1)
        return false;

    if (base != CHIP_ADDR2)
        return sstar_read_die_id(buf, len, base, words);

    /* These registers show one half of the eFuse or the other, and an SSR621Q
     * boots with the one that has no ID: 197900000000 on every read. The
     * vendor kernels' msys_read_uuid() selects the ID's half first; here the
     * selection is also put back. */
    if (!mem_reg(CHIP_ADDR2_BANK, &bank, OP_READ))
        return false;
    if (!(bank & CHIP_ADDR2_BANK_HIGH))
        return sstar_read_die_id(buf, len, base, words);

    uint32_t low = bank & ~CHIP_ADDR2_BANK_HIGH;
    if (!mem_reg(CHIP_ADDR2_BANK, &low, OP_WRITE_16))
        return false;
    bool ok = sstar_read_die_id(buf, len, base, words);
    mem_reg(CHIP_ADDR2_BANK, &bank, OP_WRITE_16);
    return ok;
}

static bool sstar_detect_brom_tag(uint32_t addr, char *buf) {
    mem_reg(addr, (uint32_t*)buf, OP_READ);

    if (buf[0] == 'M' && buf[1] == 'V' && buf[2] == 'X') {
        for (int i = 1; i < 8; i++) {
            mem_reg(addr + i * 4, (uint32_t*)(buf + i * 4), OP_READ);
        }
        return true;
    }

    return false;
}

/* Honours the adapter number rather than hardcoding the one SigmaStar
 * normally wires the sensor to. Two things were wrong while it did not: the
 * report printed `bus: 0` for a sensor answering on /dev/i2c-1, because the
 * bus field comes from i2c_adapter_nr and nothing kept the two in step; and
 * the fall-through sweep in getsensorid() re-opened the same node on every
 * iteration, so a sensor on any other bus could never be found. */
static int sstar_open_sensor_fd(int adapter_nr) {
    char adapter_name[FILENAME_MAX];

    snprintf(adapter_name, sizeof(adapter_name), "/dev/i2c-%d", adapter_nr);

    return universal_open_sensor_fd(adapter_name);
}

static const char *sstar_temp_path(void) {
    return access(TEMP_PATH, R_OK) ? TEMP_PATH_SSTAR : TEMP_PATH;
}

static float sstar_get_temp() {
    char buf[16];

    if (!line_from_file(sstar_temp_path(), "Temperature.(.+)",
                buf, sizeof(buf))) {
        return 0;
    }

    return strtof(buf, NULL);
}

static unsigned long sstar_media_mem() {
    char buf[256];

    if (!line_from_file(CMD_PATH, "mma_heap=[^ ]+sz=(\\w+)",
                buf, sizeof(buf))) {
        return 0;
    }

    return strtoul(buf, NULL, 16) / 1024;
}

#ifndef STANDALONE_LIBRARY
static unsigned long sstar_totalmem(unsigned long *media_mem) {
    *media_mem = sstar_media_mem();
    return *media_mem + kernel_mem();
}

static void sstar_chip_properties(cJSON *j_inner) {
    char buf[128];

    const char *chip_family = getchipfamily();
    if (chip_family) {
        ADD_PARAM("family", chip_family);
    }

    if (sstar_get_die_id(buf, sizeof buf)) {
        ADD_PARAM("id", buf);
    }

    if (sstar_detect_brom_tag(BROM_ADDR1, buf) ||
            sstar_detect_brom_tag(BROM_ADDR2, buf)) {
        ADD_PARAM("tag", buf);
    }
}
#endif

void sstar_setup_hal() {
    hal_die_id = sstar_get_die_id;
    /* The bus SigmaStar wires the sensor to, and now the value the report
     * prints, since the two are finally the same number. */
    i2c_adapter_nr = 1;
    open_i2c_sensor_fd = sstar_open_sensor_fd;
    possible_i2c_addrs = chip_generation == IFLIEGEN
                             ? ifliegen_possible_i2c_addrs
                             : sstar_possible_i2c_addrs;
    if (!access(sstar_temp_path(), R_OK)) {
        hal_temperature = sstar_get_temp;
    } else if (chip_generation == IFLIEGEN && !access(SGS_TEMP_PATH, R_OK)) {
        hal_temperature = thermal_zone_temp;
    }
#ifndef STANDALONE_LIBRARY
    hal_totalmem = sstar_totalmem;
    hal_chip_properties = sstar_chip_properties;
#endif
}
