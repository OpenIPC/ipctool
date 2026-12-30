#ifndef HAL_REALTEK_H
#define HAL_REALTEK_H

#include <stdbool.h>

#define VENDOR_REALTEK "Realtek"

bool rts3903_detect_cpu(char *chip_name);
void realtek_setup_hal();

#endif /* HAL_REALTEK_H */
