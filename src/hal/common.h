#ifndef HAL_COMMON_H
#define HAL_COMMON_H

#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/ioctl.h>
#include <sys/ioctl.h>

#include "cjson/cJSON.h"
#include "hal/allwinner.h"
#include "hal/ambarella.h"
#include "hal/anyka.h"
#include "hal/axera.h"
#include "hal/bcm.h"
#include "hal/fh.h"
#include "hal/gm.h"
#include "hal/goke.h"
#include "hal/hisi/hal_hisi.h"
#include "hal/ingenic.h"
#include "hal/novatek.h"
#include "hal/rockchip.h"
#include "hal/sstar.h"
#include "hal/tegra.h"
#include "hal/xilinx.h"
#include "hal/xm.h"

#define SPI_CPHA 0x01
#define SPI_CPOL 0x02
#define SPI_MODE_3 (SPI_CPOL | SPI_CPHA)
#define SPI_CS_HIGH 0x04
#define SPI_LSB_FIRST 0x08

#define SPI_IOC_MAGIC 'k'
#define SPI_IOC_WR_MODE _IOW(SPI_IOC_MAGIC, 1, __u8)
#define SPI_IOC_WR_BITS_PER_WORD _IOW(SPI_IOC_MAGIC, 3, __u8)
#define SPI_IOC_WR_MAX_SPEED_HZ _IOW(SPI_IOC_MAGIC, 4, __u32)

struct spi_ioc_transfer {
    __u64 tx_buf;
    __u64 rx_buf;

    __u32 len;
    __u32 speed_hz;

    __u16 delay_usecs;
    __u8 bits_per_word;
    __u8 cs_change;
    __u32 pad;
};

#define SPI_MSGSIZE(N)                                                         \
    ((((N) * (sizeof(struct spi_ioc_transfer))) < (1 << _IOC_SIZEBITS))        \
         ? ((N) * (sizeof(struct spi_ioc_transfer)))                           \
         : 0)
#define SPI_IOC_MESSAGE(N) _IOW(SPI_IOC_MAGIC, 0, char[SPI_MSGSIZE(N)])

enum SENSORS {
    SENSOR_ONSEMI = 1,
    SENSOR_SOI,
    SENSOR_SONY,
    SENSOR_SMARTSENS,
    SENSOR_OMNIVISION,
    SENSOR_BRIGATES,
    SENSOR_GALAXYCORE,
    SENSOR_SUPERPIX,
    SENSOR_TECHPOINT,
    SENSOR_IMAGEDESIGN,
    SENSOR_VISEMI,
    SENSOR_CVSENS,
    SENSOR_PRIMESENSOR,
    SENSOR_BYD,
};

typedef struct {
    int sensor_type;
    unsigned char *addrs;
} sensor_addr_t;

extern int i2c_adapter_nr;
/* The i2c buses a board family carries sensors on, -1-terminated, for SoCs
 * with more than one sensor interface. NULL (the default) means one sensor:
 * the report stops at the first hit, as it always has. Only set it where
 * open_i2c_sensor_fd() opens /dev/i2c-<i2c_adapter_nr> as asked, or the
 * sweep would find one sensor on every number it tries. */
extern const int *hal_sensor_buses;
/* Per port of hal_sensor_buses, where two ports share a bus and only the
 * address tells them apart: the one address of possible_i2c_addrs the port's
 * sensor answers at (only), or the one it leaves to another port (skip); 0
 * for no such limit. NULL (the default) leaves every port to
 * possible_i2c_addrs. addrs, where set, is probed instead of
 * possible_i2c_addrs, and clock_on is run before the port is probed: false
 * where the port's sensor cannot have a clock, and it is then not probed. */
typedef struct {
    unsigned char only, skip;
    sensor_addr_t *addrs;
    bool (*clock_on)(void);
} sensor_port_addr_t;
extern const sensor_port_addr_t *hal_sensor_port_addrs;
extern sensor_addr_t *possible_i2c_addrs;

typedef int (*read_register_t)(int fd, unsigned char i2c_addr,
                               unsigned int reg_addr, unsigned int reg_width,
                               unsigned int data_width);
typedef int (*write_register_t)(int fd, unsigned char i2c_addr,
                                unsigned int reg_addr, unsigned int reg_width,
                                unsigned int data, unsigned int data_width);

extern int (*open_i2c_sensor_fd)();
extern int (*open_spi_sensor_fd)();
extern bool (*close_sensor_fd)(int fd);
extern int (*i2c_change_addr)(int fd, unsigned char addr);
extern read_register_t i2c_read_register;
extern read_register_t spi_read_register;
extern write_register_t i2c_write_register;
extern write_register_t spi_write_register;
extern float (*hal_temperature)();
/* mem_reg() for a sequence that a failed read, 0, ends by itself */
uint32_t reg_rd(uint32_t addr);
void reg_wr(uint32_t addr, uint32_t val);
/* thermal_zone0, whose millidegrees are the sysfs ABI, or NAN */
float thermal_zone_temp(void);
extern bool (*hal_die_id)(char *buf, size_t len);
extern void (*hal_cleanup)();

/* Put the sensor in a state where it can answer a probe, where that takes
 * doing. Ingenic gates the sensor's clock, and whoever had the pipeline up
 * last may well have gated it off again on the way down — so this has to run
 * before every probe, not once per process. NULL where nothing is needed. */
extern void (*hal_enable_sensor_clock)();

#ifndef STANDALONE_LIBRARY
extern void (*hal_detect_ethernet)(cJSON *handle);
extern unsigned long (*hal_totalmem)(unsigned long *media_mem);
extern const char *(*hal_fmc_mode)(void);
extern void (*hal_chip_properties)(cJSON *root);
extern void (*hal_firmware_props)(cJSON *root);
#endif

void setup_hal_fallback();

int universal_open_sensor_fd(const char *dev_name);
bool universal_close_sensor_fd(int fd);

int dummy_sensor_i2c_change_addr(int fd, unsigned char addr);
int i2c_change_plain_addr(int fd, unsigned char addr);
int i2c_changenshift_addr(int fd, unsigned char addr);
int universal_i2c_write_register(int fd, unsigned char i2c_addr,
                                 unsigned int reg_addr, unsigned int reg_width,
                                 unsigned int data, unsigned int data_width);
int universal_i2c_read_register(int fd, unsigned char i2c_addr,
                                unsigned int reg_addr, unsigned int reg_width,
                                unsigned int data_width);
unsigned int sony_i2c_to_spi(unsigned int reg_addr);

unsigned long kernel_mem();
void hal_ram(unsigned long *media_mem, uint32_t *total_mem);
uint32_t rounded_num(uint32_t n);

#endif /* HAL_COMMON_H */
