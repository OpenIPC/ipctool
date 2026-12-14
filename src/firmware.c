#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dirent.h>
#include <linux/limits.h>
#include <sys/types.h>
#include <unistd.h>

#include "cjson/cJSON.h"
#include "cjson/cYAML.h"

#include "chipid.h"
#include "firmware.h"
#include "hal/common.h"
#include "tools.h"
#include "uboot.h"

/* The process with `dev` open, or -1. */
static pid_t pid_holding(const char *dev) {
    DIR *proc = opendir("/proc");
    if (!proc)
        return -1;

    pid_t found = -1, self = getpid();
    struct dirent *p;
    while (found < 0 && (p = readdir(proc))) {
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
            char link[sizeof(path) + sizeof(f->d_name)], target[64];
            snprintf(link, sizeof(link), "%s/%s", path, f->d_name);
            ssize_t len = readlink(link, target, sizeof(target) - 1);
            if (len <= 0)
                continue;
            target[len] = '\0';
            if (!strcmp(target, dev)) {
                found = pid;
                break;
            }
        }
        closedir(fds);
    }
    closedir(proc);
    return found;
}

static void get_god_app(cJSON *j_inner) {
    char sname[1024];
    pid_t godpid = -1;

    /* The encoder does the work on a GM812x, so the busiest process can be
     * anything else: TRENDnet's P2P helper, on the TV-IP862IC (#321). The
     * video pipeline is the process that holds the DVR encoder open. */
    if (!strcmp(getchipvendor(), VENDOR_GM))
        godpid = pid_holding("/dev/dvr_enc");
    // It may be gone by now, and then the busiest process is the answer
    if ((godpid > 0 && get_pid_cmdline(godpid, sname)) ||
        ((godpid = get_god_pid(NULL, 0)) > 0 && get_pid_cmdline(godpid, sname)))
        ADD_PARAM("main-app", sname);
}

static void get_kernel_version(cJSON *j_inner) {
    FILE *fp = fopen("/proc/version", "r");
    if (!fp)
        return;

    char line[1020];
    if (!fgets(line, sizeof(line), fp))
        return;
    fclose(fp);

    const char *build = "";
    char *pound = strchr(line, '#');
    if (pound) {
        char *buildstr = strchr(pound, ' ');
        if (buildstr) {
            char *end = strchr(buildstr, '\n');
            if (end)
                *end = 0;
            build = buildstr + 1;
        }
    }

    char *ptr, *toolchain = NULL;
    int pars = 0, group = 0;
    for (ptr = line; *ptr; ptr++) {
        if (*ptr == '(') {
            pars++;
            if (group == 1 && pars == 1) {
                toolchain = ptr + 1;
            }
        } else if (*ptr == ')') {
            pars--;
            if (pars == 0) {
                group++;
                if (group == 2) {
                    *ptr = 0;
                    break;
                }
            }
        }
    }

    char *version = line;
    int spaces = 0;
    for (ptr = line; *ptr; ptr++) {
        if (*ptr == ' ') {
            spaces++;
            if (spaces == 2) {
                version = ptr + 1;
            } else if (spaces == 3) {
                *ptr = 0;
                break;
            }
        }
    }
    ADD_PARAM_FMT("kernel", "%s (%s)", version, build);
    if (toolchain)
        ADD_PARAM("toolchain", toolchain);
}

static void get_libc(cJSON *j_inner) {
    char buf[PATH_MAX] = {0};

    if (readlink("/lib/libc.so.0", buf, sizeof(buf)) == -1)
        return;

    if (!strncmp(buf, "libuClibc-", 10)) {
        char *ver = buf + 10;
        for (char *ptr = ver + strlen(ver) - 1; ptr != ver; ptr--) {
            if (*ptr == '.') {
                *ptr = 0;
                break;
            }
        }
        ADD_PARAM_FMT("libc", "uClibc %s", ver);
    }
}

cJSON *detect_firmare() {
    cJSON *j_inner = cJSON_CreateObject();

    const char *uver = uboot_env_get_param("ver");
    if (uver) {
        const char *stver = strchr(uver, ' ');
        if (stver && *(stver + 1)) {
            ADD_PARAM("u-boot", stver + 1);
        }
    }

    get_kernel_version(j_inner);
    get_libc(j_inner);
    if (hal_firmware_props)
        hal_firmware_props(j_inner);
    get_god_app(j_inner);

    return j_inner;
}
