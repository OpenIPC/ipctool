#include "upgrade_env.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The word of `s` that starts with `key` (at the start or after a space),
 * or NULL. */
static const char *find_word(const char *s, const char *key) {
    for (const char *p = s; (p = strstr(p, key)); p++)
        if (p == s || p[-1] == ' ')
            return p;
    return NULL;
}

static size_t word_len(const char *w) { return strcspn(w, " "); }

bool upgrade_mtd_id_value(const char *w, char *id, size_t idsz) {
    if (!w)
        return false;
    size_t n = strcspn(w, ": ");
    if (!n || w[n] != ':' || memchr(w, '$', n) || n >= idsz)
        return false;
    memcpy(id, w, n);
    id[n] = '\0';
    return true;
}

bool upgrade_bootargs_mtdparts_is_var(const char *bootargs) {
    const char *w = bootargs ? find_word(bootargs, "mtdparts=") : NULL;
    if (!w)
        return false;
    // Only the variable upgrade sets: a reference to any other would leave
    // the kernel the old partitions while root= moved on
    w += strlen("mtdparts=");
    size_t n = word_len(w);
    return (n == 11 && !strncmp(w, "${mtdparts}", 11)) ||
           (n == 9 && !strncmp(w, "$mtdparts", 9));
}

bool upgrade_mtd_id(const char *bootargs, char *id, size_t idsz) {
    const char *w = bootargs ? find_word(bootargs, "mtdparts=") : NULL;
    if (!w)
        return false;
    w += strlen("mtdparts=");
    size_t n = strcspn(w, ": ");
    if (!n || w[n] != ':' || memchr(w, '$', n) || n >= idsz)
        return false;
    memcpy(id, w, n);
    id[n] = '\0';
    return true;
}

bool upgrade_bootargs(const char *old, int root_idx, const char *mtdparts,
                      char *out, size_t outsz) {
    char id[64];
    bool var = upgrade_bootargs_mtdparts_is_var(old);
    if (!old || (root_idx >= 0 && !find_word(old, "root=")) ||
        (!var && !upgrade_mtd_id(old, id, sizeof(id))))
        return false;

    size_t used = 0;
    const char *p = old;
    while (*p) {
        if (*p == ' ') {
            if (used + 1 >= outsz)
                return false;
            out[used++] = *p++;
            continue;
        }
        size_t n = word_len(p);
        int w;
        if (root_idx >= 0 && !strncmp(p, "root=", 5))
            w = snprintf(out + used, outsz - used, "root=/dev/mtdblock%d",
                         root_idx);
        else if (!strncmp(p, "mtdparts=", 9) && !var)
            w = snprintf(out + used, outsz - used, "mtdparts=%s", mtdparts);
        else
            w = snprintf(out + used, outsz - used, "%.*s", (int)n, p);
        if (w < 0 || (size_t)w >= outsz - used)
            return false;
        used += w;
        p += n;
    }
    out[used] = '\0';
    return true;
}

/* The one "sf read <addr> <off> <size>" of `s`: its offset and size, and
 * where the address ends and the rest of the line begins. */
static bool find_read(const char *s, uint32_t *off, uint32_t *size,
                      const char **addr_end, const char **rest) {
    if (!s)
        return false;
    const char *rd = strstr(s, "sf read ");
    if (!rd || strstr(rd + 1, "sf read "))
        return false;

    // The load address stays, a number or a variable
    const char *p = rd + strlen("sf read ");
    size_t alen = strcspn(p, " ;");
    if (!alen || p[alen] != ' ')
        return false;
    *addr_end = p + alen;
    char *end;
    p = *addr_end + 1;
    *off = strtoul(p, &end, 16);
    if (end == p || *end != ' ')
        return false;
    p = end + 1;
    *size = strtoul(p, &end, 16);
    if (end == p)
        return false;
    *rest = end;
    return true;
}

bool upgrade_bootcmd(const char *old, uint32_t off, uint32_t size, char *out,
                     size_t outsz) {
    uint32_t old_off, old_size;
    const char *addr_end, *rest;
    if (!find_read(old, &old_off, &old_size, &addr_end, &rest))
        return false;
    int w = snprintf(out, outsz, "%.*s 0x%x 0x%x%s", (int)(addr_end - old), old,
                     off, size, rest);
    return w >= 0 && (size_t)w < outsz;
}

bool upgrade_bootcmd_split(const char *old, const char *kernaddr, uint32_t off,
                           uint32_t need, char *out, size_t outsz) {
    if (!old)
        return false;
    uint32_t old_off, old_size;
    const char *addr_end, *rest;
    if (find_read(old, &old_off, &old_size, &addr_end, &rest)) {
        if (old_off != off)
            return false;
        if (old_size < need)
            return upgrade_bootcmd(old, off, need, out, outsz);
    } else {
        char *end;
        if (strcmp(old, "run bootflash") || !kernaddr ||
            strtoul(kernaddr, &end, 16) != off || end == kernaddr || *end)
            return false;
    }
    int w = snprintf(out, outsz, "%s", old);
    return w >= 0 && (size_t)w < outsz;
}

#define SPLIT_BLOCK 0x10000u

bool upgrade_split_image(const void *data, size_t len, uint32_t *kernel,
                         uint32_t *end) {
    const uint8_t *d = data;
    // More than any NOR here holds, and small enough for the sums below
    if (len < 64 || len > 0x10000000 || memcmp(d, "\x27\x05\x19\x56", 4))
        return false;
    uint32_t ksize = (uint32_t)d[12] << 24 | d[13] << 16 | d[14] << 8 | d[15];
    if (!ksize || ksize > len - 64)
        return false;
    uint32_t sq = (64 + ksize + SPLIT_BLOCK - 1) / SPLIT_BLOCK * SPLIT_BLOCK;
    if (sq > len || len - sq < 96 || memcmp(d + sq, "hsqs", 4))
        return false;
    // bytes_used, 64 bits little-endian
    const uint8_t *u = d + sq + 40;
    uint32_t used = (uint32_t)u[3] << 24 | u[2] << 16 | u[1] << 8 | u[0];
    if (u[4] | u[5] | u[6] | u[7] || !used || used > len - sq)
        return false;
    *kernel = sq;
    *end = sq + (used + SPLIT_BLOCK - 1) / SPLIT_BLOCK * SPLIT_BLOCK;
    return len <= *end;
}
