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
    uint64_t entries_lba;
    /* Both 32-bit fields in the header: a 64-bit variable here would leave
     * its upper half uninitialized, and whether the table passed the sanity
     * check below would depend on what the stack had in it. */
    uint32_t num, esize;
    memcpy(&entries_lba, hdr + 72, 8);
    memcpy(&num, hdr + 80, 4);
    memcpy(&esize, hdr + 84, 4);
    /* 128 entries of 128 bytes is the spec's own default; anything wildly
     * off is not a table to trust. */
    if (!num || num > 128 || esize < 128 || esize > 1024) {
        close(fd);
        return -1;
    }

    unsigned char *ents = malloc((size_t)num * esize);
    if (!ents) {
        close(fd);
        return -1;
    }
    ssize_t got = pread(fd, ents, (size_t)num * esize, entries_lba * EMMC_LBA);
    if (got != (ssize_t)((size_t)num * esize)) {
        free(ents);
        close(fd);
        return -1;
    }

    size_t n = 0, valid = 0;
    for (size_t i = 0; i < num; i++) {
        unsigned char *e = ents + i * esize;
        static const unsigned char zero_guid[16];
        if (!memcmp(e, zero_guid, 16))
            continue; /* an unused entry */
        uint64_t first, last;
        memcpy(&first, e + 32, 8);
        memcpy(&last, e + 40, 8);
        if (first > last || last * EMMC_LBA >= (uint64_t)devsize)
            continue; /* not a layout the kernel would have nodes for */
        valid++;
        if (n >= cap)
            continue; /* count the rest: a table fuller than the room it
                       * is read into is a refusal, not a partial read */
        gpt_name(e + 56, 36, out[n].name, sizeof(out[n].name));
        out[n].start = first * EMMC_LBA;
        out[n].size = (last - first + 1) * EMMC_LBA;
        /* The kernel numbers the nodes by the entry's own place in the
         * table (block/partitions/efi.c, put_partition(state, i+1, ...)),
         * unused entries and all: an entry's node is its index, whatever
         * the entries around it and wherever they start. */
        out[n].node = (int)i + 1;
        n++;
    }
    free(ents);
    close(fd);

    /* The plan and the rom entry read in start order; the node numbers
     * stay the kernel's. */
    qsort(out, n, sizeof(*out), part_cmp);
    return valid > cap ? -2 : (int)n;
}

/* Is this partition one the backup leaves out by name? The vendor's update
 * stash and the owner's data: a 1 GB update image and gigabytes of
 * recordings would eat the budget for nothing the catalogue or a maintainer
 * needs, and neither says what the camera runs. */
static bool left_out(const char *name) {
    return !strcmp(name, "userdata") || !strcmp(name, "update");
}

/* The firmware slots: system_a and system_b, or a vendor's plain "system".
 * They are where the camera's lives are, and they are the only partitions
 * too big to store whole -- they share what the budget has left. Exact
 * names: a vendor's system_config or system_ext is one of the partitions
 * stored whole, not a slot to divide the budget by. */
static bool system_slot(const char *name) {
    return !strcmp(name, "system") || !strcmp(name, "system_a") ||
           !strcmp(name, "system_b");
}

int emmc_plan_partitions(const emmc_part *in, size_t n, emmc_plan *out,
                         size_t cap, char *why, size_t why_cap) {
    if (why && why_cap)
        why[0] = 0;

    /* What must be stored whole, and how many slots want a share. */
    uint64_t whole = 0;
    size_t nslots = 0;
    for (size_t i = 0; i < n; i++) {
        const emmc_part *p = &in[i];
        if (!p->name[0] || left_out(p->name) || system_slot(p->name))
            continue;
        whole += p->size;
    }
    for (size_t i = 0; i < n; i++) {
        if (in[i].name[0] && system_slot(in[i].name))
            nslots++;
    }
    if (whole > EMMC_BUDGET) {
        snprintf(why, why_cap,
                 "the camera's own partitions -- the bootloaders, kernels "
                 "and settings, stored whole -- come to %llu MB, over the "
                 "%llu MB one backup carries (openipc.org refuses more than "
                 "256 MB); there is nothing left to leave out by name",
                 (unsigned long long)(whole >> 20),
                 (unsigned long long)(EMMC_BUDGET >> 20));
        return -1;
    }
    /* What is left of the budget, split evenly: both slots are where the
     * camera lives, neither worth more than the other. */
    uint64_t share = nslots ? (EMMC_BUDGET - whole) / nslots : 0;

    size_t nsel = 0;
    for (size_t i = 0; i < n; i++) {
        const emmc_part *p = &in[i];
        if (!p->name[0] || left_out(p->name))
            continue;
        uint64_t stored;
        bool truncated;
        if (system_slot(p->name)) {
            stored = p->size < share ? p->size : share;
            if (!stored)
                continue; /* nothing left of the budget for this slot */
            truncated = stored < p->size;
        } else {
            stored = p->size;
            truncated = false;
        }
        if (nsel >= cap) {
            snprintf(why, why_cap,
                     "more partitions than one backup carries (%zu)", cap);
            return -1;
        }
        out[nsel].part = *p;
        out[nsel].stored = stored;
        out[nsel].truncated = truncated;
        nsel++;
    }
    return (int)nsel;
}
