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
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <linux/fs.h>

#include "emmc.h"
#include "nand_layout.h"

/* One line out of a file under /sys, trimmed. The same read src/sdcard.c
 * does for a card's type; a static twin here keeps emmc.c free of
 * sdcard.c's ioctl machinery. */
static bool sysfs_line(const char *path, char *out, size_t cap) {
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
        char path[96];
        char type[16];
        /* An SD card in a slot reports "SD"; the soldered chip, "MMC". The
         * backup is the camera's flash, never the card in the slot. */
        snprintf(path, sizeof(path), "/sys/block/%s/device/type", e->d_name);
        if (!sysfs_line(path, type, sizeof(type)))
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
 * NUL. A code that is not ASCII stops it with nothing kept -- a half-carried
 * name could pass for one of the names the policy asks for by, and no
 * vendor's firmware names a partition that way. */
static void gpt_name(const unsigned char *src, size_t chars, char *out,
                     size_t cap) {
    size_t n = 0;
    bool clean = true;
    for (size_t i = 0; i < chars && n + 1 < cap; i++) {
        unsigned char lo = src[2 * i], hi = src[2 * i + 1];
        if (!lo && !hi)
            break;
        if (hi || lo < 0x20 || lo > 0x7e) {
            clean = false;
            break;
        }
        out[n++] = lo;
    }
    if (!clean)
        n = 0;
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

/* zlib's CRC-32, the one the GPT spec puts in the header and the entry
 * array: reflected 0xEDB88320, inverted in and out. nand_layout.c's
 * nm_crc32() is that same sum -- called as nm_crc32(0, ...), what a fresh
 * sum is -- so it is used here rather than a third table of its own. */

/* The GPT's fields are little-endian on the wire, on every chip; a memcpy
 * reads the host's endianness and only matches by the platform's luck. */
static uint64_t le64(const unsigned char *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* The block size in bytes: what the device's queue says, then what the
 * ioctl says, then 512 -- which is what a plain file (a fixture) is read
 * as, having neither. A size that is not a sane power of two is nobody's
 * block size; 512 is the answer to fall back on. */
static size_t lba_bytes(const char *node, int fd) {
    char path[128], out[16];
    const char *slash = strrchr(node, '/');
    snprintf(path, sizeof(path), "/sys/block/%s/queue/logical_block_size",
             slash ? slash + 1 : node);
    if (sysfs_line(path, out, sizeof(out))) {
        size_t v = (size_t)strtoul(out, NULL, 10);
        if (v >= 512 && v <= EMMC_LBA_MAX && !(v & (v - 1)))
            return v;
    }
    /* BLKSSZGET writes an int: a size_t here would keep its high bytes
     * untouched, harmless only on little-endian where they were zero. */
    int ssz = 0;
    if (!ioctl(fd, BLKSSZGET, &ssz) && ssz >= 512 &&
        (size_t)ssz <= EMMC_LBA_MAX && !(ssz & (ssz - 1)))
        return (size_t)ssz;
    return 512;
}

/* The protective MBR of LBA 0: the 0x55AA signature and one entry of type
 * 0xEE, the mark every partitioning tool leaves so an MBR-only program
 * sees the GPT and keeps off the disk. The kernel's is_pmbr_valid() looks
 * for that entry in all four slots of the MBR and takes more than one --
 * or none -- for a disk that is not protectively partitioned; so does
 * this, while other, non-empty slots make a hybrid it still accepts. */
static bool pmbr_ok(int fd, size_t lba) {
    unsigned char mbr[EMMC_LBA_MAX];
    if (pread(fd, mbr, lba, 0) != (ssize_t)lba)
        return false;
    if (mbr[510] != 0x55 || mbr[511] != 0xAA)
        return false;
    int efi = 0;
    for (int i = 0; i < 4; i++) {
        unsigned char type = mbr[446 + i * 16 + 4];
        if (type == 0xEE)
            efi++;
    }
    /* One 0xEE is a protective MBR, several are an overlay the kernel
     * refuses too; other, non-empty slots make a hybrid, which the
     * kernel still reads the GPT of, and so does this. */
    return efi == 1;
}

/* One GPT, whose header lies at hdr_lba: the header's own checks --
 * signature, size, its CRC, its place -- then the entry array's place and
 * CRC, then the entries themselves. Returns what emmc_read_gpt_lba
 * returns; -1 when this header is not a table to trust. */
static int read_gpt_at(int fd, off_t devsize, size_t lba, uint64_t hdr_lba,
                       emmc_part *out, size_t cap) {
    unsigned char hdr[EMMC_LBA_MAX];
    if (pread(fd, hdr, lba, (off_t)(hdr_lba * lba)) != (ssize_t)lba ||
        memcmp(hdr, "EFI PART", 8))
        return -1;
    uint32_t header_size = le32(hdr + 12);
    if (header_size < 92 || header_size > lba)
        return -1;
    /* The header's CRC covers its first header_size bytes with the CRC
     * field itself zeroed: zero it, check it, and the fields after it are
     * read as the table wrote them. */
    uint32_t header_crc = le32(hdr + 16);
    memset(hdr + 16, 0, 4);
    if (nm_crc32(0, hdr, header_size) != header_crc)
        return -1;
    /* A header that says it lies elsewhere is not this header. */
    if (le64(hdr + 24) != hdr_lba)
        return -1;

    uint64_t entries_lba = le64(hdr + 72);
    /* Both 32-bit fields in the header: a 64-bit variable here would leave
     * its upper half uninitialized, and whether the table passed the sanity
     * check below would depend on what the stack had in it. */
    uint32_t num = le32(hdr + 80), esize = le32(hdr + 84);
    /* 128 entries of 128 bytes is the spec's own default; anything wildly
     * off is not a table to trust. */
    if (!num || num > 128 || esize < 128 || esize > 1024)
        return -1;
    /* The entries must lie on the device they are read from, and not reach
     * past it: an offset out of range is a corrupt table, not one to size
     * a read by. LBAs count from nought, so the last one the device has
     * is one under their count. */
    uint64_t last_lba = (uint64_t)devsize / lba - 1;
    uint64_t ents_bytes = (uint64_t)num * esize;
    if (entries_lba < 2 || entries_lba > last_lba ||
        ents_bytes > (last_lba - entries_lba + 1) * lba)
        return -1;

    unsigned char *ents = malloc(ents_bytes);
    if (!ents)
        return -1;
    if (pread(fd, ents, ents_bytes, (off_t)(entries_lba * lba)) !=
            (ssize_t)ents_bytes ||
        nm_crc32(0, ents, ents_bytes) != le32(hdr + 88)) {
        free(ents);
        return -1;
    }

    size_t n = 0, valid = 0;
    for (size_t i = 0; i < num; i++) {
        unsigned char *e = ents + i * esize;
        static const unsigned char zero_guid[16];
        if (!memcmp(e, zero_guid, 16))
            continue; /* an unused entry */
        uint64_t first = le64(e + 32), last = le64(e + 40);
        /* LBAs 0 and 1 are the protective MBR and the header; a partition
         * claiming either, or reaching past the device, is not a layout
         * the kernel would have nodes for. */
        if (first < 2 || first > last || last > last_lba)
            continue;
        valid++;
        if (n >= cap)
            continue; /* count the rest: a table fuller than the room it
                       * is read into is a refusal, not a partial read */
        gpt_name(e + 56, 36, out[n].name, sizeof(out[n].name));
        out[n].start = first * lba;
        out[n].size = (last - first + 1) * lba;
        /* The kernel numbers the nodes by the entry's own place in the
         * table (block/partitions/efi.c, put_partition(state, i+1, ...)),
         * unused entries and all: an entry's node is its index, whatever
         * the entries around it and wherever they start. */
        out[n].node = (int)i + 1;
        out[n].boot_area = false;
        n++;
    }
    free(ents);

    /* The plan and the rom entry read in start order; the node numbers
     * stay the kernel's. */
    qsort(out, n, sizeof(*out), part_cmp);
    return valid > cap ? -2 : (int)n;
}

int emmc_read_gpt_lba(const char *node, size_t lba, emmc_part *out,
                      size_t cap) {
    int fd = open(node, O_RDONLY);
    if (fd < 0)
        return -1;
    /* Where the device ends: a partition that claims past it is a table
     * this code misread, not a layout to back up. */
    off_t devsize = lseek(fd, 0, SEEK_END);
    if (devsize <= (off_t)(2 * lba)) {
        close(fd);
        return -1;
    }
    /* The protective MBR is the disk's own claim to be GPT-partitioned:
     * one check of it, before either header is tried -- the kernel's
     * is_pmbr_valid() runs on the MBR alone. Without it, neither header
     * is a table to trust, the alternate at the disk's end included. */
    if (!pmbr_ok(fd, lba)) {
        close(fd);
        return -1;
    }
    int n = read_gpt_at(fd, devsize, lba, 1, out, cap);
    close(fd);
    if (n >= 0 || n == -2)
        return n;

    /* The primary does not read: the alternate, whose header the spec
     * keeps at the device's last LBA, is where the same table lives in
     * second copy -- the kernel reads it too when the primary fails, and
     * says so. Said out loud here: a backup read off the alternate header
     * is worth knowing about. */
    fd = open(node, O_RDONLY);
    if (fd < 0)
        return -1;
    devsize = lseek(fd, 0, SEEK_END);
    n = read_gpt_at(fd, devsize, lba, devsize / (off_t)lba - 1, out, cap);
    close(fd);
    if (n > 0 || n == -2)
        fprintf(stderr,
                "  %s: the primary GPT does not read, the alternate does; "
                "read from the alternate\n",
                node);
    return n;
}

int emmc_read_gpt(const char *node, emmc_part *out, size_t cap) {
    int fd = open(node, O_RDONLY);
    if (fd < 0)
        return -1;
    size_t lba = lba_bytes(node, fd);
    close(fd);
    return emmc_read_gpt_lba(node, lba, out, cap);
}

/* Is this partition one the backup leaves out by name? The vendor's update
 * stash and the owner's data: a 1 GB update image and gigabytes of
 * recordings would eat the budget for nothing the catalogue or a maintainer
 * needs, and neither says what the camera runs. */
static bool left_out(const char *name) {
    return !strcmp(name, "userdata") || !strcmp(name, "update");
}

/* The firmware slots, by size and not by name: a partition over
 * EMMC_SLOT_MIN is where the camera lives -- a system_a on an RV, a stock
 * Rockchip rootfs, a plain "system" -- whatever the vendor called it. The
 * name-independent line is what lets a layout this PR never saw still get
 * a backup: nothing on the flash is refused for being called something
 * else. */
static bool slot(const emmc_part *p) {
    return p->name[0] && p->size > EMMC_SLOT_MIN;
}

int emmc_plan_partitions(const emmc_part *in, size_t n, emmc_plan *out,
                         size_t cap, char *why, size_t why_cap) {
    if (why && why_cap)
        why[0] = 0;

    /* What must be stored whole, and how many slots want a share. The sum
     * is taken in a guarded add: sizes come off a read table, and one that
     * made the total wrap would look like it fits. */
    uint64_t whole = 0;
    size_t nslots = 0;
    size_t order[EMMC_PARTS_MAX];
    uint64_t slot_stored[EMMC_PARTS_MAX] = {0};
    for (size_t i = 0; i < n; i++) {
        const emmc_part *p = &in[i];
        if (!p->name[0] || left_out(p->name) || slot(p))
            continue;
        uint64_t next = whole + p->size;
        if (next < whole || next > EMMC_BUDGET)
            whole = EMMC_BUDGET + (1ULL << 20); /* past it, saturated */
        else
            whole = next;
    }
    for (size_t i = 0; i < n; i++) {
        if (!in[i].name[0] || left_out(in[i].name) || !slot(&in[i]))
            continue;
        if (nslots == EMMC_PARTS_MAX) {
            snprintf(why, why_cap, "more partitions than one read carries (%d)",
                     EMMC_PARTS_MAX);
            return -1;
        }
        order[nslots++] = i;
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
    /* What is left of the budget, the slots share: handed out smallest
     * first, each taking what it is or an even cut of what is left,
     * whichever is smaller, the remainder carried to the next. A slot
     * smaller than the even cut leaves the budget to the bigger ones
     * instead of idling it, and equal slots still take an equal cut, as
     * they did. */
    for (size_t a = 1; a < nslots; a++) { /* insertion sort, by size */
        size_t idx = order[a], b = a;
        while (b && in[order[b - 1]].size > in[idx].size) {
            order[b] = order[b - 1];
            b--;
        }
        order[b] = idx;
    }
    uint64_t left = EMMC_BUDGET - whole;
    for (size_t k = 0; k < nslots; k++) {
        size_t i = order[k];
        uint64_t even = left / (nslots - k);
        slot_stored[i] = in[i].size < even ? in[i].size : even;
        left -= slot_stored[i];
    }

    size_t nsel = 0;
    for (size_t i = 0; i < n; i++) {
        const emmc_part *p = &in[i];
        if (!p->name[0] || left_out(p->name))
            continue;
        uint64_t stored;
        bool truncated;
        if (slot(p)) {
            stored = slot_stored[i];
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

/* The run's one read of the flash: probed, read and planned the first time
 * anyone asks, reused after. The rom entry and the backup both come here,
 * so what the catalogue says is stored is what the backup stores. */
static emmc_flash flash_cache;
static bool flash_tried;

/* The size of a block device, in bytes, off its sysfs: 512-byte sectors
 * as the block layer reports them. */
static bool sysfs_size(const char *sysdev, uint64_t *out) {
    char path[128];
    unsigned long long sectors = 0;
    snprintf(path, sizeof(path), "/sys/block/%s/size", sysdev);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    bool ok = fscanf(f, "%llu", &sectors) == 1 && sectors;
    fclose(f);
    if (ok)
        *out = sectors * 512;
    return ok;
}

const emmc_flash *emmc_flash_once(void) {
    if (flash_tried)
        return &flash_cache;
    flash_tried = true;
    memset(&flash_cache, 0, sizeof(flash_cache));

    if (!emmc_find_dev(flash_cache.dev, sizeof(flash_cache.dev))) {
        flash_cache.dev[0] = 0;
        return &flash_cache;
    }
    char node[40];
    snprintf(node, sizeof(node), "/dev/%s", flash_cache.dev);
    flash_cache.nparts = emmc_read_gpt(node, flash_cache.parts, EMMC_PARTS_MAX);
    if (flash_cache.nparts == -2)
        snprintf(flash_cache.why, sizeof(flash_cache.why),
                 "the GPT declares more partitions than ipctool carries "
                 "(%d), not backed up",
                 EMMC_PARTS_MAX);
    else if (flash_cache.nparts <= 0)
        flash_cache.why[0] = 0;
    if (flash_cache.nparts <= 0) {
        flash_cache.nparts = 0;
        return &flash_cache;
    }

    /* The hardware boot areas, when the chip has them: two small block
     * devices beside the GPT that no table entry names, and where several
     * vendors keep the bootloader. They ride in the plan like the other
     * settings -- stored whole -- and in the rom entry by name and size.
     * One is planned only when its own node is there and opens: a sysfs
     * entry without a /dev node, or one whose size does not read, is left
     * out and said so at backup time -- never a plan entry promising
     * bytes nothing can then read, which would refuse the whole upload
     * this path exists to produce. */
    for (int b = 0; b < 2; b++) {
        char bname[16], bpath[96];
        struct stat st;
        snprintf(bname, sizeof(bname), "%sboot%d", flash_cache.dev, b);
        snprintf(bpath, sizeof(bpath), "/sys/block/%s", bname);
        if (stat(bpath, &st))
            continue; /* the chip, or the kernel, has no such area */
        flash_cache.boot_found[b] = true;
        uint64_t bytes = 0;
        if (!sysfs_size(bname, &bytes))
            continue; /* there, unreadable: a skip with its reason */
        char bnode[48];
        snprintf(bnode, sizeof(bnode), "/dev/%s", bname);
        int bfd = open(bnode, O_RDONLY);
        if (bfd < 0)
            continue; /* sysfs knows it, /dev does not: left out */
        close(bfd);
        if (flash_cache.nparts >= EMMC_PARTS_MAX)
            break; /* no room beside the table's own partitions */
        emmc_part *p = &flash_cache.parts[flash_cache.nparts++];
        memset(p, 0, sizeof(*p));
        snprintf(p->name, sizeof(p->name), "boot%d", b);
        p->size = bytes;
        p->boot_area = true; /* node 0: it has no place in the table */
    }

    flash_cache.nplan = emmc_plan_partitions(
        flash_cache.parts, flash_cache.nparts, flash_cache.plan, EMMC_PARTS_MAX,
        flash_cache.why, sizeof(flash_cache.why));
    if (flash_cache.nplan < 0) {
        flash_cache.nplan = 0;
        return &flash_cache;
    }
    flash_cache.ready = true;
    return &flash_cache;
}
