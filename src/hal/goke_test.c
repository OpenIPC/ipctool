/* Hardware-free cover for the GK710x model naming and the sensor-address
 * table's invariants: the kernel release string is what OpenIPC builds
 * answer with, the media driver's chip id what the vendor's own falls back
 * to (half-believed, per the id-2 story below). goke.c is linked rather
 * than included: nothing the test needs is file-static. */

#include <stdio.h>
#include <string.h>

#include "hal/common.h"
#include "hal/goke.h"

/* The sensor table goke.c exports for exactly this check: the element type
 * lives in hal/common.h, which includes goke.h, so the header cannot name
 * it. */
extern sensor_addr_t gk710x_possible_i2c_addrs[];

int chip_generation;
char chip_name[128];

static int failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
            failures++;                                                        \
        }                                                                      \
    } while (0)

int main() {
    char buf[32];

    CHECK(gk710x_model_from_kernel_version(
              "Linux version 3.4.43-Goke-gk7102s (builder@openipc) "
              "(arm-openipc-linux-musleabi-gcc) #1 PREEMPT",
              buf, sizeof(buf)));
    CHECK(!strcmp(buf, "7102s"));

    /* The vendor kernel names no family at all. */
    CHECK(gk710x_model_from_kernel_version("Linux version 3.4.43-gk "
                                           "(wx@ubuntu) #40 PREEMPT",
                                           buf, sizeof(buf)) == false);

    /* Case-insensitive, and nothing past the part number's "s". */
    CHECK(gk710x_model_from_kernel_version("GK7102S extras", buf, sizeof(buf)));
    CHECK(!strcmp(buf, "7102s"));

    /* The C revision keeps its letter, as the media driver's chip id 7
     * spells it ("7102c") -- a GK7102C is not reported as a GK7102. */
    CHECK(gk710x_model_from_kernel_version("3.4.43-Goke-gk7102c", buf,
                                           sizeof(buf)));
    CHECK(!strcmp(buf, "7102c"));
    CHECK(gk710x_model_from_kernel_version("Gk7102C (builder@openipc)", buf,
                                           sizeof(buf)));
    CHECK(!strcmp(buf, "7102c"));

    /* The bare die, and release text that is not the part's name. */
    CHECK(gk710x_model_from_kernel_version("3.4.43-Goke-gk7102", buf,
                                           sizeof(buf)));
    CHECK(!strcmp(buf, "7102"));
    CHECK(gk710x_model_from_kernel_version("3.4.43-Goke-gk7102-rt", buf,
                                           sizeof(buf)));
    CHECK(!strcmp(buf, "7102"));

    CHECK(gk710x_model_from_kernel_version("3.4.43-Goke-gk7101", buf,
                                           sizeof(buf)));
    CHECK(!strcmp(buf, "7101"));

    /* A die number is not a GK710x one. */
    CHECK(gk710x_model_from_kernel_version("3.4.43-gk7205v200", buf,
                                           sizeof(buf)) == false);

    /* Short buffers refuse rather than truncate. */
    CHECK(gk710x_model_from_kernel_version("3.4.43-Goke-gk7102s", buf, 5) ==
          false);

    /* The SDK's GK_CHIP_ID values, as the module builds answer them: the
     * vendor prebuilt (v2.0.0 r10973) answers 2 -- "GK7101" -- on the very
     * GK7102C-A board the v2.1.0 stack answers 7 for, so only 7 is
     * believed and every other id, 2 included, falls through to the
     * family. */
    CHECK(gk710x_model_from_media_ioctl(7, buf, sizeof(buf)));
    CHECK(!strcmp(buf, "7102c"));
    CHECK(gk710x_model_from_media_ioctl(2, buf, sizeof(buf)) == false);
    CHECK(gk710x_model_from_media_ioctl(5, buf, sizeof(buf)) == false);
    CHECK(gk710x_model_from_media_ioctl(-1, buf, sizeof(buf)) == false);

    /* The sensor table's invariants: jxf37's 0x8c opens the SOI list -- the
     * part the tested board carries, and the order a probe sweep follows --
     * and no word in any list is one of the two (8-bit 0x80/0x82, 7-bit
     * 0x40/0x41) that wedge the gk-i2c driver on bus 1 of that board. */
    CHECK(gk710x_possible_i2c_addrs[0].sensor_type == SENSOR_SOI);
    CHECK(gk710x_possible_i2c_addrs[0].addrs[0] == 0x8c);
    for (sensor_addr_t *row = gk710x_possible_i2c_addrs; row->addrs; row++)
        for (unsigned char *a = row->addrs; *a; a++)
            CHECK(*a != 0x80 && *a != 0x82);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
