#define _POSIX_C_SOURCE 200809L
#define _GNU_SOURCE
/* The GPT of an 8 GB chip is read at byte offsets past what a 32-bit off_t
 * would name: the toolchains that matter give a 64-bit one, this names it
 * where they do not. */
#define _FILE_OFFSET_BITS 64

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "emmc.h"

/* The GPT speaks in logical blocks; every eMMC answers to 512. */
#define EMMC_LBA 512ULL

void emmc_opts_defaults(emmc_opts *o) {
    o->include = "";
    /* The update stash and the user data are the vendor's and the owner's,
     * not the camera's identity: a 1 GB update image and gigabytes of
     * recordings would eat the whole budget for nothing the catalogue or a
     * maintainer needs. */
    o->skip = "userdata,update";
    o->part_max = EMMC_PART_MAX_DEFAULT;
    o->total_max = EMMC_TOTAL_MAX_DEFAULT;
}

bool emmc_parse_bytes(const char *s, uint64_t *out) {
    if (!s || !*s)
        return false;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (errno || end == s)
        return false;
    if (end && *end) {
        if (end[1])
            return false;
        switch (toupper((unsigned char)*end)) {
        case 'K':
            v *= 1024ULL;
            break;
        case 'M':
            v *= 1024ULL * 1024ULL;
            break;
        case 'G':
            v *= 1024ULL * 1024ULL * 1024ULL;
            break;
        default:
            return false;
        }
    }
    *out = v;
    return true;
}

/* One line out of /sys, trimmed. The same read src/sdcard.c does for a
 * card's type; a static twin here keeps emmc.c free of sdcard.c's ioctl
 * machinery. */
static bool sysfs_str(const char *dev, const char *attr, char *out,
                      size_t cap) {
    char path[256];
    snprintf(path, sizeof(path), "/sys/block/%s/device/%s", dev, attr);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    if (!fgets(out, cap, f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    size_t n = strlen(out);
    while (n && (out[n - 1] == '\n' || out[n - 1] == ' '))
        out[--n] = 0;
    return n > 0;
}

bool emmc_find_dev(char *dev, size_t cap) {
    DIR *d = opendir("/sys/block");
    if (!d)
        return false;

    bool found = false;
    struct dirent *e;
    while (!found && (e = readdir(d))) {
        if (strncmp(e->d_name, "mmcblk", 6))
            continue;
        /* mmcblk0p1 is a partition and mmcblk0boot0 a hardware boot
         * partition; the device itself is mmcblkN and nothing but digits
         * after the prefix. */
        if (strpbrk(e->d_name + 6, "pb"))
            continue;
        for (const char *p = e->d_name + 6; *p; p++) {
            if (!isdigit((unsigned char)*p))
                goto next;
        }
        char type[16];
        /* An SD card in a slot reports "SD"; the soldered chip, "MMC". The
         * backup is the camera's flash, never the card in the slot. */
        if (!sysfs_str(e->d_name, "type", type, sizeof(type)))
            continue;
        if (strcmp(type, "MMC"))
            continue;
        snprintf(dev, cap, "%s", e->d_name);
        found = true;
    next:;
    }
    closedir(d);
    return found;
}

/* The GPT entry's name is UTF-16LE: copy the ASCII of it, stopping at the
 * NUL or the first code that is not ASCII -- the vendor names this PR is
 * for ("system_a", "userdata") are ASCII, and a half-decoded name must not
 * silently match one of them. */
static void gpt_name(const unsigned char *src, size_t chars, char *out,
                     size_t cap) {
    size_t n = 0;
    for (size_t i = 0; i < chars && n + 1 < cap; i++) {
        unsigned char lo = src[2 * i], hi = src[2 * i + 1];
        if (!lo && !hi)
            break;
        if (hi || lo < 0x20 || lo > 0x7e)
            break;
        out[n++] = lo;
    }
    while (n && out[n - 1] == ' ')
        n--; /* GPT pads names with spaces */
    out[n] = 0;
}

static int part_cmp(const void *a, const void *b) {
    const emmc_part *pa = a, *pb = b;
    if (pa->start < pb->start)
        return -1;
    return pa->start > pb->start;
}

int emmc_read_gpt(const char *node, emmc_part *out, size_t cap) {
    int fd = open(node, O_RDONLY);
    if (fd < 0)
        return -1;

    /* Where the device ends: a partition that claims past it is a table
     * this code misread, not a layout to back up. */
    off_t devsize = lseek(fd, 0, SEEK_END);
    if (devsize <= (off_t)(2 * EMMC_LBA)) {
        close(fd);
        return -1;
    }

    unsigned char hdr[EMMC_LBA];
    if (pread(fd, hdr, sizeof(hdr), EMMC_LBA) != sizeof(hdr) ||
        memcmp(hdr, "EFI PART", 8)) {
        close(fd);
        return -1;
    }
    uint64_t entries_lba, num, esize;
    memcpy(&entries_lba, hdr + 72, 8);
    memcpy(&num, hdr + 80, 4);
    memcpy(&esize, hdr + 84, 4);
    /* 128 entries of 128 bytes is the spec's own default; anything wildly
     * off is not a table to trust. */
    if (!num || num > 128 || esize < 128 || esize > 1024) {
        close(fd);
        return -1;
    }

    unsigned char *ents = malloc(num * esize);
    if (!ents) {
        close(fd);
        return -1;
    }
    ssize_t got = pread(fd, ents, num * esize, entries_lba * EMMC_LBA);
    if (got != (ssize_t)(num * esize)) {
        free(ents);
        close(fd);
        return -1;
    }

    size_t n = 0;
    for (size_t i = 0; i < num && n < cap; i++) {
        unsigned char *e = ents + i * esize;
        static const unsigned char zero_guid[16];
        if (!memcmp(e, zero_guid, 16))
            continue; /* an unused entry */
        uint64_t first, last;
        memcpy(&first, e + 32, 8);
        memcpy(&last, e + 40, 8);
        if (first > last || last * EMMC_LBA >= (uint64_t)devsize)
            continue; /* not a layout the kernel would have nodes for */
        gpt_name(e + 56, 36, out[n].name, sizeof(out[n].name));
        out[n].start = first * EMMC_LBA;
        out[n].size = (last - first + 1) * EMMC_LBA;
        if (!out[n].size)
            continue;
        n++;
    }
    free(ents);
    close(fd);

    /* The kernel numbers partition nodes by where they start, not by the
     * order the table lists them in: sort so /dev/mmcblk0pK is plan[K-1]. */
    qsort(out, n, sizeof(*out), part_cmp);
    for (int i = 0; i < (int)n; i++)
        out[i].node = i + 1;
    return (int)n;
}

/* Is `name` one of the comma-separated `list`? Empty list: never. */
static bool in_list(const char *list, const char *name) {
    if (!list || !*list)
        return false;
    size_t nlen = strlen(name);
    const char *p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        while (len && *p == ' ')
            p++, len--; /* leading spaces off */
        while (len && p[len - 1] == ' ')
            len--;
        if (len == nlen && !strncmp(p, name, nlen))
            return true;
        if (!comma)
            break;
        p = comma + 1;
    }
    return false;
}

int emmc_plan_partitions(const emmc_part *in, size_t n, const emmc_opts *o,
                         emmc_plan *out, size_t cap, char *why,
                         size_t why_cap) {
    if (why && why_cap)
        why[0] = 0;

    emmc_opts def;
    if (!o) {
        emmc_opts_defaults(&def);
        o = &def;
    }

    uint64_t part_max = o->part_max ? o->part_max : EMMC_PART_MAX_DEFAULT;
    uint64_t total_max = o->total_max ? o->total_max : EMMC_TOTAL_MAX_DEFAULT;
    if (total_max > EMMC_TOTAL_MAX_CEILING) {
        snprintf(why, why_cap,
                 "--backup-max-total=%llu is over the most openipc.org "
                 "takes: 256 MB, and the YAML rides on top; 254 MB or less",
                 (unsigned long long)total_max);
        return -1;
    }
    if (part_max > total_max) {
        snprintf(why, why_cap,
                 "--backup-max-partition=%llu is over the whole backup's "
                 "--backup-max-total=%llu",
                 (unsigned long long)part_max, (unsigned long long)total_max);
        return -1;
    }

    size_t nsel = 0;
    uint64_t total = 0;
    for (size_t i = 0; i < n; i++) {
        const emmc_part *p = &in[i];
        if (!p->name[0])
            continue; /* an unnamed partition cannot be asked about by name */
        if (o->include && *o->include) {
            if (!in_list(o->include, p->name))
                continue;
        } else if (in_list(o->skip, p->name)) {
            continue;
        }
        if (nsel >= cap) {
            snprintf(why, why_cap,
                     "more partitions than one backup carries (%zu); name "
                     "the ones you need with --backup-partitions=name,...",
                     cap);
            return -1;
        }
        uint64_t stored = p->size < part_max ? p->size : part_max;
        if (total + stored > total_max) {
            snprintf(why, why_cap,
                     "the planned backup is over %llu MB and openipc.org "
                     "refuses more than 256 MB; leave a partition out with "
                     "--backup-skip=name,... or lower "
                     "--backup-max-partition (now %llu MB)",
                     (unsigned long long)(total_max >> 20),
                     (unsigned long long)(part_max >> 20));
            return -1;
        }
        out[nsel].part = *p;
        out[nsel].stored = stored;
        out[nsel].truncated = stored < p->size;
        total += stored;
        nsel++;
    }

    /* An include list that names nothing is a typo, not an empty backup. */
    if (!nsel && o->include && *o->include) {
        snprintf(why, why_cap,
                 "no partition named on --backup-partitions=%s is on the "
                 "flash; the names are:",
                 o->include);
        size_t len = strlen(why);
        for (size_t i = 0; i < n && len + 2 < why_cap; i++)
            len +=
                (size_t)snprintf(why + len, why_cap - len, " %s", in[i].name);
        return -1;
    }
    return (int)nsel;
}
