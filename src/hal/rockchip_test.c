/* Run the Rockchip HAL against fixture device-tree and sysfs inputs. Built
 * twice: as ipctool sees the HAL, and with STANDALONE_LIBRARY as libipchw --
 * and so ipcinfo -- does, where only the OTP can correct the tree. */
#undef NDEBUG
#include "hal/common.h"
#include <assert.h>
#include <dirent.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *compatible;
static size_t compatible_len;
static const char *present;
static const char *otp;
static size_t otp_len = 4;
static const char *sensor_compatible;
static const char *runtime_status;
static const char *device_dir;

static FILE *from_bytes(const char *data, size_t len) {
    if (!data)
        return NULL;
    FILE *f = tmpfile();
    assert(f && fwrite(data, 1, len, f) == len);
    rewind(f);
    return f;
}

static FILE *mock_fopen(const char *path, const char *mode) {
    assert(!strcmp(mode, "r"));
    if (!strcmp(path, "/proc/device-tree/compatible"))
        return from_bytes(compatible, compatible_len);
    if (!strcmp(path, "/sys/bus/nvmem/devices/rockchip-otp0/nvmem"))
        return from_bytes(otp, otp ? otp_len : 0);
    if (!strcmp(path, "/sys/devices/system/cpu/present"))
        return from_bytes(present, present ? strlen(present) : 0);
    if (strstr(path, "/1-001a/of_node/compatible"))
        return from_bytes(sensor_compatible, sensor_compatible
                                                 ? strlen(sensor_compatible) + 1
                                                 : 0);
    if (strstr(path, "/1-001a/power/runtime_status"))
        return from_bytes(runtime_status,
                          runtime_status ? strlen(runtime_status) : 0);
    return NULL;
}

static DIR *mock_opendir(const char *path) {
    assert(!strcmp(path, "/sys/bus/i2c/drivers/imx415"));
    return device_dir ? opendir(device_dir) : NULL;
}

#define fopen mock_fopen
#define opendir mock_opendir
#include "hal/rockchip.c"
#undef fopen
#undef opendir

int chip_generation;
char chip_name[128];
int i2c_adapter_nr;
sensor_addr_t *possible_i2c_addrs;
int (*open_i2c_sensor_fd)();
float (*hal_temperature)();
bool (*hal_die_id)(char *, size_t);
unsigned long (*hal_totalmem)(unsigned long *);
void (*hal_chip_properties)(cJSON *);

int universal_open_sensor_fd(const char *filename) {
    assert(!strcmp(filename, "/dev/i2c-2"));
    return 17;
}

unsigned long kernel_mem(void) { return 0; }
float thermal_zone_temp(void) { return 0; }
bool line_from_file(const char *path, const char *pattern, char *out,
                    size_t size) {
    (void)path;
    (void)pattern;
    (void)out;
    (void)size;
    return false;
}

static bool die_id_is(const char *name, const char *want) {
    char id[33];
    strcpy(chip_name, name);
    chip_generation =
        (!strcmp(name, "rv1103") || !strcmp(name, "rv1106")) ? RV1106 : 0;
    bool ok = rockchip_get_die_id(id, sizeof(id));
    return want ? ok && !strcmp(id, want) : !ok;
}

static void check_die_id(void) {
    static const char bytes[] = "RV\x11\x26\x04\x05\x06\x07\x08\x09\x0a\x0b\x0c"
                                "\x0d\x0e\x0f\x10\x11\x12\x13\x14\x15\x16\x17"
                                "\x18\x19";
    static const char blank[26];
    char full[26], small[32];

    otp = bytes;
    otp_len = 26;
    assert(die_id_is("rv1126", "0708090a0b0c0d0e0f10111213141516"));
    assert(die_id_is("rv1109", "0708090a0b0c0d0e0f10111213141516"));
    assert(die_id_is("rv1106", "0a0b0c0d0e0f10111213141516171819"));
    assert(die_id_is("rv1103", "0a0b0c0d0e0f10111213141516171819"));
    assert(die_id_is("rk3588", NULL));
    strcpy(chip_name, "rv1106");
    assert(!rockchip_get_die_id(small, sizeof(small)));
    otp_len = 25;
    assert(die_id_is("rv1106", NULL));
    otp_len = 26;
    otp = blank;
    assert(die_id_is("rv1106", NULL));
    memset(full, 0xff, sizeof(full));
    otp = full;
    assert(die_id_is("rv1126", NULL));
    otp = NULL;
    assert(die_id_is("rv1126", NULL));
    otp_len = 4;
    chip_name[0] = 0;
}

#ifdef STANDALONE_LIBRARY
static void check_name(const char *model, const char *cpus) {
    char actual[128];
    present = cpus;
    assert(rockchip_detect_cpu(actual) && !strcmp(actual, model));
}

int main(void) {
    check_die_id();
    static const char rv1109[] = "rockchip,rv1109-board\0rockchip,rv1109";
    compatible = rv1109;
    compatible_len = sizeof(rv1109);
    /* No OTP: the tree stands, four cores or not -- the core-count rule is
     * ipctool's alone. */
    check_name("rv1109", "0-3\n");
    /* The OTP corrects it here too: what ipcinfo -c says on the lab RV1126,
     * whose OTP reads 52 56 11 26. */
    otp = "RV\x11\x26";
    check_name("rv1126", "0-3\n");
    otp = "RV\x11\x09";
    check_name("rv1109", "0-3\n");
    compatible = "rockchip,rv1126";
    compatible_len = strlen(compatible) + 1;
    check_name("rv1109", "0-3\n");
    otp = "RV\x00\x00";
    check_name("rv1126", "0-3\n");
    puts("rockchip_test (standalone): ok");
}
#else
static void check_chip(const char *model, const char *cpus,
                       const char *expected_source, int adapter) {
    char actual[128];
    present = cpus;
    assert(rockchip_detect_cpu(actual) && !strcmp(actual, model));
    rockchip_setup_hal();
    assert(i2c_adapter_nr == adapter);
    cJSON *chip = cJSON_CreateObject();
    hal_chip_properties(chip);
    const cJSON *source = cJSON_GetObjectItem(chip, "source");
    if (expected_source)
        assert(source && !strcmp(source->valuestring, expected_source));
    else
        assert(!source);
    cJSON_Delete(chip);
    i2c_adapter_nr = 2;
    assert(open_i2c_sensor_fd(i2c_adapter_nr) == 17 && i2c_adapter_nr == 2);
}

int main(void) {
    check_die_id();
    static const char rv1109[] = "rockchip,rv1109-board\0rockchip,rv1109";
    compatible = rv1109;
    compatible_len = sizeof(rv1109);
    check_chip("rv1109", "0-1\n", NULL, 1);
    check_chip("rv1126", "0-3\n", "cpu-topology", 1);
    check_chip("rv1126", "0-1,4,7\n", "cpu-topology", 1);
    check_chip("rv1109", NULL, NULL, 1);
    check_chip("rv1109", "0-3,\n", NULL, 1);
    check_chip("rv1109", "0-3x\n", NULL, 1);
    check_chip("rv1109", "0-2,99999999999999999999\n", NULL, 1);
    check_chip("rv1109", "0-1,1-2\n", NULL, 1);
    check_chip("rv1109", "0-3\n4\n", NULL, 1);
    /* The OTP's cpu-code outranks both the tree and the core count. The lab
     * rv1126's OTP, read on the camera: 52 56 11 26. */
    otp = "RV\x11\x26";
    check_chip("rv1126", "0-3\n", "otp", 1);
    check_chip("rv1126", "0-1\n", "otp", 1);
    otp = "RV\x11\x09";
    check_chip("rv1109", "0-3\n", NULL, 1);
    otp = "RV\x00\x00";
    check_chip("rv1126", "0-3\n", "cpu-topology", 1);
    otp = NULL;
    compatible = "rockchip,rv1126";
    compatible_len = strlen(compatible) + 1;
    check_chip("rv1126", "0-1\n", NULL, 1);
    otp = "RV\x11\x09";
    check_chip("rv1109", "0-3\n", "otp", 1);
    otp = NULL;
    compatible = "rockchip,rk3588s";
    compatible_len = strlen(compatible) + 1;
    check_chip("rk3588", NULL, NULL, 1);
    static const char exact_after_board[] =
        "rockchip,rv1109-board\0rockchip,rv1126";
    compatible = exact_after_board;
    compatible_len = sizeof(exact_after_board);
    check_chip("rv1126", "0-1\n", NULL, 1);
    compatible = "rockchip,rv1106";
    compatible_len = strlen(compatible) + 1;
    check_chip("rv1106", NULL, NULL, 4);

    int bus;
    unsigned addr;
    bool suspended;
    assert(!rockchip_bound_imx415(&bus, &addr, &suspended));
    char dir[] = "/tmp/ipctool-rockchip.XXXXXX";
    device_dir = mkdtemp(dir);
    assert(device_dir);
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/1-001a", dir);
    assert(!rockchip_bound_imx415(&bus, &addr, &suspended));
    assert(!symlink("/dev/null", path));
    sensor_compatible = "sony,imx415-other";
    assert(!rockchip_bound_imx415(&bus, &addr, &suspended));
    sensor_compatible = "sony,imx415";
    runtime_status = "active\n";
    assert(rockchip_bound_imx415(&bus, &addr, &suspended));
    assert(bus == 1 && addr == 0x34 && !suspended);
    runtime_status = "suspended\n";
    assert(rockchip_bound_imx415(&bus, &addr, &suspended) && suspended);
    assert(!unlink(path) && !rmdir(dir));
    puts("rockchip_test: ok");
}
#endif
