#ifndef BACKUP_H
#define BACKUP_H

#include <stddef.h>

#include "dns.h"
#include "emmc.h"
#include "http.h"

/* What a backup left out, and why: a partition that could not be read is
 * not the same as one the eMMC policy leaves out on purpose, and a caller
 * refuses the first while telling about the second. */
typedef struct {
    size_t missed;    /* on the flash, but not read */
    size_t skipped;   /* on the flash, left out by the eMMC policy */
    size_t truncated; /* stored shorter than they are on the flash */
} backup_stats;

int do_backup(const char *yaml, size_t yaml_len, const char *filename,
              const emmc_opts *opts);
/* blocks[0] is the YAML with its NUL, then what the flash yields: every MTD
 * partition (or UBI volume) mapped read-only, or -- an eMMC camera's, which
 * has no MTD -- the partitions the policy backs up: what `backup` writes
 * and `upload --backup` sends. Returns how many blocks were filled; st
 * counts what was missed (could not be read), skipped (left out by the
 * eMMC policy) and truncated (stored shorter than on the flash). */
size_t backup_blocks_stats(const char *yaml, size_t yaml_len, span_t *blocks,
                           size_t cap, const emmc_opts *opts, backup_stats *st);
int upgrade_restore_cmd(int argc, char **argv);

#endif /* BACKUP_H */
