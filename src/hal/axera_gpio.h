#ifndef HAL_AXERA_GPIO_H
#define HAL_AXERA_GPIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The AX620E's four GPIO controllers, 32 lines each, numbered as Linux
 * numbers them: GPIO 32 * bank + line. Each line has its own register at
 * bank + 4 * (line + 1), bit 0 the driven level and bit 1 the direction
 * (1: output); an input's level is bit `line` of bank + 0x8C. */
#define AX_GPIO_NLINES 128
#define AX_GPIO_DR (1u << 0)
#define AX_GPIO_DDR (1u << 1)
#define AX_GPIO_EXT_PORTA 0x8C

bool axera_gpio_supported(void);
bool axera_gpio_valid(int gpio);
uint32_t axera_gpio_bank(int gpio);
uint32_t axera_gpio_reg(int gpio);

/* Level and direction set in one write, so the pin never drives the old
 * level first. Serialise callers: mem_reg() is single-threaded. */
bool axera_gpio_read(int gpio, bool *output, bool *level);
bool axera_gpio_write(int gpio, bool level);

/* Who in the kernel holds `gpio`: debugfs gpio when mounted, and the
 * *-gpio(s) properties of the enabled device-tree nodes (the boot flash's
 * chip select, an I2C bus's recovery lines, LEDs and keys). */
bool axera_gpio_owner(int gpio, char *who, size_t len);

/* A directory standing in for / in axera_gpio_owner(). A test seam. */
void axera_gpio_set_root(const char *root);

#endif /* HAL_AXERA_GPIO_H */
