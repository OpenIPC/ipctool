/*
 * emmc_test: what the eMMC backup path decides off a camera. The GPT is
 * read from a fixture file that stands in for /dev/mmcblk0, the plan is the
 * automatic one -- what the policy leaves out, what is stored whole, how
 * the system slots share the budget -- and every plan is checked against
 * the one contract, the 256 MB openipc.org takes. The probe of /sys/block
 * cannot run on a host and is not tested here; the reads it feeds are.
 */
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "emmc.h"
#include "http.h" // MAX_MTDBLOCKS, the cap one backup carries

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

static void reads_gpt(void) {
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
        CHECK(parts[1].start == 2 * MIB, "uboot_a starts at %llu",
              (unsigned long long)parts[1].start);
        CHECK(parts[1].size == 4 * MIB, "uboot_a is %llu bytes",
              (unsigned long long)parts[1].size);
        CHECK(parts[1].node == 2, "uboot_a is p%d", parts[1].node);
        CHECK(parts[3].size == 36 * MIB, "system_a is %llu bytes",
              (unsigned long long)parts[3].size);
    }

    /* Not a GPT: an empty file, and one whose node is not there. */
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

    unlink(path);
    unlink("/tmp/opencode/ipctool-gpt-empty.img");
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
    write_gpt("/tmp/opencode/ipctool-gpt-fixture.img", ts, n);
    *np = emmc_read_gpt("/tmp/opencode/ipctool-gpt-fixture.img", parts,
                        EMMC_PARTS_MAX);
    CHECK(*np > 0, "layout read, got %d", *np);
    unlink("/tmp/opencode/ipctool-gpt-fixture.img");
}

static void plans_mbk(void) {
    const tent ts[] = {
        {"update", 571392, 2048, false},     /* 1 MB, the vendor's stash */
        {"var", 546816, 24576, false},       /* 12 MB */
        {"userdata", 2048, 512, false},      /* 256 KB, the owner's */
        {"system_b", 251904, 163840, false}, /* 80 MB */
        {"boot_a", 22528, 32768, false},     /* 16 MB */
        {"uboot_a", 4096, 8192, false},      /* 4 MB */
        {"param", 415744, 131072, false},    /* 64 MB */
        {"system_a", 88064, 163840, false},  /* 80 MB */
        {"misc", 20480, 2048, false},        /* 1 MB */
        {"boot_b", 55296, 32768, false},     /* 16 MB */
        {"uboot_b", 12288, 8192, false},     /* 4 MB */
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
        {"uboot_a", 2 * MIB, 4 * MIB, 1},
        {"system_a", 8 * MIB, 736 * MIB, 2},
        {"param", 744 * MIB, 64 * MIB, 3},
        {"var", 808 * MIB, 12 * MIB, 4},
        {"update", 820 * MIB, MIB, 5},
        {"userdata", 821 * MIB, 512 * MIB, 6},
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

static void refuses_when_whole_overflows(void) {
    /* A partition too big to store whole and no name to leave it out by:
     * refused, with the site's own limit named, not cut into a file the
     * site would refuse. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1},
        {"kernel", 8 * MIB, 300 * MIB, 2},
        {"system_a", 400 * MIB, 736 * MIB, 3},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    CHECK(n == -1, "a 300 MB kernel is refused, got %d", n);
    CHECK(strstr(why, "256 MB") && strstr(why, "nothing left"),
          "refusal says why: %s", why);
}

static void drops_slots_when_nothing_is_left(void) {
    /* The whole-stored set filling the budget to its last byte: the slots
     * go, and no block of nothing is written. */
    emmc_part parts[] = {
        {"param", MIB, 250 * MIB, 1},
        {"system_a", 300 * MIB, 64 * MIB, 2},
        {"system_b", 400 * MIB, 64 * MIB, 3},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 3, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"param"};
    planned(plan, n, names, 1, "no room left");
    if (n == 1)
        CHECK(plan[0].stored == 250 * MIB && !plan[0].truncated, "param whole");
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
                               .node = i + 1};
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
        {"uboot_a", 2 * MIB, 4 * MIB, 1},
        {"", 8 * MIB, 700 * MIB, 2},
    };
    emmc_plan plan[MAX_MTDBLOCKS];
    char why[512];
    int n =
        emmc_plan_partitions(parts, 2, plan, MAX_MTDBLOCKS, why, sizeof why);
    const char *const names[] = {"uboot_a"};
    planned(plan, n, names, 1, "unnamed skipped");
}

static void knows_a_plain_system(void) {
    /* "system" with no letter is a vendor's single slot, and it shares the
     * budget the way system_a and system_b do. */
    emmc_part parts[] = {
        {"uboot_a", 2 * MIB, 4 * MIB, 1},
        {"system", 8 * MIB, 736 * MIB, 2},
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

int main(void) {
    reads_gpt();
    plans_mbk();
    plans_one_slot();
    refuses_when_whole_overflows();
    drops_slots_when_nothing_is_left();
    refuses_past_the_span_cap();
    skips_the_unnamed();
    knows_a_plain_system();
    if (!failed)
        printf("emmc_test: all cases passed\n");
    return failed;
}
