#include "hal/axera.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "chipid.h"
#include "hal/common.h"
#include "hal/die_id.h"
#include "tools.h"

static unsigned char sony_addrs[] = {0x34, 0};
static unsigned char ssens_addrs[] = {0x60, 0};
static unsigned char omni_addrs[] = {0x6c, 0};

static sensor_addr_t axera_possible_i2c_addrs[] = {
    {SENSOR_SONY, sony_addrs},
    {SENSOR_SMARTSENS, ssens_addrs},
    {SENSOR_OMNIVISION, omni_addrs},
    {0, NULL}};

/*
 * AX620E family (AX620Q, AX630C, AX620QX, ...): the model is fused at the
 * factory. The SDK's BL1 (boot/bl1/board/board.c get_misc_info()) reads
 * eFuse block 2 (CHIP_BOND_BLK) and takes bits 31:24 as the chip type,
 * Hamming(7,4)-encoded; store_chip_type() decodes it, turns 0 (an unfused
 * part) into AX630C and writes the result to COMMON_SYS_GLB DUMMY_SW9.
 * efuse_read() (boot/bl1/driver/secure/efuse_drv.c) is a plain load of the
 * controller's shadow register, EFSC0_BASE + EFSC_SHADOW_0 + blk * 4, with
 * no read sequence, so /dev/mem sees the same word BL1 does.
 */
#define AX620E_EFSC0_SHADOW_BLK2 (0x02200000 + 0x58 + 2 * 4)
#define AX620E_DUMMY_SW9 (0x02340000 + 0x220)

/* boot/bl1/board/include/boot_mode.h chip_type_e. Inline arrays, not
 * pointers: a pointer table costs a relocation per entry in ipcinfo. */
static const char ax620e_names[][10] = {
    "ax620e", "ax620q",  "ax620qx", "ax620v200", "ax630c",
    "ax631", "ax620qz", "ax620qp", "ax620qe",   "ax620qf",
};
#define AX630C_CHIP 4

/*
 * AX620U family (AX620U, AX620A, AX620D): the stock firmware's own
 * ax_hwinfo.ko (ax_chip_type_proc_show(), /proc/ax_proc/chip_type) names
 * the part from two registers. ax_sys.ko's ax_ddr_bits_read() is bit 24 of
 * the DDR controller's 0x00102068: clear on AX620U, set on the parts with
 * the wider DDR bus. Those are AX620D when every bit of 0x191800 is set in
 * the bond option register 0x0222001C, AX620A otherwise. 0x00102068 is a
 * setting the SPL programs for the board's DRAM (0x00010000 on a stock
 * AX620U), not a fuse, but it is the vendor's own test.
 */
#define AX620U_DDRMC_2068 0x00102068
#define AX620U_DDR_BITS (1u << 24)
#define AX620U_BOND_OPT 0x0222001C
#define AX620U_BOND_AX620D 0x00191800

/* hanming_decode_74() from board.c: bits 6:3 carry the type, bits 2:0 the
 * parity; a single flipped bit is corrected the way BL1 corrects it. The
 * code is systematic, so on a clean fuse the type is bits 6:3 verbatim, and
 * that is all ipcinfo, held to its size budget, reads; ipctool corrects. */
static int axera_hamming74_decode(uint8_t code) {
#ifndef STANDALONE_LIBRARY
    /* column[bit] is the syndrome a flip of that bit gives */
    static const uint8_t column[7] = {1, 2, 4, 3, 5, 6, 7};
    uint8_t syndrome = 0;
    int bit;

    for (bit = 0; bit < 7; bit++)
        if (code & (1 << bit))
            syndrome ^= column[bit];
    /* syndromes 3, 5, 6, 7 name data bits 3..6; 1, 2, 4 are parity */
    if (syndrome & (syndrome - 1))
        code ^= 1 << (syndrome == 3 ? 3 : syndrome - 1);
#endif
    return (code >> 3) & 0x0f;
}

/* The eFuse decides; DUMMY_SW9 only answers when the eFuse word reads 0,
 * which is also what a shadow register closed to the normal world looks
 * like. Both 0 is an unfused part, which BL1 boots as AX630C. */
static const char *axera_ax620e_name(uint32_t efuse_blk2, uint32_t dummy_sw9) {
    uint8_t code = efuse_blk2 >> 24;
    int type;

    if (code)
        type = axera_hamming74_decode(code);
    else if (dummy_sw9 && dummy_sw9 < ARRCNT(ax620e_names))
        type = dummy_sw9;
    else
        type = 0;
    if (!type)
        type = AX630C_CHIP;
    /* A type the SDK does not list is named by its family, entry 0. */
    return ax620e_names[type < (int)ARRCNT(ax620e_names) ? type : 0];
}

static const char *axera_ax620u_name(uint32_t ddrmc_2068, uint32_t bond_opt) {
    if (!(ddrmc_2068 & AX620U_DDR_BITS))
        return "ax620u";
    if ((bond_opt & AX620U_BOND_AX620D) == AX620U_BOND_AX620D)
        return "ax620d";
    return "ax620a";
}

/* Names the part from its registers. Without /dev/mem (mem_reg fails for
 * both words alike) the family name is the answer: AX620U's rule gives it
 * for the zeros left unread, AX620E's needs the check. The sensor bus is the
 * one the boards' own devicetrees and sensor libraries use: AX620U's on i2c8
 * (OS04A10 at 0x36 on the JFtech A8 board), AX620E's on i2c6 (SC450AI at
 * 0x30 on the Xiongmai IVG-A6, i2c@4856000); the fallback opener takes the
 * number, so the sweep in sensors.c still reaches the other buses. */
static bool axera_identify(char *chip_name, bool e) {
    static const uint32_t regs[2][2] = {
        {AX620U_DDRMC_2068, AX620U_BOND_OPT},
        {AX620E_EFSC0_SHADOW_BLK2, AX620E_DUMMY_SW9}};
    uint32_t a = 0, b = 0;
    bool read = mem_reg(regs[e][0], &a, OP_READ);

    mem_reg(regs[e][1], &b, OP_READ);
    chip_generation = e ? AXERA_AX620E : AXERA_AX620U;
    i2c_adapter_nr = e ? 6 : 8;
    strcpy(chip_name, !e     ? axera_ax620u_name(a, b)
                      : read ? axera_ax620e_name(a, b)
                             : ax620e_names[0]);
    return true;
}

/*
 * The root compatible only says which family's register map this is
 * ("axera,ax620e", or "axera,ax620x" on AX620U) -- every AX620E-family part
 * says "axera,ax620e" -- so it gates the register reads and the registers
 * name the part. The property is a list of NUL-separated strings and a
 * board string usually comes first ("xm,ipc", "axera,ax620e"). Read with
 * open/read, which ipcinfo already imports, rather than stdio's fread.
 */
bool axera_detect_cpu(char *chip_name) {
    char compat[512];
    int fd = open("/proc/device-tree/compatible", O_RDONLY), len;
    const char *c;

    if (fd < 0)
        return false;
    len = read(fd, compat, sizeof(compat) - 1);
    close(fd);
    if (len <= 0)
        return false;
    compat[len] = '\0';

    /* "axera,ax620e" or "axera,ax620x", the whole entry */
    for (c = compat; c < compat + len; c += strlen(c) + 1)
        if (!strncmp(c, "axera,ax620", 11) && (c[11] == 'e' || c[11] == 'x') &&
            !c[12])
            return axera_identify(chip_name, c[11] == 'e');
    return false;
}

#define AX620E_EFSC0_SHADOW_BLK0 (0x02200000 + 0x58)

/* On AX620E the eFuse's two lot ID words. BL1 hands them to the vendor kernel,
 * whose file is the only source known on AX620U. */
static bool axera_get_die_id(char *buf, size_t len) {
    uint32_t lo, hi;

    if (len < 17)
        return false;
    if (chip_generation == AXERA_AX620E &&
        mem_reg(AX620E_EFSC0_SHADOW_BLK0, &lo, OP_READ) &&
        mem_reg(AX620E_EFSC0_SHADOW_BLK0 + 4, &hi, OP_READ) && (lo | hi)) {
        snprintf(buf, len, "%08x%08x", hi, lo);
        return true;
    }
    return line_from_file("/proc/ax_proc/uid", "0x([0-9a-f]{16})", buf, len) &&
           die_id_is_usable(buf);
}

#ifndef STANDALONE_LIBRARY
static void axera_chip_properties(cJSON *j_inner) {
    char buf[32];

    if (axera_get_die_id(buf, sizeof(buf)))
        ADD_PARAM("id", buf);
}
#endif

#define AX620E_MCLK_SEL 0x02340000
#define AX620E_MCLK_EB 0x02340024
#define AX620E_MCLK0_CPLL_24M 3

static uint32_t mclk_sel_was, mclk_sel_left, mclk_eb_was, mclk_eb_left;
static bool mclk_started;

static void axera_enable_sensor_clock() {
    uint32_t sel, eb;

    if (mclk_started || chip_generation != AXERA_AX620E ||
        !mem_reg(AX620E_MCLK_EB, &eb, OP_READ) || (eb & 1) ||
        !mem_reg(AX620E_MCLK_SEL, &sel, OP_READ))
        return;

    mclk_sel_was = sel;
    mclk_eb_was = eb;
    mclk_sel_left = (sel & ~0xfu) | AX620E_MCLK0_CPLL_24M;
    mclk_eb_left = eb | 1;
    sel = mclk_sel_left;
    eb = mclk_eb_left;
    if (!mem_reg(AX620E_MCLK_SEL, &sel, OP_WRITE))
        return;
    if (!mem_reg(AX620E_MCLK_EB, &eb, OP_WRITE)) {
        sel = mclk_sel_was;
        mem_reg(AX620E_MCLK_SEL, &sel, OP_WRITE);
        return;
    }
    mclk_started = true;
    usleep(10000);
}

static void axera_put_back(uint32_t addr, uint32_t left, uint32_t was) {
    uint32_t now;

    if (mem_reg(addr, &now, OP_READ) && now == left)
        mem_reg(addr, &was, OP_WRITE);
}

static void axera_hal_cleanup() {
    if (mclk_started) {
        axera_put_back(AX620E_MCLK_EB, mclk_eb_left, mclk_eb_was);
        axera_put_back(AX620E_MCLK_SEL, mclk_sel_left, mclk_sel_was);
        mclk_started = false;
    }
    restore_printk();
}

#define AX_THM 0x02000000
#define AX_THM_TOP (AX_THM + 0x00)
#define AX_THM_MA_CTRL (AX_THM + 0x0C)
#define AX_THM_CTRL (AX_THM + 0x18)
#define AX_THM_CLK_EN (AX_THM + 0x1C)
#define AX_THM_RSTN (AX_THM + 0x24)
#define AX_THM_MSR_ONE_EN (AX_THM + 0x38)
#define AX_THM_DATA0 (AX_THM + 0x78)
#define AX_THM_VREF (AX_THM + 0xB0)
#define AX_THM_MON_CH (AX_THM + 0xC4)
#define AX_THM_MON_EN (AX_THM + 0xC8)
#define AX_THM_HIGH (AX_THM + 0xD0)
#define AX_THM_MEDIAN (AX_THM + 0xD4)
#define AX_THM_LOW (AX_THM + 0xD8)
#define AX_THM_VREF_DEFAULT 0x1f1
#define AX_THM_CH0 (1u << 0)
#define AX_THM_CH_VREF (1u << 14)

static uint32_t axera_thm_rd(uint32_t addr) {
    uint32_t v = 0;
    mem_reg(addr, &v, OP_READ);
    return v;
}

static void axera_thm_wr(uint32_t addr, uint32_t v) {
    mem_reg(addr, &v, OP_WRITE);
}

static uint32_t axera_thm_vref(void) {
    uint32_t v = axera_thm_rd(AX_THM_VREF) & 0x3ff;
    return v < 0x100 ? AX_THM_VREF_DEFAULT : v;
}

/* axera_thermal.c temp2step(), the trip points in degrees C */
static uint32_t axera_thm_step(int celsius, uint32_t vref) {
    return (uint32_t)((celsius * 100 + 450 + 27315) / 100) * (vref * 242) /
           90000;
}

/* The thresholds go in before monitoring starts: with them at zero the
 * sensor's over-temperature reset fires on the first sample. */
static void axera_thm_start(void) {
    axera_thm_wr(AX_THM_RSTN, 0);
    axera_thm_wr(AX_THM_MON_EN, 0);
    axera_thm_wr(AX_THM_CLK_EN, axera_thm_rd(AX_THM_CLK_EN) | 3);
    axera_thm_wr(AX_THM_MA_CTRL, 1);
    axera_thm_wr(AX_THM_TOP, 1);
    if (!(axera_thm_rd(AX_THM_CTRL) & 0x18))
        axera_thm_wr(AX_THM_CTRL, (7u << 5) | 0x18);
    axera_thm_wr(AX_THM_MON_CH, axera_thm_rd(AX_THM_MON_CH) | AX_THM_CH0);
    axera_thm_wr(AX_THM_RSTN, 1);
    axera_thm_wr(AX_THM_MSR_ONE_EN, AX_THM_CH_VREF);
    usleep(200);
    const uint32_t vref = axera_thm_vref();
    axera_thm_wr(AX_THM_LOW, axera_thm_step(80, vref));
    axera_thm_wr(AX_THM_MEDIAN, axera_thm_step(105, vref));
    axera_thm_wr(AX_THM_HIGH, axera_thm_step(120, vref));
    if (axera_thm_rd(AX_THM_HIGH) != axera_thm_step(120, vref))
        return;
    axera_thm_wr(AX_THM_MON_CH, axera_thm_rd(AX_THM_MON_CH) | AX_THM_CH_VREF);
    axera_thm_wr(AX_THM_MON_EN, 1);
}

static float axera_get_temp() {
    char buf[16];
    if (line_from_file("/sys/class/thermal/thermal_zone0/temp", "(-?[0-9]+)",
                       buf, sizeof(buf)))
        return strtol(buf, NULL, 10) / 1000.0f;

    uint32_t en;
    if (!mem_reg(AX_THM_MON_EN, &en, OP_READ))
        return NAN;
    if (!(en & 1) || !(axera_thm_rd(AX_THM_MON_CH) & AX_THM_CH0) ||
        !(axera_thm_rd(AX_THM_CLK_EN) & 2) ||
        !(axera_thm_rd(AX_THM_RSTN) & 1) || axera_thm_rd(AX_THM_HIGH) == 0)
        axera_thm_start();

    uint32_t code = 0;
    for (int i = 0; i < 100 && !code; i++) {
        code = axera_thm_rd(AX_THM_DATA0) & 0x3ff;
        if (!code)
            usleep(5000);
    }
    if (!code)
        return NAN;
    float sum = 0;
    for (int i = 0; i < 4; i++) {
        if (i)
            usleep(2000);
        sum += 90000.0f * (axera_thm_rd(AX_THM_DATA0) & 0x3ff) /
               (axera_thm_vref() * 242);
    }
    return sum / 4 - 277.65f;
}

void axera_setup_hal() {
    hal_die_id = axera_get_die_id;
    possible_i2c_addrs = axera_possible_i2c_addrs;
    hal_enable_sensor_clock = axera_enable_sensor_clock;
    hal_cleanup = axera_hal_cleanup;
    /* AX620U's thermal block is laid out its own way, and a wrong start could
     * trip its over-temperature limit. The stock kernel runs it, and has a
     * zone. */
    hal_temperature =
        chip_generation == AXERA_AX620E ? axera_get_temp : thermal_zone_temp;
#ifndef STANDALONE_LIBRARY
    hal_chip_properties = axera_chip_properties;
#endif
}
