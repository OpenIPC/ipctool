#ifndef HAL_ANYKA_H
#define HAL_ANYKA_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The chip-ID word sits at the foot of the system controller, which every
 * AK37/AK39 memory map puts at the same physical address. /proc/iomem does
 * not name it -- the audio driver claims the surrounding 64 KB as
 * "akpcm_AnalogCtrlRegs" -- so it has to be spelled out here. */
#define AK_PA_SYSCTRL 0x08000000
#define AK_REG_CHIP_ID (AK_PA_SYSCTRL + 0x00)
/* The AK3918AV130 keeps its ID at the far end of the same block
 * (mach-ak3918av130.c: AK_VA_SYSCTRL + 0x3FC). */
#define AK_REG_CHIP_ID_AV (AK_PA_SYSCTRL + 0x3FC)

/* chip_generation values. The ID word names a generation, never the exact
 * part: a vendor kernel compares it against the single constant picked by its
 * CONFIG_CPU_AK39xx and prints whichever name it was built for, so the same
 * 0x20160100 is announced as AK3916, AK3918 or AK3919 by three different
 * boards. The part number comes from the machine string instead. */
/* The first generation, Aimer39 (AK3918, AK3916, AK3910): its 0x20120100 is
 * shared with some AK3918EV200 boards, so the board string decides. */
/* A constant whose low nibble is 0 spells its part's suffix in its low 16
 * bits, 0xE200 being EV200, and anyka_model_name() prints it; the others have
 * none to give. */
#define AK39_EV1 0x3918E101
#define AK39_EV2 0x3918E200
#define AK39_EV3 0x3918E300
#define AK39_EV330 0x3939E330
#define AK39_EV300L 0x3918E30C
#define AK39_AV100 0x3918A100
#define AK39_AV130 0x3918A130
#define AK37_D 0x3737D001
#define AK37_E 0x3737E001

bool anyka_detect_cpu(char *chip_name);
bool anyka_get_die_id(char *buf, size_t len);
void anyka_setup_hal();

/* The parsing, split out and given its inputs as arguments. Nobody on the
 * project has an Anyka camera, so anyka_test.c feeding these fixture files is
 * the only check this code gets; anyka_detect_cpu() always passes the real
 * /proc paths. */
bool anyka_machine_name(const char *cpuinfo, char *out, size_t outlen);
int anyka_generation(uint32_t chip_id);
void anyka_model_name(const char *machine, const char *compat, int generation,
                      char *out, size_t outlen);
unsigned long anyka_media_mem(const char *cmdline, const char *iomem);
unsigned long anyka_dt_memsize(const char *reg_path);
unsigned anyka_cis_divider(uint32_t pll1);

/* The AV100's chip temperature, split from the paths the HAL reads so
 * anyka_test.c can feed fixtures, as the parsers above are. */
/* anyka_tsensor_found() walks a bus directory -- the real one is
 * /sys/bus/platform/devices -- for the device the vendor's ak_tsensor
 * driver binds to, named for its register block: 800024c.tsensor on the
 * AK3918AV100, the same node in the AV100X trees. It answers the device's
 * path when one is there, attributes or not: those come with the driver,
 * not the device. */
bool anyka_tsensor_found(const char *bus_dir, char *out, size_t outlen);
/* anyka_tsensor_temp() reads one such device: the chip temperature, or
 * NAN where there is no reading -- the driver leaves chip_temperature 0.0
 * until enabled, and enabling it is the camera's load_anyka's call, not
 * ours. The text is the value's millidegrees as two halves, "%ld.%ld"
 * with the second unpadded and sign-carrying ("56.9" being 56.009 and
 * "-3.-500" -3.5), and is put back together before strtof(). */
float anyka_tsensor_temp(const char *dir);

#endif /* HAL_ANYKA_H */
