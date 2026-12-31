#include "hal/die_id.h"

#include <stdio.h>
#include <string.h>

bool die_id_is_usable(const char *id) { return id[strspn(id, "0fF")] != 0; }

bool die_id_from_bytes(char *buf, size_t len, const unsigned char *id,
                       size_t n) {
    if (len < 2 * n + 1)
        return false;
    for (size_t i = 0; i < n; i++)
        sprintf(buf + 2 * i, "%02x", id[i]);
    return die_id_is_usable(buf);
}
