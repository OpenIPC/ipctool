#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <netinet/in.h>
#include <regex.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <fcntl.h>
#include <linux/limits.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "boards/xm.h"
#include "chipid.h"
#include "emmc.h"
#include "hal/common.h"
#include "hal/hisi/hal_hisi.h"
#include "http.h" // MAX_MTDBLOCKS
#include "mtd.h"
#include "mtd_alias.h"
#include "sha1.h"
#include "tools.h"
#include "uboot.h"

#ifndef MEMGETINFO
#define MEMGETINFO _IOR('M', 1, struct mtd_info_user)
#endif

#define MTD_NORFLASH 3
#define MTD_NANDFLASH 4
// A UBI volume shown as an MTD device by gluebi: not flash, a second view of
// what its UBI partition holds.
#define MTD_UBIVOLUME 7

#define MAX_MPOINTS 10
#define MPOINT_LEN 90

typedef struct {
    char path[MPOINT_LEN];
    bool rw;
} mpoint_t;

static void get_rootfs(mpoint_t mpoints[MAX_MPOINTS]) {
    FILE *f = fopen("/proc/cmdline", "r");
    if (!f)
        return;

    regex_t regex;
    regmatch_t matches[3];
    if (!regex_compile(&regex, "root=/dev/mtdblock([0-9]) rootfstype=(\\w+)"))
        goto exit;

    char *line = NULL;
    size_t len = 0;
    ssize_t read;

    if ((read = getline(&line, &len, f)) != -1) {
        if (regexec(&regex, line, sizeof(matches) / sizeof(matches[0]),
                    (regmatch_t *)&matches, 0) == 0) {
            regoff_t start = matches[1].rm_so;
            regoff_t end = matches[1].rm_eo;
            line[end] = 0;
            int i = strtod(line + start, NULL);

            if (i < MAX_MPOINTS) {
                start = matches[2].rm_so;
                end = matches[2].rm_eo;
                line[end] = 0;
                snprintf(mpoints[i].path, MPOINT_LEN, "/,%s", line + start);
            }
        }
    }
    if (line)
        free(line);

exit:
    regfree(&regex);
    fclose(f);
    return;
}

static void parse_partitions(mpoint_t mpoints[MAX_MPOINTS]) {
    get_rootfs(mpoints);

    FILE *fp;
    if ((fp = fopen("/proc/mounts", "r"))) {
        char mount[80];
        while (fgets(mount, sizeof mount, fp)) {
            char path[60], fs[30], attrs[80];
            int n;

            if (sscanf(mount, "/dev/mtdblock%d %s %s %s", &n, path, fs,
                       attrs)) {
                if (n < MAX_MPOINTS) {
                    snprintf(mpoints[n].path, MPOINT_LEN, "%s,%s", path, fs);
                    if (strstr(attrs, "rw")) {
                        strcat(mpoints[n].path, ",rw");
                        mpoints[n].rw = true;
                    }
                }
            }
        }
        fclose(fp);
    }
}

char *open_mtdblock(int i, int *fd, uint32_t size, int flags) {
    char filename[PATH_MAX];

    snprintf(filename, sizeof filename, "/dev/mtdblock%d", i);
    *fd = open(filename, O_RDONLY);
    if (*fd == -1) {
        return NULL;
    }

    char *addr =
        (char *)mmap(NULL, size, PROT_READ, MAP_PRIVATE | flags, *fd, 0);
    if ((void *)addr == MAP_FAILED) {
        close(*fd);
        return NULL;
    }

    return addr;
}

/*
 * /dev/mtdN, not /dev/mtdblockN. A NAND page that ECC cannot correct fails
 * mtd_read() with -EBADMSG though its data was read: mtdchar's read()
 * hands the data over, mtdblock makes it an I/O error -- a short read, or
 * SIGBUS through a mapping (#283). No fallback to mtdblock is needed:
 * enum_mtd_info() lists only partitions whose /dev/mtdN answers.
 */
int open_mtd_read(int i, char *path, size_t path_len) {
    snprintf(path, path_len, "/dev/mtd%d", i);
    return open(path, O_RDONLY);
}

// All `size` bytes, or false with errno (0 for an early end of file).
static bool read_full(int fd, char *buf, size_t size) {
    while (size) {
        ssize_t n = read(fd, buf, size);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0) {
            if (!n)
                errno = 0;
            return false;
        }
        buf += n;
        size -= (size_t)n;
    }
    return true;
}

int find_ubi_for_mtd(int mtd_num) {
    DIR *d = opendir("/sys/class/ubi");
    if (!d)
        return -1;
    int ubi_num = -1;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "ubi", 3) != 0)
            continue;
        if (strchr(de->d_name, '_'))
            continue;
        char path[128];
        snprintf(path, sizeof(path), "/sys/class/ubi/%s/mtd_num", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        int num;
        bool match = fscanf(f, "%d", &num) == 1 && num == mtd_num;
        fclose(f);
        if (match) {
            /* Parse the number BEFORE closedir(): POSIX leaves the
             * dirent invalid after closedir, and musl actively
             * invalidates it (where glibc happens to keep it alive),
             * so reading de->d_name after closedir is a segfault on
             * the aarch64 musl build. */
            sscanf(de->d_name, "ubi%d", &ubi_num);
            break;
        }
    }
    closedir(d);
    return ubi_num;
}

int enum_ubi_volumes(int ubi_num, ubi_vol_info_t *vols, int max_vols) {
    char base[128];
    snprintf(base, sizeof(base), "/sys/class/ubi/ubi%d", ubi_num);

    DIR *d = opendir(base);
    if (!d)
        return 0;

    int count = 0;
    char prefix[16];
    snprintf(prefix, sizeof(prefix), "ubi%d_", ubi_num);
    size_t plen = strlen(prefix);

    struct dirent *de;
    while ((de = readdir(d)) && count < max_vols) {
        if (strncmp(de->d_name, prefix, plen) != 0)
            continue;
        int vol_id = atoi(de->d_name + plen);

        char path[192];
        snprintf(path, sizeof(path), "%s/%s/data_bytes", base, de->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        long long data_bytes = 0;
        fscanf(f, "%lld", &data_bytes);
        fclose(f);

        snprintf(path, sizeof(path), "%s/%s/name", base, de->d_name);
        f = fopen(path, "r");
        char name[64] = {0};
        if (f) {
            if (fgets(name, sizeof(name), f)) {
                size_t len = strlen(name);
                if (len > 0 && name[len - 1] == '\n')
                    name[len - 1] = '\0';
            }
            fclose(f);
        }

        vols[count].vol_id = vol_id;
        vols[count].data_bytes = data_bytes;
        strncpy(vols[count].name, name, sizeof(vols[count].name) - 1);
        count++;
    }
    closedir(d);
    return count;
}

bool sha1_ubi_volume(int ubi_num, int vol_id, size_t data_bytes,
                     unsigned char digest[20], size_t *out_len) {
    char devpath[64];
    snprintf(devpath, sizeof(devpath), "/dev/ubi%d_%d", ubi_num, vol_id);

    int fd = open(devpath, O_RDONLY);
    if (fd == -1)
        return false;

    enum { CHUNK = 64 * 1024 };
    unsigned char *buf = malloc(CHUNK);
    if (!buf) {
        close(fd);
        return false;
    }

    SHA1_CTX ctx;
    SHA1Init(&ctx);

    size_t total = 0;
    while (total < data_bytes) {
        size_t want = data_bytes - total;
        if (want > CHUNK)
            want = CHUNK;
        ssize_t n = read(fd, buf, want);
        if (n <= 0)
            break;
        SHA1Update(&ctx, buf, (uint32_t)n);
        total += (size_t)n;
    }
    SHA1Final(digest, &ctx);

    free(buf);
    close(fd);

    if (out_len)
        *out_len = total;
    return total > 0;
}

static bool uenv_detected;

/* False when the partition is not hashed: too big to, or it could not be
 * read, and then `why` says so -- a partition left out on purpose and one
 * the flash would not give up look different in the report. */
static bool examine_part(int part_num, size_t size, size_t erasesize,
                         uint32_t *sha1, cJSON **contains, char *why,
                         size_t why_len) {
    bool res = false;
    *why = '\0';
    if (size > 0x1000000)
        return res;

    char path[32];
    int fd = open_mtd_read(part_num, path, sizeof(path));
    if (fd < 0) {
        snprintf(why, why_len, "%s: %s", path, strerror(errno));
        return res;
    }
    size_t at = 0;

    /* Read, not mapped (open_mtd_read() says why). The first two
     * partitions are searched for the U-Boot environment and XM's crypto
     * block, so they are read whole; the rest only feed the hash, a piece
     * at a time, so RAM holds no partition beyond the boot ones. */
    char *addr = NULL;
    if (part_num < 2 && !(addr = malloc(size))) {
        snprintf(why, why_len, "no memory to read %zu bytes", size);
        goto bailout;
    }
    SHA1_CTX sha;
    SHA1Init(&sha);
    static char piece[65536];
    for (size_t left = size; left;) {
        size_t n = left < sizeof(piece) ? left : sizeof(piece);
        char *to = addr ? addr + at : piece;
        if (!read_full(fd, to, n))
            goto unread;
        SHA1Update(&sha, (const unsigned char *)to, n);
        left -= n;
        at += n;
    }

    if (part_num == 0 && is_xm_board()) {
        int off = size - 0x400 /* crypto size */;
        while (off > 0) {
            uint16_t magic = *(uint16_t *)(addr + off);
            if (magic == 0xD4D2) {
                *contains = (*contains) ?: cJSON_CreateArray();
                cJSON *j_inner = cJSON_CreateObject();
                ADD_PARAM("name", "xmcrypto");
                ADD_PARAM_FMT("offset", "0x%x", off);
                cJSON_AddItemToArray(*contains, j_inner);

                break;
            }
            off -= 0x10000;
        }
    }

    if (!uenv_detected && part_num < 2) {
        int u_off = uboot_detect_env(addr, size, erasesize);
        if (u_off != -1) {
            uenv_detected = true;

            *contains = (*contains) ?: cJSON_CreateArray();
            cJSON *j_inner = cJSON_CreateObject();
            ADD_PARAM("name", "uboot-env");
            ADD_PARAM_FMT("offset", "0x%x", u_off);
            cJSON_AddItemToArray(*contains, j_inner);

            uboot_copyenv_int(addr + u_off);
        }
    }

    unsigned char digest[20];
    SHA1Final(digest, &sha);
    uint32_t head;
    memcpy(&head, digest, sizeof(head));
    *sha1 = ntohl(head);

    res = true;
    goto bailout;
unread:
    // A piece runs from `at`; the bad page is somewhere in it.
    snprintf(why, why_len, "%s: %s in the 64K from 0x%zx", path,
             errno ? strerror(errno) : "ended early", at);
bailout:
    free(addr);
    close(fd);
    return res;
}

typedef struct {
    cJSON *json;
    cJSON *j_part;
    const char *mtd_type;
    ssize_t totalsz;
    mpoint_t mpoints[MAX_MPOINTS];
} enum_mtd_ctx;

static bool cb_mtd_info(int i, const char *name, struct mtd_info_user *mtd,
                        void *ctx) {
    enum_mtd_ctx *c = (enum_mtd_ctx *)ctx;
    cJSON *j_inner = c->json;

    if (!c->mtd_type) {
        if (mtd->type == MTD_NORFLASH)
            c->mtd_type = "nor";
        else if (mtd->type == MTD_NANDFLASH)
            c->mtd_type = "nand";
        ADD_PARAM("type", c->mtd_type);
        ADD_PARAM_FMT("block", "%dK", mtd->erasesize / 1024);
        if (strlen(nor_chip_name) || strlen(nor_chip_id)) {
            cJSON *j_inner = cJSON_CreateObject();
            if (strlen(nor_chip_name)) {
                ADD_PARAM("name", nor_chip_name);
            }
            if (strlen(nor_chip_id)) {
                ADD_PARAM("id", nor_chip_id);
            }
            cJSON_AddItemToObject(c->json, "chip", j_inner);
        }
        cJSON_AddItemToObject(j_inner, "partitions", c->j_part);
    }

    j_inner = cJSON_CreateObject();
    cJSON_AddItemToArray(c->j_part, j_inner);

    ADD_PARAM("name", name);
    ADD_PARAM_FMT("size", "0x%x", mtd->size);
    /* listed, but not backed up: nothing could put it back */
    if (!(mtd->flags & MTD_WRITEABLE))
        ADD_PARAM("readonly", "true");

    if (i < MAX_MPOINTS && *c->mpoints[i].path) {
        ADD_PARAM("path", c->mpoints[i].path);
    }

    int ubi_num = find_ubi_for_mtd(i);
    if (ubi_num >= 0) {
        ADD_PARAM("dump_type", "ubifs");
        ADD_PARAM_FMT("ubi_device", "%d", ubi_num);

        ubi_vol_info_t vols[MAX_UBI_VOLS];
        int nvols = enum_ubi_volumes(ubi_num, vols, MAX_UBI_VOLS);
        if (nvols > 0) {
            cJSON *j_vols = cJSON_CreateArray();
            for (int v = 0; v < nvols; v++) {
                cJSON *j_vol = cJSON_CreateObject();
                cJSON_AddItemToArray(j_vols, j_vol);
                {
                    cJSON *j_inner = j_vol;
                    ADD_PARAM_FMT("vol_id", "%d", vols[v].vol_id);
                    ADD_PARAM("vol_name", vols[v].name);
                    ADD_PARAM_FMT("data_bytes", "0x%llx", vols[v].data_bytes);

                    size_t out_len = 0;
                    unsigned char digest[20] = {0};
                    if (sha1_ubi_volume(ubi_num, vols[v].vol_id,
                                        vols[v].data_bytes, digest, &out_len) &&
                        out_len > 0) {
                        uint32_t sha1v = ntohl(*(uint32_t *)digest);
                        ADD_PARAM_FMT("sha1", "%.8x", sha1v);
                    }
                }
            }
            cJSON_AddItemToObject(j_inner, "ubi_volumes", j_vols);
        }
    } else if (!c->mpoints[i].rw) {
        cJSON *contains = NULL;
        uint32_t sha1 = 0;
        char why[128];
        if (examine_part(i, mtd->size, mtd->erasesize, &sha1, &contains, why,
                         sizeof(why))) {
            ADD_PARAM_FMT("sha1", "%.8x", sha1);
            if (contains) {
                cJSON_AddItemToObject(j_inner, "contains", contains);
            }
        } else if (*why) {
            ADD_PARAM("read_error", why);
        }
    }
    if (mtd->type == MTD_NORFLASH || mtd->type == MTD_NANDFLASH)
        c->totalsz += mtd->size;
    return true;
}

/* Novatek has twelve partitions (ipctool#234); 10 dropped the last two
 * without a word. No more than MAX_MTDBLOCKS: restore indexes by number. */
#define MAX_MTD MAX_MTDBLOCKS

struct mtd_entry {
    int i;
    char name[80];
    struct mtd_info_user mtd;
    bool valid;
};

bool mtd_flash_offset(int num, const char *name, uint64_t size,
                      uint64_t *offset) {
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/mtd/mtd%d/offset", num);
    FILE *f = fopen(path, "r");
    unsigned long long o = 0;
    bool known = f && fscanf(f, "%llu", &o) == 1;
    if (f)
        fclose(f);
    if (known) {
        *offset = o;
        return true;
    }

    // A vendor kernel that prints it in /proc/mtd (GM8126's 2.6.28, #321)
    f = fopen("/proc/mtd", "r");
    if (f) {
        char line[160], pname[80];
        int pnum;
        uint64_t psize, poff;
        bool has_off;
        while (!known && fgets(line, sizeof(line), f))
            known = mtd_parse_proc_line(line, &pnum, &psize, &poff, &has_off,
                                        pname, sizeof(pname)) &&
                    pnum == num && has_off;
        fclose(f);
        if (known) {
            *offset = poff;
            return true;
        }
    }

    // Before 4.4 the kernel keeps this to itself
    char cmdline[4096];
    f = fopen("/proc/cmdline", "r");
    if (f) {
        size_t n = fread(cmdline, 1, sizeof(cmdline) - 1, f);
        fclose(f);
        cmdline[n] = 0;
        cmdline[strcspn(cmdline, "\n")] = 0;
        if (mtd_offset_from_cmdline(cmdline, name, size, offset))
            return true;
    }

    char *log = NULL;
    ssize_t len = get_dmesg_buf(&log);
    known = log && len > 0 && mtd_offset_from_log(log, len, name, size, offset);
    free(log);
    return known;
}

/* A registered MTD master is the parent of its partition devices. */
static bool mtd_master_path(int num, char master[PATH_MAX]) {
    char path[64];
    snprintf(path, sizeof(path), "/sys/class/mtd/mtd%d", num);
    if (!realpath(path, master))
        return false;

    char *slash = strrchr(master, '/');
    if (!slash)
        return false;
    *slash = 0;
    const char *name = strrchr(master, '/');
    if (!name || strncmp(++name, "mtd", 3))
        return false;
    size_t digits = strspn(name + 3, "0123456789");
    return digits && !name[3 + digits];
}

static bool mtd_same_master(const struct mtd_entry *mtds, int n, const int *idx,
                            const uint64_t *offs, const uint64_t *sizes) {
    char master[PATH_MAX] = {0}, path[PATH_MAX];
    bool all_have_master = true;
    for (int i = 0; i < n; i++) {
        if (!mtd_master_path(mtds[idx[i]].i, path)) {
            all_have_master = false;
            continue;
        }
        if (*master && strcmp(master, path))
            return false;
        strcpy(master, path);
    }
    if (all_have_master)
        return true;

    /* On kernels that hide the master, match the running kernel's
     * partition registration records against the enumerated partitions. */
    const char *names[MAX_MTD];
    for (int i = 0; i < n; i++)
        names[i] = mtds[idx[i]].name;
    char *log = NULL;
    ssize_t len = get_dmesg_buf(&log);
    bool same = log && len > 0 &&
                mtd_one_master_from_log(log, len, n, names, offs, sizes);
    free(log);
    return same;
}

static uint64_t mtd_report_address_end(const struct mtd_entry *mtds, int n,
                                       const int *idx, const uint64_t *offs,
                                       const bool *has_off,
                                       const uint64_t *sizes) {
    uint64_t end = 0;
    for (int i = 0; i < n; i++) {
        if (!has_off[i] || sizes[i] > UINT64_MAX - offs[i])
            return 0;
        uint64_t part_end = offs[i] + sizes[i];
        if (part_end > end)
            end = part_end;
    }
    return end && (n == 1 || mtd_same_master(mtds, n, idx, offs, sizes)) ? end
                                                                         : 0;
}

// Partition coverage and the report's legacy minimum size estimate.
static uint64_t flash_size, chip_size;

uint64_t mtd_flash_size() { return flash_size; }

static bool alias_num[MAX_MTD];

bool mtd_is_alias(int num) {
    return num >= 0 && num < MAX_MTD && alias_num[num];
}

/* `readonly`: also a partition the kernel will not let be written (a
 * mainline kernel's "...(name)ro" in mtdparts), which refuses O_RDWR. Only
 * the report lists those: a backup holding one could not be put back. */
static void enum_mtd(void *ctx, cb_mtd cb, uint64_t *address_end,
                     bool readonly) {
    FILE *fp;
    char dev[160];
    int n = 0;
    struct mtd_entry mtds[MAX_MTD] = {0};

    if ((fp = fopen("/proc/mtd", "r"))) {
        while (fgets(dev, sizeof dev, fp)) {
            uint64_t size, off;
            bool has_off;
            if (mtd_parse_proc_line(dev, &mtds[n].i, &size, &off, &has_off,
                                    mtds[n].name, sizeof(mtds[n].name)) ||
                sscanf(dev, "mtd%d:", &mtds[n].i) == 1) {
                snprintf(dev, sizeof dev, "/dev/mtd%d", mtds[n].i);
                int devfd = open(dev, O_RDWR);
                if (devfd < 0 && readonly &&
                    (errno == EACCES || errno == EROFS))
                    devfd = open(dev, O_RDONLY);
                if (devfd < 0)
                    goto skip;

                /* gluebi's devices are skipped: listing them showed a
                 * volume twice in the report and put it twice in a backup
                 * -- only the volumes not mounted, since a mounted one
                 * refuses O_RDWR here (gk7205v510 NAND, 2026-10). */
                if (ioctl(devfd, MEMGETINFO, &mtds[n].mtd) >= 0 &&
                    mtds[n].mtd.type != MTD_UBIVOLUME)
                    mtds[n].valid = true;

                close(devfd);
            skip:
                n++;
                if (n == MAX_MTD)
                    break;
            }
        }

        fclose(fp);
    }

    /*
     * Check if fix weird Anjoy partition order:
      0x000000000000-0x000000020000 : "BOOT"
      0x000000040000-0x0000001d0000 : "KERNEL"
      0x0000001d0000-0x0000007b0000 : "SYSTEM"
      0x000000020000-0x000000040000 : "UBOOT"
      0x0000007b0000-0x000000800000 : "DATA"
    */
    if (!strcmp("BOOT", mtds[0].name) && !strcmp("KERNEL", mtds[1].name) &&
        !strcmp("SYSTEM", mtds[2].name) && !strcmp("UBOOT", mtds[3].name) &&
        !strcmp("DATA", mtds[4].name)) {
        // kind of partitions sort to make them right order:
        // tmp <- (3) UBOOT
        // 3 <- (2) SYSTEM
        // 2 <- (1) KERNEL
        // 1 <- tmp
        struct mtd_entry tmp = mtds[3];
        mtds[3] = mtds[2];
        mtds[2] = mtds[1];
        mtds[1] = tmp;
    }

    // A partition that is another name for others -- "all" -- is left out.
    uint64_t offs[MAX_MTD], sizes[MAX_MTD];
    bool has_off[MAX_MTD], alias[MAX_MTD];
    int idx[MAX_MTD], m = 0;
    for (int i = 0; i < n; i++) {
        if (!mtds[i].valid)
            continue;
        offs[m] = 0;
        has_off[m] = mtd_flash_offset(mtds[i].i, mtds[i].name, mtds[i].mtd.size,
                                      &offs[m]);
        sizes[m] = mtds[i].mtd.size;
        idx[m++] = i;
    }
    if (address_end)
        *address_end =
            mtd_report_address_end(mtds, m, idx, offs, has_off, sizes);
    mtd_mark_aliases(m, offs, has_off, sizes, alias);
    int kept = 0;
    memset(alias_num, 0, sizeof(alias_num));
    for (int k = 0; k < m; k++) {
        if (alias[k]) {
            if (mtds[idx[k]].i < MAX_MTD)
                alias_num[mtds[idx[k]].i] = true;
            mtds[idx[k]].valid = false;
            continue;
        }
        offs[kept] = offs[k];
        has_off[kept] = has_off[k];
        sizes[kept++] = sizes[k];
    }
    flash_size = mtd_covered_size(kept, offs, has_off, sizes);
    chip_size = mtd_chip_size(kept, offs, has_off, sizes);

    for (int i = 0; i < n; i++) {
        if (mtds[i].valid && !cb(mtds[i].i, mtds[i].name, &mtds[i].mtd, ctx))
            break;
    }
}

void enum_mtd_info(void *ctx, cb_mtd cb) { enum_mtd(ctx, cb, NULL, false); }
/* An eMMC camera has no MTD to walk, and its rom entry says so: the type,
 * the chip's size and the GPT's partitions, by name and size, where an MTD
 * entry names its own -- and, for each partition the backup's plan stores,
 * how many bytes of it are stored, so what the catalogue promises is what
 * the blocks carry. No sha1 per partition: hashing a 736 MB system for
 * every `ipctool` run is a trade nothing on the receiving end asks for. */
static bool emmc_rom_info(cJSON *j_inner) {
    const emmc_flash *f = emmc_flash_once();
    if (!f->ready)
        return false;

    ADD_PARAM("type", "emmc");

    unsigned long long sectors = 0;
    char path[256];
    snprintf(path, sizeof(path), "/sys/block/%s/size", f->dev);
    FILE *sf = fopen(path, "r");
    if (sf) {
        if (fscanf(sf, "%llu", &sectors) != 1)
            sectors = 0;
        fclose(sf);
    }
    if (sectors)
        ADD_PARAM_FMT("size", "%dM", (int)(sectors * 512 / 1024 / 1024));

    cJSON *j_part = cJSON_CreateArray();
    for (int i = 0; i < f->nparts; i++) {
        cJSON *j_p = cJSON_CreateObject();
        cJSON_AddItemToArray(j_part, j_p);
        cJSON_AddStringToObject(j_p, "name", f->parts[i].name);
        char sz[32];
        snprintf(sz, sizeof(sz), "0x%llx",
                 (unsigned long long)f->parts[i].size);
        cJSON_AddStringToObject(j_p, "size", sz);
        for (int j = 0; j < f->nplan; j++) {
            if (!emmc_plan_of(&f->plan[j], &f->parts[i]))
                continue;
            snprintf(sz, sizeof(sz), "0x%llx",
                     (unsigned long long)f->plan[j].stored);
            cJSON_AddStringToObject(j_p, "stored", sz);
            break;
        }
    }
    cJSON_AddItemToObject(j_inner, "partitions", j_part);
    return true;
}

cJSON *get_mtd_info() {
    enum_mtd_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.json = cJSON_CreateObject();
    ctx.j_part = cJSON_CreateArray();

    parse_partitions(ctx.mpoints);

    uint64_t address_end;
    enum_mtd(&ctx, cb_mtd_info, &address_end, true);
    cJSON *j_inner = ctx.json;
    if (!ctx.mtd_type) {
        // cb_mtd_info was never called.
        cJSON_Delete(ctx.j_part);
        // No MTD to walk: the flash may be eMMC, whose rom entry tells the
        // chip's size and the GPT's partitions. Not there either, the entry
        // stays empty, as it has been.
        emmc_rom_info(j_inner);
    }

    if (ctx.totalsz) {
        const char *model = getchipname();
        bool rv11xx =
            model && (!strcmp(model, "rv1109") || !strcmp(model, "rv1126"));
        uint64_t size = rv11xx ? flash_size : chip_size;
        ADD_PARAM_FMT("size", "%dM", (int)(size / 1024 / 1024));
        if (rv11xx)
            ADD_PARAM("size-source", "partition-coverage");
        if (address_end)
            ADD_PARAM_FMT("address-end", "0x%" PRIx64, address_end);
    }

    if (hal_fmc_mode) {
        const char *fmc_mode = hal_fmc_mode();
        if (fmc_mode)
            ADD_PARAM("addr-mode", fmc_mode);
    }

    cJSON *json = cJSON_CreateArray();
    cJSON_AddItemToArray(json, ctx.json);
    return json;
}

static bool xm_warning;

int mtd_erase_block(int fd, int offset, int erasesize) {
    struct erase_info_user mtdEraseInfo;

    mtdEraseInfo.start = offset;
    mtdEraseInfo.length = erasesize;
    ioctl(fd, MEMUNLOCK, &mtdEraseInfo);

    if (ioctl(fd, MEMERASE, &mtdEraseInfo) < 0) {
        if (is_xm_board()) {
            if (!xm_warning)
                printf("Erase failed, trying XM specific algorithm...");
            if (!xm_flash_init(fd)) {
                fprintf(stderr, "xm_flash_init error\n");
                return -1;
            }
            if (!xm_spiflash_unlock_and_erase(fd, offset, erasesize)) {
                fprintf(stderr, "xm_spiflash_unlock_and_erase error\n");
                return -1;
            }
            if (!xm_warning) {
                printf("ok\n");
                xm_warning = true;
            }
            return 0;
        } else
            return -1;
    }

    return 0;
}

bool mtd_write_block(int fd, int offset, const char *data, size_t size) {
    // fprintf(stderr, "Seeking on mtd device to: %x\n", offset);
    lseek(fd, offset, SEEK_SET);

    // fprintf(stderr, "Writing buffer sized: %x\n", size);
    int nbytes = write(fd, data, size);
    if (nbytes != (int)size) {
        fprintf(stderr, "Writed block size is equal to %d rather than %d\n",
                nbytes, size);
        return false;
    }

    return true;
}

bool mtd_verify_block(int mtd, int fd, int offset, const char *data,
                      size_t size) {
    bool res = false;

    // fprintf(stderr, "Seeking on mtd device to: %x\n", offset);
    lseek(fd, offset, SEEK_SET);

    char *buf = malloc(size);

    // fprintf(stderr, "Reading buffer sized: %x\n", size);
    int nbytes = read(fd, buf, size);
    if (nbytes != (int)size) {
        fprintf(stderr, "Readed block size is equal to %d rather than %d\n",
                nbytes, size);
        goto quit;
    }

    if (memcmp(buf, data, size) != 0) {
        fprintf(
            stderr,
            "Block mtd%d [%#x, %#x] write verify error, possibly dead flash\n",
            mtd, offset, size);
        goto quit;
    }

    res = true;

quit:
    if (buf)
        free(buf);
    return res;
}

static int mtd_open(int mtd) {
    char dev[PATH_MAX];
    int ret;
    int flags = O_RDWR | O_SYNC;

    snprintf(dev, sizeof(dev), "/dev/mtd%d", mtd);
    return open(dev, flags);
}

bool mtd_write(int mtd, uint32_t offset, uint32_t erasesize, const char *data,
               size_t size) {
    int fd = mtd_open(mtd);
    if (fd < 0) {
        fprintf(stderr, "Could not open mtd device: %d\n", mtd);
        return false;
    }

    bool res = false;
    if (mtd_erase_block(fd, offset, erasesize)) {
        fprintf(stderr, "Fail to erase +0x%x\n", offset);
        goto quit;
    }

    if (!mtd_write_block(fd, offset, data, size))
        goto quit;
    if (!mtd_verify_block(mtd, fd, offset, data, size))
        goto quit;

    res = true;

quit:
    close(fd);

    return res;
}

static void mtd_unlock(int fd, int offset, int erasesize) {
    struct erase_info_user mtdEraseInfo = {
        .start = offset,
        .length = erasesize,
    };

    int ret = ioctl(fd, MEMUNLOCK, &mtdEraseInfo);
    if (ret < 0)
        fprintf(stderr, "Error while mtd_unlock() = %d\n", ret);
}

static bool mtd_unlock_cb(int i, const char *name, struct mtd_info_user *mtd,
                          void *ctx) {
    int fd = mtd_open(i);
    if (fd < 0) {
        fprintf(stderr, "Could not open mtd device: %d\n", i);
        return false;
    }

    if (mtd->type == MTD_NORFLASH) {
        printf("%s\t%#x, %#x\n", name, 0, mtd->size);
        mtd_unlock(fd, 0, mtd->size);
    }

    close(fd);
    return true;
}

int mtd_unlock_cmd() {
    enum_mtd_info(NULL, mtd_unlock_cb);

    return EXIT_SUCCESS;
}
