#include "hal/realtek.h"

#include "hal/common.h"
#include "tools.h"

#include <string.h>

/* Realtek RTS3903 ("Taroko", RLX Linux) reports no Hardware/vendor_id line
 * and "machine : Unknown" in /proc/cpuinfo. chipid.c's generic dispatcher
 * matches the "system type" line ("RLX Linux for IPCam Platform"), and the
 * core name in "cpu model" confirms the part:
 *
 *   system type : RLX Linux for IPCam Platform
 *   machine     : Unknown
 *   cpu model   : Taroko V0.2  FPU V0.1
 */
bool rts3903_detect_cpu(char *chip_name) {
    char buf[256];

    if (!line_from_file("/proc/cpuinfo", "cpu model.+:.(\\w+)", buf,
                        sizeof(buf)))
        return false;

    if (strcmp(buf, "Taroko"))
        return false;

    strcpy(chip_name, "rts3903");
    return true;
}

/* No vendor HAL is needed: the stock kernel exposes standard MTD, I2C and
 * /proc/meminfo interfaces, so the universal sensor bus and memory readers
 * work as they do on any other board. */
void realtek_setup_hal() { setup_hal_fallback(); }
