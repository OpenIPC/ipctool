#ifndef HAL_DIE_ID_H
#define HAL_DIE_ID_H

#include <stdbool.h>
#include <stddef.h>

/* False for an ID of nothing but the digits 0 and f: a block that is unfused,
 * locked or unbacked reads all zeroes or all ones, and a partly fused one a
 * mixture of the two. Callers turn an ID into a MAC address, and handing one of
 * those out would give every board in a fleet the same one. */
bool die_id_is_usable(const char *id);
/* The bytes in hex, if they fit and are an ID. */
bool die_id_from_bytes(char *buf, size_t len, const unsigned char *id,
                       size_t n);

#endif /* HAL_DIE_ID_H */
