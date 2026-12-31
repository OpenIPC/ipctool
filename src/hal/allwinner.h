#ifndef HAL_ALLWINNER_H
#define HAL_ALLWINNER_H

#include <stdbool.h>
#include <stddef.h>

bool allwinner_detect_cpu();
unsigned long allwinner_totalmem(unsigned long *media_mem);
bool allwinner_get_die_id(char *buf, size_t len);
void allwinner_setup_hal();

#endif /* HAL_ALLWINNER_H */
