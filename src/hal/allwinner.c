#include "hal/allwinner.h"

#include <arpa/inet.h>
#include <dirent.h>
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

static sensor_addr_t allwinner_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},     {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs}, {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, gc_addrs}, {0, NULL}};

bool allwinner_detect_cpu(char *chip_name) {
    char buf[256];

    if (!line_from_file("/proc/device-tree/compatible", "allwinner,(sun.*)",
                        buf, sizeof(buf)))
        return false;
    strcpy(chip_name, buf);
    if (!strcmp(chip_name, "sun8iw8p1"))
        strcpy(chip_name, "s3");
    if (!strcmp(chip_name, "sun8iw19p1"))
        strcpy(chip_name, "V83x");
    return true;
}

/* The serial as the vendor kernel's sys_info prints it, which a secure chip
 * gives through its monitor; else the same words of the chip ID: at 0x1C23800
 * on the V3s and S3, at 0x3006200 on the V83x and the V85x (sun8iw21p1). */
bool allwinner_get_die_id(char *buf, size_t len) {
    uint32_t id[3], base;

    if (len < 33)
        return false;
    if (!line_from_file("/sys/class/sunxi_info/sys_info",
                        "sunxi_serial *: ([0-9a-f]{32})", buf, len)) {
        if (!strcmp(chip_name, "s3"))
            base = 0x01c23800;
        else if (!strcmp(chip_name, "V83x") ||
                 !strcmp(chip_name, "sun8iw21p1"))
            base = 0x03006200;
        else
            return false;
        for (int i = 0; i < 3; i++)
            if (!mem_reg(base + 4 * (3 - i), &id[i], OP_READ))
                return false;
        snprintf(buf, len, "%08x%08x%08x%08x", id[0], id[1], id[2] >> 16, 0);
    }
    return buf[strspn(buf, "0")] != 0;
}

#ifndef STANDALONE_LIBRARY
static void allwinner_chip_properties(cJSON *j_inner) {
    char buf[64];

    if (allwinner_get_die_id(buf, sizeof(buf)))
        ADD_PARAM("id", buf);
}
#endif

unsigned long allwinner_totalmem(unsigned long *media_mem) {
    return kernel_mem();
}

float allwinner_get_temp() {
    float ret = -237.0;
    char buf[16];
    if (line_from_file("/sys/class/thermal/thermal_zone0/temp", "(.+)", buf,
                       sizeof(buf))) {
        ret = strtof(buf, NULL);
    }
    return (float)ret / 1000;
}

static int i2c1_open_sensor_fd() {
    return universal_open_sensor_fd("/dev/i2c-1");
}

void allwinner_setup_hal() {
    possible_i2c_addrs = allwinner_possible_i2c_addrs;
    open_i2c_sensor_fd = i2c1_open_sensor_fd;
    if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = allwinner_get_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = allwinner_totalmem;
    hal_chip_properties = allwinner_chip_properties;
#endif
}
