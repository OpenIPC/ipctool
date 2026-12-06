#include "hal/goke.h"

#include <ctype.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "chipid.h"
#include "hal/common.h"
#include "tools.h"

/* The sensor addresses the stock GK710x detection carries, as 8-bit words
 * (the common opener shifts them down one): read out of the stock
 * sensor_detect.bin, which pairs a 7-bit address with the ID registers its
 * part answers. They are the six sensors the vendor firmware knows, and the
 * probes sensors.c runs cover every one of them:
 *
 *   jxf37  0x46  SOI          0x0a=0x0f, 0x0b=0x37
 *   jxh62  0x36  SOI          0x0a=0xa0, 0x0b=0x62
 *   gc2053 0x37  GalaxyCore   0xf0=0x20, 0xf1=0x53
 *   gc1034 0x21  GalaxyCore   0xf0=0x10, 0xf1=0x34
 *   mis2003 0x30 ImageDesign  0x3000=0x20, 0x3001=0x03
 *   ov9732 0x36  OmniVision   0x300a=0x97, 0x300b=0x32
 */
static unsigned char soi_addrs[] = {0x8c, 0x6c, 0};
static unsigned char gc_addrs[] = {0x6e, 0x42, 0};
static unsigned char omni_addrs[] = {0x6c, 0};
static unsigned char imagedesign_addrs[] = {0x60, 0};

static sensor_addr_t gk710x_possible_i2c_addrs[] = {
    {SENSOR_SOI, soi_addrs},
    {SENSOR_GALAXYCORE, gc_addrs},
    {SENSOR_OMNIVISION, omni_addrs},
    {SENSOR_IMAGEDESIGN, imagedesign_addrs},
    {0, NULL}};

/* Which of the two adapters a sensor sits behind is board wiring, not
 * silicon: /proc/iomem names i2c.0 and i2c.1 with nothing to tell them
 * apart. Nominate bus 0 and let probe_sensor()'s sweep carry the question to
 * the other. */
#define GK710X_SENSOR_BUS 0

/* The first "gk710" in the string, whatever its case: the family is the
 * GK710x one, and a release naming another ("3.4.43-gk7205v200") is not
 * claimed by it. */
static const char *find_gk710(const char *s) {
    for (; s[0] && s[1] && s[2] && s[3] && s[4]; s++)
        if ((s[0] | 32) == 'g' && (s[1] | 32) == 'k' && s[2] == '7' &&
            s[3] == '1' && s[4] == '0')
            return s;
    return NULL;
}

/* "Linux version 3.4.43-Goke-gk7102s (...)": OpenIPC builds spell the family
 * in the kernel release, and chip_name is what is left once the "gk" prefix
 * has moved to getchipname(), which puts it back. One trailing letter -- the
 * "c" of the C revisions or the "s" of the -S revisions -- is part of the
 * part number and stays, so a release naming gk7102c answers "7102c" as the
 * media driver's chip id 7 does; any other letter is release text, not the
 * part, and is dropped. The vendor kernel ("3.4.43-gk") names nothing and
 * returns false. */
bool gk710x_model_from_kernel_version(const char *version, char *out,
                                      size_t outlen) {
    if (!version)
        return false;

    const char *p = find_gk710(version);
    if (!p || !isdigit((unsigned char)p[5]))
        return false;

    size_t len = 4; /* "710" + one die digit */
    if ((p[6] | 32) == 'c' || (p[6] | 32) == 's')
        len = 5;

    if (outlen <= len)
        return false;
    for (size_t i = 0; i < len; i++)
        out[i] = tolower((unsigned char)p[2 + i]);
    out[len] = '\0';
    return true;
}

/* The media driver answers a _IOR('v', 0x70, int) on /dev/gk_video with one
 * of the SDK's GK_CHIP_ID values. The two observed are mapped; anything else
 * is left to the caller to report as the family. The reader is separate so
 * the mapping can be tested without a camera. */
#define GK_MEDIA_GET_CHIP_ID _IOR('v', 0x70, int) /* 0x80047670 */

bool gk710x_model_from_media_ioctl(int id, char *out, size_t outlen) {
    const char *model = NULL;
    switch (id) {
    case 2:
        model = "7101";
        break;
    case 7:
        model = "7102c";
        break;
    }
    if (!model || outlen <= strlen(model))
        return false;
    strcpy(out, model);
    return true;
}

static int gk710x_media_chip_id(void) {
    int fd = open("/dev/gk_video", O_RDWR);
    if (fd < 0)
        return -1;

    int id = -1;
    int rc = ioctl(fd, GK_MEDIA_GET_CHIP_ID, &id);
    close(fd);

    if (rc < 0 || id < 0)
        return -1;
    return id;
}

/* Reached through the generic path, so the /proc/iomem UART dispatch above
 * has already found nothing it knows -- on a GK710x that is the normal
 * course of events: the vendor kernel registers no uart.0 resource, and
 * ipctool used to answer such a camera with "SoC not recognised". */
bool gk710x_detect_cpu(char *chip_name) {
    char buf[256];

    /* Every GK710x kernel is MACHINE_START("Goke IPC Board"), so the
     * Hardware line is the one signal every one of them gives. It says the
     * vendor, not the family -- guard it with a device only a Goke kernel
     * registers, or any Goke family yet to be learned would be reported by
     * this one. */
    if (!line_from_file("/proc/cpuinfo", "Hardware.+:.(Goke)", buf,
                        sizeof(buf)))
        return false;

    if (!line_from_file("/proc/iomem", "(gk-sd|gk-eth|musb-gk|gk-wdt|gk-gpio)",
                        buf, sizeof(buf)))
        return false;

    /* The model, best source first. OpenIPC's kernel names the family in its
     * release string, in either case, and is exact; the vendor media driver's
     * chip id is the only signal the vendor kernel gives -- and the one
     * OpenIPC's media.ko gets wrong (it hands out GK_CHIP_ID_GK7101 for a
     * GK7102C), which is why it is asked second. */
    if (line_from_file("/proc/version", "([Gg][Kk]710[0-9][A-Za-z]*)", buf,
                       sizeof(buf)) &&
        gk710x_model_from_kernel_version(buf, chip_name, 128))
        return true;

    int id = gk710x_media_chip_id();
    if (gk710x_model_from_media_ioctl(id, chip_name, 128))
        return true;

    /* Neither source named the part, but the family is certain: report it
     * rather than refuse the whole hardware report -- memory, flash and the
     * sensor probe below do not depend on knowing the die. */
    strcpy(chip_name, "710x");
    return true;
}

void gk710x_setup_hal() {
    possible_i2c_addrs = gk710x_possible_i2c_addrs;
    i2c_adapter_nr = GK710X_SENSOR_BUS;
}
