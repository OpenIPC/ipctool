/*
 * emmc_test: what the eMMC backup path decides off a camera. The GPT is
 * read from a fixture file that stands in for /dev/mmcblk0, the plan is the
 * automatic one -- what the policy leaves out, what is stored whole, how
 * the system slots share the budget -- and every plan is checked against
 * the one contract, the 256 MB openipc.org takes. The probe of /sys/block
 * cannot run on a host and is not tested here; the reads it feeds are.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "emmc.h"
#include "http.h" // MAX_MTDBLOCKS, the cap one backup carries
#include "nand_layout.h"

static int failed;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fprintf(stderr, "\n");                                             \
            failed = 1;                                                        \
        }                                                                      \
    } while (0)

/* The fixtures, wherever the runner lets a test write: mkstemp fills the
 * XXXXXX in, so no path is assumed to exist. */
static char fixture[64] = "/tmp/ipctool-emmc-test-XXXXXX";
static char empty_fixture[64] = "/tmp/ipctool-emmc-test-XXXXXX";

#define MIB (1024ULL * 1024)
static void put32(unsigned char *p, uint32_t v) {
    p[0] = v;
    p[1] = v >> 8;
    p[2] = v >> 16;
    p[3] = v >> 24;
}

static void put64(unsigned char *p, uint64_t v) {
    for (int i = 0; i < 8; i++)
        p[i] = v >> (8 * i);
}

/* zlib's CRC-32, the one the GPT carries: the same sum src/emmc.c checks
 * the header and the entries by, and nand_layout.c's nm_crc32(0, ...) is,
 * so no table of its own here. */
static uint32_t tcrc(const void *data, size_t len) {
    return nm_crc32(0, data, len);
}

/* The GPT entry's name is UTF-16LE, padded out to 72 bytes. */
static void put_name(unsigned char *e, const char *s) {
    memset(e + 56, 0, 72);
    size_t n = strlen(s);
    for (size_t i = 0; i < n; i++) {
        e[56 + 2 * i] = s[i];
        e[57 + 2 * i] = 0;
    }
}

typedef struct {
    const char *name;
    uint64_t first; /* LBA */
    uint64_t nsec;  /* sectors */
    bool named_bad; /* a name no ASCII decoder should carry through */
    bool hole;      /* an unused entry: the table keeps the place, the
                     * kernel numbers the nodes past it by entry index */
} tent;

/* A device with a GPT: a protective MBR at LBA 0, a header at LBA 1, the
 * entries at LBA 2, out of order, holes kept as places -- header and entry
 * CRCs and all, what a real table carries. The file is sparse to one LBA
 * past the last partition's end, which is where the alternate header would
 * live. */
static void write_gpt_lba(const char *path, const tent *ts, size_t n,
                          size_t lba) {
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0, "fixture: %s", path);

    unsigned char mbr[EMMC_LBA_MAX];
    memset(mbr, 0, sizeof(mbr));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    mbr[446 + 4] = 0xEE;
    CHECK(pwrite(fd, mbr, lba, 0) == (ssize_t)lba, "pmbr written");

    uint64_t end = 0;
    static unsigned char ents[66 * 128];
    memset(ents, 0, sizeof(ents));
    for (size_t i = 0; i <= n; i++) {
        unsigned char *ent = ents + i * 128;
        if (i < n && !ts[i].hole) {
            for (int g = 0; g < 16; g++)
                ent[g] = 0xA0 + g; /* a type GUID: the entry is in use */
            put64(ent + 32, ts[i].first);
            put64(ent + 40, ts[i].first + ts[i].nsec - 1);
            if (ts[i].named_bad) {
                /* "sy" then a code with the high byte set: not ASCII, and
                 * not a name to half-match "system_a" by. */
                ent[56] = 's';
                ent[57] = 0;
                ent[58] = 'y';
                ent[59] = 0;
                ent[60] = 0x00;
                ent[61] = 0x04; /* U+0400: no ASCII decoder passes it */
            } else {
                put_name(ent, ts[i].name);
            }
            uint64_t e = ts[i].first + ts[i].nsec;
            if (e > end)
                end = e;
        }
    }
    CHECK(pwrite(fd, ents, (n + 1) * 128, lba * 2) == (ssize_t)((n + 1) * 128),
          "entries written");

    unsigned char hdr[EMMC_LBA_MAX];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "EFI PART", 8);
    put32(hdr + 8, 0x10000);  /* revision */
    put32(hdr + 12, 92);      /* header size */
    put64(hdr + 24, 1);       /* this header's LBA */
    put64(hdr + 32, end + 1); /* the alternate's LBA, past the partitions */
    put64(hdr + 72, 2);       /* entries' LBA */
    put32(hdr + 80, n + 1);   /* one more than used: the unused entry */
    put32(hdr + 84, 128);     /* entry size */
    put32(hdr + 88, tcrc(ents, (n + 1) * 128));
    put32(hdr + 16, tcrc(hdr, 92)); /* CRC field zeroed when summed */
    CHECK(pwrite(fd, hdr, lba, lba) == (ssize_t)lba, "header written");

    CHECK(!ftruncate(fd, (off_t)((end + 1) * lba)), "device sized");
    close(fd);
}

static void write_gpt(const char *path, const tent *ts, size_t n) {
    write_gpt_lba(path, ts, n, 512);
}

/* One flipped byte inside a header's CRC-covered 92: the table stops
 * reading, whether by accident of the flash or a hand on it. */
static void flip_header_byte(const char *path, size_t lba, uint64_t at) {
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char b;
    CHECK(pread(fd, &b, 1, (off_t)(at * lba) + 40) == 1, "header byte read");
    b ^= 0xFF;
    CHECK(pwrite(fd, &b, 1, (off_t)(at * lba) + 40) == 1, "header byte flip");
    close(fd);
}

/* The alternate header, valid and written to the device's last LBA: the
 * same entries, its own place and CRC. */
static void write_alternate(const char *path, const tent *ts, size_t n,
                            size_t lba) {
    static unsigned char ents[66 * 128];
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    CHECK(pread(fd, ents, (n + 1) * 128, lba * 2) == (ssize_t)((n + 1) * 128),
          "entries read back");
    off_t devsize = lseek(fd, 0, SEEK_END);
    uint64_t alt = (uint64_t)devsize / lba - 1;

    unsigned char hdr[EMMC_LBA_MAX];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "EFI PART", 8);
    put32(hdr + 8, 0x10000);
    put32(hdr + 12, 92);
    put64(hdr + 24, alt); /* this header's own place */
    put64(hdr + 32, 1);   /* the primary's */
    put64(hdr + 72, 2);
    put32(hdr + 80, n + 1);
    put32(hdr + 84, 128);
    put32(hdr + 88, tcrc(ents, (n + 1) * 128));
    put32(hdr + 16, tcrc(hdr, 92));
    CHECK(pwrite(fd, hdr, lba, (off_t)(alt * lba)) == (ssize_t)lba,
          "alternate written");
    close(fd);
}

/* entries_lba pointed off the device, with the header CRC fixed up to
 * match: the bounds check is what must refuse it, not the CRC. */
static void point_entries_off_device(const char *path, size_t lba) {
    int fd = open(path, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char hdr[EMMC_LBA_MAX];
    CHECK(pread(fd, hdr, lba, lba) == (ssize_t)lba, "header read");
    put64(hdr + 72, 1ULL << 30);
    memset(hdr + 16, 0, 4);
    put32(hdr + 16, tcrc(hdr, 92));
    CHECK(pwrite(fd, hdr, lba, lba) == (ssize_t)lba, "header patched");
    close(fd);
}

static void reads_gpt(void) {
    /* Out of order on purpose, with a hole in the middle: userdata starts
     * before uboot_a, system_a after boot_a, and the table's second place
     * is an unused entry. The kernel numbers the nodes by the entry's own
     * place in the table -- userdata is p2, boot_a skips to p4 -- and the
     * reader has to match that, not renumber by where entries start. */
    const tent ts[] = {
        {"system_a", 65536, 73728, false, false}, /* 36 MB, entry 0: p1 */
        {"userdata", 2048, 512, false, false},    /* 256 KB, entry 1: p2 */
        {"", 0, 0, false, true},                  /* entry 2: unused */
        {"boot_a", 16384, 32768, false, false},   /* 16 MB, entry 3: p4 */
        {"uboot_a", 4096, 8192, false, false},    /* 4 MB, entry 4: p5 */
        {"", 81920, 64, true, false},             /* not ASCII, entry 5: p6 */
    };
    const char *path = fixture;
    write_gpt(path, ts, sizeof(ts) / sizeof(ts[0]));

    emmc_part parts[EMMC_PARTS_MAX];
    int n = emmc_read_gpt(path, parts, EMMC_PARTS_MAX);
    CHECK(n == 5, "5 partitions read, got %d", n);
    if (n == 5) {
        CHECK(!strcmp(parts[0].name, "userdata"), "first is %s", parts[0].name);
        CHECK(!strcmp(parts[1].name, "uboot_a"), "second is %s", parts[1].name);
        CHECK(!strcmp(parts[2].name, "boot_a"), "third is %s", parts[2].name);
        CHECK(!strcmp(parts[3].name, "system_a"), "fourth is %s",
              parts[3].name);
        CHECK(parts[4].name[0] == 0,
              "the non-ASCII name is not carried at all: '%s'", parts[4].name);
        CHECK(parts[1].start == 2 * MIB, "uboot_a starts at %llu",
              (unsigned long long)parts[1].start);
        CHECK(parts[1].size == 4 * MIB, "uboot_a is %llu bytes",
              (unsigned long long)parts[1].size);
        /* The kernel's numbering, hole and all: no compacting. */
        CHECK(parts[0].node == 2, "userdata is p%d, not p1", parts[0].node);
        CHECK(parts[1].node == 5, "uboot_a is p%d, not p2", parts[1].node);
        CHECK(parts[2].node == 4, "boot_a is p%d, not p3", parts[2].node);
        CHECK(parts[3].node == 1, "system_a is p%d", parts[3].node);
        CHECK(parts[4].node == 6, "the unnamed one is p%d, not p5",
              parts[4].node);
        CHECK(parts[3].size == 36 * MIB, "system_a is %llu bytes",
              (unsigned long long)parts[3].size);
    }

    /* Not a GPT: an empty file, and one whose node is not there. */
    int fd = open(empty_fixture, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0, "empty fixture");
    close(fd);
    CHECK(emmc_read_gpt(empty_fixture, parts, EMMC_PARTS_MAX) == -1,
          "an empty device is not a GPT");
    CHECK(emmc_read_gpt("ipctool-emmc-no-such-node", parts, EMMC_PARTS_MAX) ==
              -1,
          "a node that is not there is not a GPT");

    unlink(path);
    unlink(empty_fixture);
}

static void corrupt_tables_are_refused(void) {
    /* A byte flipped inside a header's CRC-covered 92, and the table is
     * not a GPT to back up from; the same for a byte inside the entries,
     * whose CRC the header carries. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    emmc_part parts[EMMC_PARTS_MAX];

    write_gpt(fixture, ts, 1);
    flip_header_byte(fixture, 512, 1);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "a corrupt header is not a GPT");
    unlink(fixture);

    write_gpt(fixture, ts, 1);
    int fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char b;
    CHECK(pread(fd, &b, 1, 512 * 2 + 60) == 1, "entry byte read");
    b ^= 0xFF;
    CHECK(pwrite(fd, &b, 1, 512 * 2 + 60) == 1, "entry byte flip");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "corrupt entries are not a GPT");
    unlink(fixture);

    /* The entries pointed off the device, with the header CRC fixed up to
     * match: the bounds check is what refuses this, not the CRC. */
    write_gpt(fixture, ts, 1);
    point_entries_off_device(fixture, 512);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "entries past the device's end are refused");
    unlink(fixture);

    /* No protective MBR: not a GPT disk, whatever LBA 1 says. */
    write_gpt(fixture, ts, 1);
    fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    b = 0x00; /* the 0xEE protective entry, cleared */
    CHECK(pwrite(fd, &b, 1, 446 + 4) == 1, "pmbr type cleared");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "a disk without the protective MBR is not a GPT");
    unlink(fixture);
}

static void the_alternate_is_read(void) {
    /* The primary corrupted, the alternate at the device's end valid: the
     * same table comes off the alternate, and says so on stderr. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    write_gpt(fixture, ts, 1);
    flip_header_byte(fixture, 512, 1);
    write_alternate(fixture, ts, 1, 512);

    emmc_part parts[EMMC_PARTS_MAX];
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == 1,
          "the alternate reads when the primary does not");
    if (parts[0].name[0]) {
        CHECK(!strcmp(parts[0].name, "system_a"), "the same table: %s",
              parts[0].name);
        CHECK(parts[0].node == 1, "the same numbering: p%d", parts[0].node);
    }
    unlink(fixture);
}

static void pmbr_checks_all_four_slots(void) {
    /* The protective entry may sit in any of the MBR's four slots -- the
     * kernel's is_pmbr_valid() looks in all of them -- and more than one
     * of them is an overlay, which is no protective MBR at all. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    emmc_part parts[EMMC_PARTS_MAX];

    write_gpt(fixture, ts, 1);
    int fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char b = 0x00;
    CHECK(pwrite(fd, &b, 1, 446 + 4) == 1, "slot 0 cleared");
    b = 0xEE;
    CHECK(pwrite(fd, &b, 1, 446 + 16 + 4) == 1, "slot 1 set");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == 1,
          "the protective entry in slot 1 is a GPT disk all the same");
    unlink(fixture);

    write_gpt(fixture, ts, 1);
    fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    b = 0xEE;
    CHECK(pwrite(fd, &b, 1, 446 + 16 + 4) == 1, "slot 1 also set");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "two protective entries are an overlay, not a GPT disk");
    unlink(fixture);
}

static void no_pmbr_refuses_even_with_an_alternate(void) {
    /* The protective MBR is the disk's own claim to be GPT-partitioned,
     * checked once, before either header is tried. Without it the
     * alternate -- valid though this one is -- reads nothing: the disk
     * never said it was a GPT disk. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    write_gpt(fixture, ts, 1);
    flip_header_byte(fixture, 512, 1);
    write_alternate(fixture, ts, 1, 512);
    int fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char b = 0x00;
    CHECK(pwrite(fd, &b, 1, 446 + 4) == 1, "pmbr type cleared");
    close(fd);
    emmc_part parts[EMMC_PARTS_MAX];
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == -1,
          "without the protective MBR the alternate is not read either");
    unlink(fixture);
}

static void entries_at_the_last_lba_are_read(void) {
    /* The entry array sitting on the device's very last LBA: on the
     * device still, and so readable -- the bounds check's own edge, the
     * one an off-by-one gets wrong in either direction. */
    const size_t lba = 512;
    int fd = open(fixture, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0, "fixture");
    CHECK(!ftruncate(fd, 6 * (off_t)lba), "sized"); /* LBAs 0..5 */

    unsigned char mbr[EMMC_LBA_MAX];
    memset(mbr, 0, sizeof(mbr));
    mbr[510] = 0x55;
    mbr[511] = 0xAA;
    mbr[446 + 4] = 0xEE;
    CHECK(pwrite(fd, mbr, lba, 0) == (ssize_t)lba, "pmbr");

    unsigned char ents[128];
    memset(ents, 0, sizeof(ents));
    for (int g = 0; g < 16; g++)
        ents[g] = 0xA0 + g;
    put64(ents + 32, 2); /* first LBA of the one partition */
    put64(ents + 40, 4); /* its last: on the device */
    put_name(ents, "onesys");
    CHECK(pwrite(fd, ents, sizeof ents, 5 * (off_t)lba) == (ssize_t)sizeof ents,
          "entries on the last LBA");

    unsigned char hdr[EMMC_LBA_MAX];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "EFI PART", 8);
    put32(hdr + 8, 0x10000);
    put32(hdr + 12, 92);
    put64(hdr + 24, 1); /* this header's own place */
    put64(hdr + 32, 5); /* the alternate's, wherever: the primary reads */
    put64(hdr + 72, 5); /* the entries, on the device's last LBA */
    put32(hdr + 80, 1);
    put32(hdr + 84, 128);
    put32(hdr + 88, tcrc(ents, sizeof ents));
    put32(hdr + 16, tcrc(hdr, 92));
    CHECK(pwrite(fd, hdr, lba, lba) == (ssize_t)lba, "header written");
    close(fd);

    emmc_part parts[EMMC_PARTS_MAX];
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == 1,
          "entries on the last LBA are on the device");
    CHECK(parts[0].node == 1, "numbered as ever: p%d", parts[0].node);
    unlink(fixture);
}

static void a_partition_past_the_lbas_is_refused(void) {
    /* A partition whose last LBA is one past the device's own: the bounds
     * check once carried an off-by-one that let such a partition through.
     * One LBA over the end is refused; ending exactly at the device's
     * last LBA is the boundary, and reads. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    emmc_part parts[EMMC_PARTS_MAX];

    write_gpt(fixture, ts, 1);
    int fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    unsigned char ents[256]; /* (1+1) entries of 128 */
    CHECK(pread(fd, ents, sizeof ents, 1024) == (ssize_t)sizeof ents,
          "entries read");
    uint64_t last = 0;
    for (int i = 7; i >= 0; i--)
        last = (last << 8) | ents[40 + i];
    put64(ents + 40, last + 1); /* the boundary: the device's last LBA */
    unsigned char hdr[EMMC_LBA_MAX];
    CHECK(pread(fd, hdr, 512, 512) == 512, "header read");
    put32(hdr + 88, tcrc(ents, sizeof ents));
    memset(hdr + 16, 0, 4);
    put32(hdr + 16, tcrc(hdr, 92));
    CHECK(pwrite(fd, ents, sizeof ents, 1024) == (ssize_t)sizeof ents,
          "entries patched");
    CHECK(pwrite(fd, hdr, 512, 512) == 512, "header patched");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == 1,
          "a partition ending at the device's last LBA reads");
    unlink(fixture);

    write_gpt(fixture, ts, 1);
    fd = open(fixture, O_RDWR);
    CHECK(fd >= 0, "fixture open");
    CHECK(pread(fd, ents, sizeof ents, 1024) == (ssize_t)sizeof ents,
          "entries read");
    last = 0;
    for (int i = 7; i >= 0; i--)
        last = (last << 8) | ents[40 + i];
    put64(ents + 40, last + 2); /* one LBA past the device's own end */
    CHECK(pread(fd, hdr, 512, 512) == 512, "header read");
    put32(hdr + 88, tcrc(ents, sizeof ents));
    memset(hdr + 16, 0, 4);
    put32(hdr + 16, tcrc(hdr, 92));
    CHECK(pwrite(fd, ents, sizeof ents, 1024) == (ssize_t)sizeof ents,
          "entries patched");
    CHECK(pwrite(fd, hdr, 512, 512) == 512, "header patched");
    close(fd);
    CHECK(emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX) == 0,
          "an entry past the device's end is no partition of the kernel's");
    unlink(fixture);
}

static void a_partition_off_the_lbas_is_skipped(void) {
    /* LBAs 0 and 1 belong to the protective MBR and the header: an entry
     * claiming them is not a partition the kernel would name. */
    const tent ts[] = {
        {"p0", 0, 64, false, false},
        {"p2", 2048, 64, false, false},
    };
    write_gpt(fixture, ts, 2);
    emmc_part parts[EMMC_PARTS_MAX];
    int n = emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX);
    CHECK(n == 1, "the LBA-0 entry is skipped, got %d", n);
    if (n == 1)
        CHECK(!strcmp(parts[0].name, "p2"), "the other one is %s",
              parts[0].name);
    unlink(fixture);
}

static void reads_a_four_k_block(void) {
    /* A chip whose logical block is 4096: the same table, every byte
     * offset four times what a 512-byte chip would name. */
    const tent ts[] = {{"system_a", 65536, 73728, false, false}};
    write_gpt_lba(fixture, ts, 1, 4096);
    emmc_part parts[EMMC_PARTS_MAX];
    int n = emmc_read_gpt_lba(fixture, 4096, parts, EMMC_PARTS_MAX);
    CHECK(n == 1, "the 4K table reads, got %d", n);
    if (n == 1) {
        CHECK(parts[0].start == 65536ULL * 4096, "starts at %llu",
              (unsigned long long)parts[0].start);
        CHECK(parts[0].size == 73728ULL * 4096, "is %llu bytes",
              (unsigned long long)parts[0].size);
        CHECK(parts[0].node == 1, "numbered as ever: p%d", parts[0].node);
    }
    /* A 4K table read on the 512 it was not written for is not a GPT. */
    CHECK(emmc_read_gpt_lba(fixture, 512, parts, EMMC_PARTS_MAX) == -1,
          "the wrong block size does not read");
    unlink(fixture);
}

/* The plan is these, in the flash's order, and it never goes over the
 * budget: that is the whole contract. */
static void planned(const emmc_plan *plan, int n, const char *const *names,
                    size_t m, const char *what) {
    CHECK((size_t)n == m, "%s: %d planned, wanted %zu", what, n, m);
    uint64_t sum = 0;
    for (int i = 0; i < n; i++) {
        sum += plan[i].stored;
        CHECK(plan[i].stored > 0, "%s: %s stores nothing", what,
              plan[i].part.name);
        if ((size_t)i < m)
            CHECK(!strcmp(plan[i].part.name, names[i]),
                  "%s: plan[%d] is %s, wanted %s", what, i, plan[i].part.name,
                  names[i]);
    }
    CHECK(sum <= EMMC_BUDGET, "%s: %llu MB stored, over the %llu MB budget",
          what, (unsigned long long)(sum >> 20),
          (unsigned long long)(EMMC_BUDGET >> 20));
}

/* An RV1109's vendor layout, the one behind report r-zjj9rear: two 736 MB
 * firmware slots nothing else on the flash comes near. */
static void lays_out(const tent *ts, size_t n, emmc_part *parts, int *np) {
    write_gpt(fixture, ts, n);
    *np = emmc_read_gpt(fixture, parts, EMMC_PARTS_MAX);
    CHECK(*np > 0, "layout read, got %d", *np);
    unlink(fixture);
}

static void plans_mbk(void) {
    const tent ts[] = {
        {"update", 571392, 2048, false, false},     /* 1 MB, the stash */
        {"var", 546816, 24576, false, false},       /* 12 MB */
        {"userdata", 2048, 512, false, false},      /* 256 KB, the owner's */
        {"system_b", 251904, 163840, false, false}, /* 80 MB */
        {"boot_a", 22528, 32768, false, false},     /* 16 MB */
        {"uboot_a", 4096, 8192, false, false},      /* 4 MB */
        {"param", 415744, 131072, false, false},    /* 64 MB */
        {"system_a", 88064, 163840, false, false},  /* 80 MB */
        {"misc", 20480, 2048, false, false},        /* 1 MB */
        {"boot_b", 55296, 32768, false, false},     /* 16 MB */
        {"uboot_b", 12288, 8192, false, false},     /* 4 MB */
    };
    emmc_part parts[EMMC_PARTS_MAX];
    int np;
    lays_out(ts, sizeof(ts) / sizeof(ts[0]), parts, &np);
    if (np != 11)
        return;

    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, np, plan, MAX_MTDBLOCKS, why, sizeof why);
    /* userdata and update out; uboot_a/b, misc, boot_a/b, param, var whole
     * (117 MB); the two slots share the 133 MB that is left, evenly. */
    const char *const names[] = {"uboot_a",  "uboot_b", "misc",
                                 "boot_a",   "boot_b",  "system_a",
                                 "system_b", "param",   "var"};
    planned(plan, n, names, sizeof(names) / sizeof(names[0]), "MBK");
    if (n == 9) {
        CHECK(plan[0].stored == 4 * MIB && !plan[0].truncated, "uboot_a whole");
        CHECK(plan[2].stored == MIB && !plan[2].truncated, "misc whole");
        CHECK(plan[5].stored == (EMMC_BUDGET - 117 * MIB) / 2 &&
                  plan[5].truncated,
              "system_a truncated to its share, %llu",
              (unsigned long long)plan[5].stored);
        CHECK(plan[6].stored == plan[5].stored && plan[6].truncated,
              "both slots take the same share");
        uint64_t sum = 0;
        for (int i = 0; i < n; i++)
            sum += plan[i].stored;
        CHECK(sum == EMMC_BUDGET, "%llu MB stored, wanted the full budget",
              (unsigned long long)(sum >> 20));
    }
}

static void plans_one_slot(void) {
    /* A camera with one firmware slot: it takes the whole of what is left,
     * not a half of it. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"system_a", 8 * MIB, 736 * MIB, 2, false},
        {"param", 744 * MIB, 64 * MIB, 3, false},
        {"var", 808 * MIB, 12 * MIB, 4, false},
        {"update", 820 * MIB, MIB, 5, false},
        {"userdata", 821 * MIB, 512 * MIB, 6, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 6, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "system_a", "param", "var"};
    planned(plan, n, names, 4, "one slot");
    if (n == 4) {
        CHECK(plan[1].stored == EMMC_BUDGET - 80 * MIB && plan[1].truncated,
              "the slot takes all that is left: %llu",
              (unsigned long long)plan[1].stored);
    }
}

static void a_giant_shares_the_budget(void) {
    /* A partition too big to store whole and no name to leave it out by:
     * a slot by size, sharing what the budget has left -- the policy is
     * sizes, so a vendor's own name for its firmware slot needs no
     * guessing. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"kernel", 8 * MIB, 300 * MIB, 2, false},
        {"system_a", 400 * MIB, 64 * MIB, 3, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "kernel", "system_a"};
    planned(plan, n, names, 3, "giant slot");
    if (n == 3) {
        CHECK(plan[1].stored == EMMC_BUDGET - 68 * MIB && plan[1].truncated,
              "the 300 MB kernel shares: %llu",
              (unsigned long long)plan[1].stored);
        CHECK(plan[2].stored == 64 * MIB && !plan[2].truncated,
              "a 64 MB partition is stored whole, on the line's under side");
    }
}

static void refuses_when_the_whole_sum_overflows(void) {
    /* The partitions stored whole coming to more than the budget, with no
     * slot to drop: refused, with the site's own limit named, not cut into
     * a file the site would refuse. */
    emmc_part parts[MAX_MTDBLOCKS];
    char names[MAX_MTDBLOCKS][8];
    for (int i = 0; i < 5; i++) {
        snprintf(names[i], sizeof(names[i]), "set%d", i);
        parts[i] = (emmc_part){.start = (uint64_t)(i + 1) * MIB,
                               .size = 60 * MIB,
                               .node = i + 1,
                               .boot_area = false};
        memcpy(parts[i].name, names[i], sizeof(names[i]));
    }
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 5, plan, MAX_MTDBLOCKS, why, sizeof why);
    CHECK(n == -1, "5 x 60 MB stored whole is refused, got %d", n);
    CHECK(strstr(why, "256 MB") && strstr(why, "nothing left"),
          "refusal says why: %s", why);
}

static void the_giant_shares_and_the_settings_go_whole(void) {
    /* The whole-stored set filling what it may, the giant partition is a
     * slot and takes what is left, and no block of nothing is written. */
    emmc_part parts[] = {
        {"param", MIB, 250 * MIB, 1, false},
        {"system_a", 300 * MIB, 64 * MIB, 2, false},
        {"system_b", 400 * MIB, 64 * MIB, 3, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"param", "system_a", "system_b"};
    planned(plan, n, names, 3, "giant param");
    if (n == 3) {
        CHECK(plan[0].stored == EMMC_BUDGET - 128 * MIB && plan[0].truncated,
              "the 250 MB param shares what is left: %llu",
              (unsigned long long)plan[0].stored);
        CHECK(plan[1].stored == 64 * MIB && plan[2].stored == 64 * MIB,
              "both 64 MB settings go whole");
    }
}

static void refuses_past_the_span_cap(void) {
    /* More partitions than one backup carries: a refusal, not a cut. */
    emmc_part parts[MAX_MTDBLOCKS + 5];
    char names[MAX_MTDBLOCKS + 5][8];
    for (int i = 0; i < MAX_MTDBLOCKS + 5; i++) {
        snprintf(names[i], sizeof(names[i]), "p%02d", i);
        parts[i] = (emmc_part){.name = {0},
                               .start = (uint64_t)(i + 1) * MIB,
                               .size = MIB,
                               .node = i + 1,
                               .boot_area = false};
        memcpy(parts[i].name, names[i], sizeof(names[i]));
    }
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n = emmc_plan_partitions(parts, MAX_MTDBLOCKS + 5, plan, MAX_MTDBLOCKS,
                                 why, sizeof why);
    CHECK(n == -1, "%d partitions on the flash are refused", MAX_MTDBLOCKS + 5);
    CHECK(strstr(why, "more partitions than one backup carries"),
          "refusal says why: %s", why);
}

static void skips_the_unnamed(void) {
    /* A partition with no GPT name cannot be asked about by name, and the
     * policy is names: it is left out, not stored on a guess. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"", 8 * MIB, 700 * MIB, 2, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 2, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a"};
    planned(plan, n, names, 1, "unnamed skipped");
}

static void knows_a_plain_system(void) {
    /* "system" with no letter is a vendor's single slot, and its size, not
     * its name, is what makes it one: it shares the budget the way
     * system_a and system_b do. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"system", 8 * MIB, 736 * MIB, 2, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 2, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "system"};
    planned(plan, n, names, 2, "plain system");
    if (n == 2)
        CHECK(plan[1].stored == EMMC_BUDGET - 4 * MIB && plan[1].truncated,
              "the slot truncated to the budget's rest: %llu",
              (unsigned long long)plan[1].stored);
}

static void keeps_system_config(void) {
    /* A vendor's system_config of 64 MB is under the slot line, so it is
     * stored whole with the other settings -- by size, no name list to
     * keep up -- and the two slots still split the budget's rest between
     * the two of them, not among three. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"system_a", 8 * MIB, 200 * MIB, 2, false},
        {"system_b", 300 * MIB, 200 * MIB, 3, false},
        {"system_config", 500 * MIB, 64 * MIB, 4, false},
        {"param", 600 * MIB, 8 * MIB, 5, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 5, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "system_a", "system_b",
                                 "system_config", "param"};
    planned(plan, n, names, 5, "system_config");
    if (n == 5) {
        CHECK(plan[3].stored == 64 * MIB && !plan[3].truncated,
              "system_config whole, got %llu",
              (unsigned long long)plan[3].stored);
        CHECK(plan[1].stored == (EMMC_BUDGET - 76 * MIB) / 2 &&
                  plan[1].truncated,
              "the slots still split the rest in two: %llu",
              (unsigned long long)plan[1].stored);
    }
}

static void a_prefixed_giant_is_still_a_slot(void) {
    /* A system-prefixed partition over the slot line shares the budget
     * like any firmware slot: the line is a size, so no vendor name buys a
     * partition a whole storing it does not fit in. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"system_config", 8 * MIB, 300 * MIB, 2, false},
        {"system_a", 400 * MIB, 64 * MIB, 3, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "system_config", "system_a"};
    planned(plan, n, names, 3, "prefixed giant");
    if (n == 3)
        CHECK(plan[1].stored == EMMC_BUDGET - 68 * MIB && plan[1].truncated,
              "the 300 MB system_config shares: %llu",
              (unsigned long long)plan[1].stored);
}

static void knows_a_stock_rockchip(void) {
    /* The layout stock Rockchip firmware ships: rootfs where another
     * vendor puts system_a, oem and recovery beside it, userdata and
     * update by their own names. Nothing here is refused for being called
     * something a name list never had: rootfs is a slot by size, oem and
     * recovery are settings, and the backup carries them. */
    emmc_part parts[] = {
        {"uboot", 4 * MIB, 4 * MIB, 1, false},
        {"trust", 8 * MIB, MIB, 2, false},
        {"misc", 9 * MIB, MIB, 3, false},
        {"baseparamer", 10 * MIB, MIB, 4, false},
        {"boot", 16 * MIB, 32 * MIB, 5, false},
        {"recovery", 48 * MIB, 60 * MIB, 6, false},
        {"backup", 108 * MIB, 32 * MIB, 7, false},
        {"security", 140 * MIB, 2 * MIB, 8, false},
        {"rootfs", 142 * MIB, 400 * MIB, 9, false},
        {"oem", 542 * MIB, 40 * MIB, 10, false},
        {"userdata", 582 * MIB, 2048 * MIB, 11, false},
        {"update", 2630 * MIB, 1024 * MIB, 12, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 12, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot",  "trust",    "misc",   "baseparamer",
                                 "boot",   "recovery", "backup", "security",
                                 "rootfs", "oem"};
    planned(plan, n, names, 10, "stock Rockchip");
    if (n == 10) {
        /* Stored whole: 4+1+1+1+32+60+32+2+40 = 173 MB; the rootfs shares
         * the 77 that is left, userdata and update out by name. */
        CHECK(plan[8].stored == EMMC_BUDGET - 173 * MIB && plan[8].truncated,
              "rootfs shares what is left: %llu",
              (unsigned long long)plan[8].stored);
        CHECK(plan[9].stored == 40 * MIB && !plan[9].truncated,
              "oem stored whole");
    }
}

static void the_slot_line_is_at_64_mb(void) {
    /* 64 MB exactly is stored whole as a setting; one byte over it is a
     * slot, planned as one. The line is the policy's own, and a partition
     * sitting on it must not flip with an off-by-one. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"settings", 8 * MIB, 64 * MIB, 2, false},
        {"big_settings", 80 * MIB, 64 * MIB + 1, 3, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a", "settings", "big_settings"};
    planned(plan, n, names, 3, "64 MB line");
    if (n == 3) {
        CHECK(plan[1].stored == 64 * MIB && !plan[1].truncated,
              "64 MB goes whole");
        CHECK(plan[2].stored == 64 * MIB + 1 && !plan[2].truncated,
              "64 MB and one byte fits its share whole: %llu",
              (unsigned long long)plan[2].stored);
    }
}

static void plans_the_boot_areas(void) {
    /* The RV1109 layout behind r-zjj9rear with the chip's hardware boot
     * areas in: they are not GPT entries -- no table names them -- but
     * they ride in the plan like the other settings, stored whole, and
     * the two firmware slots share what the budget has left after them.
     * Nine GPT partitions and two boot areas, eleven blocks. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1, false},
        {"uboot_b", 6 * MIB, 4 * MIB, 2, false},
        {"misc", 10 * MIB, MIB, 3, false},
        {"boot_a", 12 * MIB, 16 * MIB, 4, false},
        {"boot_b", 28 * MIB, 16 * MIB, 5, false},
        {"system_a", 44 * MIB, 80 * MIB, 6, false},
        {"system_b", 124 * MIB, 80 * MIB, 7, false},
        {"param", 204 * MIB, 64 * MIB, 8, false},
        {"var", 268 * MIB, 12 * MIB, 9, false},
        {"update", 280 * MIB, MIB, 10, false},
        {"userdata", 282 * MIB, 512 * MIB, 11, false},
        {"boot0", 0, 4 * MIB, 0, true},
        {"boot1", 0, 4 * MIB, 0, true},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 13, plan, MAX_MTDBLOCKS, why, sizeof why);
    /* update and userdata out; nine GPT partitions whole (117 MB) and the
     * two boot areas after them (8 MB); the slots share the 125 MB that
     * is left, evenly. */
    const char *const names[] = {"uboot_a", "uboot_b",  "misc",     "boot_a",
                                 "boot_b",  "system_a", "system_b", "param",
                                 "var",     "boot0",    "boot1"};
    planned(plan, n, names, sizeof(names) / sizeof(names[0]), "boot areas");
    if (n == 11) {
        CHECK(plan[9].part.boot_area && plan[10].part.boot_area,
              "the last two planned are the boot areas");
        CHECK(plan[9].stored == 4 * MIB && !plan[9].truncated,
              "boot0 stored whole");
        CHECK(plan[10].stored == 4 * MIB && !plan[10].truncated,
              "boot1 stored whole");
        CHECK(plan[5].stored == (EMMC_BUDGET - 125 * MIB) / 2 &&
                  plan[5].truncated,
              "system_a's share shrank by the boot areas: %llu",
              (unsigned long long)plan[5].stored);
        CHECK(plan[6].stored == plan[5].stored, "both slots take the same");
        uint64_t sum = 0;
        for (int i = 0; i < n; i++)
            sum += plan[i].stored;
        CHECK(sum == EMMC_BUDGET, "%llu MB stored, wanted the full budget",
              (unsigned long long)(sum >> 20));
    }
}

static void the_smaller_slot_leaves_the_budget_to_the_bigger(void) {
    /* A 70 MB recovery and a 2 GB rootfs, both slots by size: recovery
     * takes what it is, and rootfs gets everything the budget still has
     * -- handed out smallest first, the remainder carried -- not an even
     * share under which what the smaller did not take sat idle. */
    emmc_part parts[] = {
        {"recovery", 1 * MIB, 70 * MIB, 1, false},
        {"rootfs", 80 * MIB, 2048 * MIB, 2, false},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 2, plan, MAX_MTDBLOCKS, why, sizeof why);
    CHECK(n == 2, "both slots planned");
    CHECK(plan[0].stored == 70 * MIB && !plan[0].truncated,
          "the smaller slot is stored whole");
    CHECK(plan[1].stored == EMMC_BUDGET - 70 * MIB && plan[1].truncated,
          "the bigger slot takes all that is left: %llu",
          (unsigned long long)plan[1].stored);
    uint64_t sum = 0;
    for (int i = 0; i < n; i++)
        sum += plan[i].stored;
    CHECK(sum == EMMC_BUDGET, "the budget's last byte spent: %llu",
          (unsigned long long)(sum >> 20));
}

static void refuses_over_the_gpt_cap(void) {
    /* A GPT with more valid entries than one read carries: a refusal with
     * a code of its own, not a table that quietly ends at the cap. */
    char names[65][6];
    tent ts[65];
    for (int i = 0; i < 65; i++) {
        snprintf(names[i], sizeof(names[i]), "p%02d", i);
        ts[i] = (tent){.name = names[i],
                       .first = 2048 + (uint64_t)i * 128,
                       .nsec = 64,
                       .named_bad = false,
                       .hole = false};
    }
    const char *path = fixture;
    write_gpt(path, ts, 65);
    emmc_part parts[EMMC_PARTS_MAX];
    CHECK(emmc_read_gpt(path, parts, EMMC_PARTS_MAX) == -2,
          "65 valid entries are refused, not cut to %d", EMMC_PARTS_MAX);
    unlink(path);
}

int main(void) {
    int fx = mkstemp(fixture);
    CHECK(fx >= 0, "mkstemp fixture: %s", strerror(errno));
    close(fx);
    int fe = mkstemp(empty_fixture);
    CHECK(fe >= 0, "mkstemp empty fixture: %s", strerror(errno));
    close(fe);
    if (failed)
        return failed;

    reads_gpt();
    corrupt_tables_are_refused();
    the_alternate_is_read();
    pmbr_checks_all_four_slots();
    no_pmbr_refuses_even_with_an_alternate();
    entries_at_the_last_lba_are_read();
    a_partition_past_the_lbas_is_refused();
    a_partition_off_the_lbas_is_skipped();
    reads_a_four_k_block();
    plans_mbk();
    plans_one_slot();
    a_giant_shares_the_budget();
    refuses_when_the_whole_sum_overflows();
    the_giant_shares_and_the_settings_go_whole();
    refuses_past_the_span_cap();
    skips_the_unnamed();
    knows_a_plain_system();
    keeps_system_config();
    a_prefixed_giant_is_still_a_slot();
    knows_a_stock_rockchip();
    the_slot_line_is_at_64_mb();
    plans_the_boot_areas();
    the_smaller_slot_leaves_the_budget_to_the_bigger();
    refuses_over_the_gpt_cap();
    if (!failed)
        printf("emmc_test: all cases passed\n");
    return failed;
}
