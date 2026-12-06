/* Hardware-free cover for the GK710x model naming: the kernel release string
 * is what OpenIPC builds answer with, the media driver's chip id what the
 * vendor's own falls back to. goke.c is linked rather than included:
 * nothing the test needs is file-static. */

#include <stdio.h>
#include <string.h>

#include "hal/goke.h"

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

    /* The SDK's GK_CHIP_ID values: 2 is a GK7101, 7 a GK7102C-A. */
    CHECK(gk710x_model_from_media_ioctl(2, buf, sizeof(buf)));
    CHECK(!strcmp(buf, "7101"));
    CHECK(gk710x_model_from_media_ioctl(7, buf, sizeof(buf)));
    CHECK(!strcmp(buf, "7102c"));
    CHECK(gk710x_model_from_media_ioctl(5, buf, sizeof(buf)) == false);
    CHECK(gk710x_model_from_media_ioctl(-1, buf, sizeof(buf)) == false);

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    return 0;
}
