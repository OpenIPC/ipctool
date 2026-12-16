#ifndef HAL_AXERA_PADMUX_TYPES_H
#define HAL_AXERA_PADMUX_TYPES_H

#include <stdint.h>

#include "padmux_names.h"

/* The shape of the generated tables in axera_padmux.h: a pad's register
 * offset and Linux GPIO number (-1 for none), and one row per (pad,
 * selector) grouped by pad. `name` is an offset into padmux_names. */
typedef const struct {
    uint32_t offset;
    int8_t gpio;
} ax_pad_t;

typedef const struct {
    uint8_t pad;
    uint8_t sel;
    uint16_t name;
} ax_func_t;

#endif /* HAL_AXERA_PADMUX_TYPES_H */
