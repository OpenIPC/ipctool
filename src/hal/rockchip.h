#ifndef HAL_ROCKCHIP_H
#define HAL_ROCKCHIP_H

#include <stdbool.h>
#include <stddef.h>

#define RV1106 0x1106
#define RV1109 0x1109
#define RV1126 0x1126

bool rockchip_detect_cpu(char *chip_name);
unsigned long rockchip_totalmem(unsigned long *media_mem);
bool rockchip_get_die_id(char *buf, size_t len);
void rockchip_setup_hal();
#ifndef STANDALONE_LIBRARY
bool rockchip_bound_imx415(int *bus, unsigned *addr, bool *suspended);
#endif

#endif /* HAL_ROCKCHIP_H */
