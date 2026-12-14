/* mtd_alias_test: which partitions are another name for the whole chip. */
#include <stdio.h>
#include <string.h>

#include "mtd_alias.h"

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

int main(void) {
    // Novatek NT98566 on 128 MB NAND (ipctool#234): twelve partitions, the
    // last one "all".
    uint64_t off[12] = {0,        0x40000,  0x80000,   0xc0000,
                        0x2c0000, 0x2e0000, 0x300000,  0x800000,
                        0x6000000, 0x7000000, 0x7c00000, 0};
    uint64_t size[12] = {0x40000,   0x40000,  0x40000,  0x200000,
                         0x20000,   0x20000,  0x500000, 0x5800000,
                         0x1000000, 0xc00000, 0x400000, 0x8000000};
    bool has[12], alias[12];
    for (int i = 0; i < 12; i++)
        has[i] = true;
    mtd_mark_aliases(12, off, has, size, alias);
    for (int i = 0; i < 11; i++)
        CHECK(!alias[i], "partition %d called an alias", i);
    CHECK(alias[11], "\"all\" not called an alias");

    // The same without offsets (an old kernel): by size.
    for (int i = 0; i < 12; i++)
        has[i] = false;
    mtd_mark_aliases(12, off, has, size, alias);
    for (int i = 0; i < 11; i++)
        CHECK(!alias[i], "by size: partition %d called an alias", i);
    CHECK(alias[11], "by size: \"all\" not called an alias");

    // An ordinary NOR layout: nothing is an alias, even where one partition
    // is the size of the others combined by chance with offsets known.
    uint64_t noff[4] = {0, 0x40000, 0x50000, 0x250000};
    uint64_t nsize[4] = {0x40000, 0x10000, 0x200000, 0x250000};
    bool nhas[4] = {true, true, true, true}, nalias[4];
    mtd_mark_aliases(4, noff, nhas, nsize, nalias);
    for (int i = 0; i < 4; i++)
        CHECK(!nalias[i], "NOR partition %d called an alias", i);

    // A parent partition with a split inside it (hi3516cv610, 8 MB NOR):
    // firmware is kernel + rootfs, while rootfs_data is only rootfs's tail,
    // and dropping rootfs for holding it lost the squashfs from backups.
    const char *cv[6] = {"u-boot", "env",    "firmware",
                         "kernel", "rootfs", "rootfs_data"};
    uint64_t coff[6] = {0, 0x40000, 0x50000, 0x50000, 0x250000, 0x6d0000};
    uint64_t csize[6] = {0x40000,  0x10000,  0x7b0000,
                         0x200000, 0x5b0000, 0x130000};
    bool chas[6] = {true, true, true, true, true, true}, calias[6];
    mtd_mark_aliases(6, coff, chas, csize, calias);
    for (int i = 0; i < 6; i++)
        CHECK(calias[i] == (i == 2), "%s alias=%d", cv[i], calias[i]);

    // A parent of parents goes too; a parent with a hole in it stays
    uint64_t goff[5] = {0, 0x100000, 0, 0x100000, 0x300000};
    uint64_t gsize[5] = {0x800000, 0x700000, 0x100000, 0x200000, 0x500000};
    bool ghas[5] = {true, true, true, true, true}, galias[5];
    mtd_mark_aliases(5, goff, ghas, gsize, galias);
    CHECK(galias[0] && galias[1] && !galias[2] && !galias[3] && !galias[4],
          "parent of parents");
    uint64_t hoff[3] = {0, 0, 0x200000};
    uint64_t hsize[3] = {0x400000, 0x100000, 0x200000};
    bool hhas[3] = {true, true, true}, halias[3];
    mtd_mark_aliases(3, hoff, hhas, hsize, halias);
    CHECK(!halias[0], "a parent with a hole called an alias");

    // Listed in any order
    uint64_t roff[3] = {0x200000, 0, 0};
    uint64_t rsize[3] = {0x200000, 0x400000, 0x200000};
    bool rhas[3] = {true, true, true}, ralias[3];
    mtd_mark_aliases(3, roff, rhas, rsize, ralias);
    CHECK(!ralias[0] && ralias[1] && !ralias[2], "out of order");

    // What is left of that layout is 8 MB, not the 9.2 of its sizes
    uint64_t kept_off[5] = {0, 0x40000, 0x50000, 0x250000, 0x6d0000};
    uint64_t kept_size[5] = {0x40000, 0x10000, 0x200000, 0x5b0000, 0x130000};
    bool kept_has[5] = {true, true, true, true, true};
    uint64_t sz = mtd_covered_size(5, kept_off, kept_has, kept_size);
    CHECK(sz == 0x800000, "covered %llx", (unsigned long long)sz);
    // In any order, with a hole not counted, and a tail that outruns
    uint64_t any_off[4] = {0x700000, 0, 0x600000, 0x100000};
    uint64_t any_size[4] = {0x100000, 0x100000, 0x180000, 0x100000};
    bool any_has[4] = {true, true, true, true};
    sz = mtd_covered_size(4, any_off, any_has, any_size);
    CHECK(sz == 0x400000, "covered %llx", (unsigned long long)sz);
    // Unknown offsets are all that can be added up, and none at all is 0
    kept_has[1] = false;
    sz = mtd_covered_size(5, kept_off, kept_has, kept_size);
    CHECK(sz == 0x800000, "partly known %llx", (unsigned long long)sz);
    CHECK(!mtd_covered_size(0, NULL, NULL, NULL), "no partitions");

    // The chip reaches as far as its last partition: the GM8128 of #305,
    // whose header at 0 and a block at 0x66000 no partition holds, is 16 MB
    uint64_t gm_off[5] = {0x67000, 0x568000, 0x1000, 0x6000, 0xfa0000};
    uint64_t gm_size[5] = {0x501000, 0xa38000, 0x5000, 0x60000, 0x60000};
    bool gm_has[5] = {true, true, true, true, true};
    sz = mtd_covered_size(5, gm_off, gm_has, gm_size);
    CHECK(sz == 0xffe000, "gm covered %llx", (unsigned long long)sz);
    sz = mtd_chip_size(5, gm_off, gm_has, gm_size);
    CHECK(sz == 0x1000000, "gm chip %llx", (unsigned long long)sz);
    sz = mtd_chip_size(4, any_off, any_has, any_size);
    CHECK(sz == 0x800000, "chip %llx", (unsigned long long)sz);
    // Without offsets it is what the partitions cover
    for (int i = 0; i < 5; i++)
        gm_has[i] = false;
    sz = mtd_chip_size(5, gm_off, gm_has, gm_size);
    CHECK(sz == 0xffe000, "gm no offsets %llx", (unsigned long long)sz);
    CHECK(!mtd_chip_size(0, NULL, NULL, NULL), "no partitions, no chip");

    // One partition alone is never an alias.
    uint64_t one = 0x1000000, zero = 0;
    bool f = false, a;
    mtd_mark_aliases(1, &zero, &f, &one, &a);
    CHECK(!a, "a lone partition called an alias");

    // Where a partition lies, as a kernel without sysfs offsets tells it
    uint64_t at;
    const char *hi = "mem=32M console=ttyAMA0,115200 root=/dev/mtdblock3 "
                     "mtdparts=hi_sfc:256k(boot),64k(env),2048k(kernel),"
                     "5120k(rootfs),-(rootfs_data) panic=20";
    CHECK(mtd_offset_from_cmdline(hi, "boot", 0x40000, &at) && at == 0, "boot");
    CHECK(mtd_offset_from_cmdline(hi, "rootfs", 0x500000, &at) &&
              at == 0x250000,
          "rootfs at %llx", (unsigned long long)at);
    // "-" says nothing of the size, and the size is not asked of it
    CHECK(mtd_offset_from_cmdline(hi, "rootfs_data", 0x2b0000, &at) &&
              at == 0x750000,
          "rootfs_data at %llx", (unsigned long long)at);
    // The size is what says this table is the one the kernel used
    CHECK(!mtd_offset_from_cmdline(hi, "boot", 0x20000, &at), "wrong size");
    CHECK(!mtd_offset_from_cmdline(hi, "nope", 0x40000, &at), "wrong name");
    CHECK(!mtd_offset_from_cmdline("root=/dev/ram", "boot", 0x40000, &at),
          "no mtdparts");

    const char *over = "mtdparts=spi0.0:1M@0x10000(a)ro,0x20000(b),"
                       "16M@0(all),8m@2M(c)lk;nand:1g(d)";
    CHECK(mtd_offset_from_cmdline(over, "a", 0x100000, &at) && at == 0x10000,
          "@ and ro");
    CHECK(mtd_offset_from_cmdline(over, "b", 0x20000, &at) && at == 0x110000,
          "after @");
    CHECK(mtd_offset_from_cmdline(over, "all", 0x1000000, &at) && at == 0,
          "all");
    CHECK(mtd_offset_from_cmdline(over, "c", 0x800000, &at) && at == 0x200000,
          "suffixed @ and lk");
    CHECK(mtd_offset_from_cmdline(over, "d", 0x40000000, &at) && at == 0,
          "second chip");

    // The last mtdparts= is the one the kernel keeps, not a lookalike
    CHECK(mtd_offset_from_cmdline("mtdparts=a:1M(x) mtdparts=a:1M@2M(x)", "x",
                                  0x100000, &at) &&
              at == 0x200000,
          "last wins");
    CHECK(!mtd_offset_from_cmdline("xmtdparts=a:1M(x)", "x", 0x100000, &at),
          "lookalike");
    // Two chips, one name and size: which is it
    CHECK(!mtd_offset_from_cmdline("mtdparts=a:1M(x);b:1M@1M(x)", "x", 0x100000,
                                   &at),
          "ambiguous");
    CHECK(!mtd_offset_from_cmdline("mtdparts=a:zz(x)", "x", 0x100000, &at),
          "garbage");
    CHECK(!mtd_offset_from_cmdline("mtdparts=a:1M(x", "x", 0x100000, &at),
          "unterminated");

    const char *ebaina = "mtdparts=spi-nand0:1M@3M(vnvm),4M(uboot),8M(boot),"
                         "144M(rootfs),96M(oem),-(userdata)";
    const char *parts[] = {"vnvm", "uboot", "boot", "rootfs", "oem"};
    uint64_t ebaina_offs[5] = {0},
             ebaina_sizes[] = {
                 0x100000, 0x400000, 0x800000, 0x9000000, 0x6000000,
             };
    bool ebaina_known[] = {true, true, true, true, true}, ebaina_aliases[5];
    for (int i = 0; i < 5; i++)
        CHECK(mtd_offset_from_cmdline(ebaina, parts[i], ebaina_sizes[i],
                                      &ebaina_offs[i]),
              "Ebaina partition %s", parts[i]);
    CHECK(ebaina_offs[0] == 0x300000, "Ebaina leading gap");
    CHECK(ebaina_offs[4] + ebaina_sizes[4] == 0x10000000, "Ebaina address end");
    mtd_mark_aliases(5, ebaina_offs, ebaina_known, ebaina_sizes,
                     ebaina_aliases);
    for (int i = 0; i < 5; i++)
        CHECK(!ebaina_aliases[i], "Ebaina partition %s is not an alias",
              parts[i]);
    CHECK(mtd_covered_size(5, ebaina_offs, ebaina_known, ebaina_sizes) ==
              253 * 1024 * 1024,
          "Ebaina coverage");
    static const char ebaina_log[] =
        "<5>[0.59] Creating 5 MTD partitions on \"spi-nand0\":\n"
        "<5>[0.60] 0x300000-0x400000 : \"vnvm\"\n"
        "<5>[0.60] 0x400000-0x800000 : \"uboot\"\n"
        "<5>[0.61] 0x800000-0x1000000 : \"boot\"\n"
        "<5>[0.61] 0x1000000-0xa000000 : \"rootfs\"\n"
        "<5>[0.61] 0xa000000-0x10000000 : \"oem\"\n";
    CHECK(mtd_one_master_from_log(ebaina_log, sizeof(ebaina_log) - 1, 5, parts,
                                  ebaina_offs, ebaina_sizes),
          "Ebaina partition registration on one flash");
    static const char split_log[] =
        "Creating 2 MTD partitions on \"spi-nand0\":\n"
        "0x300000-0x400000 : \"vnvm\"\n"
        "0x400000-0x800000 : \"uboot\"\n"
        "Creating 3 MTD partitions on \"spi-nand1\":\n"
        "0x800000-0x1000000 : \"boot\"\n"
        "0x1000000-0xa000000 : \"rootfs\"\n"
        "0xa000000-0x10000000 : \"oem\"\n";
    CHECK(!mtd_one_master_from_log(split_log, sizeof(split_log) - 1, 5, parts,
                                   ebaina_offs, ebaina_sizes),
          "matching boot offsets cannot override separate flash registrations");

    // The kernel's own format, on 3.0 to 6.x, in the shapes dmesg gives it
    static const char klog[] =
        "<5>Creating 5 MTD partitions on \"hi_sfc\":\n"
        "<5>0x000000000000-0x000000020000 : \"BOOT\"\n"
        "<5>[    1.234567] 0x000000040000-0x0000001d0000 : \"KERNEL\"\n"
        "0x000000020000-0x000000040000 : \"UBOOT\"\n"
        "<5>0x000000100000-0x000000110000 : \"twice\"\n"
        "<5>0x000000200000-0x000000210000 : \"twice\"\n"
        "<5>0x000000300000-0x000000310000 : \"same\"\n"
        "<5>0x000000300000-0x000000310000 : \"same\"\n"
        "<6>spi: at 0x12340000 irq 5\n"
        "<5>0x0000007b0000-0x000000800000 : \"cut";
    size_t klen = sizeof(klog) - 1;
    CHECK(mtd_offset_from_log(klog, klen, "BOOT", 0x20000, &at) && at == 0,
          "BOOT");
    CHECK(mtd_offset_from_log(klog, klen, "KERNEL", 0x190000, &at) &&
              at == 0x40000,
          "timestamped");
    CHECK(mtd_offset_from_log(klog, klen, "UBOOT", 0x20000, &at) &&
              at == 0x20000,
          "bare");
    CHECK(!mtd_offset_from_log(klog, klen, "BOOT", 0x10000, &at), "wrong size");
    CHECK(!mtd_offset_from_log(klog, klen, "nope", 0x20000, &at), "wrong name");
    CHECK(!mtd_offset_from_log(klog, klen, "twice", 0x10000, &at),
          "two places");
    CHECK(mtd_offset_from_log(klog, klen, "same", 0x10000, &at) &&
              at == 0x300000,
          "logged twice");
    CHECK(!mtd_offset_from_log(klog, klen, "cut", 0x50000, &at), "torn line");
    // Bounded by len: nothing after it is read
    CHECK(!mtd_offset_from_log(klog, 10, "BOOT", 0x20000, &at), "len");
    CHECK(!mtd_offset_from_log("", 0, "BOOT", 0x20000, &at), "empty");

    // /proc/mtd, as most kernels print it and as the TRENDnet TV-IP862IC's
    // GM8128 2.6.28 kernel does, with an offset column and spaces (#321)
    static const char *const tv[] = {
        "mtd0: 00ea9000 00001000 000d6000 \"Linux Section\"\n",
        "mtd1: 00080000 00001000 00f80000 \"User Section\"\n",
        "mtd2: 00005000 00001000 00001000 \"Loader Section\"\n",
        "mtd3: 000a0000 00001000 00006000 \"BurnIn Section\"\n",
        "mtd4: 00030000 00001000 000a6000 \"UBoot Section\"\n",
        "mtd5: 00002000 00001000 00efe000 \"PIB Section\"\n",
        "mtd6: 00020000 00001000 00f00000 \"DB Section\"\n",
        "mtd7: 00020000 00001000 00f20000 \"Log Section\"\n",
        "mtd8: 00020000 00001000 00f40000 \"DB_bak Section\"\n",
        "mtd9: 00020000 00001000 00f60000 \"Log_bak Section\"\n",
        "mtd10: 01000000 00001000 00000000 \"full\"\n",
        "mtd11: 005a3000 00001000 0095b000 \"varfs Section\"\n"};
    uint64_t tv_off[12], tv_size[12];
    bool tv_has[12], tv_alias[12];
    char pname[80];
    int pnum;
    for (int i = 0; i < 12; i++) {
        CHECK(mtd_parse_proc_line(tv[i], &pnum, &tv_size[i], &tv_off[i],
                                  &tv_has[i], pname, sizeof(pname)) &&
                  pnum == i && tv_has[i],
              "tv-ip862ic line %d", i);
    }
    CHECK(!strcmp(pname, "varfs Section") && tv_off[11] == 0x95b000 &&
              tv_size[11] == 0x5a3000,
          "tv-ip862ic varfs '%s'", pname);
    // "full" holds a boot header at 0 that no other partition does: it stays,
    // and the chip is 16 MB, not the 38 MB the sizes add up to
    mtd_mark_aliases(12, tv_off, tv_has, tv_size, tv_alias);
    CHECK(!tv_alias[10], "tv-ip862ic full");
    sz = mtd_chip_size(12, tv_off, tv_has, tv_size);
    CHECK(sz == 0x1000000, "tv-ip862ic chip %llx", (unsigned long long)sz);

    CHECK(mtd_parse_proc_line("mtd3: 00500000 00010000 \"rootfs\"\n", &pnum,
                              &sz, &at, &f, pname, sizeof(pname)) &&
              pnum == 3 && sz == 0x500000 && !f && !strcmp(pname, "rootfs"),
          "common line");
    CHECK(!mtd_parse_proc_line("dev:    size   erasesize  name\n", &pnum, &sz,
                               &at, &f, pname, sizeof(pname)),
          "header");
    CHECK(!mtd_parse_proc_line("mtd3: 00500000 00010000 \"torn\n", &pnum, &sz,
                               &at, &f, pname, sizeof(pname)),
          "torn name");
    CHECK(mtd_parse_proc_line("mtd3: 1 1 \"a long name\"\n", &pnum, &sz, &at,
                              &f, pname, 4) &&
              !strcmp(pname, "a l"),
          "truncated '%s'", pname);

    if (!failed)
        printf("mtd_alias_test: ok\n");
    return failed;
}
