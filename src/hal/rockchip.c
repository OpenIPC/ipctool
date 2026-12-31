#include "hal/rockchip.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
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
static unsigned char imagedesign_addrs[] = {0x60, 0};

static sensor_addr_t rockchip_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},     {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_ONSEMI, onsemi_addrs}, {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_GALAXYCORE, gc_addrs}, {SENSOR_IMAGEDESIGN, imagedesign_addrs},
    {0, NULL}};

#ifndef STANDALONE_LIBRARY
static bool four_present_cpus(void) {
    FILE *f = fopen("/sys/devices/system/cpu/present", "r");
    if (!f)
        return false;

    char *mask = NULL;
    size_t capacity = 0;
    ssize_t len = getline(&mask, &capacity, f);
    bool complete = fgetc(f) == EOF && !ferror(f);
    fclose(f);
    long count = 0;
    long previous = -1;
    char *p = mask;
    if (!complete || len <= 0 || memchr(mask, 0, len))
        goto done;

    while (isdigit((unsigned char)*p)) {
        char *end;
        errno = 0;
        long first = strtol(p, &end, 10);
        long last = first;
        if (*end == '-' && isdigit((unsigned char)end[1]))
            last = strtol(end + 1, &end, 10);
        if (errno == ERANGE || first <= previous || last > INT_MAX ||
            last < first || last - first >= 4 - count)
            break;

        count += last - first + 1;
        previous = last;
        if (*end == '\n')
            end++;
        if (!*end) {
            free(mask);
            return count == 4;
        }
        if (*end != ',')
            break;
        p = end + 1;
    }

done:
    free(mask);
    return false;
}

#endif

/* The SoC id the boot ROM's OTP carries, the one the vendor kernel's
 * rockchip-cpuinfo trusts: rv1126.dtsi declares it as cpu-code@2, two bytes
 * big-endian, 0x1109 or 0x1126. The device tree cannot settle it, because
 * boards ship an RV1109 board's tree on an RV1126 (the Ebaina camera behind
 * #316, and the lab rv1126, both "rockchip,rv1109" over four cores and an OTP
 * reading 52 56 11 26). 0 when the OTP is not exposed. */
static bool rockchip_otp_read(unsigned char *buf, size_t len) {
    FILE *f = fopen("/sys/bus/nvmem/devices/rockchip-otp0/nvmem", "r");
    if (!f)
        return false;
    size_t n = fread(buf, 1, len, f);
    fclose(f);
    return n == len;
}

static unsigned rockchip_otp_cpu_code(void) {
    unsigned char head[4];
    if (!rockchip_otp_read(head, sizeof(head)))
        return 0;
    return head[2] << 8 | head[3];
}

/* The 16 bytes the vendor device trees name "id": id@a in rv1106.dtsi, id@7 in
 * rv1126.dtsi. The Serial in /proc/cpuinfo is a CRC of them. */
bool rockchip_get_die_id(char *buf, size_t len) {
    unsigned char otp[0x0a + 16];
    unsigned at, any = 0, all = 0xff;

    if (!strcmp(chip_name, "rv1103") || !strcmp(chip_name, "rv1106"))
        at = 0x0a;
    else if (!strcmp(chip_name, "rv1109") || !strcmp(chip_name, "rv1126"))
        at = 0x07;
    else
        return false;
    if (len < 33 || !rockchip_otp_read(otp, at + 16))
        return false;
    for (int i = 0; i < 16; i++) {
        any |= otp[at + i];
        all &= otp[at + i];
        snprintf(buf + 2 * i, 3, "%02x", otp[at + i]);
    }
    return any && all != 0xff;
}

#ifndef STANDALONE_LIBRARY
static const char *chip_source;
#endif

bool rockchip_detect_cpu(char *name) {
    FILE *f = fopen("/proc/device-tree/compatible", "r");
    if (!f)
        return false;

    const char prefix[] = "rockchip,";
    char *entry = NULL;
    size_t capacity = 0;
    ssize_t len;
    bool found = false;
    while ((len = getdelim(&entry, &capacity, '\0', f)) > 0) {
        if (entry[len - 1] != '\0' ||
            strncmp(entry, prefix, sizeof(prefix) - 1))
            continue;
        const char *model = entry + sizeof(prefix) - 1;
        if (model[0] != 'r' || (model[1] != 'k' && model[1] != 'v'))
            continue;
        size_t digits = strspn(model + 2, "0123456789");
        if (!digits || digits + 2 >= sizeof(chip_name))
            continue;

        size_t model_len = digits + 2;
        bool exact = !model[model_len];
        if (!found || exact) {
            memcpy(name, model, model_len);
            name[model_len] = 0;
            found = true;
        }
        if (exact)
            break;
    }
    free(entry);
    fclose(f);
    if (!found)
        return false;

#ifndef STANDALONE_LIBRARY
    chip_source = NULL;
#endif
    if (!strcmp(name, "rv1109") || !strcmp(name, "rv1126")) {
        unsigned code = rockchip_otp_cpu_code();
        const char *otp_name =
            code == 0x1109 ? "rv1109" : code == 0x1126 ? "rv1126" : NULL;
#ifndef STANDALONE_LIBRARY
        if (otp_name) {
            if (strcmp(name, otp_name))
                chip_source = "otp";
        } else if (!strcmp(name, "rv1109") && four_present_cpus()) {
            /* No OTP to read: four cores is still no RV1109. */
            otp_name = "rv1126";
            chip_source = "cpu-topology";
        }
#endif
        if (otp_name)
            strcpy(name, otp_name);
    }

    chip_generation =
        (!strcmp(name, "rv1103") || !strcmp(name, "rv1106")) ? RV1106 : 0;
    return true;
}

#ifndef STANDALONE_LIBRARY
static void rockchip_chip_properties(cJSON *j_inner) {
    if (chip_source)
        ADD_PARAM("source", chip_source);

    char id[33];
    if (rockchip_get_die_id(id, sizeof(id)))
        ADD_PARAM("id", id);
}

static bool imx415_compatible(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f)
        return false;

    char *entry = NULL;
    size_t capacity = 0;
    bool match = false;
    ssize_t len;
    while ((len = getdelim(&entry, &capacity, '\0', f)) > 0) {
        if (entry[len - 1] == '\0' && !strcmp(entry, "sony,imx415")) {
            match = true;
            break;
        }
    }
    free(entry);
    fclose(f);
    return match;
}

bool rockchip_bound_imx415(int *bus, unsigned *addr, bool *suspended) {
    const char driver[] = "/sys/bus/i2c/drivers/imx415";
    DIR *dir = opendir(driver);
    if (!dir)
        return false;

    bool found = false;
    struct dirent *entry;
    while ((entry = readdir(dir))) {
        int adapter, consumed;
        unsigned address;
        if (sscanf(entry->d_name, "%d-%4x%n", &adapter, &address, &consumed) !=
                2 ||
            adapter < 0 || address > 0x7f || entry->d_name[consumed])
            continue;

        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s/of_node/compatible", driver,
                 entry->d_name);
        if (!imx415_compatible(path))
            continue;

        // Entries under the driver's sysfs directory are its bound devices.
        char state[16];
        snprintf(path, sizeof(path), "%s/%s/power/runtime_status", driver,
                 entry->d_name);
        *suspended = false;
        FILE *f = fopen(path, "r");
        if (f) {
            *suspended =
                fgets(state, sizeof(state), f) &&
                (!strcmp(state, "suspended\n") || !strcmp(state, "suspended"));
            fclose(f);
        }
        *bus = adapter;
        *addr = address << 1;
        found = true;
        if (*suspended)
            break;
    }
    closedir(dir);
    return found;
}
#endif

static unsigned get_size_from_proc(const char *filename) {
    FILE *fp = fopen(filename, "r");
    if (fp == NULL)
        return 0;

    unsigned value = 0;
    int ret = fread(&value, 1, sizeof(value), fp);
    value = ntohl(value);

    fclose(fp);
    return value;
}

static unsigned long rockchip_media_mem() {
    unsigned long total = 0;
    char buf[320] = {0};

    const char *proc_dir = "/proc/device-tree/reserved-memory";
    DIR *dir = opendir(proc_dir);
    if (!dir)
        return false;

    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (*entry->d_name && *entry->d_name != '.' &&
            entry->d_type == DT_DIR) {
            snprintf(buf, sizeof(buf), "%s/%s/size", proc_dir, entry->d_name);
            unsigned size = get_size_from_proc(buf);
            total += size;
        }
    }

    closedir(dir);
    return total / 1024;
}

unsigned long rockchip_totalmem(unsigned long *media_mem) {
    *media_mem = rockchip_media_mem();
    return *media_mem + kernel_mem();
}

float rockchip_get_temp() {
    float ret = -237.0;
    char buf[16];
    if (line_from_file("/sys/class/thermal/thermal_zone0/temp", "(.+)", buf,
                       sizeof(buf))) {
        ret = strtof(buf, NULL);
    }
    return (float)ret / 1000;
}

static int rockchip_open_i2c_fd(int adapter) {
    char adapter_name[FILENAME_MAX];

    snprintf(adapter_name, sizeof(adapter_name), "/dev/i2c-%d", adapter);

    return universal_open_sensor_fd(adapter_name);
}

void rockchip_setup_hal() {
    i2c_adapter_nr = chip_generation == RV1106 ? 4 : 1;
    possible_i2c_addrs = rockchip_possible_i2c_addrs;
    open_i2c_sensor_fd = rockchip_open_i2c_fd;
    if (!access("/sys/class/thermal/thermal_zone0/temp", R_OK))
        hal_temperature = rockchip_get_temp;
#ifndef STANDALONE_LIBRARY
    hal_totalmem = rockchip_totalmem;
    hal_chip_properties = rockchip_chip_properties;
#endif
}