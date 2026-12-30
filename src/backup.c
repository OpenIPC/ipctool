#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE
// for strnlen

#include <arpa/inet.h>
#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <netdb.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <linux/fs.h>

#include "backup.h"
#include "boards/common.h"
#include "boards/xm.h"
#include "chipid.h"
#include "cjson/cJSON.h"
#include "dns.h"
#include "emmc.h"
#include "hal/common.h"
#include "http.h"
#include "jffs2.h"
#include "mtd.h"
#include "network.h"
#include "raw_image.h"
#include "sha1.h"
#include "tools.h"
#include "uboot.h"
#include "upgrade_env.h"
#include "watchdog.h"


typedef struct {
    size_t count;
    span_t *blocks;
    size_t cap;
    size_t missed; // partitions or UBI volumes that could not be read
} mtd_backup_ctx;

static bool cb_mtd_backup(int i, const char *name, struct mtd_info_user *mtd,
                          void *ctx) {
    mtd_backup_ctx *c = (mtd_backup_ctx *)ctx;

    int ubi_num = find_ubi_for_mtd(i);
    if (ubi_num >= 0) {
        ubi_vol_info_t vols[MAX_UBI_VOLS];
        int nvols = enum_ubi_volumes(ubi_num, vols, MAX_UBI_VOLS);
        for (int v = 0; v < nvols; v++) {
            if (c->count == c->cap) {
                fprintf(stderr, "  %s: more partitions than ipctool backs up\n",
                        name);
                c->missed++;
                continue;
            }
            /* Streamed from the volume as it is sent, not read into RAM: a
             * NAND camera's rootfs volume is tens of MB, more than such a
             * camera has free, and malloc() failing on it was the whole
             * backup refused as "1 partition could not be read". */
            char devpath[64];
            snprintf(devpath, sizeof(devpath), "/dev/ubi%d_%d", ubi_num,
                     vols[v].vol_id);
            int fd = open(devpath, O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "  %s (UBI volume %s, %s): %s\n", name,
                        vols[v].name, devpath, strerror(errno));
                c->missed++;
                continue;
            }
            close(fd);
            char *path = strdup(devpath);
            if (!path) {
                c->missed++;
                continue;
            }
            c->blocks[c->count].data = NULL;
            c->blocks[c->count].len = vols[v].data_bytes;
            c->blocks[c->count].path = path;
            c->count++;
        }
        return true;
    }

    if (c->count == c->cap) {
        fprintf(stderr, "  %s: more partitions than ipctool backs up\n", name);
        c->missed++;
        return true;
    }
    /* Streamed as it is written or sent, not mapped from /dev/mtdblockN:
     * a NAND page ECC cannot correct was an I/O error at that page through
     * the mapping, and fwrite() stopped short there -- the partition cut,
     * every later one shifted in the file, exit status 0, and an upload
     * broken off as "Could not reach" the server (#283). /dev/mtdN hands
     * the page over; open_mtd_read() has the rest, and a read that fails
     * all the same now stops the backup by name. */
    char devpath[32];
    int fd = open_mtd_read(i, devpath, sizeof(devpath));
    char *path = fd >= 0 ? strdup(devpath) : NULL;
    if (!path) {
        fprintf(stderr, "  %s (/dev/mtd%d): %s\n", name, i, strerror(errno));
        if (fd >= 0)
            close(fd);
        c->missed++;
        return true;
    }
    close(fd);

    c->blocks[c->count].data = NULL;
    c->blocks[c->count].len = mtd->size;
    c->blocks[c->count].path = path;
    c->count++;
    return true;
}

static int map_mtdblocks(span_t *blocks, size_t bl_len, size_t *missed) {
    mtd_backup_ctx mtd;
    mtd.blocks = blocks;
    mtd.cap = bl_len;
    mtd.count = 0;
    mtd.missed = 0;

    enum_mtd_info(&mtd, cb_mtd_backup);
    if (missed)
        *missed = mtd.missed;
    return mtd.count;
}

int save_file(const char *filename, span_t blocks[MAX_MTDBLOCKS + 1],
              size_t blocks_num) {
    FILE *fp = fopen(filename, "wb+");
    if (!fp) {
        fprintf(stderr, "Error writing '%s', aborting\n", filename);
        return 1;
    }

    size_t len = 0;
    for (size_t i = 0; i < blocks_num; i++) {
        len += blocks[i].len;
        // add len header
        if (i)
            len += sizeof(uint32_t);
    }

    for (size_t i = 0; i < blocks_num; i++) {
        if (i) {
            /* Little-endian on the wire: what restore's read_le32() and the
             * site's parser both read, whatever this build's endianness. */
            unsigned char len_header[4] = {
                (unsigned char)blocks[i].len,
                (unsigned char)(blocks[i].len >> 8),
                (unsigned char)(blocks[i].len >> 16),
                (unsigned char)(blocks[i].len >> 24)};
            fwrite(len_header, 1, sizeof(len_header), fp);
        }

        if (blocks[i].path) {
            // A partition or a UBI volume, streamed as the upload sends it.
            static char piece[65536];
            FILE *src = fopen(blocks[i].path, "rb");
            size_t left = blocks[i].len;
            const char *failed = src ? NULL : blocks[i].path;
            while (src && left) {
                size_t n = fread(
                    piece, 1, left < sizeof(piece) ? left : sizeof(piece), src);
                if (!n) {
                    fprintf(stderr, "'%s' ended at %zu of %zu bytes%s%s\n",
                            blocks[i].path, blocks[i].len - left, blocks[i].len,
                            ferror(src) ? ": " : "",
                            ferror(src) ? strerror(errno) : "");
                    failed = blocks[i].path;
                    break;
                }
                if (fwrite(piece, 1, n, fp) != n) {
                    failed = filename;
                    break;
                }
                left -= n;
            }
            if (src)
                fclose(src);
            if (failed) {
                fprintf(stderr, "Error %s '%s', aborting\n",
                        failed == filename ? "writing" : "reading", failed);
                fclose(fp);
                return 1;
            }
            continue;
        }
        if (fwrite(blocks[i].data, 1, blocks[i].len, fp) != blocks[i].len) {
            fprintf(stderr, "Error writing '%s', aborting\n", filename);
            fclose(fp);
            return 1;
        }
    }

    if (fclose(fp)) {
        fprintf(stderr, "Error writing '%s', aborting\n", filename);
        return 1;
    }
    return 0;
}

/* The eMMC path: the soldered chip's GPT read, the policy applied, every
 * planned partition handed over as a span streamed from its node -- the
 * same shape the UBI volumes take, so a 736 MB system costs no RAM. Names
 * what it stores, what it leaves out and what it truncates, on stderr,
 * where the MTD path names what it could not read. When the flash offers
 * no backup -- no GPT, a refused plan, nothing planned -- sets *failed:
 * the caller refuses the backup rather than write a YAML-only file. */
static size_t emmc_fill_blocks(span_t *blocks, size_t cap, bool *failed,
                               size_t *skipped, size_t *truncated) {
    *skipped = 0;
    *truncated = 0;
    *failed = false;
    /* One probe, one GPT read and one plan per run: the rom entry read
     * them first, this reuses what it saw -- the catalogue and the backup
     * cannot disagree about what is stored. */
    const emmc_flash *f = emmc_flash_once();
    if (!f->dev[0]) {
        /* No MTD brought us here, and no eMMC either: a file of YAML alone
         * is not a backup, so this is a refusal, not an empty one. */
        fprintf(stderr,
                "  no soldered eMMC was found, and there is no MTD either: "
                "nothing to back up\n");
        *failed = true;
        return 0;
    }
    char node[40];
    snprintf(node, sizeof(node), "/dev/%s", f->dev);
    if (!f->ready) {
        if (f->why[0])
            fprintf(stderr, "  %s: %s\n", node, f->why);
        else
            fprintf(stderr,
                    "  %s: an eMMC without a readable GPT, not backed up\n",
                    node);
        *failed = true;
        return 0;
    }
    /* The plan was made against the run's own ceiling of blocks: more
     * planned than this backup carries is a refusal, said the same way the
     * plan refuses. */
    if ((size_t)f->nplan > cap) {
        fprintf(stderr,
                "  %s: %d partitions planned, more than one backup carries "
                "(%zu)\n",
                node, f->nplan, cap);
        *failed = true;
        return 0;
    }

    fprintf(stderr, "  %s: %d partitions, backing up %d\n", node, f->nparts,
            f->nplan);
    /* The hardware boot areas, out loud: a chip may have none, and one
     * whose size does not read is left out with its reason -- the plan
     * carries only what somebody read. */
    if (!f->boot_found[0] && !f->boot_found[1])
        fprintf(stderr,
                "  no hardware boot areas (%sboot0, %sboot1) on this chip: "
                "left out\n",
                f->dev, f->dev);
    else
        for (int b = 0; b < 2; b++) {
            bool planned = false;
            for (int j = 0; j < f->nplan && !planned; j++)
                planned =
                    f->plan[j].part.boot_area &&
                    !strcmp(f->plan[j].part.name, b == 0 ? "boot0" : "boot1");
            if (!planned && f->boot_found[b])
                fprintf(stderr,
                        "  %sboot%d is there, but its size or its node does "
                        "not read: left out\n",
                        f->dev, b);
        }
    size_t n = 0;
    for (int i = 0; i < f->nplan; i++) {
        const emmc_plan *pl = &f->plan[i];
        char partnode[48];
        /* A hardware boot area is a block device of its own, named by its
         * suffix; a GPT partition is a pN of the chip. */
        if (pl->part.boot_area)
            snprintf(partnode, sizeof(partnode), "/dev/%s%s", f->dev,
                     pl->part.name);
        else
            snprintf(partnode, sizeof(partnode), "/dev/%sp%d", f->dev,
                     pl->part.node);
        if (pl->part.boot_area) {
            /* The boot area's own node vouches for itself: the ioctl asks
             * it how big it is, and a plan that promises other bytes than
             * the node holds is a plan gone stale -- refused, all of it.
             * A node that opened at plan time and opens no more is the
             * same gone-stale: the rom entry, of the same plan, still
             * says how many bytes this area stores, and writing the rest
             * would put every block after it under the wrong name. */
            int fd = open(partnode, O_RDONLY);
            if (fd < 0) {
                fprintf(stderr, "  %s: %s: the backup is refused\n", partnode,
                        strerror(errno));
                *failed = true;
                return 0;
            }
            uint64_t real = 0;
            bool told = ioctl(fd, BLKGETSIZE64, &real) == 0;
            close(fd);
            if (!told || real != pl->part.size) {
                fprintf(stderr,
                        "  %s: the kernel says %llu bytes, the plan %llu: "
                        "the node and the plan have come apart, the backup "
                        "is refused\n",
                        partnode, (unsigned long long)real,
                        (unsigned long long)pl->part.size);
                *failed = true;
                return 0;
            }
        } else {
            /* The kernel's own word on where this node starts and how long it
             * is, in 512-byte sectors as the block layer reports them. A
             * mismatch means the name and the node have come apart -- the GPT
             * read, the kernel numbered otherwise -- and the bytes behind the
             * node belong to nobody this backup can name: refused, all of it,
             * a backup of the wrong flash being worse than none. Sysfs not
             * answering at all is the same refusal -- nobody vouched for where
             * these bytes lie. */
            char sysfs[96];
            unsigned long long sysstart = 0, syssize = 0;
            bool answered = true;
            snprintf(sysfs, sizeof(sysfs), "/sys/block/%s/%s/start", f->dev,
                     partnode + strlen("/dev/"));
            FILE *sf = fopen(sysfs, "r");
            if (sf) {
                answered = fscanf(sf, "%llu", &sysstart) == 1;
                fclose(sf);
            } else
                answered = false;
            snprintf(sysfs, sizeof(sysfs), "/sys/block/%s/%s/size", f->dev,
                     partnode + strlen("/dev/"));
            sf = fopen(sysfs, "r");
            if (sf) {
                answered = answered && fscanf(sf, "%llu", &syssize) == 1;
                fclose(sf);
            } else
                answered = false;
            if (!answered || sysstart * 512ULL != pl->part.start ||
                syssize * 512ULL != pl->part.size) {
                fprintf(stderr,
                        "  %s: the kernel has it at %llu for %llu bytes, the "
                        "GPT at %llu for %llu: the node and the name have come "
                        "apart, the backup is refused\n",
                        partnode, sysstart * 512ULL, syssize * 512ULL,
                        (unsigned long long)pl->part.start,
                        (unsigned long long)pl->part.size);
                *failed = true;
                return 0;
            }
        }
        if (pl->truncated)
            fprintf(stderr, "  %s (%s): %llu of %llu MB, truncated\n", partnode,
                    pl->part.name, (unsigned long long)(pl->stored >> 20),
                    (unsigned long long)(pl->part.size >> 20));
        else
            fprintf(stderr, "  %s (%s): %llu MB\n", partnode, pl->part.name,
                    (unsigned long long)(pl->stored >> 20));
        int fd = open(partnode, O_RDONLY);
        if (fd < 0) {
            /* The plan promised this partition and its node is not there:
             * the rom entry, built from the same plan, still says how
             * many bytes it stores -- writing the rest would put every
             * block after this one under the wrong name. A refusal, like
             * a node that disagrees with its own table. */
            fprintf(stderr, "  %s: %s: the backup is refused\n", partnode,
                    strerror(errno));
            *failed = true;
            return 0;
        }
        close(fd);
        char *path = strdup(partnode);
        if (!path) {
            /* Same promise, same refusal: out of memory here is as if the
             * node had not opened. */
            fprintf(stderr, "  %s: out of memory: the backup is refused\n",
                    partnode);
            *failed = true;
            return 0;
        }
        if (pl->truncated)
            (*truncated)++;
        blocks[n].data = NULL;
        blocks[n].len = pl->stored;
        blocks[n].path = path;
        n++;
    }
    /* Not one partition opened: a file of YAML alone is not a backup, so
     * this is a refusal, like a plan that does not fit. */
    if (!n)
        *failed = true;
    /* The plan's own leavings, by name: the policy's, not failures. Every
     * planned partition opened -- one that did not refused the backup
     * above -- so what is left out is what the plan never took. */
    *skipped = (size_t)f->nparts - n;
    if (*skipped) {
        fprintf(stderr, "  left out:");
        for (int i = 0; i < f->nparts; i++) {
            bool planned = false;
            for (int j = 0; j < f->nplan && !planned; j++)
                planned = emmc_plan_of(&f->plan[j], &f->parts[i]);
            if (planned)
                continue;
            fprintf(stderr, " %s",
                    f->parts[i].name[0] ? f->parts[i].name : "(unnamed)");
        }
        fprintf(stderr, "\n");
    }
    return n;
}

size_t backup_blocks_stats(const char *yaml, size_t yaml_len, span_t *blocks,
                           size_t cap, backup_stats *st) {
    blocks[0].data = yaml;
    blocks[0].len = yaml_len + 1; // end string data with \0
    blocks[0].path = NULL;
    size_t missed = 0;
    size_t n = map_mtdblocks(blocks + 1, cap - 1, &missed);
    size_t skipped = 0, truncated = 0;
    bool emmc_failed = false;
    /* An eMMC camera has no MTD to walk: /proc/mtd is empty and nothing was
     * missed. An MTD camera that answered with unreadable partitions has
     * missed set, and stays on the MTD path. */
    if (!n && !missed) {
        bool failed = false;
        n = emmc_fill_blocks(blocks + 1, cap - 1, &failed, &skipped,
                             &truncated);
        emmc_failed = failed;
    }
    if (st) {
        st->missed = missed;
        st->skipped = skipped;
        st->truncated = truncated;
        st->emmc_failed = emmc_failed;
    }
    return n + 1;
}

int do_backup(const char *yaml, size_t yaml_len, const char *filename) {
    span_t blocks[MAX_MTDBLOCKS + 1];
    backup_stats st = {0, 0, 0, false};
    size_t bl_num =
        backup_blocks_stats(yaml, yaml_len, blocks, MAX_MTDBLOCKS + 1, &st);
    /* The eMMC path said why it has no backup, on stderr: refuse here, a
     * YAML-only file is not a backup, and not one the site would take. */
    if (st.emmc_failed)
        return EXIT_FAILURE;
    if (st.missed)
        fprintf(stderr,
                "Warning: %zu partition(s) could not be read and are "
                "not in the backup\n",
                st.missed);
    if (st.skipped)
        fprintf(stderr,
                "The backup holds %zu of the flash's partitions: %zu left "
                "out, named above\n",
                bl_num - 1, st.skipped);
    if (st.truncated)
        fprintf(stderr,
                "Warning: %zu partition(s) are truncated to their "
                "first bytes, what the budget had left, not the whole\n",
                st.truncated);
    return save_file(filename, blocks, bl_num);
}

static int yaml_idlvl(char *from, char *start) {
    int cnt = 0;
    while (start != --from) {
        if (*from != ' ')
            break;
        cnt++;
    }
    return cnt;
}

typedef struct {
    size_t off_flashb;
    size_t size;
    char sha1[9];
    char name[64];
    char *data;
    // When set, only the first `payload` bytes are in `data` and the rest of
    // `size` is erased flash (0xFF): an image is written from where it lies
    // rather than copied into a partition-sized buffer.
    bool padded;
    size_t payload;
    bool is_ubi;
    int ubi_device;
    int vol_id;
    char vol_name[64];
    // Written straight to /dev/mtd<dev> from its start, for an image that
    // knows where each partition really lies
    bool to_dev;
    int dev;
} stored_mtd_t;

static int yaml_parseblock(char *start, int indent, stored_mtd_t *mi) {
    char *ptr = start;
    char *param = NULL;
    bool linestart = true;
    int spaces = 0;
    int len = strlen(start);
    bool has_dash = false;

    int i = -1;
    int rootlvl = -1;
    size_t offset = 0;
    bool in_ubi_vols = false;
    int ubi_vols_lvl = -1;
    int cur_ubi_device = -1;
    char cur_part_name[64] = {0};
    size_t cur_part_size = 0;
    int ubi_parent = -1;

    while (ptr < start + len) {
        if (linestart) {
            if (*ptr == '-')
                has_dash = true;
            if (*ptr == ' ' || *ptr == '-') {
                spaces++;
            } else {
                if (has_dash) {
                    if (rootlvl == -1)
                        rootlvl = spaces;
                    if (rootlvl == spaces) {
                        in_ubi_vols = false;
                        ubi_vols_lvl = -1;
                        cur_ubi_device = -1;
                        memset(cur_part_name, 0, sizeof(cur_part_name));
                        cur_part_size = 0;
                        ubi_parent = -1;
                        i++;
                        if (i == MAX_MTDBLOCKS)
                            break;
                    } else if (in_ubi_vols && spaces == ubi_vols_lvl) {
                        i++;
                        if (i == MAX_MTDBLOCKS)
                            break;
                        mi[i].is_ubi = true;
                        mi[i].ubi_device = cur_ubi_device;
                        strncpy(mi[i].name, cur_part_name,
                                sizeof(mi[i].name) - 1);
                    }
                }
                linestart = false;
                if (spaces <= indent)
                    break;
                param = ptr;
            }
        }
        if (*ptr == '\n') {
            if (param && in_ubi_vols && spaces == ubi_vols_lvl) {
                if (!strncmp(param, "data_bytes: ", 12)) {
                    mi[i].size = strtoul(param + 12, NULL, 16);
                } else if (!strncmp(param, "vol_name: ", 10)) {
                    size_t n =
                        MIN(ptr - param - 10, (int)sizeof(mi[i].vol_name) - 1);
                    memcpy(mi[i].vol_name, param + 10, n);
                } else if (!strncmp(param, "vol_id: ", 8)) {
                    mi[i].vol_id = atoi(param + 8);
                } else if (!strncmp(param, "sha1: ", 6)) {
                    memcpy(mi[i].sha1, param + 6, MIN(ptr - param - 6, 8));
                }
            } else if (param && spaces == rootlvl) {
                if (!strncmp(param, "size: ", 6)) {
                    mi[i].off_flashb = offset;
                    mi[i].size = strtoul(param + 6, NULL, 16);
                    cur_part_size = mi[i].size;
                    offset += mi[i].size;
                } else if (!strncmp(param, "name: ", 6)) {
                    size_t n =
                        MIN(ptr - param - 6, (int)sizeof(mi[i].name) - 1);
                    memcpy(mi[i].name, param + 6, n);
                    memcpy(cur_part_name, param + 6, n);
                    cur_part_name[n] = '\0';
                } else if (!strncmp(param, "sha1: ", 6)) {
                    memcpy(mi[i].sha1, param + 6, MIN(ptr - param - 6, 8));
                } else if (!strncmp(param, "dump_type: ubifs", 16)) {
                    mi[i].is_ubi = true;
                    ubi_parent = i;
                } else if (!strncmp(param, "ubi_device: ", 12)) {
                    cur_ubi_device = atoi(param + 12);
                    mi[i].ubi_device = cur_ubi_device;
                } else if (!strncmp(param, "ubi_volumes:", 12)) {
                    in_ubi_vols = true;
                    ubi_vols_lvl = -1;
                    // Remove the placeholder partition entry — volumes
                    // will replace it. Rewind index so first volume
                    // overwrites the parent entry.
                    i--;
                }
            }
            linestart = true;
            spaces = 0;
            has_dash = false;
        }
        ptr++;
    }
    return i + 1;
}

#define MAX_NAME 32
typedef struct {
    ssize_t totalsz;
    size_t erasesize;
    struct {
        char name[MAX_NAME];
        size_t size;
    } part[MAX_MTDBLOCKS];
    bool skip_env;
    int env_dev;
    size_t env_offset;
} mtd_restore_ctx_t;

static ssize_t mtd_size_by_name(mtd_restore_ctx_t *ctx, const char *name) {
    for (int i = 0; i < MAX_MTDBLOCKS; i++) {
        if (!strcmp(ctx->part[i].name, name))
            return ctx->part[i].size;
    }
    return -1;
}

static bool cb_mtd_restore(int i, const char *name, struct mtd_info_user *mtd,
                           void *ctx) {
    mtd_restore_ctx_t *c = (mtd_restore_ctx_t *)ctx;
    if (!c->erasesize)
        c->erasesize = mtd->erasesize;

    if (c->env_dev == -1 && i < ENV_MTD_NUM) {
        int fd;
        char *addr = open_mtdblock(i, &fd, mtd->size, 0);
        if (!addr)
            return true;
        int u_off = uboot_detect_env(addr, mtd->size, mtd->erasesize);
        if (u_off != -1) {
            c->env_dev = i;
            c->env_offset = u_off;
            uboot_copyenv_int(addr + u_off);
        }
        close(fd);
    }

    strncpy(c->part[i].name, name, MAX_NAME);
    c->part[i].size = mtd->size;
    c->totalsz += mtd->size;
    return true;
}

static bool try_umount(const char *path) {
    for (int i = 0; i < 3; i++) {
        if (i != 0) {
            fprintf(stderr, ", trying again...\n");
            sleep(3);
        }
        int ret = umount2(path, MNT_FORCE | MNT_DETACH);
        if (ret == 0)
            return true;
        // Consider 'No such file or directory' as already done
        if (errno == 2)
            return true;
        fprintf(stderr, "Cannot umount '%s' because of %s (%d)", path,
                strerror(errno), errno);
    }
    return false;
}

static void umount_fs(const char *path) {
    // skip root
    if (!strcmp(path, "/"))
        return;

    // Only ever called once everything on flash is read-only, so a mount
    // that will not detach is in the way of nothing
    if (!try_umount(path))
        fprintf(stderr, ", leaving it\n");
    else
        printf("Unmounting %s\n", path);
}

static bool umount_all() {

    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp)
        return false;

    char mount[80];
    while (fgets(mount, sizeof mount, fp)) {
        char dev[80], path[80], fs[80], attrs[80];
        int n;

        if (sscanf(mount, "%s %s %s %s", dev, path, fs, attrs)) {
            if (!strncmp(dev, "/dev/mtdblock", 13) && strstr(attrs, "rw"))
                umount_fs(path);
            else if (!strcmp(fs, "squashfs") || !strcmp(fs, "cramfs"))
                umount_fs(path);
            else if (!strcmp(fs, "ubifs"))
                umount_fs(path);
        }
    }

    fclose(fp);
    return true;
}

/*
 * Everything below runs while the system is still executing from the flash
 * that is about to be rewritten. umount_all() only detaches mounts lazily and
 * leaves "/" alone, so every running process keeps paging code and data in
 * from the root squashfs, and a jffs2 kept alive by an overlay keeps its
 * garbage collector writing. The first page fault that lands on an erased or
 * already-rewritten block kills the system and leaves the flash half written
 * (issue #223). isolate_from_flash() removes those readers and writers before
 * the first erase.
 */

static int wdt_fd = -1;

// Every keepalive there is: which one a driver honours is not knowable from
// here, and the others are harmless (an unknown ioctl is ENOTTY). On a
// Hi3516EV300 write() returns 0 and the board resets 10 s later.
static void feed_watchdog() {
    if (wdt_fd < 0)
        return;
    ioctl(wdt_fd, HISINEW_WDIOC_KEEPALIVE, 0);
    ioctl(wdt_fd, WDIOC_KEEPALIVE, 0);
    ssize_t unused = write(wdt_fd, "k", 1);
    (void)unused;
}

// The processes that hold the watchdog open are the ones feeding it. A node
// that reads " (deleted)" is a driver already unloaded, timer and all.
static int watchdog_holders(pid_t *pids, int max) {
    DIR *proc = opendir("/proc");
    if (!proc)
        return 0;

    int n = 0;
    pid_t self = getpid();
    struct dirent *p;
    while (n < max && (p = readdir(proc))) {
        pid_t pid = atoi(p->d_name);
        if (pid <= 0 || pid == self)
            continue;

        char path[64];
        snprintf(path, sizeof(path), "/proc/%d/fd", pid);
        DIR *fds = opendir(path);
        if (!fds)
            continue;
        struct dirent *f;
        while ((f = readdir(fds))) {
            char link[64], target[64];
            snprintf(link, sizeof(link), "%s/%s", path, f->d_name);
            ssize_t len = readlink(link, target, sizeof(target) - 1);
            if (len <= 0)
                continue;
            target[len] = '\0';
            if (!strncmp(target, "/dev/watchdog", 13) &&
                !strstr(target, "(deleted)")) {
                pids[n++] = pid;
                break;
            }
        }
        closedir(fds);
    }
    closedir(proc);
    return n;
}

// Kill the feeders and take the watchdog over at once: the timer runs from
// their last keepalive, as little as 10 s. Their exit is what frees the
// device, so the open is retried until it does.
static bool take_over_watchdog(pid_t *pids, int n) {
    for (int i = 0; i < n; i++)
        kill(pids[i], SIGKILL);

    for (int i = 0; i < 60 && wdt_fd < 0; i++) {
        wdt_fd = open("/dev/watchdog", O_WRONLY);
        if (wdt_fd < 0)
            usleep(50 * 1000);
    }
    if (wdt_fd < 0) {
        fprintf(stderr, "Cannot take over the watchdog: %s\n", strerror(errno));
        return false;
    }
    feed_watchdog();
    // Room for a slow erase; best effort, the default can be 10 s
    int timeout = 60;
    ioctl(wdt_fd, WDIOC_SETTIMEOUT, &timeout);
    feed_watchdog();
    printf("Took over the watchdog\n");
    return true;
}

// SIGKILL to every userspace process but init and ourselves. Not kill(-1):
// that also reaches the kernel threads which accept signals, such as a jffs2
// garbage collector, and those are not ours to stop. A kernel thread has no
// executable.
static int kill_userspace() {
    DIR *proc = opendir("/proc");
    if (!proc)
        return 0;

    int killed = 0;
    pid_t self = getpid();
    struct dirent *p;
    while ((p = readdir(proc))) {
        pid_t pid = atoi(p->d_name);
        if (pid <= 1 || pid == self)
            continue;

        char path[64], exe[16];
        snprintf(path, sizeof(path), "/proc/%d/exe", pid);
        if (readlink(path, exe, sizeof(exe)) <= 0)
            continue;
        if (!kill(pid, SIGKILL))
            killed++;
    }
    closedir(proc);
    return killed;
}

// init cannot be killed or stopped, and it wakes to reap everything
// kill_userspace() leaves behind. Mapping its executable and libraries here,
// under mlockall(MCL_FUTURE), locks their page-cache pages, which are the
// very pages init faults on, so it never reads them from the flash again.
static void pin_init_mappings() {
    FILE *fp = fopen("/proc/1/maps", "r");
    if (!fp)
        return;

    char seen[16][128];
    int nseen = 0;
    char line[256];
    while (nseen < 16 && fgets(line, sizeof line, fp)) {
        char *path = strchr(line, '/');
        if (!path || strstr(path, "(deleted)"))
            continue;
        path[strcspn(path, "\n")] = '\0';

        bool dup = false;
        for (int i = 0; i < nseen && !dup; i++)
            dup = !strcmp(seen[i], path);
        if (dup)
            continue;
        snprintf(seen[nseen++], sizeof(seen[0]), "%s", path);

        int fd = open(path, O_RDONLY);
        struct stat st;
        if (fd < 0 || fstat(fd, &st) || !st.st_size) {
            if (fd >= 0)
                close(fd);
            continue;
        }
        // Deliberately never unmapped: the lock must outlive this function
        if (mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) == MAP_FAILED)
            fprintf(stderr, "Cannot pin %s: %s\n", path, strerror(errno));
        close(fd);
    }
    fclose(fp);
}

static bool is_flash_fs(const char *dev, const char *fs) {
    return !strncmp(dev, "/dev/mtdblock", 13) || !strcmp(fs, "jffs2") ||
           !strcmp(fs, "ubifs") || !strcmp(fs, "yaffs2") ||
           !strcmp(fs, "overlay");
}

// Remount every writable flash-backed filesystem read-only, "/" included, in
// reverse mount order so an overlay goes before its upper layer. A read-only
// jffs2 stops its garbage collector. One that stays writable can write over
// the image, so that is a failure.
static bool remount_flash_ro() {
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) {
        fprintf(stderr, "Cannot read /proc/mounts: %s\n", strerror(errno));
        return false;
    }

    char paths[32][80];
    int n = 0;
    char line[256];
    while (n < 32 && fgets(line, sizeof line, fp)) {
        char dev[80], path[80], fs[80], attrs[80];
        if (sscanf(line, "%79s %79s %79s %79s", dev, path, fs, attrs) != 4)
            continue;
        if (strncmp(attrs, "rw", 2) || !is_flash_fs(dev, fs))
            continue;
        strcpy(paths[n++], path);
    }
    fclose(fp);

    bool ok = true;
    while (n--) {
        feed_watchdog();
        if (mount(NULL, paths[n], NULL, MS_REMOUNT | MS_RDONLY, NULL)) {
            fprintf(stderr, "Cannot remount '%s' read-only: %s\n", paths[n],
                    strerror(errno));
            ok = false;
        } else
            printf("Remounted %s read-only\n", paths[n]);
    }
    return ok;
}

// First half of the isolation, the part that can still back out: nothing has
// been stopped yet when it fails.
static bool pin_to_ram() {
    // Nothing of ours may be paged in from the flash after this point
    if (mlockall(MCL_CURRENT | MCL_FUTURE)) {
        fprintf(stderr, "Cannot lock ipctool into memory: %s, aborting\n",
                strerror(errno));
        return false;
    }
    pin_init_mappings();
    return true;
}

// Second half. From here on the system has no services left, so a failure
// cannot return to the shell: the caller reboots, which on this path is safe
// because nothing has been erased yet.
//
// `read_only` runs once every flash filesystem is read-only and before any is
// unmounted: the one moment their contents can be read and can no longer
// change, which is when upgrade takes the settings it carries.
static bool isolate_from_flash(bool (*read_only)(void *), void *arg) {
    printf("Stopping every other process before touching the flash.\n"
           "A network session will drop here; flashing continues and the\n"
           "device reboots when done. Progress goes to the serial console.\n");
    fflush(stdout);

    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);

    // A terminal (an ssh or telnet pty, most likely) is about to go away; a
    // redirect to a file keeps working and is left alone
    int con = open("/dev/console", O_WRONLY | O_NOCTTY);
    if (con < 0)
        con = open("/dev/null", O_WRONLY);
    if (con >= 0) {
        if (isatty(STDOUT_FILENO))
            dup2(con, STDOUT_FILENO);
        if (isatty(STDERR_FILENO))
            dup2(con, STDERR_FILENO);
        if (con > STDERR_FILENO)
            close(con);
    }

    sync();

    pid_t feeders[8];
    int nfeeders = watchdog_holders(feeders, 8);
    if (nfeeders && !take_over_watchdog(feeders, nfeeders))
        return false;

    // SIGKILL and not SIGTERM, because a graceful exit is itself harmful here:
    // `udhcpc -R` releases the lease and deconfigures the interface, which
    // leaves a log on a network share, and every write to it, waiting on a
    // timeout. Later passes catch what was forked or respawned meanwhile.
    for (int pass = 0; pass < 3 && kill_userspace(); pass++) {
        feed_watchdog();
        sleep(1);
    }
    feed_watchdog();

    // Remounting read-only has flushed the flash filesystems. No sync() after
    // this point: it would also wait on network filesystems.
    if (!remount_flash_ro())
        return false;
    if (read_only && !read_only(arg))
        return false;
    umount_all();
    feed_watchdog();
    return true;
}

static void print_flash_progress(int cur, int max, char status) {
    char *bar = alloca(max + 1);
    for (int i = 0; i < max; i++) {
        if (cur == i)
            bar[i] = status;
        else if (i < cur)
            bar[i] = 'w';
        else
            bar[i] = '.';
    }
    bar[max] = 0;
    printf("Flashing [%s]\r", bar);
    fflush(stdout);
}

static int map_old_new_mtd(int old_num, size_t old_offset, size_t *new_offset,
                           stored_mtd_t *mtdbackup, mtd_restore_ctx_t *mtd) {
    size_t find_off = mtdbackup[old_num].off_flashb + old_offset;
    size_t cur_off = 0;
    for (int i = 0; i < MAX_MTDBLOCKS; i++) {
        if (!mtd->part[i].size) {
            // OpenIPC's bootloader lists "firmware", over kernel and rootfs,
            // ahead of rootfs_data. It takes a number and no flash of its
            // own; any other gap is flash of a size nobody knows.
            if (mtd_is_alias(i))
                continue;
            return -1;
        }
        if (mtd->part[i].size + cur_off > find_off) {
            *new_offset = find_off - cur_off;
#if 0
            printf("[%.8x] Map %d,%.8x -> %d,%.8x\n", find_off, old_num,
                   find_off, i, *new_offset);
#endif
            return i;
        }
        cur_off += mtd->part[i].size;
    }
    return -1;
}

static bool ubi_restore_partition(int mtd_num, stored_mtd_t *vols, int nvols,
                                  bool simulate) {
    if (simulate)
        return true;

    char devpath[64];

    // Detach existing UBI device if any
    int ubi_num = find_ubi_for_mtd(mtd_num);
    if (ubi_num >= 0) {
        int ctrl_fd = open("/dev/ubi_ctrl", O_RDONLY);
        if (ctrl_fd >= 0) {
            int32_t dev = ubi_num;
            ioctl(ctrl_fd, UBI_IOCDET, &dev);
            close(ctrl_fd);
        }
    }

    // Erase entire MTD partition
    snprintf(devpath, sizeof(devpath), "/dev/mtd%d", mtd_num);
    int mtd_fd = open(devpath, O_RDWR);
    if (mtd_fd < 0) {
        fprintf(stderr, "Cannot open %s\n", devpath);
        return false;
    }
    struct mtd_info_user mtd_info;
    if (ioctl(mtd_fd, MEMGETINFO, &mtd_info) == 0) {
        for (uint32_t off = 0; off < mtd_info.size; off += mtd_info.erasesize) {
            feed_watchdog();
            mtd_erase_block(mtd_fd, off, mtd_info.erasesize);
        }
    }
    close(mtd_fd);

    // Attach UBI
    int ctrl_fd = open("/dev/ubi_ctrl", O_RDONLY);
    if (ctrl_fd < 0) {
        fprintf(stderr, "Cannot open /dev/ubi_ctrl\n");
        return false;
    }

    struct ubi_attach_req att_req;
    memset(&att_req, 0, sizeof(att_req));
    att_req.ubi_num = UBI_DEV_NUM_AUTO;
    att_req.mtd_num = mtd_num;
    if (ioctl(ctrl_fd, UBI_IOCATT, &att_req) < 0) {
        fprintf(stderr, "UBI attach failed for mtd%d: %s\n", mtd_num,
                strerror(errno));
        close(ctrl_fd);
        return false;
    }
    close(ctrl_fd);

    ubi_num = att_req.ubi_num;

    // Create and write each volume
    snprintf(devpath, sizeof(devpath), "/dev/ubi%d", ubi_num);
    int ubi_fd = open(devpath, O_RDONLY);
    if (ubi_fd < 0) {
        fprintf(stderr, "Cannot open %s\n", devpath);
        return false;
    }

    for (int v = 0; v < nvols; v++) {
        struct ubi_mkvol_req mk_req;
        memset(&mk_req, 0, sizeof(mk_req));
        mk_req.vol_id = vols[v].vol_id;
        mk_req.alignment = 1;
        mk_req.bytes = vols[v].size;
        mk_req.vol_type = UBI_DYNAMIC_VOLUME;
        mk_req.name_len = strlen(vols[v].vol_name);
        strncpy(mk_req.name, vols[v].vol_name, UBI_MAX_VOLUME_NAME);

        if (ioctl(ubi_fd, UBI_IOCMKVOL, &mk_req) < 0) {
            fprintf(stderr, "UBI mkvol failed for '%s': %s\n", vols[v].vol_name,
                    strerror(errno));
            close(ubi_fd);
            return false;
        }

        // Write volume data
        char vol_path[64];
        snprintf(vol_path, sizeof(vol_path), "/dev/ubi%d_%d", ubi_num,
                 vols[v].vol_id);
        int vol_fd = open(vol_path, O_RDWR);
        if (vol_fd < 0) {
            fprintf(stderr, "Cannot open %s\n", vol_path);
            close(ubi_fd);
            return false;
        }

        int64_t bytes = vols[v].size;
        if (ioctl(vol_fd, UBI_IOCVOLUP, &bytes) < 0) {
            fprintf(stderr, "UBI volup failed for '%s': %s\n", vols[v].vol_name,
                    strerror(errno));
            close(vol_fd);
            close(ubi_fd);
            return false;
        }

        size_t written = 0;
        while (written < vols[v].size) {
            feed_watchdog();
            ssize_t n =
                write(vol_fd, vols[v].data + written, vols[v].size - written);
            if (n <= 0) {
                fprintf(stderr, "UBI write failed for '%s': %s\n",
                        vols[v].vol_name, strerror(errno));
                close(vol_fd);
                close(ubi_fd);
                return false;
            }
            written += n;
        }
        close(vol_fd);
        printf("  Wrote UBI volume '%s' (%zu bytes)\n", vols[v].vol_name,
               vols[v].size);
    }

    close(ubi_fd);
    return true;
}

static bool do_flash(const char *phase, stored_mtd_t *mtdbackup,
                     mtd_restore_ctx_t *mtd, bool skip_env, bool simulate) {
    for (int i = 0; i < MAX_MTDBLOCKS; i++) {
        if (!*mtdbackup[i].name)
            continue;

        if (mtdbackup[i].is_ubi) {
            // Collect consecutive UBI volume entries for the same partition
            int first = i;
            int nvols = 0;
            while (i < MAX_MTDBLOCKS && mtdbackup[i].is_ubi &&
                   !strcmp(mtdbackup[i].name, mtdbackup[first].name)) {
                nvols++;
                i++;
            }
            i--; // will be incremented by for loop

            // Find which MTD device this partition maps to
            int mtd_num = -1;
            for (int m = 0; m < MAX_MTDBLOCKS; m++) {
                if (!strcmp(mtd->part[m].name, mtdbackup[first].name)) {
                    mtd_num = m;
                    break;
                }
            }
            if (mtd_num < 0) {
                fprintf(stderr, "Cannot find MTD for UBI partition '%s'\n",
                        mtdbackup[first].name);
                return false;
            }

            printf("%s UBI partition %s (%d volumes)\n", phase,
                   mtdbackup[first].name, nvols);

            if (!ubi_restore_partition(mtd_num, &mtdbackup[first], nvols,
                                       simulate))
                return false;
            continue;
        }

        printf("%s %s\n", phase, mtdbackup[i].name);
        size_t chunk = mtd->erasesize;
        // One block to pad the end of an image in, allocated on the trial
        // pass, before anything is locked in memory
        static char *pad;
        static size_t padlen;
        if (padlen < chunk) {
            free(pad);
            pad = malloc(chunk);
            padlen = pad ? chunk : 0;
            if (!pad) {
                fprintf(stderr, "Allocation error\n");
                return false;
            }
        }
        int cnt = mtdbackup[i].size / chunk;
        for (int c = 0; c < cnt; c++) {
            size_t this_offset = c * chunk;
            int newi = mtdbackup[i].to_dev
                           ? mtdbackup[i].dev
                           : map_old_new_mtd(i, c * chunk, &this_offset,
                                             mtdbackup, mtd);
            if (newi == -1) {
                fprintf(stderr, "\nOffset algorithm error, aborting...\n");
                return false;
            }
            char op = 'e';
            if (skip_env && mtd->env_dev == newi &&
                mtd->env_offset == this_offset)
                op = 's';
            if (!simulate) {
                feed_watchdog();
                print_flash_progress(c, cnt, op);
                if (op != 's') {
#if 0
                    printf("mtd_write(%d, %x, %x, %p, %zx)\n", newi,
                           this_offset, mtd->erasesize,
                           mtdbackup[i].data + c * chunk, chunk);
#else
                    // A pointer into the data only where there is data: the
                    // settings partition of --wipe-settings has none at all
                    const char *src;
                    size_t off = c * chunk;
                    if (mtdbackup[i].padded &&
                        off + chunk > mtdbackup[i].payload) {
                        size_t have = off < mtdbackup[i].payload
                                          ? mtdbackup[i].payload - off
                                          : 0;
                        memset(pad, 0xff, chunk);
                        if (have)
                            memcpy(pad, mtdbackup[i].data + off, have);
                        src = pad;
                    } else
                        src = mtdbackup[i].data + off;
                    if (!mtd_write(newi, this_offset, mtd->erasesize, src,
                                   chunk)) {
                        fprintf(stderr,
                                "\nSomething went wrong, aborting...\n");
                        return false;
                    }
#endif
                }
            }
        }
        if (!simulate) {
            print_flash_progress(cnt, cnt, 'e');
            printf("\n");
        }
    }

    return true;
}

// Filesystems stay mounted here: they are unmounted by isolate_from_flash()
// once nothing can write to them any more.
static bool free_resources(bool force) {
    if (is_xm_board()) {
        if (!xm_kill_stuff(force)) {
            fprintf(stderr, "aborting...\n");
            return false;
        }
    }
    sync();
    return true;
}

static void reboot_with_msg() {
    printf("System will be restarted...\n");
    fflush(stdout);
    fflush(stderr);
    // reboot() does not flush: without this a log redirected to a network
    // share loses its ending. Only the log, not a global sync(), and from a
    // child given 5 s, as either could wait on an unreachable share forever.
    pid_t child = fork();
    if (child == 0) {
        fsync(STDOUT_FILENO);
        fsync(STDERR_FILENO);
        _exit(0);
    }
    for (int i = 0; child > 0 && i < 50; i++) {
        feed_watchdog();
        if (waitpid(child, NULL, WNOHANG) == child)
            break;
        usleep(100 * 1000);
    }
    reboot(RB_AUTOBOOT);
}

// After isolate_from_flash() there is nothing to return to: every service is
// gone and the flash is read-only or partly rewritten. Rebooting is the one
// way back, and when nothing was erased yet it is a clean one.
static void reboot_after_failure(const char *what) {
    fprintf(stderr, "%s failed after all processes were stopped\n", what);
    reboot_with_msg();
}

static int restore_backup(const char *arg, bool skip_env, bool force) {
    /* Backups are files: ipctool no longer keeps a copy of anyone's flash
     * anywhere (#78). Refused before anything is stopped or unmounted. */
    if (arg == NULL || access(arg, R_OK)) {
        fprintf(stderr, "restore needs a backup file made by `ipctool backup "
                        "<file>`: ipctool restore <file>\n");
        return 1;
    }
    const char *uboot_env = "  U-Boot env overwrite will be skipped";
    printf("Restoring the backup\n%s\n", skip_env ? uboot_env : "");

    /* An eMMC backup holds GPT partitions that exist on no MTD camera;
     * matched by name with --force they would be written where they do
     * not belong. The YAML is the file's first block, over at its NUL,
     * so its head is all the answer needs: a few KB read here, before
     * anything is stopped, and matched within the head only -- partition
     * data past the NUL may carry the very bytes this looks for. */
    char head[16 * 1024];
    ssize_t got = 0;
    int hf = open(arg, O_RDONLY);
    if (hf >= 0) {
        got = read(hf, head, sizeof(head));
        close(hf);
    }
    if (got <= 0 || !memchr(head, 0, (size_t)got)) {
        /* No NUL in the head is no YAML this tool writes, of either
         * flash; refusing here leaves the camera as it was. */
        fprintf(stderr, "Broken backup, aborting...\n");
        return 1;
    }
    if (strstr(head, "type: emmc")) {
        fprintf(stderr, "The backup is of an eMMC camera, and restore "
                        "writes MTD flash only; aborting...\n");
        return 1;
    }

    /* An eMMC camera has no MTD at all: erasesize stays 0 and do_flash()
     * would divide by it before writing anything. Restore knows MTD only;
     * refusing here, before any process is stopped, says so and leaves the
     * camera as it was. */
    mtd_restore_ctx_t mtd;
    memset(&mtd, 0, sizeof(mtd));
    if (skip_env) {
        mtd.skip_env = skip_env;
        mtd.env_dev = -1;
    }
    enum_mtd_info(&mtd, cb_mtd_restore);
    mtd.totalsz = mtd_flash_size();
    if (!mtd.erasesize) {
        fprintf(stderr, "This camera has no MTD flash to restore to; "
                        "aborting...\n");
        return 1;
    }

    if (!free_resources(force))
        return 1;

    if (skip_env) {
        if (mtd.env_dev != -1)
            printf("U-Boot env detected at #%d/0x%x\n", mtd.env_dev,
                   mtd.env_offset);
        else {
            fprintf(stderr, "No U-Boot env found, aborting...\n");
            return -1;
        }
    }

    size_t size;
    fprintf(stderr, "Loading backup from file %s...\n", arg);
    char *backup = file_to_buf(arg, &size);

    if (backup) {
        /* The eMMC check ran on the head, before free_resources(); what
         * is left here is the MTD walk itself. */
        char *pptr = backup + strnlen(backup, size) + 1;
        if (pptr - backup >= (int)size) {
            fprintf(stderr, "Broken description found, aborting...\n");
            goto bailout;
        }

        if (!force) {
            char c;
            fprintf(stderr, "Are you sure to proceed? (y/n)? ");
            int ret = scanf(" %c", &c);
            if (c != 'y')
                goto bailout;
        }

        // TODO: sane YAML parser
        char *ps = strstr(backup, "partitions:\n");
        if (!ps) {
            fprintf(stderr, "Broken backup, aborting...\n");
            puts(backup);
            printf("len = %d, ptr = %p\n", size, backup);
            goto bailout;
        }

        stored_mtd_t mtdbackup[MAX_MTDBLOCKS];
        memset(&mtdbackup, 0, sizeof(mtdbackup));
        size_t tsize = 0;
        int n = yaml_parseblock(strchr(ps, '\n') + 1, yaml_idlvl(ps, backup),
                                mtdbackup);
        for (int i = 0; i < n; i++) {
            tsize += mtdbackup[i].size;

            // check SHA1
            size_t blen = read_le32(pptr);
            if (blen != mtdbackup[i].size) {
                fprintf(stderr, "Broken backup: next block len 0x%x != 0x%zx\n",
                        blen, mtdbackup[i].size);
                goto bailout;
            }
            pptr += 4;
            if (pptr + blen - backup > (int)size) {
                fprintf(stderr, "Early backup end found, aborting...\n");
                goto bailout;
            }
            mtdbackup[i].data = pptr;

            uint32_t sha1;
            char digest[21] = {0};
            if (*mtdbackup[i].sha1) {
                printf("Checking %s... %32s\r", mtdbackup[i].name, "");
                fflush(stdout);
                SHA1(digest, pptr, blen);
                sha1 = ntohl(*(uint32_t *)&digest);
                snprintf(digest, sizeof(digest), "%.8x", sha1);
                if (strcmp(digest, mtdbackup[i].sha1)) {
                    fprintf(stderr,
                            "SHA1 digest differs for '%s', aborting...\n",
                            mtdbackup[i].name);
                    goto bailout;
                }
            } else {
                printf("Not checked (no SHA1)\r");
                fflush(stdout);
            }
#if 1
            fprintf(stderr, "\n[%d] 0x%.8zx\t0x%.8zx\t%8.8s\t%.8s\n", i,
                    mtdbackup[i].off_flashb, mtdbackup[i].size,
                    *mtdbackup[i].sha1 ? mtdbackup[i].sha1 : "n/a", digest);
#endif
            // end of sha1 check

            pptr += blen;
        }
        if ((ssize_t)tsize != mtd.totalsz) {
            fprintf(stderr,
                    "Broken backup: backup size: 0x%x, real flash size: 0x%x\n",
                    tsize, mtd.totalsz);
            char c;
            fprintf(stderr, "Are you sure to proceed? (y/n)? ");
            int ret = scanf(" %c", &c);
            if (c != 'y')
                goto bailout;
        }
        printf("Backups were checked\n");

        if (!do_flash("Analyzing", mtdbackup, &mtd, skip_env, true))
            goto bailout;
        if (!pin_to_ram())
            goto bailout;
        if (!isolate_from_flash(NULL, NULL))
            reboot_after_failure("Preparing the flash");
        if (!do_flash("Restoring", mtdbackup, &mtd, skip_env, false))
            reboot_after_failure("Restoring");

        reboot_with_msg();

    bailout:

        free(backup);
    }
    return 1;
}

typedef struct {
    mtd_restore_ctx_t mtd; // first: cb_mtd_restore() is handed this struct
    raw_part_t part[MAX_MTDBLOCKS];
    size_t nparts;
} raw_ctx_t;

static bool cb_mtd_raw(int i, const char *name, struct mtd_info_user *mtd,
                       void *ctx) {
    raw_ctx_t *c = (raw_ctx_t *)ctx;
    if (c->nparts == MAX_MTDBLOCKS || i >= MAX_MTDBLOCKS)
        return false;
    raw_part_t *p = &c->part[c->nparts++];
    *p = (raw_part_t){.num = i,
                      .size = mtd->size,
                      .erasesize = mtd->erasesize,
                      .nor = mtd->type == MTD_NORFLASH};
    p->has_offset = mtd_flash_offset(i, name, mtd->size, &p->offset);
    return cb_mtd_restore(i, name, mtd, ctx);
}

static void image_sha1(const char *image, size_t size, char digest[20]) {
    SHA1_CTX sha;
    SHA1Init(&sha);
    for (size_t off = 0; off < size;) {
        size_t n = MIN(size - off, 1024 * 1024);
        SHA1Update(&sha, (const unsigned char *)image + off, n);
        off += n;
        feed_watchdog();
    }
    SHA1Final((unsigned char *)digest, &sha);
}

/*
 * A plain image of the whole NOR flash, from a programmer or `dd`. It says
 * nothing about itself, so what makes it safe to write is that it fits this
 * flash exactly, and all of that is settled before anything is stopped.
 */
static int restore_raw(const char *arg, bool skip_env, bool force) {
    if (arg == NULL || access(arg, R_OK)) {
        fprintf(stderr, "restore --raw needs a flash image: "
                        "ipctool restore --raw <file>\n");
        return 1;
    }

    static raw_ctx_t ctx;
    ctx.mtd.env_dev = skip_env ? -1 : 0;
    ctx.mtd.skip_env = skip_env;
    enum_mtd_info(&ctx, cb_mtd_raw);
    if (skip_env && ctx.mtd.env_dev == -1) {
        fprintf(stderr, "No U-Boot env found, aborting...\n");
        return 1;
    }

    // Mapped rather than read, like an upgrade bundle: a dump in /tmp would
    // be in RAM twice. pin_to_ram() holds its pages, not their contents, so
    // what was shown is checked again once nothing else is left to change it.
    int fd = open(arg, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) {
        fprintf(stderr, "Cannot read '%s': %s\n", arg, strerror(errno));
        if (fd >= 0)
            close(fd);
        return 1;
    }
    char why[160];
    static raw_part_t plan[MAX_MTDBLOCKS];
    size_t nplan = raw_image_plan(ctx.part, ctx.nparts, st.st_size, plan, why,
                                  sizeof(why));
    if (!nplan) {
        fprintf(stderr, "Not writing '%s': %s\n", arg, why);
        close(fd);
        return 1;
    }
    // Every partition planned has this erase size; the first one listed
    // need not be among them.
    ctx.mtd.erasesize = plan[0].erasesize;
    // The plan may write the env's partition through one around it ("full"
    // on a GM8128, #321), so the block to skip is found in that one.
    int env_num;
    uint64_t env_at;
    if (skip_env &&
        !raw_image_place(ctx.part, ctx.nparts, plan, nplan, ctx.mtd.env_dev,
                         ctx.mtd.env_offset, &env_num, &env_at)) {
        fprintf(stderr,
                "Not writing '%s': cannot place the U-Boot env at #%d/0x%zx "
                "in a partition being written\n",
                arg, ctx.mtd.env_dev, ctx.mtd.env_offset);
        close(fd);
        return 1;
    }
    if (skip_env) {
        ctx.mtd.env_dev = env_num;
        ctx.mtd.env_offset = env_at;
    }
    char *image = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (image == MAP_FAILED) {
        fprintf(stderr, "Cannot map '%s': %s\n", arg, strerror(errno));
        close(fd);
        return 1;
    }

    // Nothing in the image can be checked, so show what would be written
    char digest[20];
    image_sha1(image, st.st_size, digest);
    printf("Raw image %s, 0x%llx bytes, SHA1 ", arg,
           (unsigned long long)st.st_size);
    for (size_t i = 0; i < sizeof(digest); i++)
        printf("%02x", (unsigned char)digest[i]);
    printf("\n%s", skip_env ? "  U-Boot env overwrite will be skipped\n" : "");

    static stored_mtd_t stored[MAX_MTDBLOCKS];
    for (size_t k = 0; k < nplan; k++) {
        const raw_part_t *p = &plan[k];
        // A name is what makes do_flash() write an entry at all
        snprintf(stored[k].name, sizeof(stored[k].name), "mtd%d %s", p->num,
                 ctx.mtd.part[p->num].name);
        stored[k].off_flashb = p->offset;
        stored[k].size = p->size;
        stored[k].data = image + p->offset;
        stored[k].to_dev = true;
        stored[k].dev = p->num;
        printf("[%zu] 0x%.8zx\t0x%.8zx\t%s\n", k, stored[k].off_flashb,
               stored[k].size, stored[k].name);
    }

    if (!force) {
        char c = 0;
        fprintf(stderr, "This image replaces the whole flash, bootloader "
                        "included.\nAre you sure to proceed? (y/n)? ");
        int ret = scanf(" %c", &c);
        (void)ret;
        if (c != 'y')
            goto bailout;
    }

    if (!free_resources(force))
        goto bailout;
    if (!do_flash("Analyzing", stored, &ctx.mtd, skip_env, true))
        goto bailout;
    if (!pin_to_ram())
        goto bailout;
    if (!isolate_from_flash(NULL, NULL)) {
        reboot_after_failure("Preparing the flash");
        goto bailout;
    }

    // Size first: reading past the end of a truncated file is a SIGBUS, and
    // from here that would leave a camera with no services and no reboot
    struct stat now;
    char again[sizeof(digest)];
    if (fstat(fd, &now) || now.st_size != st.st_size) {
        fprintf(stderr, "The image changed size\n");
        reboot_after_failure("Checking the image");
        goto bailout;
    }
    image_sha1(image, st.st_size, again);
    if (memcmp(digest, again, sizeof(digest))) {
        fprintf(stderr, "The image is not the one shown\n");
        reboot_after_failure("Checking the image");
        goto bailout;
    }

    if (!do_flash("Restoring", stored, &ctx.mtd, skip_env, false))
        reboot_after_failure("Restoring");

    reboot_with_msg();

bailout:
    close(fd);
    munmap(image, st.st_size);
    return 1;
}

#define MAX_MTDPARTS 1024
static void add_mtdpart(char *dst, const char *name, uint32_t size) {
    size_t len = strlen(dst);
    bool need_comma = false;
    char prev = len ? dst[len - 1] : '\0';
    if (len && prev != ':' && prev != '=' && prev != ',')
        need_comma = true;
    snprintf(dst + len, MAX_MTDPARTS - len, "%s%dk(%s)", need_comma ? "," : "",
             size / 1024, name);
}

#define ASSERT_JSON(obj)                                                       \
    if (!obj) {                                                                \
        const char *error_ptr = cJSON_GetErrorPtr();                           \
        if (error_ptr) {                                                       \
            fprintf(stderr, "Error before: %s\n", error_ptr);                  \
        }                                                                      \
        ret = 1;                                                               \
        goto bailout;                                                          \
    }

#define JSON_CHECK(obj, type)                                                  \
    if (!obj || !cJSON_Is##type(obj)) {                                        \
        fprintf(stderr, "Error parsing json\n");                               \
        ret = 2;                                                               \
        goto bailout;                                                          \
    }

static uint32_t platform_ramstart() {
    switch (chip_generation) {
    case HISI_V1:
    case HISI_V2A:
    case HISI_V2:
    case HISI_V3A:
    case HISI_V3:
    case HISI_V4A:
        return 0x82000000;
    case HISI_V4:
        return 0x42000000;
    default:
        return 0;
    }
}

static void handle_signal(int signal) {
    printf("Ignore %s\n", strsignal(signal));
}

static void skip_signals() {
    struct sigaction sa = {
        .sa_handler = &handle_signal,
        // Restart the system call, if at all possible
        .sa_flags = SA_RESTART,
    };
    // Block every signal during the handler
    sigfillset(&sa.sa_mask);
    sigaction(SIGHUP, &sa, NULL);
    // Danger area, use only in production for sure
#if 1
    sigaction(SIGKILL, &sa, NULL);
#endif
}

/*
 * The settings, carried across a repartition. They live on a jffs2 overlay
 * whose partition moves when the layout changes, and the running kernel has
 * no partition at the new place to mount, so they travel as a ready-made
 * jffs2 image written there along with the kernel and the rootfs.
 */
typedef struct {
    char dir[80];         // where the old settings partition is mounted
    stored_mtd_t *region; // the new settings partition, as written
    size_t region_len, erasesize;
} carry_t;

// Where partition `num` (named `name`) is mounted as jffs2, if it is. The
// kernel prints the source as it was given, and each of these mounts it.
static bool jffs2_mountpoint(int num, const char *name, char *path,
                             size_t sz) {
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp)
        return false;
    char block[32], bare[16], byname[80], line[256];
    snprintf(block, sizeof(block), "/dev/mtdblock%d", num);
    snprintf(bare, sizeof(bare), "mtd%d", num);
    snprintf(byname, sizeof(byname), "mtd:%s", name);
    bool found = false;
    while (!found && fgets(line, sizeof line, fp)) {
        char dev[80], mnt[80], fs[80];
        if (sscanf(line, "%79s %79s %79s", dev, mnt, fs) == 3 &&
            !strcmp(fs, "jffs2") &&
            (!strcmp(dev, block) || !strcmp(dev, bare) ||
             !strcmp(dev, byname))) {
            snprintf(path, sz, "%s", mnt);
            found = true;
        }
    }
    fclose(fp);
    return found;
}

// The image of the settings into the region, everything after it erased.
// work/ goes empty: it is overlayfs's scratch space, and overlayfs makes
// what it needs there as it mounts.
// Erase blocks jffs2 must find free to collect garbage in. A partition the
// carried settings fill to the last block mounts, and the first write to it
// -- a saved setting, a changed password -- fails with ENOSPC. The kernel
// holds back about this many for its own use on a NOR partition this size.
#define JFFS2_GC_BLOCKS 5

static bool build_carry(void *arg) {
    carry_t *c = arg;
    size_t headroom = JFFS2_GC_BLOCKS * c->erasesize;
    if (c->region_len <= headroom) {
        fprintf(stderr, "Cannot carry the settings: the new settings "
                        "partition is too small to leave jffs2 room to work\n");
        return false;
    }
    jffs2_img_t *img = jffs2_new(c->erasesize, c->region_len - headroom);
    bool ok = img && jffs2_add_tree(img, c->dir, "work");
    if (ok) {
        // Only the image is kept; the rest of the partition is written as
        // erased flash
        size_t len;
        const uint8_t *data = jffs2_data(img, &len);
        char *copy = malloc(len);
        if (copy) {
            memcpy(copy, data, len);
            free(c->region->data);
            c->region->data = copy;
            c->region->payload = len;
            printf("Settings: %d entries in %zu of %zu KB\n",
                   jffs2_entries(img), len / 1024, c->region_len / 1024);
        } else {
            fprintf(stderr, "Cannot carry the settings: out of memory\n");
            ok = false;
        }
    } else
        fprintf(stderr, "Cannot carry the settings: %s\n",
                img ? jffs2_error(img) : "out of memory");
    jffs2_free(img);
    return ok;
}

static int do_upgrade(const char *filename, bool force, bool wipe_settings) {
    if (!getchipname()) {
        fprintf(stderr, "Chip has not been detected\n");
        return 1;
    }

    cJSON *binfo = detect_board();
    char board[1024] = {0}, board_id[1024] = {0};
    const char *bstr =
        cJSON_GetStringValue(cJSON_GetObjectItem(binfo, "vendor"));
    if (bstr)
        snprintf(board, sizeof(board), "%s", bstr);

    bstr = cJSON_GetStringValue(cJSON_GetObjectItem(binfo, "model"));
    if (bstr) {
        snprintf(board_id, sizeof(board_id), "%s", bstr);
        size_t used = strlen(board);
        snprintf(board + used, sizeof(board) - used, " %s", bstr);
    }
    if (binfo)
        cJSON_Delete(binfo);

    uint32_t ram_start = platform_ramstart();
    if (!ram_start) {
        fprintf(stderr, "Platform unknown.\n");
        return 1;
    }

    if (!free_resources(force))
        return 1;

    skip_signals();

    mtd_restore_ctx_t mtd = {.env_dev = -1};
    enum_mtd_info(&mtd, cb_mtd_restore);
    mtd.totalsz = mtd_flash_size();
    if (mtd.env_dev == -1) {
        fprintf(stderr, "Cannot find env, internal error\n");
        return 1;
    }

    stored_mtd_t mtdwrite[MAX_MTDBLOCKS] = {0};
    char mtdparts[MAX_MTDPARTS] = {0};

    int ret = 0;
    size_t len;
    if (!filename) {
        fprintf(
            stderr,
            "Cloud support is not available yet, please specify bundle path\n");
        return 1;
    } else
        printf("Using '%s' as upgrade bundle\n", filename);
    /* Mapped rather than read: the bundle is usually in /tmp, a tmpfs, and
     * reading it would hold it in RAM twice -- 10 MB more on a camera with
     * 40 MB to spare, before the partitions are even laid out. */
    char *jsond = NULL;
    int bfd = open(filename, O_RDONLY);
    struct stat bst;
    if (bfd >= 0 && !fstat(bfd, &bst) && bst.st_size > 0) {
        len = bst.st_size;
        jsond = mmap(NULL, len, PROT_READ, MAP_PRIVATE, bfd, 0);
        if (jsond == MAP_FAILED)
            jsond = NULL;
    }
    if (bfd >= 0)
        close(bfd);
    if (!jsond || !memchr(jsond, '\0', len)) {
        fprintf(stderr, "'%s' is not found or is not a bundle\n", filename);
        return 1;
    }

    int curr_mtd_part = 0;
    size_t json_size = strlen(jsond);
    cJSON *json = cJSON_ParseWithLength(jsond, json_size);
    ASSERT_JSON(json);

    char *read_ptr = jsond + json_size + 1;

    const cJSON *mtdparts_pr =
        cJSON_GetObjectItemCaseSensitive(json, "mtdPrefix");
    if (mtdparts_pr && cJSON_IsString(mtdparts_pr)) {
        strcpy(mtdparts, mtdparts_pr->valuestring);
        const char *ptr = mtdparts;
        bool comma_encounted = false;
        int part_len = 0;
        while (*ptr) {
            if (*ptr == ':')
                comma_encounted = true;
            else if (comma_encounted) {
                if (*ptr == ',')
                    part_len = 0;
                else {
                    if (part_len == 1)
                        curr_mtd_part++;
                    part_len++;
                }
            }
            ptr++;
        }
    }

    const cJSON *setTotalMem =
        cJSON_GetObjectItemCaseSensitive(json, "setTotalMem");
    char total_mem[32] = {0};
    if (setTotalMem && cJSON_IsBool(setTotalMem) && cJSON_IsTrue(setTotalMem)) {
        unsigned long mmem;
        uint32_t tmem = hal_totalmem(&mmem);
        snprintf(total_mem, sizeof(total_mem), "%uM", rounded_num(tmem / 1024));
    }

    char kernel_mem[32] = {0};
    const cJSON *kernelMem =
        cJSON_GetObjectItemCaseSensitive(json, "kernelMem");
    if (kernelMem && cJSON_IsString(kernelMem))
        strncpy(kernel_mem, kernelMem->valuestring, sizeof(kernel_mem));

    // offset from flash start
    uint32_t goff = 0;
    const cJSON *skip_envs = cJSON_GetObjectItemCaseSensitive(json, "skip");
    if (skip_envs && cJSON_IsArray(skip_envs)) {
        const cJSON *skip_env = NULL;
        cJSON_ArrayForEach(skip_env, skip_envs) {
            if (cJSON_IsString(skip_env)) {
                const char *name = skip_env->valuestring;
                ssize_t size = mtd_size_by_name(&mtd, name);
                if (size == -1) {
                    // Skipping nothing here wrote the kernel over the
                    // bootloader's environment on a board that calls it
                    // something else ("wtf" on XiongMai)
                    fprintf(stderr,
                            "The bundle keeps partition '%s', which this "
                            "flash does not have. Nothing was written.\n",
                            name);
                    ret = 1;
                    goto bailout;
                }
                add_mtdpart(mtdparts, name, size);
                curr_mtd_part++;
                goff += size;
                printf("skipped original partition %s sized %#zx\n", name,
                       (size_t)size);
            }
        }
    }

    const cJSON *offset = cJSON_GetObjectItemCaseSensitive(json, "offset");
    if (offset && cJSON_IsString(offset)) {
        goff = strtol(offset->valuestring, 0, 16);
        printf("Using offset: %#X\n", goff);
    }
    size_t payload;

    const cJSON *parts = cJSON_GetObjectItemCaseSensitive(json, "partitions");
    ASSERT_JSON(parts);
    const cJSON *part;
    int i = 0;

    /* A bundle that says nothing about what to keep keeps what the camera
     * has in front of its kernel: the bootloader, its environment and
     * whatever else a vendor put there, under this flash's own names and
     * sizes. The bootloader reads its parts at fixed offsets, so they are
     * the one part of a layout that cannot move -- and they need not be
     * where their names suggest: a XiongMai bootloader keeps its environment
     * at 0x30000, inside "boot", with a 64 KB "wtf" after it. Keeping up to
     * the environment alone wrote the kernel over "wtf". The environment is
     * then edited rather than rewritten. */
    bool writes_boot = false;
    const char *first_written = NULL;
    cJSON_ArrayForEach(part, parts) {
        const char *n =
            cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(part, "name"));
        if (n && !first_written)
            first_written = n;
        if (n && !strcmp(n, "boot"))
            writes_boot = true;
    }
    bool keep_front = !writes_boot && !mtdparts_pr && !skip_envs && !offset;
    /* The split layout: one image, firmware.bin, from where the kernel starts
     * now to the end of the chip. The kernel in it divides that partition
     * itself, and the settings go where it will look for them. */
    bool split = first_written && !strcmp(first_written, "firmware");
    if (split && (!keep_front || cJSON_GetArraySize(parts) != 1)) {
        fprintf(stderr, "The bundle has a split-layout firmware together with "
                        "a layout of its own. Nothing was written.\n");
        ret = 2;
        goto bailout;
    }
    const char *start_at = split ? "kernel" : first_written;
    uint32_t split_kernel = 0;
    if (keep_front) {
        // The partitions are named in bootargs, or, as OpenIPC's own
        // bootloader keeps them, in a variable bootargs refers to
        char id[64];
        const char *ba = uboot_env_get_param("bootargs");
        if (!upgrade_mtd_id(ba, id, sizeof(id)) &&
            !(upgrade_bootargs_mtdparts_is_var(ba) &&
              upgrade_mtd_id_value(uboot_env_get_param("mtdparts"), id,
                                   sizeof(id)))) {
            fprintf(stderr, "The bootloader's environment names no "
                            "partitions (no literal mtdparts= in bootargs or "
                            "in a mtdparts variable it refers to), so there "
                            "is no telling what to keep. Nothing was "
                            "written.\n");
            ret = 1;
            goto bailout;
        }
        int keep = -1;
        for (int p = 0; start_at && p < MAX_MTDBLOCKS && keep < 0; p++)
            if (!strcmp(mtd.part[p].name, start_at))
                keep = p;
        // On the split layout the kernel's partitions lie inside "firmware",
        // which is not listed: its number is left out before "kernel"
        for (int p = 0; p < keep; p++)
            if (!mtd.part[p].size) {
                if (mtd_is_alias(p))
                    fprintf(stderr, "This camera already runs the split "
                                    "layout; sysupgrade is what upgrades it. "
                                    "Nothing was written.\n");
                else
                    fprintf(stderr,
                            "mtd%d, before the kernel, cannot be read. "
                            "Nothing was written.\n",
                            p);
                ret = 1;
                goto bailout;
            }
        if (keep <= mtd.env_dev) {
            fprintf(stderr,
                    "This flash has no '%s' partition after the bootloader's "
                    "environment (in #%d), so there is no telling where to "
                    "start. Nothing was written.\n",
                    start_at ? start_at : "?", mtd.env_dev);
            ret = 1;
            goto bailout;
        }
        snprintf(mtdparts, sizeof(mtdparts), "%s:", id);
        for (int p = 0; p < keep; p++) {
            add_mtdpart(mtdparts, mtd.part[p].name, mtd.part[p].size);
            curr_mtd_part++;
            goff += mtd.part[p].size;
            printf("Keeping %s (%zu KB)\n", mtd.part[p].name,
                   mtd.part[p].size / 1024);
        }
    }
    int root_part = -1;
    int kernel_part = -1;

    cJSON_ArrayForEach(part, parts) {
        cJSON *jname = cJSON_GetObjectItemCaseSensitive(part, "name");
        JSON_CHECK(jname, String);
        strcpy(mtdwrite[i].name, jname->valuestring);

        uint32_t psize = 0;
        cJSON *jpsize = cJSON_GetObjectItemCaseSensitive(part, "partitionSize");
        if (jpsize) {
            if (cJSON_IsNumber(jpsize))
                psize = jpsize->valueint;
            else if (cJSON_IsString(jpsize))
                psize = strtol(jpsize->valuestring, 0, 16);
        }

        mtdwrite[i].off_flashb = goff;
        cJSON *jfile = cJSON_GetObjectItemCaseSensitive(part, "file");
        if (jfile) {
            JSON_CHECK(jfile, String);
            mtdwrite[i].data =
                fread_to_buf(jfile->valuestring, &mtdwrite[i].size,
                             psize ? psize : mtd.erasesize, &payload);
            assert(mtdwrite[i].data);
            fprintf(stderr, "read %s into memory\n", jfile->valuestring);
        } else {
            cJSON *jpayload =
                cJSON_GetObjectItemCaseSensitive(part, "payloadSize");
            if (!jpayload || !cJSON_IsNumber(jpayload)) {
                fprintf(stderr, "Bad payload size\n");
                return 1;
            }
            payload = jpayload->valueint;
            if (payload > len - (read_ptr - jsond)) {
                fprintf(stderr, "The bundle ends before '%s' does\n",
                        mtdwrite[i].name);
                ret = 1;
                goto bailout;
            }
            // Written from the mapped bundle: a copy padded to the partition
            // would be 13 MB more for an ultimate image, on a camera that may
            // have 16 MB available all told
            mtdwrite[i].size = ceil_up(payload, psize ? psize : mtd.erasesize);
            mtdwrite[i].data = read_ptr;
            mtdwrite[i].padded = true;
            mtdwrite[i].payload = payload;
            read_ptr += payload;
        }

        if (psize && psize < mtdwrite[i].size) {
            fprintf(stderr,
                    "image 0x%zx doesn't fit to 0x%x partition, aborting...\n",
                    mtdwrite[i].size, psize);
            ret = 1;
            goto bailout;
        }
        if (split) {
            uint32_t end;
            if (!upgrade_split_image(mtdwrite[i].data, payload, &split_kernel,
                                     &end) ||
                end % mtd.erasesize) {
                fprintf(stderr, "The bundle's firmware is not a whole "
                                "split-layout image (a uImage, then a "
                                "squashfs). Nothing was written.\n");
                ret = 2;
                goto bailout;
            }
            mtdwrite[i].size = end;
            mtdwrite[i].padded = true;
            mtdwrite[i].payload = payload;
        } else
            add_mtdpart(mtdparts, mtdwrite[i].name, mtdwrite[i].size);
        if (!strcmp(mtdwrite[i].name, "rootfs")) {
            root_part = curr_mtd_part;
        } else if (!strcmp(mtdwrite[i].name, "kernel")) {
            kernel_part = i;
        }
        curr_mtd_part++;
        printf("\t%s\t%p, size: %zu bytes\n", mtdwrite[i].name,
               mtdwrite[i].data, mtdwrite[i].size);
        goff += mtdwrite[i].size;

        cJSON *jsha1 = cJSON_GetObjectItemCaseSensitive(part, "sha1");
        if (jsha1 && cJSON_IsString(jsha1)) {
            char digest[21] = {0};
            SHA1(digest, mtdwrite[i].data, payload);
            uint32_t sha1 = ntohl(*(uint32_t *)&digest);
            snprintf(digest, sizeof(digest), "%.8x", sha1);
            if (strcmp(digest, jsha1->valuestring)) {
                fprintf(stderr, "SHA1 digest differs for '%s', aborting...\n",
                        mtdwrite[i].name);
                ret = 3;
                goto bailout;
            }
        }

        if (!strcmp(mtdwrite[i].name, "boot")) {
            // Copy existing env just right after boot as separate partition
            size_t env_len;
            char *env = uboot_fullenv(&env_len);

            i++;

            mtd.env_dev =
                map_old_new_mtd(i, goff, &mtd.env_offset, mtdwrite, &mtd);

            mtdwrite[i].off_flashb = goff;
            mtdwrite[i].size = env_len;
            mtdwrite[i].data = env;
            strcpy(mtdwrite[i].name, "env");
            add_mtdpart(mtdparts, mtdwrite[i].name, mtdwrite[i].size);
            curr_mtd_part++;
            printf("\t%s\t%p, size: %zu bytes\n", mtdwrite[i].name,
                   mtdwrite[i].data, mtdwrite[i].size);
            goff += mtdwrite[i].size;
        }

        i++;
    }
    // The bundle stays mapped: the images are written from it

    if (split)
        kernel_part = 0;
    else if (root_part == -1 || kernel_part == -1) {
        fprintf(stderr,
                "Cannot proceed with unknown kernel or root fs partition\n");
        return 1;
    }

    snprintf(mtdparts + strlen(mtdparts), MAX_MTDPARTS - strlen(mtdparts),
             split ? ",-(firmware)" : ",-(rootfs_data)");

    carry_t carry = {.erasesize = mtd.erasesize};
    char new_bootargs[1024], new_bootcmd[1024], new_bootcmdnor[1024] = "";
    if (keep_front) {
        if ((ssize_t)goff >= mtd.totalsz) {
            fprintf(stderr,
                    "The images end at %#x, the flash at %#zx: no room for "
                    "the settings. Nothing was written.\n",
                    goff, (size_t)mtd.totalsz);
            ret = 1;
            goto bailout;
        }
        // The new settings partition is written whole, carried or not:
        // what lies there now is the middle of the old one, and jffs2 would
        // mount its stale nodes as files
        carry.region_len = mtd.totalsz - goff;
        carry.region = &mtdwrite[i];
        strcpy(mtdwrite[i].name, "rootfs_data");
        mtdwrite[i].off_flashb = goff;
        mtdwrite[i].size = carry.region_len;
        mtdwrite[i].padded = true; // erased unless settings are carried
        int data_part = -1;
        for (int p = 0; p < MAX_MTDBLOCKS && data_part < 0; p++)
            if (!strcmp(mtd.part[p].name, "rootfs_data"))
                data_part = p;
        if (wipe_settings)
            printf("Settings will not be carried over\n");
        else if (data_part < 0)
            printf("This flash has no settings partition; the new one "
                   "starts empty\n");
        else if (!jffs2_mountpoint(data_part, "rootfs_data", carry.dir,
                                   sizeof(carry.dir))) {
            // Starting empty would lose the settings without a word if
            // they are only mounted in a way this does not recognise
            fprintf(stderr,
                    "rootfs_data (mtd%d) is not mounted as jffs2, so the "
                    "settings cannot be read to carry over. Nothing was "
                    "written; --wipe-settings upgrades without them.\n",
                    data_part);
            ret = 5;
            goto bailout;
        } else if (!build_carry(&carry)) {
            // A trial now, so a refusal comes while nothing is stopped. The
            // real image is taken once the partition is read-only.
            fprintf(stderr, "Nothing was written; --wipe-settings upgrades "
                            "without them.\n");
            ret = 5;
            goto bailout;
        }
        i++;

        // root= is left alone for a split image (root_part is -1): its kernel
        // does not go by one that names the flash
        uint32_t kernel_off = mtdwrite[kernel_part].off_flashb;
        const char *bootcmd = uboot_env_get_param("bootcmd");
        const char *kernaddr = uboot_env_get_param("kernaddr");
        if (!upgrade_bootargs(uboot_env_get_param("bootargs"), root_part,
                              mtdparts, new_bootargs, sizeof(new_bootargs)) ||
            !(split ? upgrade_bootcmd_split(bootcmd, kernaddr, kernel_off,
                                            split_kernel, new_bootcmd,
                                            sizeof(new_bootcmd))
                    : upgrade_bootcmd(bootcmd, kernel_off,
                                      mtdwrite[kernel_part].size, new_bootcmd,
                                      sizeof(new_bootcmd)))) {
            fprintf(stderr,
                    "Cannot find root= and mtdparts= in bootargs, or the one "
                    "kernel read (sf read) in bootcmd, to edit. Nothing was "
                    "written.\n");
            ret = 1;
            goto bailout;
        }
        // OpenIPC's bootloader keeps a second copy of the kernel read, which
        // its setnor8m/setnor16m and failsafe run; it follows the layout too
        // A copy with no kernel read is left alone; one with a read that
        // cannot be edited is refused like bootcmd, or failsafe would boot
        // the old kernel's place
        const char *nor = uboot_env_get_param("bootcmdnor");
        bool nor_edited = false;
        if (nor && strstr(nor, "sf read")) {
            nor_edited =
                split ? upgrade_bootcmd_split(nor, NULL, kernel_off,
                                              split_kernel, new_bootcmdnor,
                                              sizeof(new_bootcmdnor))
                      : upgrade_bootcmd(nor, kernel_off,
                                        mtdwrite[kernel_part].size,
                                        new_bootcmdnor, sizeof(new_bootcmdnor));
            if (!nor_edited) {
                fprintf(stderr, "bootcmdnor reads the kernel in a way this "
                                "cannot edit. Nothing was written.\n");
                ret = 1;
                goto bailout;
            }
        }
        if (!nor_edited)
            new_bootcmdnor[0] = '\0';
        printf("bootargs will be: %s\nbootcmd will be: %s\n", new_bootargs,
               new_bootcmd);
        if (uboot_env_get_param("mtdparts"))
            printf("mtdparts will be: %s\n", mtdparts);
        if (*new_bootcmdnor)
            printf("bootcmdnor will be: %s\n", new_bootcmdnor);
    }

    // The bundle's variables, checked while nothing is stopped. bootargs and
    // bootcmd are what upgrade itself writes for the new layout: a bundle
    // value would be reported as set and then replaced.
    const cJSON *jenv = cJSON_GetObjectItemCaseSensitive(json, "env");
    const cJSON *jvar;
    if (jenv && !cJSON_IsObject(jenv)) {
        fprintf(stderr, "The bundle's env is not an object. Nothing was "
                        "written.\n");
        ret = 2;
        goto bailout;
    }
    cJSON_ArrayForEach(jvar, jenv) {
        if (!cJSON_IsString(jvar) || !strcmp(jvar->string, "bootargs") ||
            !strcmp(jvar->string, "bootcmd") ||
            !strcmp(jvar->string, "bootcmdnor") ||
            !strcmp(jvar->string, "mtdparts")) {
            fprintf(stderr,
                    "The bundle sets '%s', which upgrade %s. Nothing was "
                    "written.\n",
                    jvar->string,
                    cJSON_IsString(jvar) ? "writes itself for the new layout"
                                         : "can only set to a string");
            ret = 2;
            goto bailout;
        }
    }

    if (!do_flash("Analyzing", mtdwrite, &mtd, false, true)) {
        printf("Early exit, check the logs\n");
        ret = 4;
        goto bailout;
    }
    if (!pin_to_ram()) {
        ret = 4;
        goto bailout;
    }
    if (!isolate_from_flash(*carry.dir ? build_carry : NULL, &carry))
        reboot_after_failure("Preparing the flash");
    if (!do_flash("Upgrading", mtdwrite, &mtd, false, false))
        reboot_after_failure("Upgrading");

    // Variables the bundle sets, e.g. the address this firmware upgrades from
    cJSON_ArrayForEach(jvar, jenv) {
        set_env_param_ram(jvar->string, jvar->valuestring);
        printf("set %s=%s\n", jvar->string, jvar->valuestring);
    }

    if (keep_front) {
        // The variable a bootargs of mtdparts=${mtdparts} reads, and the
        // copy setnor8m/setnor16m keep, go with the layout either way
        if (uboot_env_get_param("mtdparts"))
            set_env_param_ram("mtdparts", mtdparts);
        if (*new_bootcmdnor)
            set_env_param_ram("bootcmdnor", new_bootcmdnor);
        set_env_param_ram("bootcmd", new_bootcmd);
        set_env_param_rom("bootargs", new_bootargs, mtd.env_dev,
                          mtd.env_offset, mtd.erasesize);
        reboot_with_msg();
    }

    char value[1024];

    cJSON *josmem = cJSON_GetObjectItemCaseSensitive(json, "osmem");
    if (josmem && cJSON_IsString(josmem))
        set_env_param_ram("osmem", josmem->valuestring);
    if (*total_mem) {
        set_env_param_ram("totalmem", total_mem);
        printf("set_env_param: total_mem=%s\n", total_mem);
    }
    if (*board_id)
        set_env_param_ram("hardware", board_id);
    set_env_param_ram("soc", getchipname());

    snprintf(value, sizeof(value),
             "setenv setargs setenv bootargs ${bootargs}; run setargs; "
             "sf probe 0; sf read 0x%x 0x%zx 0x%zx; "
             "bootm 0x%x",
             // kernel params
             ram_start, mtdwrite[kernel_part].off_flashb,
             mtdwrite[kernel_part].size, ram_start);
    set_env_param_ram("bootcmd", value);

    snprintf(value, sizeof(value),
             "mem=%s console=ttyAMA0,115200 panic=20 "
             "root=/dev/mtdblock%d rootfstype=squashfs "
             "mtdparts=%s",
             *kernel_mem ? kernel_mem : "${osmem}", root_part, mtdparts);
    cJSON *jaddcmdline =
        cJSON_GetObjectItemCaseSensitive(json, "additionalCmdline");
    if (jaddcmdline && cJSON_IsString(jaddcmdline))
        snprintf(value + strlen(value), sizeof(value) - strlen(value), " %s",
                 jaddcmdline->valuestring);
    set_env_param_rom("bootargs", value, mtd.env_dev, mtd.env_offset,
                      mtd.erasesize);
    reboot_with_msg();

    // only makes sense for memleak detection
bailout:
    cJSON_Delete(json);

    return ret;
}

extern void print_usage();

int upgrade_restore_cmd(int argc, char **argv) {
    const char *short_options = "fs";
    const struct option long_options[] = {
        {"force", no_argument, NULL, 'f'},
        {"skip-env", no_argument, NULL, 's'},
        {"wipe-settings", no_argument, NULL, 'w'},
        {"raw", no_argument, NULL, 'r'},
        {NULL, 0, NULL, 0},
    };
    bool skip_env = false;
    bool force = false;
    bool wipe_settings = false;
    bool raw = false;
    int res;
    int option_index;

    while ((res = getopt_long_only(argc, argv, "", long_options,
                                   &option_index)) != -1) {
        switch (res) {
        case 's':
            skip_env = true;
            break;
        case 'f':
            force = true;
            break;
        case 'w':
            wipe_settings = true;
            break;
        case 'r':
            raw = true;
            break;

        case '?':
            print_usage();
            return EXIT_FAILURE;
        }
    }

    const char *optarg = argv[optind];

    bool restore_mode = argv[0][0] == 'r';
    if (raw && !restore_mode) {
        fprintf(stderr, "--raw is an option of restore\n");
        return EXIT_FAILURE;
    }
    if (raw)
        return restore_raw(optarg, skip_env, force);
    if (restore_mode)
        return restore_backup(optarg, skip_env, force);
    else
        return do_upgrade(optarg, force, wipe_settings);
}
