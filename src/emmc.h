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

/* The one contract: openipc.org refuses a backup over 256 MB -- MaxBackup,
 * service/internal/reports/backup.go in the website -- and the parser
 * counts the YAML with its NUL and a uint32 length header on top of every
 * partition. The working budget takes those off the 256 MB and asks for no
 * more than this much of the flash, so a backup written under it is one the
 * site takes, whatever its YAML weighed. There are no knobs to move it: an
 * owner either has a flash that fits or has no backup to send. */
#define EMMC_BUDGET (250ULL << 20)

/* GPT names at most 128 partitions; 64 is what openipc.org's parser counts,
 * and MAX_MTDBLOCKS (src/http.h), what one backup carries, is tighter than
 * both. */
#define EMMC_PARTS_MAX 64

/* The largest logical block a read believes: 512 bytes on nearly every
 * chip, 2048 and 4096 on a few. */
#define EMMC_LBA_MAX 4096ULL

typedef struct {
    char name[36];  /* GPT name, UTF-16LE decoded, NUL-terminated */
    uint64_t start; /* first byte on the device */
    uint64_t size;  /* bytes on the device */
    int node;       /* the entry's own 1-based place in the GPT: /dev/
                     * mmcblk0pN's N, which the kernel numbers by the
                     * entry's index, unused entries and all, not by start */
} emmc_part;

/* One partition as the backup will store it: `stored` is at most `size`,
 * less when truncated. */
typedef struct {
    emmc_part part;
    uint64_t stored;
    bool truncated;
} emmc_plan;

/* The soldered eMMC, as /sys/block names it: an "mmcblkN" of type MMC, not
 * an SD card and not a partition or a boot hardware partition of one. The
 * numbering is probe order, so the walk is by type, not by number. */
bool emmc_find_dev(char *dev, size_t cap);

/* The GPT of `node` (a whole device, or a file that stands in for one in
 * tests): the entries with a type GUID, sorted by where they start, which
 * is the order the plan and the rom entry read in. Each partition's `node`
 * is its own place in the table, one-based, unused entries and all -- that
 * is how the kernel numbers the /dev/mmcblk0pN nodes. The header's size,
 * place and CRC and the entry array's CRC are checked, and a primary that
 * does not read falls back to the alternate at the device's last LBA, said
 * out loud on stderr. Returns how many, -1 when neither header is a GPT to
 * trust or the table does not read, -2 when it holds more valid entries
 * than `cap` holds: a refusal, not a partial table. */
int emmc_read_gpt(const char *node, emmc_part *out, size_t cap);

/* The same read with the block size given instead of asked off the device
 * (its queue, then its ioctl): what the tests use to read a fixture whose
 * block size is the test's to choose. */
int emmc_read_gpt_lba(const char *node, size_t lba, emmc_part *out, size_t cap);

/* The backup's partition plan out of the GPT's, on its own: userdata and
 * update left out, the bootloaders, kernels and settings stored whole --
 * they are the minimum a backup must carry, and their not fitting is a
 * refusal, not a truncation -- and the system slots sharing whatever the
 * budget has left, evenly, stored truncated to their share. A plan never
 * goes over the budget, so what `save_file` writes from it is a file
 * openipc.org takes. Returns how many are planned, -1 with `why` when
 * nothing that fits comes of the flash. */
int emmc_plan_partitions(const emmc_part *in, size_t n, emmc_plan *out,
                         size_t cap, char *why, size_t why_cap);

#endif /* EMMC_H */
