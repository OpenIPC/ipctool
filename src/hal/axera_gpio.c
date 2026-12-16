#include "hal/axera_gpio.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "chipid.h"
#include "hal/axera.h"
#include "ipchw.h"
#include "tools.h"

static const uint32_t banks[] = {0x04800000, 0x04801000, 0x06000000,
                                 0x06001000};

bool axera_gpio_supported(void) { return chip_generation == AXERA_AX620E; }

bool axera_gpio_valid(int gpio) {
    if (!axera_gpio_supported() || gpio < 0 || gpio >= AX_GPIO_NLINES)
        return false;
    ipchw_padmux_t row;
    return ipchw_padmux_by_pad(gpio, &row, 1) > 0;
}

uint32_t axera_gpio_bank(int gpio) {
    return axera_gpio_valid(gpio) ? banks[gpio / 32] : 0;
}

uint32_t axera_gpio_reg(int gpio) {
    return axera_gpio_valid(gpio) ? banks[gpio / 32] + 4u * (gpio % 32 + 1) : 0;
}

bool axera_gpio_read(int gpio, bool *output, bool *level) {
    uint32_t v;
    if (!axera_gpio_valid(gpio) || !mem_reg(axera_gpio_reg(gpio), &v, OP_READ))
        return false;
    *output = (v & AX_GPIO_DDR) != 0;
    if (*output) {
        *level = (v & AX_GPIO_DR) != 0;
        return true;
    }
    if (!mem_reg(banks[gpio / 32] + AX_GPIO_EXT_PORTA, &v, OP_READ))
        return false;
    *level = (v >> (gpio % 32)) & 1;
    return true;
}

bool axera_gpio_write(int gpio, bool level) {
    uint32_t v;
    if (!axera_gpio_valid(gpio) || !mem_reg(axera_gpio_reg(gpio), &v, OP_READ))
        return false;
    v = (level ? v | AX_GPIO_DR : v & ~AX_GPIO_DR) | AX_GPIO_DDR;
    return mem_reg(axera_gpio_reg(gpio), &v, OP_WRITE);
}

static const char *root = "";
static char owners[AX_GPIO_NLINES][64];
static bool owners_read;
static uint32_t phandles[sizeof banks / sizeof *banks];
static struct {
    uint32_t phandle, cells;
} ctrls[64];
static size_t nctrls;

void axera_gpio_set_root(const char *dir) {
    root = dir ? dir : "";
    owners_read = false;
}

static void set_owner(int gpio, const char *name) {
    if (gpio >= 0 && gpio < AX_GPIO_NLINES && !owners[gpio][0])
        snprintf(owners[gpio], sizeof owners[gpio], "%.63s", name);
}

static void read_gpiolib_owners(void) {
    char path[256];
    snprintf(path, sizeof path, "%s/sys/kernel/debug/gpio", root);
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        int gpio;
        const char *bar = strchr(line, '|');
        char consumer[128];
        if (sscanf(line, " gpio-%d", &gpio) != 1 || !bar ||
            sscanf(bar + 1, "%127[^)]", consumer) != 1)
            continue;
        size_t n = strlen(consumer);
        while (n > 0 && consumer[n - 1] == ' ')
            consumer[--n] = '\0';
        if (n > 0 && strcmp(consumer, "sysfs") != 0)
            set_owner(gpio, consumer);
    }
    fclose(f);
}

static bool read_u32(const char *path, uint32_t *v) {
    unsigned char b[4];
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    bool ok = fread(b, 1, 4, f) == 4;
    fclose(f);
    *v = (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 |
         b[3];
    return ok;
}

static bool node_enabled(const char *dir) {
    char path[512], status[16] = "";
    snprintf(path, sizeof path, "%s/status", dir);
    FILE *f = fopen(path, "rb");
    if (!f)
        return true;
    size_t n = fread(status, 1, sizeof status - 1, f);
    fclose(f);
    status[n] = '\0';
    return !strcmp(status, "okay") || !strcmp(status, "ok");
}

static bool gpio_property(const char *name) {
    size_t n = strlen(name);
    return !strcmp(name, "gpios") || !strcmp(name, "gpio") ||
           (n > 5 && !strcmp(name + n - 5, "-gpio")) ||
           (n > 6 && !strcmp(name + n - 6, "-gpios"));
}

static bool ctrl_cells(uint32_t ph, uint32_t *cells) {
    for (size_t i = 0; i < nctrls; i++)
        if (ctrls[i].phandle == ph) {
            *cells = ctrls[i].cells;
            return true;
        }
    return false;
}

static uint32_t be32(const unsigned char *p) {
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
           p[3];
}

/* pass 0 learns every GPIO controller's phandle and #gpio-cells, pass 1
 * reads the properties that point at the Axera banks. */
static void dt_walk(const char *dir, int depth, int pass) {
    if (depth > 16 || (pass == 1 && !node_enabled(dir)))
        return;
    const char *node = strrchr(dir, '/');
    node = node ? node + 1 : dir;
    unsigned long addr;
    char path[512];
    uint32_t ph, cells;
    snprintf(path, sizeof path, "%s/gpio-controller", dir);
    if (pass == 0 && nctrls < sizeof ctrls / sizeof *ctrls &&
        !access(path, F_OK)) {
        snprintf(path, sizeof path, "%s/phandle", dir);
        bool have = read_u32(path, &ph);
        snprintf(path, sizeof path, "%s/#gpio-cells", dir);
        if (have && read_u32(path, &cells)) {
            ctrls[nctrls].phandle = ph;
            ctrls[nctrls++].cells = cells;
        }
    }
    if (pass == 0 && sscanf(node, "gpio@%lx", &addr) == 1) {
        for (size_t b = 0; b < sizeof banks / sizeof *banks; b++) {
            snprintf(path, sizeof path, "%s/phandle", dir);
            if (addr == banks[b] && !read_u32(path, &phandles[b]))
                phandles[b] = 0;
        }
    }
    DIR *d = opendir(dir);
    if (!d)
        return;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.')
            continue;
        snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            dt_walk(path, depth + 1, pass);
            continue;
        }
        if (pass == 0 || !gpio_property(e->d_name))
            continue;
        if (st.st_size <= 0 || st.st_size > 4096)
            continue;
        FILE *f = fopen(path, "rb");
        if (!f)
            continue;
        unsigned char prop[4096];
        size_t n = fread(prop, 1, (size_t)st.st_size, f);
        fclose(f);
        for (size_t i = 0; i + 4 <= n;) {
            ph = be32(prop + i);
            if (!ph) {
                i += 4;
                continue;
            }
            if (!ctrl_cells(ph, &cells) || cells < 1 ||
                i + 4 * (1 + cells) > n)
                break;
            uint32_t line = be32(prop + i + 4);
            for (size_t b = 0; b < sizeof banks / sizeof *banks; b++) {
                if (ph != phandles[b] || line >= 32)
                    continue;
                char name[160];
                snprintf(name, sizeof name, "%s %s", node, e->d_name);
                set_owner((int)(32 * b + line), name);
            }
            i += 4 * (1 + cells);
        }
    }
    closedir(d);
}

static void read_owners(void) {
    memset(owners, 0, sizeof owners);
    memset(phandles, 0, sizeof phandles);
    nctrls = 0;
    read_gpiolib_owners();
    char dt[256];
    snprintf(dt, sizeof dt, "%s/proc/device-tree", root);
    dt_walk(dt, 0, 0);
    dt_walk(dt, 0, 1);
    owners_read = true;
}

bool axera_gpio_owner(int gpio, char *who, size_t len) {
    if (gpio < 0 || gpio >= AX_GPIO_NLINES)
        return false;
    if (!owners_read)
        read_owners();
    if (!owners[gpio][0])
        return false;
    if (len)
        snprintf(who, len, "%s", owners[gpio]);
    return true;
}
