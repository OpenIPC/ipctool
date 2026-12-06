#ifndef HAL_GOKE_H
#define HAL_GOKE_H

#include <stdbool.h>
#include <stddef.h>

/* The GK7101/GK7102 family: one ARM1176 die wearing several labels (GK7101,
 * GK7102, GK7102C, and their -S revisions). Its vendor kernel is a 3.4.43
 * machine named "Goke IPC Board" that registers no UART0 with /proc/iomem,
 * so the HiSilicon-style dispatch by the UART0 base in chipid.c cannot reach
 * it; it is picked up on the generic path instead. */

/* chip_generation for the family: the die wears several labels, so the
 * generation is the family, and getchipfamily() answers "gk710x" for it --
 * the string OPENIPC_SOC_FAMILY carries. Not a chip-ID register value the
 * hardware hands out (the family has none that is known), just a key in
 * the shape of the HISI_V* and GOKE_7206 constants. */
#define GOKE_710X 0x71000100

bool gk710x_detect_cpu(char *chip_name);
void gk710x_setup_hal(void);

/* The model, as far as a kernel release string names it: "7102s" out of
 * "Linux version 3.4.43-Goke-gk7102s (...)", "7102c" out of one naming the
 * C revision. The builds known here name no family (OpenIPC's
 * CONFIG_LOCALVERSION is "-Goke", the vendor kernel's "-gk"), so on them
 * this answers false; it stays for builds whose LOCALVERSION carries the
 * part. Shared with the test. */
bool gk710x_model_from_kernel_version(const char *version, char *out,
                                      size_t outlen);

/* The model, as the vendor media driver names it: the id on the wire tracks
 * the module build, not the silicon -- the vendor-prebuilt v2.0.0 r10973
 * media.ko answers 2 ("GK7101") on the same GK7102C-A board the v2.1.0
 * stack answers 7 ("GK7102C_A") for -- so only 7 is believed, as "7102c",
 * and every other id is left to the caller's family fallback. Shared with
 * the test. */
bool gk710x_model_from_media_ioctl(int id, char *out, size_t outlen);

#endif /* HAL_GOKE_H */
