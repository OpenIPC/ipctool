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
#include "hal/die_id.h"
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

/* The chip ID's unique words, in the order the vendor kernel's sunxi_serial has
 * them. A chip in secure mode may hide them from us but not from that kernel,
 * whose file is the fallback. */
static bool allwinner_get_die_id(char *buf, size_t len) {
    uint32_t id[3], base = 0;

    if (len < 33)
        return false;
    if (!strcmp(chip_name, "s3")) /* and V3s */
        base = 0x01c23800;
    else if (chip_name[0] == 'V' || !strcmp(chip_name, "sun8iw21p1"))
        base = 0x03006200;
    if (base && mem_reg(base + 12, &id[0], OP_READ) &&
        mem_reg(base + 8, &id[1], OP_READ) &&
        mem_reg(base + 4, &id[2], OP_READ) && (id[0] | id[1])) {
        snprintf(buf, len, "%08x%08x%08x%08x", id[0], id[1], id[2] >> 16, 0);
        return true;
    }
    return line_from_file("/sys/class/sunxi_info/sys_info",
                          "sunxi_serial *: ([0-9a-f]{32})", buf, len) &&
           die_id_is_usable(buf);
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

static int i2c1_open_sensor_fd() {
    return universal_open_sensor_fd("/dev/i2c-1");
}

void allwinner_setup_hal() {
    hal_die_id = allwinner_get_die_id;
    possible_i2c_addrs = allwinner_possible_i2c_addrs;
    open_i2c_sensor_fd = i2c1_open_sensor_fd;
    if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = thermal_zone_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = allwinner_totalmem;
    hal_chip_properties = allwinner_chip_properties;
#endif
}
