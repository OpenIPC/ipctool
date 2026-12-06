#ifndef HAL_GOKE_H
#define HAL_GOKE_H

#include <stdbool.h>
#include <stddef.h>

/* The GK7101/GK7102 family: one ARM1176 die wearing several labels (GK7101,
 * GK7102, GK7102C, and their -S revisions). Its vendor kernel is a 3.4.43
 * machine named "Goke IPC Board" that registers no UART0 with /proc/iomem,
 * so the HiSilicon-style dispatch by the UART0 base in chipid.c cannot reach
 * it; it is picked up on the generic path instead. */

bool gk710x_detect_cpu(char *chip_name);
void gk710x_setup_hal(void);

/* The model, as far as the kernel release string names it: "gk7102s" out of
 * "Linux version 3.4.43-Goke-gk7102s (...)", "gk7102c" out of one naming the
 * C revision. Shared with the test. */
bool gk710x_model_from_kernel_version(const char *version, char *out,
                                      size_t outlen);

/* The model, as the vendor media driver names it: GK_CHIP_ID_GK7101 is 2 and
 * GK_CHIP_ID_GK7102C_A is 7. Shared with the test. */
bool gk710x_model_from_media_ioctl(int id, char *out, size_t outlen);

#endif /* HAL_GOKE_H */
