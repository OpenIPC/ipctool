#include "hal/gm.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <unistd.h>

#include "hal/common.h"
#include "tools.h"

static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char ssens_addrs[] = {0x60, 0};
#ifndef STANDALONE_LIBRARY
/* 0x42: the OV77xx, on GM8126 cameras. 0x60: the OV9710, on a GM8128 (#321);
 * OmniVision is probed before SmartSens, which shares the address. */
static unsigned char omni_addrs[] = {0x6c, 0x42, 0x60, 0};
#else
static unsigned char omni_addrs[] = {0x6c, 0};
#endif
#ifndef STANDALONE_LIBRARY
/* 0xBA: the Aptina MT9P006, on GM8128 cameras */
static unsigned char onsemi_addrs[] = {0x20, 0xba, 0};
#else
static unsigned char onsemi_addrs[] = {0x20, 0};
#endif
static unsigned char gc_addrs[] = {0x6e, 0};

static sensor_addr_t gm_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},     {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs}, {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, gc_addrs}, {0, NULL}};

bool gm_detect_cpu(char *chip_name) {

    char buf[256];
    char chip[256];

    if (!line_from_file("/proc/pmu/chipver", "([0-9]+)", buf, sizeof(buf)))
        return false;
    sprintf(chip_name, "GM%.4s", buf);
    return true;
}

#ifndef STANDALONE_LIBRARY
/* The GM8126 generation's die from its PMU ID word (0x99000000 >> 8):
 * 0x812610 GM8126, 0x812620 GM8126 MP, 0x812621 and 0x812622 GM8128 MP
 * (GM8128_MP_CHIP_ID and GM8128_MP1_CHIP_ID in the vendor pmu.h; the
 * GM8128s of #305 and #321 read 0x812622). NULL for anything else. */
static const char *gm8126_die(unsigned long ver) {
    switch (ver) {
    case 0x812621:
    case 0x812622:
        return "GM8128";
    case 0x812610:
    case 0x812620:
        return "GM8126";
    }
    return NULL;
}

/* A mainline kernel: no /proc/pmu, the device tree names the chip. The
 * GM8126 is old and rare: only ipctool knows it, not ipcinfo. Its tree is
 * "grainmedia,gm8126" for the GM8128 too (#321), so there the PMU's ID
 * word decides, read from the register; a kernel that refuses /dev/mem
 * keeps the tree's name. */
bool gm_dt_detect_cpu(char *chip_name) {
    static const char prefix[] = "grainmedia,gm";
    char buf[256];

    FILE *f = fopen("/proc/device-tree/compatible", "r");
    if (!f)
        return false;
    size_t len = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[len] = 0;

    /* NUL-separated strings, the board's before the chip's */
    for (char *s = buf; s < buf + len; s += strlen(s) + 1) {
        if (!strncmp(s, prefix, sizeof(prefix) - 1)) {
            sprintf(chip_name, "GM%.4s", s + sizeof(prefix) - 1);
            uint32_t id;
            const char *die;
            if (!strcmp(chip_name, "GM8126") &&
                mem_reg(0x99000000, &id, OP_READ) &&
                (die = gm8126_die(id >> 8)))
                strcpy(chip_name, die);
            return true;
        }
    }
    return false;
}

/* The PMU's ID word (0x99000000 >> 8) as the vendor 2.6.28 kernel shows it:
 * the value under "Attribute name : pmuver" in /proc/pmu/attribute. */
static unsigned long gm_pmuver() {
    char line[128], name[32];
    bool ours = false;
    unsigned long ver = 0;

    FILE *f = fopen("/proc/pmu/attribute", "r");
    if (!f)
        return 0;
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "Attribute name : %31s", name) == 1)
            ours = !strcmp(name, "pmuver");
        else if (ours && sscanf(line, "Attribute value: %lu", &ver) == 1)
            break;
    }
    fclose(f);
    return ver;
}

/* The vendor 2.6.28 kernel of the GM8126 generation says "Hardware :
 * Faraday GM8126" whatever the die, and has no /proc/pmu/chipver. It tells
 * the dies apart on its boot line ("IC: GM8128 MP") from the PMU ID word
 * (gm8126_die()). Without one of those the Hardware line names only the
 * generation, so that is all the report claims. */
bool gm_faraday_detect_cpu(char *chip_name) {
    char buf[256];

    if (!line_from_file("/proc/cpuinfo", "Hardware.+:.Faraday.GM([0-9]+)", buf,
                        sizeof(buf)))
        return false;

    const char *die = gm8126_die(gm_pmuver());
    strcpy(chip_name, die ? die : "GM812x");
    return true;
}

/* A module of that name is in /proc/modules: the vendor's sensor driver,
 * where two sensors answer with one ID. */
bool gm_module_loaded(const char *name) {
    FILE *f = fopen("/proc/modules", "r");
    if (!f)
        return false;
    char line[256];
    size_t len = strlen(name);
    bool found = false;
    while (!found && fgets(line, sizeof(line), f))
        found = !strncmp(line, name, len) && line[len] == ' ';
    fclose(f);
    return found;
}
#endif

static unsigned long gm_media_mem() {
    char buf[256];
    // Fixme: this seems to be currently allocated size
    if (!line_from_file("/proc/frammap/ddr_info", "size:.([0-9A-Fx]+)", buf,
                        sizeof(buf)))
        return 0;
    return strtoul(buf, NULL, 16) / 1024;
}

unsigned long gm_totalmem(unsigned long *media_mem) {
    *media_mem = gm_media_mem();
    return kernel_mem();
}

float gm_get_temp() {
    float ret = -237.0;
    char buf[16];
    if (line_from_file("/sys/class/thermal/thermal_zone0/temp", "(.+)", buf,
                       sizeof(buf))) {
        ret = strtof(buf, NULL);
    }
    return ret;
}

void gm_setup_hal() {
    possible_i2c_addrs = gm_possible_i2c_addrs;
    if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = gm_get_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = gm_totalmem;
#endif
}
