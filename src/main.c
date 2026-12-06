#include <errno.h>
#include <getopt.h>
#include <math.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include "backup.h"
#include "bootrom.h"
#include "chipid.h"
#include "cjson/cJSON.h"
#include "cjson/cYAML.h"
#include "clocks.h"
#include "cpubench.h"
#include "cryptobench.h"
#include "decoders.h"
#include "ethernet.h"
#include "firmware.h"
#include "hal/hisi/hal_hisi.h"
#include "hwinfo.h"
#include "i2cspi.h"
#include "membw.h"
#include "mtd.h"
#include "nand_migrate.h"
#include "network.h"
#include "ptrace.h"
#include "ram.h"
#include "reginfo.h"
#include "report.h"
#include "sdcard.h"
#include "sensors.h"
#include "snstool.h"
#include "tools.h"
#include "uboot.h"
#include "version.h"
#include "watchdog.h"

#include "boards/buildroot.h"
#include "boards/common.h"
#include "boards/xm.h"

#define RESET_CL "\x1b[0m"
#define FG_RED "\x1b[31m"

void print_usage() {
#ifndef SKIP_VERSION
    printf("ipctool, version: ");

    const char *vers = get_git_version();
    if (*vers)
        printf("%s , built on %s\n", vers, get_builddate());
    else
        printf("%s+%s, built on %s\n", get_git_branch(), get_git_revision(),
               get_builddate());
#endif

#ifndef SKIP_FUNDING
    printf("\n" FG_RED "OpenIPC is asking for your help!" RESET_CL
           "\nPlease help the Team of OpenIPC project to cover the cost of "
           "development"
           "\nand long-term maintenance of what we believe will be a stable, "
           "flexible"
           "\nOpen IP Network Camera Framework for users worldwide.\n"
           "\nYour contribution could help us to advance the development and "
           "keep you"
           "\nupdated on improvements and new features more regularly.\n"
           "\nPlease visit https://openipc.org/sponsor/ to learn more. Thank "
           "you.\n\n");
#endif

    printf(
        "Usage: ipctool [OPTIONS] [COMMANDS]\n"
        "Where:\n"
        "  -c, --chip-name           read chip name\n"
        "  -s, --sensor-name         read sensor model and control line\n"
        "  -t, --temp                read chip temperature (where supported)\n"
        "\n"
        "  backup <filename>         save backup into a file\n"
        "     [--backup-partitions=n] eMMC: only these partitions, by GPT\n"
        "                             name, comma-separated\n"
        "     [--backup-skip=n]       eMMC: leave these out (default:\n"
        "                             userdata,update)\n"
        "     [--backup-max-partition=N]  eMMC: store at most this much of\n"
        "                             one partition (default 32M)\n"
        "     [--backup-max-total=N]  eMMC: cap the whole backup (default\n"
        "                             240M, at most 254M)\n"
        "  upload [--backup [--public] | --no-backup] [--yes]\n"
        "                            send this report to openipc.org's board\n"
        "                            catalogue; reviewed before publishing.\n"
        "                            Asks whether to add a flash backup,\n"
        "                            private or public (ipctool upload -h)\n"
        "  restore <filename>        restore from a backup file\n"
        "     [-s, --skip-env]       skip environment\n"
        "     [-f, --force]          enforce\n"
        "     [--raw]                the file is a plain image of the whole\n"
        "                            NOR flash, not a backup; must match the\n"
        "                            flash size exactly\n"
        "  upgrade <bundle>          upgrade to OpenIPC firmware\n"
        "                            (experimental! use only on cameras with "
        "UART)\n"
        "     [-f, --force]          enforce\n"
        "     [--wipe-settings]      do not carry the settings over\n"
        "  nand-migrate [--dry-run] [--wipe-settings] <rootfs.ubifs>\n"
        "                            move a NAND camera off the retired\n"
        "                            layout with a `kernel` UBI volume\n"
        "  printenv                  drop-in replacement for fw_printenv\n"
        "  setenv <key> <value>      drop-in replacement for fw_setenv\n"
        "  dmesg                     drop-in replacement for dmesg\n"
        "  i2cget <device address> <register>\n"
        "  spiget <register>\n"
        "                            read data from I2C/SPI device\n"
        "  i2cset <device address> <register> <new value>\n"
        "  spiset <register> <new value>\n"
        "                            write a value to I2C/SPI device\n"
        "  i2cdump [--script] [-b, --bus] <device address> <from register> <to "
        "register>\n"
        "  spidump [--script] <from register> <to register>\n"
        "                            dump data from I2C/SPI device\n"
        "  i2cdetect [-b, --bus]     attempt to detect devices on I2C bus\n"
        "  reginfo [--script]        dump current status of pinmux registers\n"
        "  reginfo --pads            what each pad carries, and what else it "
        "could\n"
        "  gpio (dump|scan|mux)      GPIO utilities; dump [--json] prints\n"
        "                            every pin's mux and level, read-only\n"
        "  clocks|freq [--json]      show CPU/peripheral PLL, DDR clock and\n"
        "                            per-die HPM bin (Hisilicon V4 / Goke "
        "V300\n"
        "                            family only for now)\n"
        "  cpubench [--json] [--loops N]\n"
        "                            triangulate CPU clock by running three\n"
        "                            tight inline-asm patterns (ARM only)\n"
        "  cryptobench [--json] [--bytes N] [--iters N] [--no-hw]\n"
        "                            AEAD seal rate at packet size, in\n"
        "                            software and on the SoC cipher engine\n"
        "  membw [--size MB] [--iters N] [--ops set,...] [--json]\n"
        "                            DDR bandwidth probe (memset / read scan "
        "/\n"
        "                            memcpy)\n"
        "  bootrom [--dump] [--base ADDR] [--size N] [--json]\n"
        "                            inspect or dump the SoC mask-ROM region\n"
        "                            (V4 / V4A: default 0x04000000, 64 KB)\n"
        "  sensor monitor            poll AE/exposure registers from the\n"
        "                            running sensor every 2s. Supported:\n"
        "                            SC2315E, IMX291, IMX385.\n"
        "  decoder [--release-reset] [--json]\n"
        "                            find a DVR's analog video decoders\n"
        "                            (Nextchip, TechPoint, Conexant)\n"
        "  trace [--skip=usleep] [--output=PATH] <full/path/to/executable> "
        "[program arguments]\n"
        "                            dump original firmware calls and data "
        "structures\n"
        "                            (--output= keeps child's stdout/stderr "
        "untouched)\n"
        "  -h, --help                this help\n");
}

void add_yaml_fragment(cJSON *root, const char *key, cJSON *json) {
    if (!json)
        return;

    // Don't show empty section
    if (!json->child) {
        cJSON_Delete(json);
        return;
    }

    cJSON_AddItemToObject(root, key, json);
}

/* A V1 XM board whose sensor bus gives nothing back still names its sensor in
 * the factory HWID, which is what the vendor firmware itself goes by. Marked
 * as such: nothing was read from the part. */
static cJSON *detect_sensors_or_hwid() {
    cJSON *j = detect_sensors();
    if (j)
        return j;

    const char *vendor, *model, *control;
    if (!xm_hwid_sensor(&vendor, &model, &control))
        return NULL;

    j = cJSON_CreateArray();
    cJSON *j_sensor = cJSON_CreateObject();
    cJSON_AddItemToArray(j, j_sensor);
    cJSON_AddStringToObject(j_sensor, "vendor", vendor);
    cJSON_AddStringToObject(j_sensor, "model", model);
    cJSON *j_control = cJSON_CreateObject();
    cJSON_AddItemToObject(j_sensor, "control", j_control);
    cJSON_AddStringToObject(j_control, "type", control);
    cJSON_AddStringToObject(j_sensor, "source", "xm-hwid");
    return j;
}

static cJSON *build_yaml() {
    if (!getchipname()) {
        explain_unknown_chip();
        return NULL;
    }

    cJSON *root = cJSON_CreateObject();
    add_yaml_fragment(root, "chip", detect_chip());
    add_yaml_fragment(root, "board", detect_board());
    add_yaml_fragment(root, "ethernet", detect_ethernet());
    add_yaml_fragment(root, "rom", get_mtd_info());
    add_yaml_fragment(root, "ram", detect_ram());
    add_yaml_fragment(root, "firmware", detect_firmare());
    add_yaml_fragment(root, "sensors", detect_sensors_or_hwid());
    add_yaml_fragment(root, "video_decoders", detect_video_decoders());
    add_yaml_fragment(root, "clocks", clocks_build_json(true));

    return root;
}

char *build_report_yaml(void) {
    cJSON *yaml = build_yaml();
    if (!yaml)
        return NULL;
    char *string = cYAML_Print(yaml);
    cJSON_Delete(yaml);
    return string;
}

static int backup_with_yaml(const char *backup_file, const emmc_opts *opts) {
    cJSON *yaml = build_yaml();
    if (!yaml)
        return EXIT_FAILURE;
    char *string = cYAML_Print(yaml);

    int ret = do_backup(string, strlen(string), backup_file, opts);

    free(string);
    cJSON_Delete(yaml);
    /* do_backup()'s verdict is this command's exit status. It was computed and
     * then dropped, so `ipctool backup <file>` has been exiting on whatever
     * was in the return register. */
    return ret;
}

int main(int argc, char *argv[]) {
    // Only ever PID 1 as the /sbin/init `nand-migrate` hands busybox init
    if (getpid() == 1)
        return nand_migrate_pid1();

    // Don't use common option parser for these commands
    if (argc > 1) {
        if (!strcmp(argv[1], "gpio"))
            return gpio_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "reginfo"))
            return reginfo_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "watchdog"))
            return watchdog_cmd(argc - 1, argv + 1);
        else if (!strncmp(argv[1], "i2c", 3) || !strncmp(argv[1], "spi", 3))
            return i2cspi_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "upload"))
            return report_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "restore") || !strcmp(argv[1], "upgrade"))
            return upgrade_restore_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "nand-migrate"))
            return nand_migrate_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "printenv"))
            return cmd_printenv();
        else if (!strcmp(argv[1], "setenv"))
            return cmd_set_env(argc - 1, argv + 1);
        else if (!strcmp(argv[optind], "dmesg"))
            return dmesg();
        else if (!strcmp(argv[optind], "mtd-unlock"))
            return mtd_unlock_cmd();
        else if (!strcmp(argv[optind], "sensor"))
            return snstool_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "decoder"))
            return decoder_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "clocks") || !strcmp(argv[1], "freq"))
            return clocks_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "cpubench"))
            return cpubench_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "cryptobench"))
            return cryptobench_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "membw"))
            return membw_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "bootrom"))
            return bootrom_cmd(argc - 1, argv + 1);
        else if (!strcmp(argv[1], "sdcard"))
            return sdcard_cmd(argc - 1, argv + 1);
#ifdef __arm__
        else if (!strcmp(argv[1], "trace"))
            return ptrace_cmd(argc - 1, argv + 1);
#endif
    }

    const struct option long_options[] = {
        {"chip-name", no_argument, NULL, 'c'},
        {"help", no_argument, NULL, 'h'},
        {"sensor-name", no_argument, NULL, 's'},
        {"temp", no_argument, NULL, 't'},
        /* The eMMC backup's knobs; an MTD camera reads none of them. */
        {"backup-partitions", required_argument, NULL, 1001},
        {"backup-skip", required_argument, NULL, 1002},
        {"backup-max-partition", required_argument, NULL, 1003},
        {"backup-max-total", required_argument, NULL, 1004},
        {NULL, 0, NULL, 0}};

    static const char *opt_backup_partitions, *opt_backup_skip;
    static const char *opt_backup_max_partition, *opt_backup_max_total;

    int res;
    int option_index;

    while ((res = getopt_long_only(argc, argv, "chst", long_options,
                                   &option_index)) != -1) {
        switch (res) {
        case 1001:
            opt_backup_partitions = optarg;
            break;
        case 1002:
            opt_backup_skip = optarg;
            break;
        case 1003:
            opt_backup_max_partition = optarg;
            break;
        case 1004:
            opt_backup_max_total = optarg;
            break;
        case 'h':
            print_usage();
            return EXIT_SUCCESS;

        case '1':
        case 'c': {
            const char *chipname = getchipname();
            if (!chipname) {
                explain_unknown_chip();
                return EXIT_FAILURE;
            }
            puts(chipname);
            return EXIT_SUCCESS;
        }

        case '2':
        case 's': {
            const char *sensor = getsensoridentity();
            const char *vendor, *model, *control;
            if (!sensor && xm_hwid_sensor(&vendor, &model, &control)) {
                printf("%s_%s\n", model, control);
                return EXIT_SUCCESS;
            }
            if (!sensor) {
                if (!getchipname())
                    explain_unknown_chip();
                else
                    fprintf(stderr, "No sensor detected\n");
                return EXIT_FAILURE;
            }
            puts(sensor);
            return EXIT_SUCCESS;
        }

        case 't': {
            float temp = gethwtemp();
            if (isnan(temp)) {
                fprintf(stderr, "Temperature cannot be retrieved\n");
                return EXIT_FAILURE;
            }
            printf("%.2f\n", temp);
            return EXIT_SUCCESS;
        }

        case '0':

        default:
            printf("found unknown option\n");
            // fall through
        case '?':
            print_usage();
            return EXIT_FAILURE;
        }
    }

    if (argc > optind) {
        if (!strcmp(argv[optind], "backup")) {
            if (argv[optind + 1] == NULL) {
                print_usage();
                return EXIT_FAILURE;
            }
            emmc_opts emmc;
            emmc_opts_defaults(&emmc);
            if (opt_backup_partitions)
                emmc.include = opt_backup_partitions;
            if (opt_backup_skip)
                emmc.skip = opt_backup_skip;
            if (opt_backup_max_partition &&
                !emmc_parse_bytes(opt_backup_max_partition, &emmc.part_max)) {
                fprintf(stderr, "cannot read --backup-max-partition=%s\n",
                        opt_backup_max_partition);
                return EXIT_FAILURE;
            }
            if (opt_backup_max_total &&
                !emmc_parse_bytes(opt_backup_max_total, &emmc.total_max)) {
                fprintf(stderr, "cannot read --backup-max-total=%s\n",
                        opt_backup_max_total);
                return EXIT_FAILURE;
            }
            return backup_with_yaml(argv[optind + 1], &emmc);

        } else {
            printf("found unknown command: %s\n\n", argv[optind]);
            print_usage();
            return EXIT_FAILURE;
        }
    }

    cJSON *yaml = build_yaml();
    if (!yaml)
        return EXIT_FAILURE;
    char *string = cYAML_Print(yaml);
    printf("%s", string);
    free(string);
    cJSON_Delete(yaml);

    return EXIT_SUCCESS;
}
