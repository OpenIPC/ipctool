/*
 * emmc_test: what the eMMC backup path decides off a camera. The GPT is
 * read from a fixture file that stands in for /dev/mmcblk0, the plan is the
 * include/skip lists and the caps that keep a backup inside what
 * openipc.org takes. The probe of /sys/block cannot run on a host and is
 * not tested here; the reads it feeds are.
 */
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "emmc.h"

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

#define LBA 512ULL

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
} tent;

/* A device with a GPT: a header at LBA 1, the entries at LBA 2, out of
 * order, and one unused. The file is sparse to its last partition's end. */
static void write_gpt(const char *path, const tent *ts, size_t n) {
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0, "fixture: %s", path);

    unsigned char hdr[LBA];
    memset(hdr, 0, sizeof(hdr));
    memcpy(hdr, "EFI PART", 8);
    put32(hdr + 8, 0x10000); /* revision */
    put32(hdr + 12, 92);     /* header size */
    put64(hdr + 24, 1);      /* this header's LBA */
    put64(hdr + 72, 2);      /* entries' LBA */
    put32(hdr + 80, n + 1);  /* one more than used: the unused entry */
    put32(hdr + 84, 128);    /* entry size */
    CHECK(pwrite(fd, hdr, sizeof(hdr), LBA) == (ssize_t)sizeof(hdr),
          "header written");

    uint64_t end = 0;
    unsigned char ent[128];
    for (size_t i = 0; i <= n; i++) {
        memset(ent, 0, sizeof(ent));
        if (i < n) {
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
        CHECK(pwrite(fd, ent, sizeof(ent), LBA * 2 + i * 128) ==
                  (ssize_t)sizeof(ent),
              "entry %zu written", i);
    }
    CHECK(!ftruncate(fd, (off_t)(end * LBA)), "device sized");
    close(fd);
}

static void parses(void) {
    /* Out of order on purpose: userdata starts before uboot_a, system_a
     * after boot_a, and the table lists them system first. The kernel
     * numbers nodes by where a partition starts, and the plan has to match
     * /dev/mmcblk0pK. */
    const tent ts[] = {
        {"system_a", 65536, 73728, false}, /* 36 MB from 32 MB in */
        {"userdata", 2048, 512, false},    /* 256 KB from 1 MB in */
        {"boot_a", 16384, 32768, false},   /* 16 MB from 8 MB in */
        {"uboot_a", 4096, 8192, false},    /* 4 MB from 2 MB in */
        {"", 81920, 64, true},             /* a name that is not ASCII */
    };
    const char *path = "/tmp/opencode/ipctool-gpt-fixture.img";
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
        CHECK(!strcmp(parts[4].name, "sy"),
              "the non-ASCII name is cut at it, not half-kept: '%s'",
              parts[4].name);
        CHECK(parts[1].start == 2 * 1024 * 1024, "uboot_a starts at %llu",
              (unsigned long long)parts[1].start);
        CHECK(parts[1].size == 4ULL * 1024 * 1024, "uboot_a is %llu bytes",
              (unsigned long long)parts[1].size);
        CHECK(parts[3].size == 36ULL * 1024 * 1024, "system_a is %llu bytes",
              (unsigned long long)parts[3].size);
    }

    /* Not a GPT: an empty file, and one whose signature is cut. */
    int fd = open("/tmp/opencode/ipctool-gpt-empty.img",
                  O_RDWR | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0, "empty fixture");
    close(fd);
    CHECK(emmc_read_gpt("/tmp/opencode/ipctool-gpt-empty.img", parts,
                        EMMC_PARTS_MAX) == -1,
          "an empty device is not a GPT");
    CHECK(emmc_read_gpt("/tmp/opencode/ipctool-gpt-no-such-node", parts,
                        EMMC_PARTS_MAX) == -1,
          "a node that is not there is not a GPT");

    emmc_opts o;
    emmc_opts_defaults(&o);
    emmc_plan plan[EMMC_PARTS_MAX];
    char why[512];

    /* The defaults: userdata skipped, the rest in, system_a truncated.
     * The partition whose name no ASCII decoder carries through is flash
     * like any other: it rides along, and no name list can catch it. */
    int np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                                  sizeof why);
    CHECK(np == 4, "4 of 5 planned by default, got %d: %s", np, why);
    if (np == 4) {
        CHECK(!strcmp(plan[0].part.name, "uboot_a") &&
                  !strcmp(plan[1].part.name, "boot_a") &&
                  !strcmp(plan[2].part.name, "system_a") &&
                  !strcmp(plan[3].part.name, "sy"),
              "the plan is %s, %s, %s, %s", plan[0].part.name,
              plan[1].part.name, plan[2].part.name, plan[3].part.name);
        CHECK(plan[0].stored == 4ULL << 20 && !plan[0].truncated,
              "uboot_a whole");
        CHECK(plan[2].stored == 32ULL << 20 && plan[2].truncated,
              "system_a truncated to its first 32 MB");
        CHECK(plan[3].stored == parts[4].size && !plan[3].truncated,
              "the unnamed one whole");
    }

    /* A skip list of one: system_a comes back, whole. */
    o.skip = "userdata,system_a";
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == 3, "3 with system_a skipped, got %d: %s", np, why);
    if (np == 3)
        CHECK(!plan[1].truncated, "nothing left to truncate");

    /* An include list of one: only it, still capped. Spaces around the
     * names are the terminal's, not part of them. */
    o.include = " uboot_a ,system_a";
    o.skip = "";
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == 2, "2 with an include list, got %d: %s", np, why);
    if (np == 2)
        CHECK(!strcmp(plan[0].part.name, "uboot_a"), "include keeps the "
                                                     "flash's order");

    /* An include list that names nothing is a typo, said so. */
    o.include = "system_b";
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == -1 && strstr(why, "no partition named"), "typo said: %s", why);

    /* A smaller per-partition cap truncates the boot partition too. */
    o.include = "";
    o.skip = "userdata,update";
    o.part_max = 1024 * 1024;
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == 4, "4 with a 1 MB cap, got %d: %s", np, why);
    if (np == 4)
        CHECK(plan[1].stored == 1024 * 1024 && plan[1].truncated,
              "boot_a truncated to 1 MB");

    /* A total the plan cannot fit is refused with the way out, never cut
     * silently into a file the site would refuse. */
    o.total_max = 2ULL << 20;
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == -1 && strstr(why, "backup-skip"), "over budget said: %s", why);

    /* Over what openipc.org takes: refused before any byte is read. */
    o.part_max = 0;
    o.total_max = 260ULL << 20;
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == -1 && strstr(why, "256 MB"), "over the site's cap said: %s",
          why);

    /* A per-partition cap over the total is an options mistake. */
    o.total_max = 8ULL << 20;
    o.part_max = 32ULL << 20;
    np = emmc_plan_partitions(parts, n, &o, plan, EMMC_PARTS_MAX, why,
                              sizeof why);
    CHECK(np == -1 && strstr(why, "backup-max-partition"), "cap mixup: %s",
          why);

    /* Two partitions and room for two: a third is an options job. */
    o.part_max = 0;
    o.total_max = 0;
    o.skip = "";
    np = emmc_plan_partitions(parts, n, &o, plan, 2, why, sizeof why);
    CHECK(np == -1 && strstr(why, "backup-partitions"), "span cap said: %s",
          why);

    unlink(path);
    unlink("/tmp/opencode/ipctool-gpt-empty.img");
}

static void parse_bytes(void) {
    uint64_t v = 0;
    CHECK(emmc_parse_bytes("32M", &v) && v == 32ULL << 20, "32M is %llu",
          (unsigned long long)v);
    CHECK(emmc_parse_bytes("512K", &v) && v == 512ULL << 10, "512K");
    CHECK(emmc_parse_bytes("1G", &v) && v == 1ULL << 30, "1G");
    CHECK(emmc_parse_bytes("1073741824", &v) && v == 1ULL << 30, "plain");
    CHECK(!emmc_parse_bytes("", &v), "empty is not a size");
    CHECK(!emmc_parse_bytes("12X", &v), "12X is not a size");
    CHECK(!emmc_parse_bytes("1 MB", &v), "1 MB is not a size");
    CHECK(!emmc_parse_bytes("abc", &v), "abc is not a size");
}

int main(void) {
    parse_bytes();
    parses();
    if (!failed)
        printf("emmc_test: all cases passed\n");
    return failed;
}
