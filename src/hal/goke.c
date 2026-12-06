#include "hal/goke.h"

#include <ctype.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include "chipid.h"
#include "hal/common.h"
#include "tools.h"

/* The sensor addresses a GK710x probe sweeps, as 8-bit words (the common
 * opener shifts them down one; the names below quote the 7-bit form). The
 * first six are the stock sensor_detect.bin's, with the ID registers its
 * parts answer, and the probes sensors.c runs cover every one of them:
 *
 *   jxf37  0x46  SOI          0x0a=0x0f, 0x0b=0x37
 *   jxh62  0x36  SOI          0x0a=0xa0, 0x0b=0x62
 *   gc2053 0x37  GalaxyCore   0xf0=0x20, 0xf1=0x53
 *   gc1034 0x21  GalaxyCore   0xf0=0x10, 0xf1=0x34
 *   mis2003 0x30 ImageDesign  0x3000=0x20, 0x3001=0x03
 *   ov9732 0x36  OmniVision   0x300a=0x97, 0x300b=0x32
 *
 * The OpenIPC package ships 20 further sensor configs for this family
 * (goke-osdrv-gk710x/files/sensor/config/), and the words their parts
 * answer go in per vendor: SmartSens' SC1035/SC1045/SC1135/SC1145/SC2035/
 * SC2045/SC2135 at 0x60 (their OpenIPC drivers' word), Sony's IMX122/
 * IMX291/IMX323 at 0x1a, onsemi's AR0130/AR0237 at 0x20 (what the OpenIPC
 * ar0130 and ar0237 drivers ask for, not the Aptina-default 0x10),
 * GalaxyCore's GC1024 at 0x29, and the OmniVision family's other two SCCB
 * words 0x30/0x60 beside the stock 0x36 (the package's ov9732 answer; its
 * OV2710/OV9750 drivers name 0x6c -- left out until a board answers
 * there).
 *
 * 7-bit 0x40/0x41 -- the 8-bit 0x80/0x82 -- are deliberately absent: on
 * this SoC they wedge the gk-i2c driver on bus 1, and they are the words
 * the remaining SOI configs (jxf22, jxh42, jxh61) answer. MIS1002 and
 * BG0701 wait on detectors sensors.c does not carry yet, so no address of
 * theirs is swept either. */
static unsigned char soi_addrs[] = {0x8c, 0x6c, 0};
static unsigned char ssens_addrs[] = {0xc0, 0};
static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char onsemi_addrs[] = {0x40, 0};
static unsigned char gc_addrs[] = {0x6e, 0x42, 0x52, 0};
static unsigned char omni_addrs[] = {0x6c, 0x60, 0xc0, 0};
static unsigned char imagedesign_addrs[] = {0x60, 0};

sensor_addr_t gk710x_possible_i2c_addrs[] = {
    {SENSOR_SOI, soi_addrs},
    {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_SONY, sony_addrs},
    {SENSOR_ONSEMI, onsemi_addrs},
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

/* A kernel release that names the part, either case: chip_name is what is
 * left once the "gk" prefix has moved to getchipname(), which puts it back.
 * One trailing letter -- the "c" of the C revisions or the "s" of the -S
 * revisions -- is part of the part number and stays, so a release naming
 * gk7102c answers "7102c" as the media driver's chip id 7 does; any other
 * letter is release text, not the part, and is dropped. The builds known
 * here name no family -- OpenIPC's CONFIG_LOCALVERSION is "-Goke" and the
 * vendor kernel's is "-gk", so /proc/version says "3.4.43-Goke" and this
 * returns false -- but a build whose LOCALVERSION carries the part
 * ("-Goke-gk7102s" and the like) is answered here, exact. */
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
 * of the SDK's GK_CHIP_ID values: 1 GK7102, 2 GK7101, 3 GK7102S, 4 GK7101S,
 * 5 GK7102C, 7 GK7102C_A, 8 GK7102C_T, 9 GK7102C_W (6 has no name in the
 * stock sensordetect, which is where the enum is read off). The value on
 * the wire tracks the module build, not the silicon: on the same GK7102C-A
 * board the vendor-prebuilt media.ko the OpenIPC package ships (v2.0.0,
 * svn r10973) answers 2 -- "GK7101" -- while the v2.1.0 vendor stack
 * answers 7. Taking 2 at face value would therefore label a GK7102C a
 * GK7101 on exactly the builds this HAL runs under, so only 7 is believed
 * and every other id -- 2 included -- is left to the caller's family
 * fallback. The reader is separate so the mapping can be tested without a
 * camera. */
#define GK_MEDIA_GET_CHIP_ID _IOR('v', 0x70, int) /* 0x80047670 */

bool gk710x_model_from_media_ioctl(int id, char *out, size_t outlen) {
    const char *model = NULL;
    switch (id) {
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

/* Reached through the generic path with the "Goke" pattern already matched
 * against the Hardware line -- every GK710x kernel is
 * MACHINE_START("Goke IPC Board"), so that is the one signal each of them
 * gives -- meaning the /proc/iomem UART dispatch above has already found
 * nothing it knows. On a GK710x that is the normal course of events: the
 * vendor kernel registers no uart.0 resource, and ipctool used to answer
 * such a camera with "SoC not recognised". What is left to guard is a
 * device only a Goke kernel registers, or any Goke family yet to be
 * learned would be reported by this one. */
bool gk710x_detect_cpu(char *chip_name) {
    char buf[256];

    if (!line_from_file("/proc/iomem", "(gk-sd|gk-eth|musb-gk|gk-wdt|gk-gpio)",
                        buf, sizeof(buf)))
        return false;

    /* The family is certain from here on, whatever ends up naming the die:
     * one ARM1176 wearing several labels, so the generation is the family
     * and getchipfamily() answers "gk710x" for it. */
    chip_generation = GOKE_710X;

    /* The model, best source first. A kernel release naming the part is
     * exact, in either case -- but the builds known here do not: OpenIPC's
     * CONFIG_LOCALVERSION is "-Goke" and the vendor kernel's is "-gk", so
     * /proc/version says "3.4.43-Goke" and names no model. The vendor media
     * driver's chip id is what answers on those -- and the one OpenIPC's
     * packaged prebuilt gets wrong (v2.0.0 r10973 hands out
     * GK_CHIP_ID_GK7101 on a GK7102C), which is why it is asked second and
     * only half-believed. */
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
