#ifndef HAL_DIE_ID_H
#define HAL_DIE_ID_H

#include <stdbool.h>
#include <stddef.h>

/* An OTP row that is unfused, locked or unbacked reads all-zeroes or all-ones,
 * and a partially fused one reads a mixture of the two -- as does a V4 die-ID
 * block on a part that never had one fused, which the trailing-zero strip above
 * leaves as a string of zeroes rather than rejecting.
 *
 * None of those is an identity, and callers turn this string into a MAC
 * address: handing one out would give every board in a fleet the same address.
 * Rejecting on the digits rather than on whole words keeps the partially fused
 * mixture out too, while still accepting a legitimate id that contains a zero
 * word.
 */
bool die_id_is_usable(const char *id);
/* The bytes in hex, if they fit and are an ID. */
bool die_id_from_bytes(char *buf, size_t len, const unsigned char *id,
                       size_t n);

#endif /* HAL_DIE_ID_H */
