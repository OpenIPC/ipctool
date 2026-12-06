#ifndef EMMC_H
#define EMMC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A camera whose flash is eMMC has no MTD to walk: ipctool's backup reads
 * /proc/mtd and /dev/mtdN, and an eMMC chip offers neither. What it offers
 * instead is a block device with a GPT partition table, readable partition
 * nodes and no erase-block rules on reading -- a partition's first bytes are
 * as good as its whole. The backup then keeps the format it always had (the
 * YAML and a NUL, then each partition as a uint32 LE length and that many
 * bytes, src/backup.c save_file), so openipc.org takes it as any other. */

/* An MTD partition list has no room for an 8 GB eMMC's every partition: a
 * backup that big openipc.org refuses (its MaxBackup is 256 MB, and its
 * parser caps partitions at 64). The default plan keeps the partitions that
 * say what the camera runs -- the bootloaders, the kernels, the systems,
 * the settings -- and leaves out what only the vendor's update flow needs:
 * the update stash and the user data. A partition longer than the per-
 * partition cap is stored from its start, truncated; nothing is silently
 * dropped, every choice is printed as the backup is written. */
#define EMMC_PART_MAX_DEFAULT (32ULL << 20)   /* one partition's stored cap */
#define EMMC_TOTAL_MAX_DEFAULT (240ULL << 20) /* all partitions' stored sum */
/* Nothing over this is accepted from the options: openipc.org refuses a
 * backup over 256 MB, and the YAML with its NUL rides on top of the
 * partitions. */
#define EMMC_TOTAL_MAX_CEILING (254ULL << 20)

/* GPT names at most 128 partitions; MAX_MTDBLOCKS (src/http.h) is what one
 * backup carries, and that is the tighter of the two. */
#define EMMC_PARTS_MAX 36

typedef struct {
    char name[36];  /* GPT name, UTF-16LE decoded, NUL-terminated */
    uint64_t start; /* first byte on the device */
    uint64_t size;  /* bytes on the device */
    int node;       /* 1-based place among the partitions that start before
                     * it: /dev/mmcblk0pN's N, which the kernel numbers by
                     * start, not by the table's order */
} emmc_part;

/* One partition as the backup will store it: `stored` is at most `size`,
 * less when truncated. */
typedef struct {
    emmc_part part;
    uint64_t stored;
    bool truncated;
} emmc_plan;

typedef struct {
    /* Only these partitions, by GPT name, comma-separated; empty takes the
     * default set. */
    const char *include;
    /* Left out of the default set, comma-separated; empty skips the
     * defaults. Answered by --include too: a name on both lists is left
     * out. */
    const char *skip;
    uint64_t part_max;  /* 0 puts the default back */
    uint64_t total_max; /* 0 puts the default back */
} emmc_opts;

void emmc_opts_defaults(emmc_opts *o);

/* The soldered eMMC, as /sys/block names it: an "mmcblkN" of type MMC, not
 * an SD card and not a partition or a boot hardware partition of one. The
 * numbering is probe order, so the walk is by type, not by number. */
bool emmc_find_dev(char *dev, size_t cap);

/* The GPT of `node` (a whole device, or a file that stands in for one in
 * tests): the entries with a type GUID, sorted by where they start, which is
 * the order the kernel numbers the nodes by. Returns how many, -1 when the
 * table is not a GPT or does not read. */
int emmc_read_gpt(const char *node, emmc_part *out, size_t cap);

/* The backup's partition plan out of the GPT's: the include and skip lists
 * applied, every partition capped at part_max, and the sum capped at
 * total_max -- a plan over either cap is refused with `why` saying what to
 * tighten, never silently cut to a file the site would refuse. Returns how
 * many are planned, -1 with `why` when nothing usable comes of the options. */
int emmc_plan_partitions(const emmc_part *in, size_t n, const emmc_opts *o,
                         emmc_plan *out, size_t cap, char *why, size_t why_cap);

/* "32M", "512K", "1073741824": bytes from a number with an optional K/M/G
 * suffix. true when the whole string reads as one. */
bool emmc_parse_bytes(const char *s, uint64_t *out);

#endif /* EMMC_H */
