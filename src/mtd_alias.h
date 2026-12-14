#ifndef MTD_ALIAS_H
#define MTD_ALIAS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Marks alias[i] for each partition that is another name for flash the
 * others already cover -- Novatek's "all", 0..chip size, after "loader" to
 * "encrypt". Where the kernel gives offsets (has_off), it is a partition the
 * smaller ones inside it cover from end to end: holding one is not enough.
 * OpenIPC's "firmware" is kernel + rootfs and goes, while "rootfs_data" is
 * only the tail of "rootfs", which stays because the squashfs is nowhere else.
 * Without offsets, an alias is one whose size is the sum of all the others'.
 * Backing up an alias would put the chip in twice. */
void mtd_mark_aliases(int n, const uint64_t *off, const bool *has_off,
                      const uint64_t *size, bool *alias);

/* How much flash `n` partitions cover, each byte once: nested partitions are
 * not a bigger chip. One with no offset can only be added on. */
uint64_t mtd_covered_size(int n, const uint64_t *off, const bool *has_off,
                          const uint64_t *size);

/* How big the chip is at least: as far as a partition reaches, where offsets
 * are known, or what the partitions cover. Flash that no partition holds -- a
 * GM8126's boot header at 0, a gap between two -- counts here and not in
 * mtd_covered_size(), which is what a backup of the partitions holds. */
uint64_t mtd_chip_size(int n, const uint64_t *off, const bool *has_off,
                       const uint64_t *size);

/*
 * Where a partition starts, for kernels before 4.4: they have no
 * /sys/class/mtd/mtdN/offset. A partition is found by name and size, and is
 * not found if two places claim it.
 *
 * From the `mtdparts=` on a kernel command line. Only says something when the
 * kernel took its partitions from there, which the size match stands in for.
 */
bool mtd_offset_from_cmdline(const char *cmdline, const char *name,
                             uint64_t size, uint64_t *offset);
/* One line of /proc/mtd: "mtd0: 00ea9000 00001000 \"name\"", or with the
 * partition's offset after the erase size, as a GM8126 vendor 2.6.28 kernel
 * prints it (#321). A name may hold spaces ("Linux Section"). *has_off says
 * whether the line gave the offset. False for the header and anything else. */
bool mtd_parse_proc_line(const char *line, int *num, uint64_t *size,
                         uint64_t *offset, bool *has_off, char *name,
                         size_t name_len);
/* A complete kernel registration group contains all of these partitions. */
bool mtd_one_master_from_log(const char *log, size_t len, int n,
                             const char *const *names, const uint64_t *offs,
                             const uint64_t *sizes);
/* From the line the kernel logs per partition as it adds it, which also covers
 * tables built into the kernel. `log` need not be NUL-terminated. */
bool mtd_offset_from_log(const char *log, size_t len, const char *name,
                         uint64_t size, uint64_t *offset);

#endif /* MTD_ALIAS_H */
