#ifndef HAL_INGENIC_H
#define HAL_INGENIC_H

#include <stdbool.h>
#include <stddef.h>

#define T10 0x10
#define T20 0x20
#define T21 0x21
#define T23 0x23
#define T30 0x30
#define T31 0x31
#define T40 0x40
#define T41 0x41

bool ingenic_detect_cpu(char *chip_name);
bool ingenic_get_chip_id(char *buf, size_t len);
unsigned long ingenic_totalmem(unsigned long *media_mem);
void setup_hal_ingenic();

#endif /* HAL_INGENIC_H */
