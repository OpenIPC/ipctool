#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/ioctl.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <unistd.h>

#include "chipid.h"
#include "cjson/cJSON.h"
#include "hal/common.h"
#include "hal/hisi/ethernet.h"
#include "hal/hisi/hal_hisi.h"
#include "hal/hisi/ispreg.h"
#include "ram.h"
#include "tools.h"

struct CV100_PERI_CRG12 {
    unsigned int sense_cksel : 3;
};

static char *cv100_sensor_clksel(unsigned int sensor_clksel) {
    switch (sensor_clksel) {
    case 0:
        return "12MHz";
    case 1:
        return "24MHz";
    case 2:
    case 5:
        return "27MHz";
    case 3:
        return "54MHz";
    case 4:
        return "13.54MHz";
    case 6:
        return "37.125MHz";
    case 7:
        return "74.25MHz";
    }

    /* The caller reads a three-bit field, so every value above is covered and
     * this is unreachable -- but the compiler is looking at an unsigned int,
     * and a function that falls off its end returns whatever is in the
     * register. */
    return "unknown";
}

#define CV100_PERI_CRG12_ADDR 0x20030030
static void hisi_cv100_sensor_clock(cJSON *j_inner) {
    struct CV100_PERI_CRG12 crg12;
    if (mem_reg(CV100_PERI_CRG12_ADDR, (uint32_t *)&crg12, OP_READ)) {
        ADD_PARAM("clock", cv100_sensor_clksel(crg12.sense_cksel));
    }
}

static void hisi_cv100_sensor_data(cJSON *j_root) {
    cJSON *j_inner = cJSON_CreateObject();
    cJSON_AddItemToObject(j_root, "data", j_inner);
    ADD_PARAM("type", "DC");
}

enum CV200_MIPI_PHY {
    CV200_PHY_MIPI_MODE = 0,
    CV200_PHY_LVDS_MODE,
    CV200_PHY_CMOS_MODE,
    CV200_PHY_BYPASS
};

struct CV200_MISC_CTRL1 {
    unsigned int sdio0_card_det_mode : 1;
    unsigned int sdio1_card_det_mode : 1;
    unsigned int tde_ddrt_mst_sel : 1;
    bool bootram0_ck_gt_en : 1;
    bool bootram1_ck_gt_en : 1;
    unsigned int res0 : 1;
    unsigned int bootrom_pgen : 1;
    unsigned int uart1_rts_ctrl : 1;
    unsigned int spi0_cs0_ctrl : 1;
    unsigned int spi1_cs0_ctrl : 1;
    unsigned int spi1_cs1_ctrl : 1;
    unsigned int res1 : 1;
    unsigned int ive_gzip_mst_sel : 1;
    unsigned int res2 : 7;
    enum CV200_MIPI_PHY mipi_phy_mode : 2;
    unsigned int res3 : 4;
    unsigned int ssp1_cs_sel : 2;
    unsigned int res4 : 2;
    unsigned int vicap_vpss_online : 1;
};

#define CV200_MISC_CTRL1_ADDR 0x20120004
static void hisi_cv200_sensor_data(cJSON *j_root) {
    cJSON *j_inner = cJSON_CreateObject();

    struct CV200_MISC_CTRL1 ctrl1;
    bool res = mem_reg(CV200_MISC_CTRL1_ADDR, (uint32_t *)&ctrl1, OP_READ);
    if (res && *(uint32_t *)&ctrl1) {
        switch (ctrl1.mipi_phy_mode) {
        case CV200_PHY_MIPI_MODE:
            ADD_PARAM("type", "MIPI");
            break;
        case CV200_PHY_CMOS_MODE:
            ADD_PARAM("type", "DC");
            break;
        case CV200_PHY_LVDS_MODE:
            ADD_PARAM("type", "LVDS");
            break;
        case CV200_PHY_BYPASS:
            ADD_PARAM("type", "BYPASS");
            break;
        default:
            return;
        }
    }
    cJSON_AddItemToObject(j_root, "data", j_inner);
}

enum CV300_MIPI_PHY {
    CV300_PHY_MIPI_MODE = 0,
    CV300_PHY_LVDS_MODE,
    CV300_PHY_CMOS_MODE,
    CV300_PHY_RESERVED
};

struct CV300_MISC_CTRL0 {
    unsigned int res0 : 1;
    unsigned int spi0_cs0_pctrl : 1;
    unsigned int spi1_cs0_pctrl : 1;
    unsigned int spi1_cs1_pctrl : 1;
    unsigned int ssp1_cs_sel : 1;
    enum CV300_MIPI_PHY mipi_phy_mode : 3;
    bool vicap_vpss_online_mode : 1;
    unsigned int test_clksel : 4;
    unsigned int res1 : 2;
    bool commtx_rx_int_en : 1;
};

enum AV200_VICAP_INPUT_SEL {
    AV200_VICAP_INPUT_MIPI0 = 0,
    AV200_VICAP_INPUT_MIPI1,
    AV200_VICAP_INPUT_CMOS0,
    AV200_VICAP_INPUT_CMOS1,
};

struct AV200_MISC_CTRL0 {
    enum AV200_VICAP_INPUT_SEL vicap0_input_sel : 2;
    enum AV200_VICAP_INPUT_SEL vicap1_input_sel : 2;
    enum CV300_MIPI_PHY mipi1_work_mode : 2;
    enum CV300_MIPI_PHY mipi0_work_mode : 2;
};

struct CV200_PERI_CRG11 {
    bool vi0_cken : 1;
    unsigned int vi0_pctrl : 1;
    unsigned int vi0_sc_sel : 1;
    unsigned int res0 : 1;
    unsigned int phy_hs_lat : 2;
    unsigned int phy_cmos_lat : 2;
    unsigned int vi0_srst_req : 1;
    unsigned int vi_hrst_req : 1;
    unsigned int mipi_srst_req : 1;
    unsigned int res1 : 1;
    unsigned int isp_core_srst_req : 1;
    unsigned int isp_cfg_srst_req : 1;
    bool mipi_cken : 1;
    unsigned int res2 : 1;
    unsigned int sensor_cksel : 3;
    bool sensor_cken : 1;
    unsigned int sensor_srst_req : 1;
};

struct CV300_PERI_CRG11 {
    unsigned int vi0_cken : 1;
    unsigned int vi0_pctrl : 1;
    unsigned int vi0_sc_sel : 3;
    unsigned int res0 : 3;
    unsigned int vi0_srst_req : 1;
    unsigned int vi_hrst_req : 1;
    unsigned int vi_ch0_srst_req : 1;
    unsigned int mipi_srst_req : 1;
    unsigned int res1 : 1;
    unsigned int isp_core_srst_req : 1;
    unsigned int isp_cfg_srst_req : 1;
    unsigned int mipi_cken : 1;
    unsigned int mipi_core_srst_req : 1;
    unsigned int isp_clksel : 1;
    unsigned int isp_cken : 1;
    unsigned int phy_hs_lat : 2;
    unsigned int phy_cmos_lat : 2;
    unsigned int sensor_clksel : 3;
    bool sensor_cken : 1;
    unsigned int sensor_srst_req : 1;
    unsigned int res2 : 4;
};

#define CV300_MIPI_BASE 0x11300000
#define CV300_LVDS0_IMGSIZE_ADDR CV300_MIPI_BASE + 0x130C
struct LVDS0_IMGSIZE {
    unsigned int lvds_imgwidth_lane : 16;
    unsigned int lvds_imgheight : 16;
};

#define CV300_LVDS0_WDR_ADDR CV300_MIPI_BASE + 0x1300
struct CV300_LVDS0_WDR {
    bool lvds_wdr_en : 1;
    unsigned int res0 : 3;
    unsigned int lvds_wdr_num : 2;
    unsigned int res1 : 2;
    unsigned int lvds_wdr_mode : 4;
    unsigned int lvds_wdr_id_shift : 4;
};

typedef enum {
    RAW_UNKNOWN = 0,
    RAW_DATA_8BIT,
    RAW_DATA_10BIT,
    RAW_DATA_12BIT,
    RAW_DATA_14BIT,
    RAW_DATA_16BIT,
} raw_data_type_e;

typedef enum {
    LVDS_SYNC_MODE_SOF = 0, /* sensor SOL, EOL, SOF, EOF */
    LVDS_SYNC_MODE_SAV,     /* SAV, EAV */
} lvds_sync_mode_t;

typedef enum {
    LVDS_ENDIAN_LITTLE = 0x0,
    LVDS_ENDIAN_BIG = 0x1,
} lvds_bit_endian_t;

#define CV300_LVDS0_CTRL_ADDR CV300_MIPI_BASE + 0x1304
struct LVDS0_CTRL {
    lvds_sync_mode_t lvds_sync_mode : 1;
    unsigned int res0 : 3;
    raw_data_type_e lvds_raw_type : 3;
    unsigned int res1 : 1;
    lvds_bit_endian_t lvds_pix_big_endian : 1;
    lvds_bit_endian_t lvds_code_big_endian : 1;
    unsigned int res2 : 2;
    bool lvds_crop_en : 1;
    unsigned int res3 : 3;
    unsigned int lvds_split_mode : 3;
};

#define CV200_MIPI_LANES_NUM_ADDR 0x20680000 + 0x1030
struct CV200_MIPI_LANES_NUM {
    unsigned int lane_num : 2;
};

static size_t cv200_mipi_lanes_num() {
    struct CV200_MIPI_LANES_NUM lnum;
    mem_reg(CV200_MIPI_LANES_NUM_ADDR, (uint32_t *)&lnum, OP_READ);
    return lnum.lane_num + 1;
}

#define CV300_MIPI0_LANES_NUM_ADDR CV300_MIPI_BASE + 0x1004
struct CV300_MIPI0_LANES_NUM {
    unsigned int lane_num : 3;
};

static size_t cv300_mipi_lanes_num() {
    struct CV300_MIPI0_LANES_NUM lnum;
    mem_reg(CV300_MIPI0_LANES_NUM_ADDR, (uint32_t *)&lnum, OP_READ);
    return lnum.lane_num + 1;
}

#define EV200_MIPI_LANES_NUM_ADDR 0x11240000 + 0x1004
struct EV200_MIPI_LANES_NUM {
    unsigned int lane_num : 2;
};

static size_t ev200_mipi_lanes_num() {
    struct EV200_MIPI_LANES_NUM lnum;
    mem_reg(EV200_MIPI_LANES_NUM_ADDR, (uint32_t *)&lnum, OP_READ);
    return lnum.lane_num + 1;
}

#define EV300_MIPI_LANES_NUM_ADDR 0x11240000 + 0x1004
struct EV300_MIPI_LANES_NUM {
    unsigned int lane_num : 3;
};

static size_t ev300_mipi_lanes_num() {
    struct EV300_MIPI_LANES_NUM lnum;
    mem_reg(EV300_MIPI_LANES_NUM_ADDR, (uint32_t *)&lnum, OP_READ);
    return lnum.lane_num + 1;
}

static size_t mipi_lanes_num() {
    switch (chip_generation) {
    case HISI_V2A:
    case HISI_V2:
        return cv200_mipi_lanes_num();
    case HISI_V3:
        return cv300_mipi_lanes_num();
    case HISI_V4:
        if (!strcmp(chip_name, "3516EV200"))
            return ev200_mipi_lanes_num();
        else
            return ev300_mipi_lanes_num();
    }
    return 0;
}

#define CV200_MIPI_BASE 0x20680000
#define CV200_LANE_ID_LINK0_ADDR CV200_MIPI_BASE + 0x1014
struct CV200_LANE_ID_LINK0 {
    unsigned int lane0_id : 2;
    unsigned int res0 : 2;
    unsigned int lane1_id : 2;
    unsigned int res1 : 2;
    unsigned int lane2_id : 2;
    unsigned int res2 : 2;
    unsigned int lane3_id : 2;
    unsigned int res3 : 2;
};

#define CV300_ALIGN0_LANE_ID_ADDR CV300_MIPI_BASE + 0x1600
struct CV300_ALIGN0_LANE_ID {
    unsigned int lane0_id : 4;
    unsigned int lane1_id : 4;
    unsigned int lane2_id : 4;
    unsigned int lane3_id : 4;
};

#define EV300_MIPI_BASE 0x11240000
#define EV200_LANE_ID0_CHN_ADDR EV300_MIPI_BASE + 0x1800
struct EV200_LANE_ID0_CHN {
    unsigned int lane0_id : 4;
    unsigned int res0 : 4;
    unsigned int lane2_id : 4;
    unsigned int res1 : 4;
};

#define EV300_LANE_ID0_CHN_ADDR EV300_MIPI_BASE + 0x1800
struct EV300_LANE_ID0_CHN {
    unsigned int lane0_id : 4;
    unsigned int lane1_id : 4;
    unsigned int lane2_id : 4;
    unsigned int lane3_id : 4;
};

static void ev300_enum_lanes(cJSON *j_inner, size_t lanes) {
    if (!strcmp(chip_name, "3516EV200")) {
        struct EV200_LANE_ID0_CHN lid;
        if (mem_reg(EV200_LANE_ID0_CHN_ADDR, (uint32_t *)&lid, OP_READ)) {
            cJSON *j_lanes = cJSON_AddArrayToObject(j_inner, "lane-id");
            cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane0_id));
            if (lanes > 1)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane2_id));
        }

    } else {
        struct EV300_LANE_ID0_CHN lid;
        if (mem_reg(EV300_LANE_ID0_CHN_ADDR, (uint32_t *)&lid, OP_READ)) {
            cJSON *j_lanes = cJSON_AddArrayToObject(j_inner, "lane-id");
            cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane0_id));
            if (lanes > 1)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane1_id));
            if (lanes > 2)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane2_id));
            if (lanes > 3)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane3_id));
        }
    }
}

static void lvds_code_set(cJSON *j_inner, const char *param,
                          lvds_bit_endian_t val) {
    if (val == LVDS_ENDIAN_LITTLE)
        ADD_PARAM(param, "LVDS_ENDIAN_LITTLE");
    else
        ADD_PARAM(param, "LVDS_ENDIAN_BIG");
}

#define LO(x) x & 0xffff
#define HI(x) x & 0xffff0000 >> 16

static void cv300_enum_sync_codes(cJSON *j_inner) {
    uint32_t addr = 0x11301320;
    uint32_t end_addr = 0x1130141C;

    cJSON *j_codes = cJSON_AddArrayToObject(j_inner, "sync-code");

    for (int l = 0; l < 4; l++) {
        char sync_code[4][64] = {0};

        uint32_t reg[8];
        for (int r = 0; r < 8; r++)
            mem_reg(addr + 4 * r, &reg[r], OP_READ);
        addr += 4 * 8;

        snprintf(sync_code[0], 64, "0x%x, 0x%x, 0x%x, 0x%x", LO(reg[0]),
                 LO(reg[2]), LO(reg[4]), LO(reg[6]));
        snprintf(sync_code[1], 64, "0x%x, 0x%x, 0x%x, 0x%x", HI(reg[0]),
                 HI(reg[2]), HI(reg[4]), HI(reg[6]));
        snprintf(sync_code[2], 64, "0x%x, 0x%x, 0x%x, 0x%x", LO(reg[1]),
                 LO(reg[3]), LO(reg[4]), LO(reg[6]));
        snprintf(sync_code[3], 64, "0x%x, 0x%x, 0x%x, 0x%x", HI(reg[1]),
                 HI(reg[3]), HI(reg[4]), HI(reg[6]));

        cJSON *j_lane = cJSON_CreateArray();
        cJSON_AddItemToArray(j_lane, cJSON_CreateString(sync_code[0]));
        cJSON_AddItemToArray(j_lane, cJSON_CreateString(sync_code[1]));
        cJSON_AddItemToArray(j_lane, cJSON_CreateString(sync_code[2]));
        cJSON_AddItemToArray(j_lane, cJSON_CreateString(sync_code[3]));
        cJSON_AddItemToArray(j_codes, j_lane);
    }
}

static void vicap_input_set(cJSON *j_inner, const char *param,
                            enum AV200_VICAP_INPUT_SEL val) {
    switch (val) {
    case AV200_VICAP_INPUT_MIPI0:
        ADD_PARAM(param, "MIPI0");
        break;
    case AV200_VICAP_INPUT_MIPI1:
        ADD_PARAM(param, "MIPI1");
        break;
    case AV200_VICAP_INPUT_CMOS0:
        ADD_PARAM(param, "CMOS0");
        break;
    case AV200_VICAP_INPUT_CMOS1:
        ADD_PARAM(param, "CMOS1");
        break;
    }
}

static const char *cv300_mipi_phy(enum CV300_MIPI_PHY val) {
    switch (val) {
    case CV300_PHY_CMOS_MODE:
        return "DC";
    case CV300_PHY_LVDS_MODE:
        return "LVDS";
    case CV300_PHY_MIPI_MODE:
        return "MIPI";
    default:
        return NULL;
    }
}

#define AV200_MISC_CTRL0_ADDR 0x12030000
static void hisi_av200_sensor_data(cJSON *j_root, int vistate) {
    struct AV200_MISC_CTRL0 ctrl0;
    if (!mem_reg(AV200_MISC_CTRL0_ADDR, (uint32_t *)&ctrl0, OP_READ))
        return;

    cJSON *j_inner = cJSON_CreateObject();

    if (vistate & 1) {
        vicap_input_set(j_inner, "vicap0-input", ctrl0.vicap0_input_sel);
        ADD_PARAM("mipi0-type", cv300_mipi_phy(ctrl0.mipi0_work_mode));
    }
    if (vistate & 2) {
        vicap_input_set(j_inner, "vicap1-input", ctrl0.vicap1_input_sel);
        ADD_PARAM("mipi1-type", cv300_mipi_phy(ctrl0.mipi1_work_mode));
    }

    cJSON_AddItemToObject(j_root, "data", j_inner);
}

#define CV300_MISC_CTRL0_ADDR 0x12030000
static void hisi_cv300_sensor_data(cJSON *j_root) {
    struct CV300_MISC_CTRL0 ctrl0;
    if (!mem_reg(CV300_MISC_CTRL0_ADDR, (uint32_t *)&ctrl0, OP_READ))
        return;

    cJSON *j_inner = cJSON_CreateObject();
    ADD_PARAM("type", cv300_mipi_phy(ctrl0.mipi_phy_mode));

    if (ctrl0.mipi_phy_mode == CV300_PHY_LVDS_MODE ||
        ctrl0.mipi_phy_mode == CV300_PHY_MIPI_MODE) {
        size_t lanes = mipi_lanes_num();

        struct CV300_ALIGN0_LANE_ID lid;
        if (mem_reg(CV300_ALIGN0_LANE_ID_ADDR, (uint32_t *)&lid, OP_READ)) {
            cJSON *j_lanes = cJSON_AddArrayToObject(j_inner, "lane-id");
            cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane0_id));
            if (lanes > 1)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane1_id));
            if (lanes > 2)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane2_id));
            if (lanes > 3)
                cJSON_AddItemToArray(j_lanes, cJSON_CreateNumber(lid.lane3_id));
        }
    }

    if (ctrl0.mipi_phy_mode == CV300_PHY_LVDS_MODE) {
        struct CV300_LVDS0_WDR wdr;
        if (mem_reg(CV300_LVDS0_WDR_ADDR, (uint32_t *)&wdr, OP_READ)) {
            ADD_PARAM_NUM("lvds-wdr-en", wdr.lvds_wdr_en);
            ADD_PARAM_NUM("lvds-wdr-mode", wdr.lvds_wdr_mode);
            ADD_PARAM_NUM("lvds-wdr-num", wdr.lvds_wdr_num);
        }

        struct LVDS0_CTRL lvds0_ctrl;
        if (mem_reg(CV300_LVDS0_CTRL_ADDR, (uint32_t *)&lvds0_ctrl, OP_READ)) {

            const char *raw;
            switch (lvds0_ctrl.lvds_raw_type) {
            case RAW_DATA_8BIT:
                raw = "RAW_DATA_8BIT";
                break;
            case RAW_DATA_10BIT:
                raw = "RAW_DATA_10BIT";
                break;
            case RAW_DATA_12BIT:
                raw = "RAW_DATA_12BIT";
                break;
            case RAW_DATA_14BIT:
                raw = "RAW_DATA_14BIT";
                break;
            case RAW_DATA_16BIT:
                raw = "RAW_DATA_16BIT";
                break;
            default:
                raw = NULL;
            }
            if (raw)
                ADD_PARAM("raw-data-type", raw);
        }
        if (lvds0_ctrl.lvds_sync_mode == LVDS_SYNC_MODE_SOF)
            ADD_PARAM("sync-mode", "LVDS_SYNC_MODE_SOF");
        else
            ADD_PARAM("sync-mode", "LVDS_SYNC_MODE_SAV");

        lvds_code_set(j_inner, "data-endian", lvds0_ctrl.lvds_pix_big_endian);
        lvds_code_set(j_inner, "sync-code-endian",
                      lvds0_ctrl.lvds_code_big_endian);
        cv300_enum_sync_codes(j_inner);
    }

    cJSON_AddItemToObject(j_root, "data", j_inner);
}

static char *cv200_cv300_map_sensor_clksel(unsigned int sensor_clksel) {
    switch (sensor_clksel) {
    case 0:
        return "74.25MHz";
    case 1:
        return "37.125MHz";
    case 2:
        return "54MHz";
    case 3:
        return "27MHz";
    default:
        if (sensor_clksel & 1) {
            return "25MHz";
        } else {
            return "24MHz";
        }
    }
}

#define CV200_PERI_CRG11_ADDR 0x2003002c
static void hisi_cv200_sensor_clock(cJSON *j_inner) {
    struct CV200_PERI_CRG11 crg11;
    int res = mem_reg(CV200_PERI_CRG11_ADDR, (uint32_t *)&crg11, OP_READ);
    // consider sensor clock value only when it's enabled
    if (res && crg11.sensor_cken) {
        ADD_PARAM("clock", cv200_cv300_map_sensor_clksel(crg11.sensor_cksel));
    }
}

static void hisi_cv300_sensor_clock(cJSON *j_inner) {
    struct CV300_PERI_CRG11 crg11;
    int res = mem_reg(CV300_PERI_CRG11_ADDR, (uint32_t *)&crg11, OP_READ);
    // consider sensor clock value only when it's enabled
    if (res && crg11.sensor_cken) {
        ADD_PARAM("clock", cv200_cv300_map_sensor_clksel(crg11.sensor_clksel));
    }
}

enum EV300_MIPI_PHY {
    EV300_PHY_MIPI_MODE = 0,
    EV300_PHY_LVDS_MODE,
    EV300_PHY_RESERVED0,
    EV300_PHY_RESERVED1
};

#define EV300_MISC_CTRL6_ADDR 0x12028018
struct EV300_MISC_CTRL6 {
    enum EV300_MIPI_PHY mipirx0_work_mode : 2;
};

#define EV300_MIPI_IMGSIZE EV300_MIPI_BASE + 0x1224
struct CV300_EV300_MIPI_IMGSIZE {
    unsigned int mipi_imgwidth : 16;
    unsigned int mipi_imgheight : 16;
};

#define EV300_MIPI_DI_1_ADDR EV300_MIPI_BASE + 0x1010
struct EV300_MIPI_DI_1 {
    unsigned int di0_dt : 6;
    unsigned int di0_vc : 2;
    unsigned int di1_dt : 6;
    unsigned int di1_vc : 2;
    unsigned int di2_dt : 6;
    unsigned int di2_vc : 2;
    unsigned int di3_dt : 6;
    unsigned int di3_vc : 2;
};

static const char *ev300_mipi_raw_data(unsigned int di0_dt) {
    switch (di0_dt) {
    case 0x2A:
        return "DATA_TYPE_RAW_8BIT";
    case 0x2B:
        return "DATA_TYPE_RAW_10BIT";
    case 0x2C:
        return "DATA_TYPE_RAW_12BIT";
    case 0x2D:
        return "DATA_TYPE_RAW_14BIT";
    default:
        return NULL;
    }
}

static void hisi_ev300_sensor_data(cJSON *j_root) {
    cJSON *j_inner = cJSON_CreateObject();

    struct EV300_MISC_CTRL6 ctrl6;
    bool res = mem_reg(EV300_MISC_CTRL6_ADDR, (uint32_t *)&ctrl6, OP_READ);
    if (res) {
        switch (ctrl6.mipirx0_work_mode) {
        case EV300_PHY_MIPI_MODE:
            ADD_PARAM("type", "MIPI");

            struct EV300_MIPI_DI_1 di1;
            mem_reg(EV300_MIPI_DI_1_ADDR, (uint32_t *)&di1, OP_READ);
            ADD_PARAM("input-data-type", ev300_mipi_raw_data(di1.di0_dt));

            // MIPI_CTRL_MODE_HS
            // vc_mode
            // hdr_mode

            size_t lanes = mipi_lanes_num();
            ev300_enum_lanes(j_inner, lanes);

            struct CV300_EV300_MIPI_IMGSIZE size;
            mem_reg(EV300_MIPI_IMGSIZE, (uint32_t *)&size, OP_READ);
            ADD_PARAM_FMT("image", "%dx%d", size.mipi_imgwidth + 1,
                          size.mipi_imgheight + 1);
            break;
        case EV300_PHY_LVDS_MODE:
            ADD_PARAM("type", "LVDS");
            break;
        default:
            return;
        }
    }
    cJSON_AddItemToObject(j_root, "data", j_inner);
}

static const char *ev300_map_sensor_clksel(unsigned int sensor0_cksel) {
    switch (sensor0_cksel) {
    case 0:
        return "74.25MHz";
    case 1:
        return "72MHz";
    case 2:
        return "54MHz";
    case 3:
        return "24MHz";
    case 4:
        return "37.125MHz";
    case 5:
        return "36MHz";
    case 6:
        return "27MHz";
    case 7:
        return "12MHz";
    default:
        return NULL;
    }
}

static void hisi_ev300_sensor_clock(cJSON *j_inner) {
    struct EV300_PERI_CRG60 crg60;
    int res = mem_reg(EV300_PERI_CRG60_ADDR, (uint32_t *)&crg60, OP_READ);
    if (res && crg60.sensor0_cken) {
        ADD_PARAM("clock", ev300_map_sensor_clksel(crg60.sensor0_cksel));
    }
}

#if defined(IPCHW_HISI_V4) || defined(IPCHW_HISI_V4A)
static bool hisi_ev300_get_die_id(char *buf, size_t len) {
    const uint32_t base_id_addr = 0x12020400;
    const int words = 6;

    if (len < (size_t)words * 8 + 1)
        return false;

    char *ptr = buf;
    for (uint32_t id_addr = base_id_addr + (words - 1) * 4;
         id_addr >= base_id_addr; id_addr -= 4) {
        uint32_t val;
        if (!mem_reg(id_addr, &val, OP_READ))
            return false;
        int outsz = snprintf(ptr, len, "%08x", val);
        ptr += outsz;
        len -= outsz;
    }

    // remove trailing zeroes
    int nlen = strlen(buf);
    for (int i = nlen; i > 0; i--) {
        if (buf[i - 1] != '0') {
            buf[i] = 0;
            break;
        }
    }

    return true;
}

/* Per-die identity on V5 (HISI_OT).
 *
 * V5 has no counterpart to the V4 die-ID block at 0x12020400. The vendor keeps
 * the die ID in OTP and reaches it through a bootrom call (otp_get_die_id() in
 * gsl/drivers/share_drivers/share_drivers.c), but every OTP row is also
 * shadowed into a register window at the same offset it occupies in OTP, so
 * the 16 bytes of OTP_DIE_ID appear at OTP_SHADOW_BASE + 0xF0.
 *
 * Both vendor SDKs that cover the five HISI_OT parts agree on the window:
 *   Hi3516CV610_SDK_V1.0.2.0, covering 3516CV608/CV610/CV613:
 *     gsl/include/platform.h   OTP_SHADOW_BASE = SCPU_OTPC_BASE_ADDR
 *                                              = 0x101E0000
 *     gsl/drivers/otp/otp.h    OTP_DIE_ID 0xF0, 16 bytes
 *   Hi3519DV500 SDK R11, covering both DV500 parts in one bsp tree (see
 *   bsp/pub/hi3516dv500_image_glibc and svb.h's OTP_16D/OTP_19D ids):
 *     gsl/include/platform.h   OTP_SHADOW_BASE = SCPU_OTPC_BASE_ADDR
 *                                              = 0x101E0000
 *     gsl/drivers/otp/otp.h    OTP_DIE_ID 0xF0, 16 bytes
 *
 * The window is readable from the non-secure side: the OEM's own hwconf.ko
 * ioremaps the ATE chip version register in it from an ordinary kernel module
 * (OTP_VERSION_ID_REG, +0x10C on the CV6xx parts and +0x120 on the DV500s).
 */
#endif /* IPCHW_HISI_V4 || IPCHW_HISI_V4A */

#define V5_OTP_SHADOW_BASE 0x101E0000u
#define V5_OTP_DIE_ID 0xF0
#define V5_DIE_ID_WORDS 4

#ifdef IPCHW_HISI_V5
static bool hisi_ot_get_die_id(char *buf, size_t len) {
    uint32_t id[V5_DIE_ID_WORDS];
    uint8_t bytes[sizeof id];

    if (len < 2 * sizeof bytes + 1)
        return false;

    for (size_t i = 0; i < V5_DIE_ID_WORDS; i++) {
        if (!mem_reg(V5_OTP_SHADOW_BASE + V5_OTP_DIE_ID + i * 4, &id[i],
                     OP_READ))
            return false;
        // Bytes are emitted in OTP order. The shadow words are little-endian,
        // so byte i of what otp_get_die_id() would hand back is
        // word[i / 4] >> (8 * (i % 4)).
        for (size_t b = 0; b < 4; b++)
            bytes[i * 4 + b] = (id[i] >> (8 * b)) & 0xFF;
    }

    for (size_t i = 0; i < sizeof bytes; i++)
        snprintf(buf + 2 * i, len - 2 * i, "%02x", bytes[i]);

    return true;
}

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
#endif /* IPCHW_HISI_V5 */

static bool die_id_is_usable(const char *buf) {
    for (const char *p = buf; *p; p++)
        if (*p != '0' && *p != 'f')
            return true;
    return false;
}

bool hisi_get_die_id(char *buf, size_t len) {
    bool ok;

    switch (chip_generation) {
#ifdef IPCHW_HISI_V4A
    case HISI_V4A:
#endif
#ifdef IPCHW_HISI_V4
    case HISI_V4:
#endif
#if defined(IPCHW_HISI_V4) || defined(IPCHW_HISI_V4A)
        ok = hisi_ev300_get_die_id(buf, len);
        break;
#endif
#ifdef IPCHW_HISI_V5
    case HISI_OT:
        ok = hisi_ot_get_die_id(buf, len);
        break;
#endif
    default:
        return false;
    }

    return ok && die_id_is_usable(buf);
}

#define CV300_ISP_AF_CFG_ADDR 0x12200
struct CV300_ISP_AF_CFG {
    bool en : 1;
    bool iir0_en0 : 1;
    bool iir0_en1 : 1;
    bool iir0_en2 : 1;
    bool iir1_en0 : 1;
    bool iir1_en1 : 1;
    bool iir1_en2 : 1;
    unsigned int peak_mode : 1;
    unsigned int squ_mode : 1;
    bool offset_en : 1;
    bool crop_en : 1;
    bool lpf_en : 1;
    bool mean_en : 1;
    bool sqrt_en : 1;
    bool raw_mode : 1;
    unsigned int bayer_mode : 2;
    bool iir0_ds_en : 1;
    bool iir1_ds_en : 1;
    bool fir0_lpf_en : 1;
    bool fir1_lpf_en : 1;
    bool iir0_ldg_en : 1;
    bool iir1_ldg_en : 1;
    bool fir0_ldg_en : 1;
    bool fir1_ldg_en : 1;
    unsigned int res : 6;
    bool ck_gt_en : 1;
};

enum CV300_ISP_AF_BAYER {
    CV300_B_RGGB = 0,
    CV300_B_GRBG,
    CV300_B_GBRG,
    CV300_B_BGGR,
};

struct PT_INTF_MOD {
    unsigned int mode : 1;
    unsigned int res : 30;
    bool enable : 1;
};

// cv100 - 0x0110
// cv200 - 0x0110
// cv300 - 0x0110
// cv500 - 0x1000 + PT_N x 0x100
// ev300 - 0x1000 + PT_N x 0x100

#if defined(IPCHW_HISI_GOKE7206) && !defined(STANDALONE_LIBRARY)
/* GK7206V1x: a Synopsys DesignWare CSI-2 host per VI device behind two
 * 2-lane D-PHYs, none of it HiSilicon's. Layout from the vendor's xm_vi.ko
 * (its hal_reg_mipi_* setters, hal_vi_mipi_rx_enable, hal_vi_dev_reset);
 * the device tree's mipi@11240000 is not what that driver maps. */
#define GK7206_MIPI_HOST0 0x10FE0000
#define GK7206_MIPI_HOST1 0x11010000
#define GK7206_MIPI_N_LANES 0x04       // [2:0] lanes - 1
#define GK7206_MIPI_CSI2_RESETN 0x08   // [0]
#define GK7206_MIPI_IPI_DATA_TYPE 0x88 // [5:0] CSI-2 data type
/* The PHY controls live in the MISC block. PHY_SEL [0] joins PHY0 and PHY1
 * into one 4-lane PHY; LANE_SEL holds two bits per PHY data lane, PHY0's
 * dl0/dl1 in [1:0]/[3:2] and PHY1's in [5:4]/[7:6]; each PHY_CTRL has
 * csi_en in [0] and its dl0/dl1 enables in [1]/[2]. */
#define GK7206_MIPI_PHY_SEL 0x12028900
#define GK7206_MIPI_LANE_SEL 0x120289AC
#define GK7206_MIPI_PHY0_CTRL 0x120289B0
#define GK7206_MIPI_PHY1_CTRL 0x120289D0

/* The PHY a receiver is running on, or -1. Asked of the PHY controls, which
 * are readable whenever the chip is up, before the CSI-2 host is touched at
 * all: the host's clock is the VI driver's to turn on, and what a read of it
 * gated does has not been tried. VI device N drives PHY N, and a 4-lane
 * receiver is device 0 on the joined pair. */
static int gk7206_mipi_phy(bool *joined) {
    uint32_t sel, phy0, phy1;

    if (!mem_reg(GK7206_MIPI_PHY_SEL, &sel, OP_READ) ||
        !mem_reg(GK7206_MIPI_PHY0_CTRL, &phy0, OP_READ) ||
        !mem_reg(GK7206_MIPI_PHY1_CTRL, &phy1, OP_READ))
        return -1;
    *joined = sel & 1;
    if (phy0 & 1)
        return 0;
    if (phy1 & 1)
        return 1;
    return -1;
}

static uint32_t gk7206_mipi_host(int phy) {
    return phy ? GK7206_MIPI_HOST1 : GK7206_MIPI_HOST0;
}

static int gk7206_vi_is_running(cJSON *j_inner) {
    bool joined;
    uint32_t resetn = 0;
    const int phy = gk7206_mipi_phy(&joined);

    if (phy >= 0)
        mem_reg(gk7206_mipi_host(phy) + GK7206_MIPI_CSI2_RESETN, &resetn,
                OP_READ);
    if (!(resetn & 1)) {
        ADD_PARAM("vicap-state", "down");
        return 0;
    }
    return 1;
}

static void gk7206_sensor_data(cJSON *j_root) {
    bool joined;
    uint32_t n_lanes, dt, lane_sel;
    const int phy = gk7206_mipi_phy(&joined);

    if (phy < 0)
        return;
    const uint32_t host = gk7206_mipi_host(phy);
    if (!mem_reg(host + GK7206_MIPI_N_LANES, &n_lanes, OP_READ) ||
        !mem_reg(host + GK7206_MIPI_IPI_DATA_TYPE, &dt, OP_READ) ||
        !mem_reg(GK7206_MIPI_LANE_SEL, &lane_sel, OP_READ))
        return;

    cJSON *j_inner = cJSON_CreateObject();
    ADD_PARAM("type", "MIPI");
    ADD_PARAM_NOTNULL("input-data-type", ev300_mipi_raw_data(dt & 0x3f));

    /* Logical lanes in order: the PHY's two data lanes, then PHY1's two when
     * the pair is joined. */
    const size_t lanes = (n_lanes & 7) + 1;
    const unsigned first = joined ? 0 : phy * 2;
    cJSON *j_lanes = cJSON_AddArrayToObject(j_inner, "lane-id");
    for (size_t i = 0; i < lanes && first + i < 4; i++)
        cJSON_AddItemToArray(
            j_lanes,
            cJSON_CreateNumber((lane_sel >> ((first + i) * 2)) & 3));

    cJSON_AddItemToObject(j_root, "data", j_inner);
}
#endif

int hisi_vi_is_running(cJSON *j_inner) {
    uint32_t vicap0 = 0, vicap1 = 0, PT_N = 0;
    switch (chip_generation) {
    case HISI_V1:
    case HISI_V2A:
    case HISI_V2:
        vicap0 = 0x20580000 + 0x0100;
        break;
    case HISI_V3A:
        vicap0 = 0x11380000 + 0x0100;
        vicap1 = 0x11480000 + 0x0100;
        break;
    case HISI_V3:
        vicap0 = 0x11380000 + 0x0100;
        break;
    case HISI_V4A:
        vicap0 = 0x11300000 + 0x1000 + PT_N * 0x100;
        break;
    case HISI_V4:
        vicap0 = 0x11000000 + 0x1000 + PT_N * 0x100;
        break;
#if defined(IPCHW_HISI_GOKE7206) && !defined(STANDALONE_LIBRARY)
    case GOKE_7206:
        return gk7206_vi_is_running(j_inner);
#endif
    default:
        return false;
    }
    struct PT_INTF_MOD reg1, reg2;
    if (!mem_reg(vicap0, (uint32_t *)&reg1, OP_READ))
        return 0;
    if (vicap1 == 0) {
        if (!reg1.enable)
            ADD_PARAM("vicap-state", "down");
        return reg1.enable;
    }
    ADD_PARAM("vicap0-state", reg1.enable ? "up" : "down");

    if (!mem_reg(vicap1, (uint32_t *)&reg2, OP_READ))
        return 0;
    ADD_PARAM("vicap1-state", reg2.enable ? "up" : "down");
    return reg1.enable | (reg2.enable << 1);
}

static void determine_sensor_data_type(cJSON *j_inner, int vistate) {
    switch (chip_generation) {
    case HISI_V1:
        return hisi_cv100_sensor_data(j_inner);
    case HISI_V2A:
    case HISI_V2:
        return hisi_cv200_sensor_data(j_inner);
    case HISI_V3A:
        return hisi_av200_sensor_data(j_inner, vistate);
    case HISI_V3:
        return hisi_cv300_sensor_data(j_inner);
    case HISI_V4:
        return hisi_ev300_sensor_data(j_inner);
#if defined(IPCHW_HISI_GOKE7206) && !defined(STANDALONE_LIBRARY)
    case GOKE_7206:
        return gk7206_sensor_data(j_inner);
#endif
    default:
        return;
    }
}

static void determine_sensor_clock(cJSON *j_inner) {
    switch (chip_generation) {
    case HISI_V1:
        return hisi_cv100_sensor_clock(j_inner);
    case HISI_V2A:
    case HISI_V2:
        return hisi_cv200_sensor_clock(j_inner);
    case HISI_V3:
        return hisi_cv300_sensor_clock(j_inner);
    case HISI_V4:
        return hisi_ev300_sensor_clock(j_inner);
    }
}

void hisi_vi_information(sensor_ctx_t *ctx) {
    int vistate = hisi_vi_is_running(ctx->j_sensor);
    if (vistate == 0)
        return;

    determine_sensor_data_type(ctx->j_sensor, vistate);
    determine_sensor_clock(ctx->j_sensor);
}

#define CV100_FMC_BASE 0x10010000

#define CV100_GLOBAL_CONFIG_ADDR 0x0100
struct CV100_GLOBAL_CONFIG {
    unsigned int mode : 1;
    bool wp_en : 1;
    unsigned int flash_addr_mode : 1;
};

#define CV200_FMC_BASE 0x10010000
#define CV300_FMC_BASE 0x10000000
#define EV300_FMC_BASE 0x10000000

#define CV200_FMC_CFG CV200_FMC_BASE + 0
#define CV300_FMC_CFG CV300_FMC_BASE + 0
#define EV300_FMC_CFG EV300_FMC_BASE + 0
struct FMC_CFG {
    unsigned int op_mode : 1;
    unsigned int flash_sel : 2;
    unsigned int page_size : 2;
    unsigned int ecc_type : 3;
    unsigned int block_size : 2;
    unsigned int spi_nor_addr_mode : 1;
    unsigned int spi_nand_sel : 2;
};

static const char *hisi_flash_mode(unsigned int value) {
    switch (value) {
    case 0:
        return "3-byte";
    case 1:
        return "4-byte";
    default:
        return NULL;
    }
}

static const char *hisi_fmc_mode(uint32_t addr) {
    struct FMC_CFG val;
    if (mem_reg(addr, (uint32_t *)&val, OP_READ))
        return (hisi_flash_mode(val.spi_nor_addr_mode));
    return NULL;
}

const char *hisi_detect_fmc() {
    const char *mode = NULL;
    switch (chip_generation) {
    case HISI_V1: {
        struct CV100_GLOBAL_CONFIG val;
        if (mem_reg(CV100_GLOBAL_CONFIG_ADDR, (uint32_t *)&val, OP_READ))
            mode = hisi_flash_mode(val.flash_addr_mode);
    } break;
    case HISI_V2:
    case HISI_V2A:
        mode = hisi_fmc_mode(CV200_FMC_CFG);
        break;
    case HISI_V3:
        mode = hisi_fmc_mode(CV300_FMC_CFG);
        break;
    case HISI_V4:
        mode = hisi_fmc_mode(EV300_FMC_CFG);
        break;
    }
    return mode;
}

// for IMX291 1920x1110
struct PT_SIZE {
    unsigned int width : 16;
    unsigned int height : 16;
};

struct PT_OFFSET {
    unsigned int offset : 6;
    unsigned int res : 9;
    bool rev : 1;
    unsigned int mask : 16;
};

// PT_UNIFY_TIMING_CFG

#ifdef IPCHW_HISI_3536D
/* SCSYSID0[31:24], "chip version" in the Hi3536DV100 data sheet, which
 * leaves its value as TBD. Revision 2 parts exist and the 2018 SDK
 * (V2.0.2.0) cannot drive them: its vdec and venc read the same
 * revision back from 0x12060024 and refuse every frame above 1, while
 * later vendor builds carry a separate path for 2. An NVR whose decoder
 * starts but never outputs a picture is answered by this field. */
#define HI3536D_SCSYSID0 0x12050EE0

static bool hisi_3536d_revision(uint32_t *rev) {
    uint32_t val;

    if (!mem_reg(HI3536D_SCSYSID0, &val, OP_READ))
        return false;
    *rev = val >> 24;
    return true;
}
#endif /* IPCHW_HISI_3536D */

void hisi_chip_properties(cJSON *j_inner) {
    char buf[1024];
    if (hisi_get_die_id(buf, sizeof buf)) {
        ADD_PARAM("id", buf);
    }
#ifdef IPCHW_HISI_3536D
    uint32_t rev;
    if (chip_generation == HISI_3536D && hisi_3536d_revision(&rev)) {
        ADD_PARAM_NUM("revision", rev);
    }
#endif
}
