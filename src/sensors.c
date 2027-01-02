#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fcntl.h>
#include <linux/i2c-dev.h>
#include <linux/i2c.h>
#include <linux/ioctl.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include "chipid.h"
#include "cjson/cJSON.h"
#include "hal/common.h"
#include "hal/hisi/hal_hisi.h"
#include "hal/rockchip.h"
#include "hal/xm.h"
#include "ipchw.h"
#include "sensors.h"
#include "tools.h"

static read_register_t sensor_read_register;
static write_register_t sensor_write_register;

#define READ_0(addr) sensor_read_register(fd, i2c_addr, addr, 2, 1)
#define READ(addr) READ_0((addr) + 0x3000)

#ifndef STANDALONE_LIBRARY
#define SENSOR_ERR(name, code)                                                 \
    fprintf(stderr, "Error: unexpected value for %s == 0x%x\n", name, code);
#else
#define SENSOR_ERR(name, code)                                                 \
    do {                                                                       \
    } while (0)
#endif

#ifndef STANDALONE_LIBRARY

#define IMX219_TEMP 0x140
static int sony_imx219_tempc(int code) {
    if (code < 6)
        return -10;
    if (code < 12)
        return -5;
    if (code < 18)
        return 0;
    if (code < 24)
        return 5;
    if (code < 30)
        return 10;
    if (code < 36)
        return 15;
    if (code < 43)
        return 20;
    if (code < 49)
        return 25;
    if (code < 55)
        return 30;
    if (code < 61)
        return 35;
    if (code < 67)
        return 40;
    if (code < 73)
        return 45;
    if (code < 79)
        return 50;
    if (code < 85)
        return 55;
    if (code < 91)
        return 60;
    if (code < 97)
        return 65;
    if (code < 104)
        return 70;
    if (code < 110)
        return 75;
    if (code < 116)
        return 80;
    if (code < 122)
        return 85;
    if (code < 128)
        return 90;
    return 95;
}

static void sony_imx219_params(sensor_ctx_t *ctx, int fd,
                               unsigned char i2c_addr) {
    cJSON *j_inner = cJSON_CreateObject();

    sensor_write_register(fd, i2c_addr, IMX219_TEMP, 2, 0x80, 1);
    // https://forums.developer.nvidia.com/t/i2c-regmap-read-issue/154601/4
    usleep(500000);
    int temp = sony_imx219_tempc(READ_0(IMX219_TEMP));
    ADD_PARAM_NUM("temp", temp);
}

static int sony_imx291_fps(u_int8_t frsel, u_int16_t hmax) {
    switch (frsel) {
    case 2:
        // 30/25
        if (hmax == 0x1130)
            return 30;
        else if (hmax == 0x14A0)
            return 25;
        break;
    case 1:
        // 60/50
        if (hmax == 0x0898)
            return 60;
        else if (hmax == 0x0A50)
            return 50;
        break;
    case 0:
        // 120/100
        if (hmax == 0x044C)
            return 120;
        else if (hmax == 0x0528)
            return 100;
        break;
    }
    return 0;
}

static const char *sony_imx291_databus(int odbit) {
    switch (odbit) {
    case 0:
        return "Parallel CMOS SDR";
    case 0xD:
        return "LVDS 2 ch";
    case 0xE:
        return "LVDS 4 ch";
    case 0xF:
        return "LVDS 8 ch";
    default:
        return NULL;
    }
}

static void sony_imx291_params(sensor_ctx_t *ctx, int fd,
                               unsigned char i2c_addr) {
    cJSON *j_inner = cJSON_CreateObject();

    int adbit = READ(0x5) & 1 ? 12 : 10;
    ADD_PARAM_NUM("bitness", adbit);

    ADD_PARAM("databus", sony_imx291_databus((READ(0x46) & 0xF0) >> 4));

    int frsel = (READ(9) & 3);
    int hmax = READ(0x1D) << 8 | READ(0x1C);
    ADD_PARAM_NUM("fps", sony_imx291_fps(frsel, hmax));
    ctx->j_params = j_inner;
}
#endif

/* ID masks from Linux drivers/media/i2c/sony-starvis2.c. */
static bool match_starvis2(sensor_ctx_t *ctx, int fd, unsigned char i2c_addr) {
    static const struct {
        uint16_t reg, mask, id;
        const char *name;
    } ids[] = {
        {0x5A1D, 0x3FF, 0x259, "IMX585"}, {0x4D1C, 0x3FF, 0x296, "IMX662"},
        {0x4D1C, 0x3FF, 0x298, "IMX664"}, {0x4D1C, 0x3FF, 0x2A6, "IMX678"},
        {0x4D1C, 0x3FF, 0x340, "IMX832"}, {0x4D12, 0xFFF, 0x576, "IMX675"},
        {0x4D12, 0xFFF, 0x676, "IMX676"},
    };
    int lo = -1, hi = -1;
    bool need_hi = false;
    for (size_t i = 0; i < ARRCNT(ids); i++) {
        if (!i || ids[i].reg != ids[i - 1].reg) {
            lo = READ_0(ids[i].reg);
            need_hi = true;
        }
        if (lo != (ids[i].id & 0xFF))
            continue;
        if (need_hi) {
            hi = READ_0(ids[i].reg + 1);
            need_hi = false;
        }
        if (hi >= 0 && (((hi << 8) | lo) & ids[i].mask) == ids[i].id) {
            strcpy(ctx->sensor_id, ids[i].name);
            return true;
        }
    }
    return false;
}

static int detect_sony_sensor(sensor_ctx_t *ctx, int fd,
                              unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    if (i2c_addr && match_starvis2(ctx, fd, i2c_addr))
        return true;

    // 0x3057 is Y_OUT_SIZE MSB and is host-writable: IMX335 reads 0x06
    // here after a WDR-cropping cycle (#157). Disambiguate via the OB
    // cropping size, AREA2_WIDTH_1, which no mode with this Y_OUT_SIZE moves:
    //   IMX335: 0x3072=0x28 (0x30 only in 2x2 binning, where 0x3057=0x03)
    //   IMX347: 0x3072=0x14
    // Not 0x3074 (AREA3_ST_ADR_1): it is the crop's start and moves with the
    // mode and with vertical flip. 2592x1520 line WDR leaves 0x50 or 0x70.
    int chip_id = READ(0x57);
    if (chip_id == 0x06) {
        if (READ(0x72) != 0x28) {
            sprintf(ctx->sensor_id, "IMX347");
            return true;
        }
        // IMX335 with reprogrammed Y_OUT_SIZE — fall through to 0x316A.
    }

    if (READ(0x41C) == 0x47) {
        int r302E = READ(0x2E);
        int r302F = READ(0x2F);
        if (r302E == 0x18 && r302F == 0xF) {
            sprintf(ctx->sensor_id, "IMX334");
            return true;
        }
    }

    // from IMX335 datasheet, p.40
    // 316Ah - 2-6 bits are 1, 7 bit is 0
    int r316A = READ(0x16A);
    // early break
    if (r316A == -1)
        return false;

    // 0x316A is INCKSEL4: IMX415 reads 0x7E here just like IMX335, and
    // libsns_imx335.so *writes* 0x316A=0x7E in both its linear and WDR init
    // tables. Once an IMX415 has been brought up with the IMX335 driver the
    // misdetection latches until the sensor loses power. Rule IMX415 out
    // first: 3B00h is "set to 2Eh, reset default 28h" (IMX415 datasheet p.46)
    // and 300Bh is a reset default that neither vendor init table touches
    // (IMX415: 0xA0, IMX335: 0x00).
    int r3B00 = READ(0xB00);
    int r300B = READ(0xB);
    int is_imx415 = (r3B00 == 0x2E || r3B00 == 0x28) && r300B == 0xA0;

    if (r316A > 0 && ((r316A & 0xFC) == 0x7C) && !is_imx415) {
        // A failed read (-1) must not pass for "not IMX415": a latched
        // IMX415 would slip back into IMX335 here and re-arm the loop.
        // Only this decision needs the guard — the checks below re-test
        // 0x3B00 on their own.
        if (r3B00 == -1 || r300B == -1)
            return false;
        sprintf(ctx->sensor_id, "IMX335");
        return true;
    }

    // Fixed to "40h"
    if (READ(0x13) == 0x40) {

        if (READ(0x4F) == 0x7) {
            sprintf(ctx->sensor_id, "IMX323");
        } else {
            sprintf(ctx->sensor_id, "IMX322");
        }
        return true;
    }

    // from IMX415 datasheet, p.46
    // 3B00h, Set to "2Eh", default value after reset is 28h
    // Looser than the is_imx415 test above on purpose: catches an IMX415
    // whose 0x300B differs, once 0x316A has ruled IMX335 out.
    if (r3B00 == 0x2E || r3B00 == 0x28) {
        sprintf(ctx->sensor_id, "IMX415");
        return true;
    }

    // Sony IMX662 (Starvis 2). 0x3B00 reads 0x41 at power-on reset -- the
    // state at boot-time auto-detection -- and the standard init sets it to
    // 0x39 ("Set to 39h", IMX662 Standard Register Setting v2.0); both are
    // distinct from IMX415's 0x2E/0x28 ruled out just above. 0x341C=0x01
    // (IMX334 reads 0x47 there) holds in either state and guards a stray
    // 0x3B00 match. Verified on a live IMX662 on a Hi3516CV610.
    if ((r3B00 == 0x41 || r3B00 == 0x39) && READ(0x41C) == 0x01) {
        sprintf(ctx->sensor_id, "IMX662");
        return true;
    }

    // HINT: possible check 0x3015 == 0x3c
    int r33B4 = READ(0x3B4);
    if (r33B4 == 0x96 || r33B4 == 0xFE) {
        sprintf(ctx->sensor_id, "IMX178");
        return true;
    }

    if (READ(0x120) == 0x80 && READ(0x129) == 0xD) {
        sprintf(ctx->sensor_id, "IMX274");
        return true;
    }

    // HINT: possible check 0x303A == 0xC9
    // OR 0x3012 == 0x50 && 0x3110 == 0XE
    if (READ(0x15) == 0x3C) {
        sprintf(ctx->sensor_id, "IMX185");
        return true;
    }

    if (READ(0x5B8) == 0xFA) {
        sprintf(ctx->sensor_id, "IMX294");
        return true;
    }

    if (READ(0x1C) == 0x8B) {
        sprintf(ctx->sensor_id, "IMX226");
        return true;
    }

    if (READ(0xCE) == 0x16) {
        sprintf(ctx->sensor_id, "IMX122");
        return true;
    }

    // IMX326 too?
    if (READ(0x45) == 0x32) {
        sprintf(ctx->sensor_id, "IMX226");
        return true;
    }

    int r31DC = READ(0x1DC);
    // Masking -1 would match IMX327.
    if (r31DC >= 0 && r31DC != 0xFF) {
        switch (r31DC & 6) {
        case 4:
            sprintf(ctx->sensor_id, "IMX307");
            return true;
        case 6:
            // HINT: possible check 0x3004 == 0x10 && 0x3008 != 0xA0
            sprintf(ctx->sensor_id, "IMX327");
            return true;
        default: {
            if (READ(0x1E) == 0xB2 && READ(0x1F) == 0x1) {
                int r309C = READ(0x9C);
                switch (r309C) {
                case 0x20:
                case 0x22:
                    sprintf(ctx->sensor_id, "IMX291");
                    break;
                case 0:
                    sprintf(ctx->sensor_id, "IMX290");
                    break;
                default:
                    SENSOR_ERR("Sony29x", r309C);
                    return false;
                }
#ifndef STANDALONE_LIBRARY
                sony_imx291_params(ctx, fd, i2c_addr);
#endif
                return true;
            }
        }
        }
    }

    // special case for IMX219 (it has own chip id registers)
    if (READ_0(0) == 0x2 && READ_0(1) == 0x19) {
        sprintf(ctx->sensor_id, "IMX219");
#ifndef STANDALONE_LIBRARY
        sony_imx219_params(ctx, fd, i2c_addr);
#endif
        return true;
    }

    if (READ(0x4) == 0x10) {
        if (READ(0xC) == 0 && READ(0xE) == 0x1) {
            int r300D = READ(0xD);
            int r3010 = READ(0x10);

            if (r300D == 0x20 && r3010 == 0x39 && READ(0x6) == 0 &&
                READ(0xF) == 0x1 && READ(0x12) == 0x50) {
                sprintf(ctx->sensor_id, "IMX138");
                return true;
            }

            if (r300D == 0 && r3010 == 0x1 && READ(0x11) == 0 &&
                READ(0x1E) == 0x1 && READ(0x1F) == 0) {
                if (READ(0x338) != 0) {
                    sprintf(ctx->sensor_id, "IMX385");
                    return true;
                }

                sprintf(ctx->sensor_id, "IMX225");
                return true;
            }
        }

        if (READ(0x9E) == 0x71) {
            sprintf(ctx->sensor_id, "IMX123");
            return true;
        }
    }

    int r30A4 = READ(0xA4);
    switch (r30A4 & 0xF0) {
    case 0xA0:
        if (READ(0xC44) == 6) {
            sprintf(ctx->sensor_id, "IMX664");
            return true;
        }

        // TODO: not tested yet
        if (READ(0xC40) == 5) {
            sprintf(ctx->sensor_id, "IMX662");
            return true;
        }

        // TODO: not tested yet
        if (READ(0xC7C) == 0x16) {
            sprintf(ctx->sensor_id, "IMX675");
            return true;
        }
        break;

    case 0x20:
        // TODO: not tested yet
        if (READ(0x152) == 0x1E) {
            sprintf(ctx->sensor_id, "IMX482");
            return true;
        }
    }

    return false;
}

// tested on H42, F22, F23, F37, H62, H65, K05
// TODO(FlyRouter): test on H81
static int detect_soi_sensor(sensor_ctx_t *ctx, int fd,
                             unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    // Product ID number (Read only)
    int pid = i2c_read_register(fd, i2c_addr, 0xa, 1, 1);
    // early break
    if (pid == -1)
        return false;

    // Product version number (Read only)
    int ver = i2c_read_register(fd, i2c_addr, 0xb, 1, 1);
    switch (pid) {
    case 0xf:
        sprintf(ctx->sensor_id, "JXF%x", ver);
        return true;
    case 0xa0:
    case 0xa:
        sprintf(ctx->sensor_id, "JXH%x", ver);
        return true;
    case 0x5:
        if (ver == 0x07)
            sprintf(ctx->sensor_id, "JXQ03");
        else
            sprintf(ctx->sensor_id, "JXK%.2x", ver);
        return true;
    case 0x8:
        if (ver == 0x43) {
            sprintf(ctx->sensor_id, "JXQ03P");
            return true;
        } else if (ver == 0x41) {
            sprintf(ctx->sensor_id, "JXF37P");
            return true;
        } else if (ver == 0x42) {
            sprintf(ctx->sensor_id, "JXF53");
            return true;
        } else if (ver == 0x44) {
            sprintf(ctx->sensor_id, "JXF38P");
            return true;
        } else if (ver == 0x48) {
            // the Xiongmai V200 isp daemons' H63P
            sprintf(ctx->sensor_id, "JXH63P");
            return true;
        }
        // fall through
    case 0:
    // it can be another sensor type
    case 0xff:
        return false;
    default:
        SENSOR_ERR("SOI", (pid << 8) + ver);
        return false;
    }
}

// tested on AR0130
static int detect_onsemi_sensor(sensor_ctx_t *ctx, int fd,
                                unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    // sensor_write_register(0x301A, 1);
    // msDelay(100);

#if defined(IPCHW_VENDOR_GM) && !defined(STANDALONE_LIBRARY)
    /* The Aptina MT9P0xx have one-byte register addresses and two-byte data,
     * and CHIP_VERSION at 0x00: 0x1801 on the MT9P001, MT9P031 and MT9P006
     * alike, so the register cannot tell them apart. The GM8128 camera of
     * #305 runs an MT9P006 (its firmware loads isp_mt9p031.cfg for it) at
     * 0xBA. The second value is the same reading with the bytes swapped, as
     * the universal reader assembles two bytes. */
    if (i2c_addr == 0xBA) {
        int ver = i2c_read_register(fd, i2c_addr, 0x00, 1, 2);
        if (ver != 0x1801 && ver != 0x0118)
            return false;
        strcpy(ctx->sensor_id, "MT9P006");
        ctx->reg_width = 1;
        return true;
    }
#endif

    int pid = i2c_read_register(fd, i2c_addr, 0x3000, 2, 2);
    int sid = 0;

    switch (pid) {
    case 0x2402:
        sid = 0x0130;
        break;
    /* AR0230 CHIP_VERSION_REG. The Ambarella S3L firmware drives one (its
     * ar0230 module reads 0x3000 at probe); the second value is the same
     * reading with the bytes swapped, as the AR0237's 0x0950 arrives as 0x5009
     * through the reader the S3L HAL uses. */
    case 0x0056:
    case 0x5600:
        sid = 0x0230;
        break;
    case 0x256:
        sid = 0x0237;
        break;
    /* Register 0x3000 reads 0x0950 on the DS-2CD2423G0-I, whose firmware
     * drives that sensor with its ar0237 module. No datasheet to hand: the
     * vendor driver reads this register but does not check it. */
    case 0x5009:
        sid = 0x0237;
        break;
    case 0x2602:
        sid = 0x0331;
        break;
    case 0x2604:
        sid = 0x0330;
        break;
    case 0:
    case 0xffffffff:
    case 0xffff:
        // no response
        return false;
    default:
        break;
    }

    if (sid) {
        sprintf(ctx->sensor_id, "AR%04x", sid);
    }
    return sid;
}

// SC1135 holds no ID in 0x3107/0x3108; it is told by 0x3008 = 0x60 and
// 0x3005 = 0x22. That is the pair the Xiongmai XM510 isp daemon accepts as an
// SC1135 once 0x3107/0x3108 matched none of its IDs: a sweep of every 0x3005
// value with 0x3008 = 0x60 under emulation accepted 0x22 alone. The reads are
// 16-bit addressed, which an 8-bit device takes as a register write, so they
// are made only when 0x3107/0x3108 read empty.
static bool is_smartsens_sc1135(int fd, unsigned char i2c_addr) {
    return i2c_read_register(fd, i2c_addr, 0x3008, 2, 1) == 0x60 &&
           i2c_read_register(fd, i2c_addr, 0x3005, 2, 1) == 0x22;
}

static int detect_smartsens_sensor(sensor_ctx_t *ctx, int fd,
                                   unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    // could be 0x3005 for SC1035, SC1145, SC1135
    int high = i2c_read_register(fd, i2c_addr, 0x3107, 2, 1);
    // early break
    if (high == -1)
        return false;

    int lower = i2c_read_register(fd, i2c_addr, 0x3108, 2, 1);
    if (lower == -1)
        return false;

    int res = high << 8 | lower;
    switch (res) {
    case 0x0010:
        // aka fake Aptina AR0130
        res = 0x1035;
        break;
    case 0x0031:
        strcpy(ctx->sensor_id, "SC031GS");
        return true;
    case 0x0108:
        strcpy(ctx->sensor_id, "SC035GS");
        return true;
    case 0x0132:
        strcpy(ctx->sensor_id, "SC132GS");
        return true;
    case 0x1045:
        break;
    case 0x1145:
        break;
    case 0x1235:
        break;
    case 0x1245:
        /* 0x3020 tells two silicon revisions apart (the Anyka driver picks
         * its init variant by it, 2 or 3); it is not a different part. */
        strcpy(ctx->sensor_id, "SC2145H");
        return true;
    case 0x2032:
        res = 0x2035;
        break;
    case 0x2045:
        break;
    case 0x2135:
        break;
    case 0x2145:
        break;
    case 0x2232: {
        if (i2c_read_register(fd, i2c_addr, 0x3109, 2, 1) == 0x20)
            strcpy(ctx->sensor_id, "SC2235E");
        else // 0x01
            strcpy(ctx->sensor_id, "SC2235P");
        return true;
    }
    case 0x2235:
        break;
    case 0x2238:
        // aka SC4239Р and SC307E
        strcpy(ctx->sensor_id, "SC2315E");
        return true;
    case 0x2245:
        res = 0x1145;
        break;
    case 0x17cb:
        strcpy(ctx->sensor_id, "SC210IoT");
        return true;
    case 0x2300:
        // XM530
        strcpy(ctx->sensor_id, "SC307P");
        return true;
    case 0x2310:
        break;
    case 0x2311:
        // XM
        strcpy(ctx->sensor_id, "SC2315");
        return true;
    case 0x2330:
        strcpy(ctx->sensor_id, "SC307H");
        return true;
    case 0x3035:
        break;
    case 0x3235:
        res = 0x4236;
        break;
    case 0x4210:
        break;
    case 0x4235:
        res = 0x4238;
        break;
    case 0x5235:
        break;
    case 0x5300:
        strcpy(ctx->sensor_id, "SC335E");
        return true;
    case 0xbd2f:
        strcpy(ctx->sensor_id, "SC450AI");
        return true;
    case 0xca13:
        // XM530
        strcpy(ctx->sensor_id, "SC1335T");
        return true;
    case 0xca18:
        // XM530
        strcpy(ctx->sensor_id, "SC1330T");
        return true;
    case 0xcb07:
        // aka SC307C
        strcpy(ctx->sensor_id, "SC2232H");
        return true;
    case 0xcb08:
        res = 0x2320;
        break;
    case 0xcb10:
        res = 0x2239;
        break;
    case 0xcb14:
        res = 0x2335;
        break;
    case 0xcb34:
        strcpy(ctx->sensor_id, "SC230AI");
        return true;
    case 0xcb5c:
        strcpy(ctx->sensor_id, "SC2331");
        return true;
    case 0xcb6a:
        strcpy(ctx->sensor_id, "SC231HAI");
        return true;
    case 0xcb17:
        if (strstr(getchipvendor(), VENDOR_INGENIC))
            strcpy(ctx->sensor_id, "SC2332");
        else
            strcpy(ctx->sensor_id, "SC2232");
        return true;
    case 0xcb1c:
        if (strstr(getchipvendor(), VENDOR_SSTAR))
            strcpy(ctx->sensor_id, "SC200AI");
        else
            strcpy(ctx->sensor_id, "SC337H");
        return true;
    case 0xcc05:
        // AKA AUGE
        res = 0x3235;
        break;
    case 0xcc1a:
        res = 0x3335;
        break;
    case 0xcc40:
        strcpy(ctx->sensor_id, "SC301IoT");
        return true;
    case 0xcc41:
        res = 0x3336;
        break;
    case 0x9c41:
        strcpy(ctx->sensor_id, "SC3336P");
        return true;
    case 0xcd01:
        // XM
        strcpy(ctx->sensor_id, "SC4335P");
        return true;
    case 0xcb3a:
        // XM530
        res = 0x2336;
        break;
    // SC223A, SC2239P and SC233A are one die wearing three labels. Their
    // vendor drivers share a register map byte for byte and differ only in
    // PLL/timing constants (81 vs 84 MHz SCLK, 0x5a0 vs 0x640 VTS) and in the
    // settings index they write to 0x301f -- 0x08, 0x0d, 0x09/0x65. Nothing
    // read-only separates them: no driver so much as touches 0x3109, the
    // register the field reports had hoped would disambiguate them, and it
    // reads 0x01 on unrelated SmartSens parts too, so it is a revision byte.
    // 0x301f only says which init table the running driver loaded, which is a
    // statement about the firmware and not about the silicon. See issue #112.
    // SC223AP is another part with the same ID: the Xiongmai V200 isp daemons
    // take 0xcb3e for an SC223A where 0x801b reads 0 and for an SC223AP
    // otherwise, and run a different driver for each.
    case 0xcb3e: {
        // XM
        int variant = i2c_read_register(fd, i2c_addr, 0x801b, 2, 1);
        strcpy(ctx->sensor_id, variant > 0 ? "SC223AP" : "SC223A");
        return true;
    }
    case 0xcd2e:
        // XM
        strcpy(ctx->sensor_id, "SC401AI");
        return true;
    case 0xcd6b:
        strcpy(ctx->sensor_id, "SC431AI");
        return true;
    case 0xce39:
        strcpy(ctx->sensor_id, "SC430AI");
        return true;
    case 0xce1a:
        // XM
        res = 0x5332;
        break;
    case 0xce1f:
        // XM
        strcpy(ctx->sensor_id, "SC501AI");
        return true;
    case 0xce50:
        strcpy(ctx->sensor_id, "SC5336");
        return true;
    case 0xce78:
        strcpy(ctx->sensor_id, "SC535HAI");
        return true;
    case 0xce7c:
        // XM IPC_NT98566_N8H; see OpenIPC/firmware#3528
        strcpy(ctx->sensor_id, "SC532HAI");
        return true;
    case 0x8e39:
        strcpy(ctx->sensor_id, "SC530AI");
        return true;
    case 0xda23:
        // XM 530
        res = 0x1345;
        break;
    case 0xdc42:
        res = 0x4336;
        break;
    case 0xda4d:
        strcpy(ctx->sensor_id, "SC1346");
        return true;
    case 0x9a4d:
        strcpy(ctx->sensor_id, "SC1A4T");
        return true;
    case 0x9c42:
        strcpy(ctx->sensor_id, "SC4336P");
        return true;
    case 0xc143:
        strcpy(ctx->sensor_id, "SC830AI");
        return true;
    case 0xc170:
        strcpy(ctx->sensor_id, "SC831HAI");
        return true;
    case 0xbd1e:
        strcpy(ctx->sensor_id, "SC850SL");
        return true;
    case 0xbd82:
        strcpy(ctx->sensor_id, "SC465SL");
        return true;
    case 0x8235:
        strcpy(ctx->sensor_id, "SC8238");
        return true;
    // SC2336P and SC2337P both read 0x9b3a once streaming (in standby they
    // read 0xcb3a, as the SC2336 does); the Xiongmai V200 isp daemons tell
    // the SC2337P by 0x801e's low nibble being non-zero.
    case 0x9b3a: {
        int variant = i2c_read_register(fd, i2c_addr, 0x801e, 2, 1);
        strcpy(ctx->sensor_id,
               variant > 0 && variant & 0xf ? "SC2337P" : "SC2336P");
        return true;
    }
    // The four below are what the Xiongmai V200 isp daemons name these IDs.
    case 0xca3f:
        strcpy(ctx->sensor_id, "SC1336");
        return true;
    case 0xda2a:
        strcpy(ctx->sensor_id, "SC120AT");
        return true;
    case 0xeb52:
        strcpy(ctx->sensor_id, "SC202CS");
        return true;
    case 0x2210:
        strcpy(ctx->sensor_id, "SC2210");
        return true;
    case 0xeb2c:
        strcpy(ctx->sensor_id, "SC2355");
        return true;
    case 0:
    case 0xffff:
        // SC1135 has no ID here; only then are two more registers read
        if (is_smartsens_sc1135(fd, i2c_addr)) {
            strcpy(ctx->sensor_id, "SC1135");
            return true;
        }
        return false;
    default:
        SENSOR_ERR("SmartSens", res);
        return false;
    }

    sprintf(ctx->sensor_id, "SC%04x", res);
    return true;
}

static int detect_omni_sensor(sensor_ctx_t *ctx, int fd,
                              unsigned char i2c_addr) {
    int prod_msb;
    int prod_lsb;
    int res;

    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

#if defined(IPCHW_VENDOR_GM) && !defined(STANDALONE_LIBRARY)
    // The OV77xx have one-byte registers: the manufacturer's ID at 0x1C, the
    // product's at 0x0A, whose low byte is the version. The last one read
    // tells the OV7725 (0x21) from the OV7720 (0x20).
    if (i2c_addr == 0x42) {
        static const unsigned char id[][2] = {
            {0x1C, 0x7F}, {0x1D, 0xA2}, {0x0A, 0x77}};
        for (int i = 0; i < 3; i++)
            if (i2c_read_register(fd, i2c_addr, id[i][0], 1, 1) != id[i][1])
                return false;
        res = i2c_read_register(fd, i2c_addr, 0x0B, 1, 1);
        if ((res | 1) != 0x21)
            return false;
        strcpy(ctx->sensor_id, res & 1 ? "OV7725" : "OV7720");
        ctx->reg_width = 1;
        return true;
    }
    // The OV9710/OV9712 at 0x60, also one-byte registers, so the two-byte
    // reads below would write the register they name. Both read 0x97 0x11;
    // the vendor's own driver module is the only thing that tells them apart
    // (fisp_ov9710 on the TRENDnet TV-IP862IC, #321).
    if (i2c_addr == 0x60 && !strcmp(getchipvendor(), VENDOR_GM)) {
        if (i2c_read_register(fd, i2c_addr, 0x1C, 1, 1) != 0x7F ||
            i2c_read_register(fd, i2c_addr, 0x1D, 1, 1) != 0xA2 ||
            i2c_read_register(fd, i2c_addr, 0x0A, 1, 1) != 0x97 ||
            i2c_read_register(fd, i2c_addr, 0x0B, 1, 1) != 0x11)
            return false;
        strcpy(ctx->sensor_id,
               gm_module_loaded("fisp_ov9710") ? "OV9710" : "OV9712");
        ctx->reg_width = 1;
        return true;
    }
#endif

    // HISI_V2 needs width 2. Old OmniVision sensors do not provide mfg_id
    // register.
    prod_msb = i2c_read_register(fd, i2c_addr, 0x300A, 2, 1);
    prod_lsb = i2c_read_register(fd, i2c_addr, 0x300B, 2, 1);
    res = prod_msb << 8 | prod_lsb;

    switch (res) {
    case 0x2710:
    case 0x2715:
    case 0x2718:
    case 0x5647:
    case 0x9732:
        sprintf(ctx->sensor_id, "OV%04x", res);
        return true;
    case 0x4688:
        sprintf(ctx->sensor_id, "OV4689");
        return true;
    case 0x5303:
        if (strstr(getchipvendor(), VENDOR_SSTAR))
            sprintf(ctx->sensor_id, "OS03A10");
        else
            sprintf(ctx->sensor_id, "SP4329");
        return true;
    case 0x5304:
        sprintf(ctx->sensor_id, "OS04A10");
        return true;
    case 0x5305:
        sprintf(ctx->sensor_id, "OS05A10");
        return true;
    case 0x5308:
        sprintf(ctx->sensor_id, "OS08A10");
        return true;
    default:
        break;
    }

    // Check OmniVision ManufacturerID
    int mfg_msb = i2c_read_register(fd, i2c_addr, 0x301C, 1, 1);
    int mfg_lsb = i2c_read_register(fd, i2c_addr, 0x301D, 1, 1);
    if (mfg_msb == -1 || mfg_lsb == -1 || mfg_msb != 0x7f || mfg_lsb != 0xa2)
        return false;

    prod_msb = i2c_read_register(fd, i2c_addr, 0x300A, 1, 1);
    // early break
    if (prod_msb == -1)
        return false;

    prod_lsb = i2c_read_register(fd, i2c_addr, 0x300B, 1, 1);
    if (prod_lsb == -1)
        return false;

    res = prod_msb << 8 | prod_lsb;

    // skip empty result
    if (!res)
        return false;

    // model mapping
    switch (res) {
    case 0x2770:
        res = 0x2718;
        break;
    case 0x4688:
        res = 0x4689;
        break;
    case 0x9711:
        res = 0x9712;
        break;
    case 0x2710:
    case 0x2715:
    case 0x9732:
    case 0x9750:
        // for models with identical ID for model name
        break;
    case 0x5305:
        sprintf(ctx->sensor_id, "OS05A");
        break;
    case 0:
    case 0xffff:
        return false;
    default:
        SENSOR_ERR("OmniVision", res);
        return false;
    }
    sprintf(ctx->sensor_id, "OV%04x", res);

    return true;
}

/* The Hi3516CV610 back-end reads a register as one transfer: the address,
 * then a repeated start. A GC4653 takes two-byte addresses, and one byte
 * followed by a repeated start wedges it -- every later transfer on the bus
 * fails until the sensor is reset (#271, isolated there one transfer at a
 * time). It sits at 0x52, which only this probe visits, so on those boards
 * detection found nothing and the camera came up without video
 * (OpenIPC/firmware#3071). The same #271 measurements showed that a one-byte
 * write ending in a stop and a read on its own both leave it answering, so
 * there the byte-address read is those two transfers. That is the two-phase
 * write and read of SCCB, which GalaxyCore parts take. Replaceable so that
 * sensors_test can watch it. */
static read_register_t galaxycore_split_read = universal_i2c_read_register;

static int sweep_read_register(int fd, unsigned char i2c_addr,
                               unsigned int reg_addr, unsigned int reg_width,
                               unsigned int data_width);
static int sweep_counted_read(read_register_t read, int fd,
                              unsigned char i2c_addr, unsigned int reg_addr,
                              unsigned int reg_width, unsigned int data_width);

static int galaxycore_narrow_read(int fd, unsigned char i2c_addr,
                                  unsigned int reg) {
    if (chip_generation != HISI_OT)
        return i2c_read_register(fd, i2c_addr, reg, 1, 1);
    /* On a swept bus this goes past the reader the sweep installed, so it
     * keeps that reader's count: once the bus has timed out it is not
     * touched again from here either. */
    if (i2c_read_register == sweep_read_register)
        return sweep_counted_read(galaxycore_split_read, fd, i2c_addr, reg, 1,
                                  1);
    return galaxycore_split_read(fd, i2c_addr, reg, 1, 1);
}

/* A GalaxyCore ID read a byte-address at a time, 0 when it is not one. */
static int galaxycore_narrow_id(int fd, unsigned char i2c_addr) {
    int prod_msb = galaxycore_narrow_read(fd, i2c_addr, 0xf0);
    if (prod_msb == -1)
        return 0;
    int prod_lsb = galaxycore_narrow_read(fd, i2c_addr, 0xf1);
    if (prod_lsb == -1)
        return 0;
    return prod_msb << 8 | prod_lsb;
}

static int detect_galaxycore_sensor(sensor_ctx_t *ctx, int fd,
                                    unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    /* The byte-address ID first. A two-byte address is a write as far as a
     * part with one-byte addresses is concerned: reading 0x3f0 sends 0x03,
     * 0xf0, and such a part stores 0xf0 in its register 0x03. On an SP2305 /
     * OV2735 that is the exposure, and a camera that was streaming went white
     * and stayed white until its streamer restarted -- the GC1004 this
     * address was added for has its exposure at 0x03 too. Every part this
     * probe has ever named by its byte-address ID is named here before
     * anything is written to it. */
    int res = galaxycore_narrow_id(fd, i2c_addr);
    switch (res) {
    case 0x1004:
    case 0x1024:
    case 0x1034:
    case 0x1054:
    case 0x2023:
    case 0x2033:
    case 0x2053:
    case 0x2063:
    case 0x2083:
    case 0x2093:
    case 0x3003:
    case 0x4023:
    case 0x4653:
    case 0x46c3:
    case 0x5035:
    case 0x5603:
        sprintf(ctx->sensor_id, "GC%04x", res);
        ctx->reg_width = 1;
        return true;
    }

    int prod_msb = i2c_read_register(fd, i2c_addr, 0x3f0, 2, 1);
    int prod_lsb = i2c_read_register(fd, i2c_addr, 0x3f1, 2, 1);
    if (prod_msb == -1 || prod_lsb == -1)
        return false;

    int wide = prod_msb << 8 | prod_lsb;
    switch (wide) {
    // GC1084 and GC3003 as the Xiongmai V200 isp daemons read them, at
    // 0x3f0/0x3f1 with two-byte addresses (I2C address 0x37)
    case 0x1084:
    case 0x3003:
    case 0x2053:
    case 0x2083:
    case 0x2093:
    case 0x4023:
    case 0x4653:
    case 0x8613:
        // named through two-byte addresses, so that is what the part takes
        sprintf(ctx->sensor_id, "GC%04x", wide);
        ctx->reg_width = 2;
        return true;
    case 0xffff:
        // no response
        return false;
    }
    if (res && res != 0xffff)
        SENSOR_ERR("GalaxyCore", res);
    return false;
}

static int detect_superpix_on_page0(sensor_ctx_t *ctx, int fd,
                                    unsigned char i2c_addr);

static int detect_superpix_sensor(sensor_ctx_t *ctx, int fd,
                                  unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    /* The ID is on page 0, and the page is left as it was found. A streamer
     * driving this sensor writes its exposure to page 1 and does not select
     * the page again before every write, so a probe that leaves page 0
     * selected sends the next exposure to the wrong page. One data byte: two
     * wrote 0x00 on into 0xFE as well. */
    int page = i2c_read_register(fd, i2c_addr, 0xFD, 1, 1);
    if (page > 0)
        i2c_write_register(fd, i2c_addr, 0xFD, 1, 0x00, 1);
    int res = detect_superpix_on_page0(ctx, fd, i2c_addr);
    if (page > 0)
        i2c_write_register(fd, i2c_addr, 0xFD, 1, page, 1);
    return res;
}

static int detect_superpix_on_page0(sensor_ctx_t *ctx, int fd,
                                    unsigned char i2c_addr) {
    int prod_msb = i2c_read_register(fd, i2c_addr, 0x02, 1, 1);
    if (prod_msb == -1)
        return false;

    int prod_lsb = i2c_read_register(fd, i2c_addr, 0x03, 1, 1);
    if (prod_lsb == -1)
        return false;

    int prod_mod = i2c_read_register(fd, i2c_addr, 0x04, 1, 1);
    int res2 = (prod_msb << 16) | (prod_lsb  << 8) | prod_mod;

    int res = prod_msb << 8 | prod_lsb;
    if (!res)
        return false;

    // This probe matches a register family (0xFD-paged, id at 0x02/0x03) that
    // the WillSemi group ships under both SuperPix (SP) and OmniVision (OV/OS)
    // part numbers, so the vendor follows the id we matched, not the probe that
    // found it. Every branch sets it; get_sensor_id_i2c() does not override.
    switch (res) {
    case 0x140a:
        strcpy(ctx->vendor, "SuperPix");
        sprintf(ctx->sensor_id, "SP%04x", res);
        return true;
    // OmniVision OV2735. SuperPix ships the same die as SP2305 — identical
    // paged register map and the same 0x2735 id, so the two labels cannot be
    // told apart by detection alone
    case 0x2735:
        strcpy(ctx->vendor, "OmniVision");
        sprintf(ctx->sensor_id, "OV%04x", res);
        return true;
    case 0x4308:
        strcpy(ctx->vendor, "OmniVision");
        sprintf(ctx->sensor_id, "OS04B10");
        return true;
    case 0x5302:
        strcpy(ctx->vendor, "SuperPix");
        sprintf(ctx->sensor_id, "SP2308"); // or OmniVision OS02M10
        return true;
    case 0x5303:
        strcpy(ctx->vendor, "OmniVision");
        sprintf(ctx->sensor_id, "OS03B10");
        return true;
    case 0x5602:
        strcpy(ctx->vendor, "OmniVision");
        sprintf(ctx->sensor_id, "OS02G10");
        return true;
    }

    switch (res2) {
    case 0x530444:
        strcpy(ctx->vendor, "OmniVision");
        sprintf(ctx->sensor_id, "OS04D10");
        return true;
    // OS04L10: 0x5304 0x4c 0x10, the 4-byte ID at 0x02..0x05 on page 0
    // (Reolink E1, SigmaStar Ifado).
    case 0x53044c:
        if (i2c_read_register(fd, i2c_addr, 0x05, 1, 1) == 0x10) {
            strcpy(ctx->vendor, "OmniVision");
            strcpy(ctx->sensor_id, "OS04L10");
            return true;
        }
        break;
    }

    prod_msb = i2c_read_register(fd, i2c_addr, 0xfa, 1, 1);
    // early break
    if (prod_msb == -1)
        return false;

    prod_lsb = i2c_read_register(fd, i2c_addr, 0xfb, 1, 1);
    if (prod_lsb == -1)
        return false;

    res = prod_msb << 8 | prod_lsb;
    if (!res)
        return false;

    switch (res) {
    // hax, sensor doesnt seem to have id register
    case 0x2073:
    case 0x0000:
        res = 0x2305;
        break;
    case 0xffff:
        // no response
        return false;
    default:
        SENSOR_ERR("SuperPix", res);
        return false;
    }

    if (res) {
        strcpy(ctx->vendor, "SuperPix");
        sprintf(ctx->sensor_id, "SP%04x", res);
    }

    return res;
}

static int detect_techpoint_adc(sensor_ctx_t *ctx, int fd,
                                unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int prod_msb = i2c_read_register(fd, i2c_addr, 0xfe, 1, 1);
    if (prod_msb == -1)
        return false;

    int prod_lsb = i2c_read_register(fd, i2c_addr, 0xff, 1, 1);
    if (prod_lsb == -1)
        return false;

    int res = prod_msb << 8 | prod_lsb;
    if (!res)
        return false;
    else
        sprintf(ctx->sensor_id, "TP%04x", res);

    return res;
}

static int detect_imagedesign_sensor(sensor_ctx_t *ctx, int fd,
                                     unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int msb = i2c_read_register(fd, i2c_addr, 0x3000, 2, 1);
    if (msb == -1)
        return false;

    int lsb = i2c_read_register(fd, i2c_addr, 0x3001, 2, 1);
    if (lsb == -1)
        return false;

    int res = msb << 8 | lsb;
    switch (res) {
    case 0x2003:
    case 0x2006:
        sprintf(ctx->sensor_id, "MIS%04x", res);
        return true;
    // MIS2008 and MIS2009 both read 0x2008: Ingenic's mis2008 driver and its
    // t23/t41 mis2009 drivers all check for it, and the two are the same
    // 1936x1096 2.79um die (the 2009 adds DVP). Nothing read-only is known to
    // separate them. The MIS2008 datasheet (2021, p.39) gives DEVICE_ID 0x2009
    // instead, but no MIS2008 driver accepts that.
    case 0x2008:
        strcpy(ctx->sensor_id, "MIS2008");
        return true;
    // MIS2031 (Rockchip SDK driver) and MIS2032 (Sophgo and Ingenic drivers)
    // share 0x2009 -- the 90fps HDR successors of the 0x2008 die.
    case 0x2009:
        strcpy(ctx->sensor_id, "MIS2031");
        return true;
    case 0x20e1:
        strcpy(ctx->sensor_id, "MIS20S1");
        return true;
    // MIS4001 and MIS5001 both read 0x1311: every MIS5001 driver checks for it
    // (Ingenic, Sophgo cvi_sensor, Rockchip RV1106 -- which even logs
    // "Detected mis4001"). Nothing read-only is known to separate them.
    case 0x1311:
        strcpy(ctx->sensor_id, "MIS4001");
        return true;
    case 0x5003:
        strcpy(ctx->sensor_id, "MIS5011");
        return true;
    }

    // MIS40C1 is not identified at 0x3000; its Sophgo driver reads 0x03fc from
    // 0x541d/0x541e. (Ingenic's checks 0x0004 at 0x3004/0x3005, but on MIS2008
    // that is BROADCAST_ID, read-write with reset default 0x0004, so it would
    // match any MIS part.)
    msb = i2c_read_register(fd, i2c_addr, 0x541d, 2, 1);
    lsb = i2c_read_register(fd, i2c_addr, 0x541e, 2, 1);
    if (msb == 0x03 && lsb == 0xfc) {
        strcpy(ctx->sensor_id, "MIS40C1");
        return true;
    }

    return false;
}

static int detect_visemi_sensor(sensor_ctx_t *ctx, int fd,
                                unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int res = i2c_read_register(fd, i2c_addr, 0x3000, 2, 2);

    switch (res) {
    case 0x4388:
        break;
    case 0:
    case 0xffffffff:
    case 0xffff:
        // no response
        return false;
    default:
        SENSOR_ERR("ViSemi", res);
        return false;
    }
    sprintf(ctx->sensor_id, "VS%04x", res);

    return true;
}

static int detect_cvsens_sensor(sensor_ctx_t *ctx, int fd,
                                     unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int msb = i2c_read_register(fd, i2c_addr, 0x3003, 2, 1);
    if (msb == -1)
        return false;

    int lsb = i2c_read_register(fd, i2c_addr, 0x3002, 2, 1);
    if (lsb == -1)
        return false;

    int res = msb << 8 | lsb;

    switch (res) {
    case 0x2004:
        sprintf(ctx->sensor_id, "CV2003");
        return true;
    case 0x2005:
        sprintf(ctx->sensor_id, "CV%04x", res);
		return true;
    default:
        SENSOR_ERR("CVSENS", res);
        return false;
    }
}

#ifndef STANDALONE_LIBRARY
/* PrimeSensor PS52xx, as the Anyka EV200/EV300 drivers read it: the ID is in
 * bank 0, registers 0x00/0x01, byte addresses, and the bank is selected
 * through 0xef. The bank is put back as it was found, like the SuperPix page:
 * a streamer driving the sensor writes its exposure to another bank. */
static int detect_primesensor_sensor(sensor_ctx_t *ctx, int fd,
                                     unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int bank = i2c_read_register(fd, i2c_addr, 0xef, 1, 1);
    if (bank == -1 || bank == 0xff)
        return false;
    /* A bank that cannot be selected would make the ID reads come from the
     * wrong one: give up rather than name the sensor from them. */
    if (bank && i2c_write_register(fd, i2c_addr, 0xef, 1, 0x00, 1) < 0)
        return false;
    int msb = i2c_read_register(fd, i2c_addr, 0x00, 1, 1);
    int lsb = i2c_read_register(fd, i2c_addr, 0x01, 1, 1);
    /* Retried once: a streamer driving this sensor writes to the bank it
     * left selected. */
    if (bank && i2c_write_register(fd, i2c_addr, 0xef, 1, bank, 1) < 0)
        i2c_write_register(fd, i2c_addr, 0xef, 1, bank, 1);
    if (msb == -1 || lsb == -1)
        return false;

    int res = msb << 8 | lsb;
    switch (res) {
    case 0x5250:
    case 0x5260:
    case 0x5268:
    case 0x5270:
    case 0x5280:
        sprintf(ctx->sensor_id, "PS%04x", res);
        return true;
    default:
        SENSOR_ERR("PrimeSensor", res);
        return false;
    }
}

/* BYD BF3703 (VGA, Anyka EV200 SDK), ID at byte registers 0xfc/0xfd. */
static int detect_byd_sensor(sensor_ctx_t *ctx, int fd,
                             unsigned char i2c_addr) {
    if (i2c_change_addr(fd, i2c_addr) < 0)
        return false;

    int msb = i2c_read_register(fd, i2c_addr, 0xfc, 1, 1);
    if (msb == -1)
        return false;
    int lsb = i2c_read_register(fd, i2c_addr, 0xfd, 1, 1);
    if (lsb == -1)
        return false;

    int res = msb << 8 | lsb;
    switch (res) {
    case 0x3703:
        sprintf(ctx->sensor_id, "BF%04x", res);
        return true;
    default:
        SENSOR_ERR("BYD", res);
        return false;
    }
}
#endif /* !STANDALONE_LIBRARY */

/* The address a port probe is held to, and the one it leaves to another port
 * on its bus (hal_sensor_port_addrs); 0 for neither, as every other probe. */
static sensor_port_addr_t port_addr;

/* Hold the probe to port `port`'s addresses, where ports share a bus. */
static void set_port_addrs(int port) {
    port_addr = hal_sensor_port_addrs ? hal_sensor_port_addrs[port]
                                      : (sensor_port_addr_t){0};
}

static int detect_possible_sensors(sensor_ctx_t *ctx, int fd,
                                   int (*detect_fn)(sensor_ctx_t *ctx, int,
                                                    unsigned char),
                                   int type) {
    sensor_addr_t *sdata =
        port_addr.addrs ? port_addr.addrs : possible_i2c_addrs;
    if (sdata == NULL)
        return false;

    while (sdata->sensor_type) {
        if (sdata->sensor_type == type) {
            unsigned char *addr = sdata->addrs;
            for (; *addr; addr++) {
                if ((port_addr.only && *addr != port_addr.only) ||
                    *addr == port_addr.skip)
                    continue;
                if (detect_fn(ctx, fd, *addr)) {
                    ctx->addr = *addr;
                    return true;
                };
            }
        }
        sdata++;
    }
    return false;
}

/* A bus the HAL did not nominate is left alone once transfers on it keep
 * timing out. A controller with nothing on its pads can wait out its whole
 * timeout on every transfer where a working bus would say NACK at once: on an
 * NT98566 two such buses, one second a transfer, held `ipcinfo` for 27 s at
 * boot (OpenIPC/firmware#1889). Only a timeout counts, and only several in a
 * row, so an empty bus is still probed in full and one hiccup costs nothing.
 * A failure that took half a second is enough alone, whatever its errno:
 * SigmaStar's driver waits 10 s and then says EPERM, as it does for a NACK.
 * After that every read fails without touching the bus; the write that puts a
 * register page back does not come through here and still goes out. */
#define SWEEP_BUS_TIMEOUTS 2
#define SWEEP_BUS_STALL_MS 500
static read_register_t sweep_bus_read;
static int sweep_timeouts;

static long long monotonic_ms(void) {
    struct timespec t;

    if (clock_gettime(CLOCK_MONOTONIC, &t))
        return 0;
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}
static long long (*sweep_clock_ms)(void) = monotonic_ms;

static int sweep_counted_read(read_register_t read, int fd,
                              unsigned char i2c_addr, unsigned int reg_addr,
                              unsigned int reg_width, unsigned int data_width) {
    if (sweep_timeouts >= SWEEP_BUS_TIMEOUTS)
        return -1;

    const long long start = sweep_clock_ms();
    errno = 0;
    int val = read(fd, i2c_addr, reg_addr, reg_width, data_width);
    if (val == -1 && sweep_clock_ms() - start >= SWEEP_BUS_STALL_MS)
        sweep_timeouts = SWEEP_BUS_TIMEOUTS;
    else if (val == -1 && errno == ETIMEDOUT)
        sweep_timeouts++;
    else
        sweep_timeouts = 0;
    return val;
}

static int sweep_read_register(int fd, unsigned char i2c_addr,
                               unsigned int reg_addr, unsigned int reg_width,
                               unsigned int data_width) {
    return sweep_counted_read(sweep_bus_read, fd, i2c_addr, reg_addr,
                              reg_width, data_width);
}

static bool get_sensor_id_i2c(sensor_ctx_t *ctx) {
    bool detected = false;
    int fd = open_i2c_sensor_fd(i2c_adapter_nr);
    if (fd == -1)
        return false;

    sensor_read_register = i2c_read_register;
    sensor_write_register = i2c_write_register;
    if (detect_possible_sensors(ctx, fd, detect_soi_sensor, SENSOR_SOI)) {
        strcpy(ctx->vendor, "Silicon Optronics");
        ctx->reg_width = 1;
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_onsemi_sensor,
                                       SENSOR_ONSEMI)) {
        strcpy(ctx->vendor, "ON Semiconductor");
        ctx->data_width = 2;
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_omni_sensor,
                                       SENSOR_OMNIVISION)) {
        strcpy(ctx->vendor, "OmniVision");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_sony_sensor,
                                       SENSOR_SONY)) {
        strcpy(ctx->vendor, "Sony");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_smartsens_sensor,
                                       SENSOR_SMARTSENS)) {
        strcpy(ctx->vendor, "SmartSens");
        detected = true;
    /* SuperPix before GalaxyCore. On HiSilicon both are probed at the same
     * device (0x78 and 0x79 are one 7-bit address), and the SuperPix probe
     * only ever reads and writes a byte-address at a time, so a sensor of
     * that family is named before any two-byte address reaches it -- which on
     * a one-byte-address part is a register write. */
    } else if (detect_possible_sensors(ctx, fd, detect_superpix_sensor,
                                       SENSOR_SUPERPIX)) {
        // vendor is set by the probe itself: this register family carries both
        // SuperPix and OmniVision part numbers
        ctx->reg_width = 1;
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_galaxycore_sensor,
                                       SENSOR_GALAXYCORE)) {
        // the probe sets reg_width: one byte or two, by the ID it matched
        strcpy(ctx->vendor, "GalaxyCore");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_techpoint_adc,
                                       SENSOR_TECHPOINT)) {
        strcpy(ctx->vendor, "TechPoint");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_imagedesign_sensor,
                                       SENSOR_IMAGEDESIGN)) {
        strcpy(ctx->vendor, "ImageDesign");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_visemi_sensor,
                                       SENSOR_VISEMI)) {
        strcpy(ctx->vendor, "ViSemi");
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_cvsens_sensor,
                                       SENSOR_CVSENS)) {
        strcpy(ctx->vendor, "CVSENS");
        detected = true;
#ifndef STANDALONE_LIBRARY
    } else if (detect_possible_sensors(ctx, fd, detect_primesensor_sensor,
                                       SENSOR_PRIMESENSOR)) {
        strcpy(ctx->vendor, "PrimeSensor");
        ctx->reg_width = 1;
        detected = true;
    } else if (detect_possible_sensors(ctx, fd, detect_byd_sensor,
                                       SENSOR_BYD)) {
        strcpy(ctx->vendor, "BYD");
        ctx->reg_width = 1;
        detected = true;
#endif
    }
exit:
    close_sensor_fd(fd);
    hal_cleanup();
    return detected;
}

/* The do-nothing stand-in for chips whose bus needs no address change. It has
 * always been empty; returning explicitly is the difference between "no change
 * needed, fine" and whatever happened to be in the return register. */
static int dummy_change_addr(int fd, unsigned char addr) {
    (void)fd;
    (void)addr;

    return 0;
}

static bool get_sensor_id_spi(sensor_ctx_t *ctx) {
    if (open_spi_sensor_fd == NULL || spi_read_register == NULL)
        return false;

    int fd = open_spi_sensor_fd();
    if (fd < 0)
        return false;

    /* Borrowed, not taken: both are process-global function pointers and the
     * i2c sweep that runs after this probe needs them back the way the HAL
     * left them. Leaving the dummy addr-setter installed is the dangerous
     * half -- it reports success without issuing ioctl(I2C_SLAVE), and
     * universal_i2c_read_register, the reader every HAL but HiSilicon and XM
     * leaves in place, ignores its address argument and plain read()s the
     * descriptor. It can only ever reach the slave that call selected.
     *
     * No board hits that today, and it is worth being exact about why rather
     * than leaving a scary comment: HiSilicon is the only vendor that installs
     * open_spi_sensor_fd, so it is the only vendor that reaches this function
     * at all, and HiSilicon carries the address per message (I2C_RDWR) and
     * does not consult the pointer. Measured both ways -- an A/B with and
     * without this restore found the sensor either way on a lab Hi3516AV300
     * and on a lab SSC30KQ. The restore is here so that stays true when some
     * other vendor gains SPI sensor support, which is the moment the latent
     * version of this becomes a real one. */
    read_register_t saved_read = sensor_read_register;
    int (*saved_change_addr)(int, unsigned char) = i2c_change_addr;

    sensor_read_register = spi_read_register;
    i2c_change_addr = dummy_change_addr;

    int res = detect_sony_sensor(ctx, fd, 0);
    if (res) {
        strcpy(ctx->vendor, "Sony");
    }
    close(fd);

    sensor_read_register = saved_read;
    i2c_change_addr = saved_change_addr;

    return res;
}

/* get_sensor_id_i2c() with the reader above in place. The probes call
 * i2c_read_register by that name, so it is the global that is borrowed, and
 * given back as the HAL left it. */
static bool get_sensor_id_on_swept_bus(sensor_ctx_t *ctx) {
    sweep_timeouts = 0;
    /* getsensorid() takes no lock. A second thread that finds the reader already
     * borrowed must not save it as the HAL's: it would then call itself. */
    const read_register_t reader = i2c_read_register;
    if (reader != sweep_read_register)
        sweep_bus_read = reader;
    i2c_read_register = sweep_read_register;

    const bool found = get_sensor_id_i2c(ctx);

    i2c_read_register = sweep_bus_read;
    sensor_read_register = i2c_read_register;
    return found;
}

/* Which i2c adapter a descriptor is on, 0 if that is not known. Some HAL
 * openers answer several numbers with one bus -- Novatek's gives /dev/i2c-0 for
 * 5, and /dev/i2c-1 for every number on some dies -- and the sweep probed it
 * again each time. Only an i2c-dev node (major 89) is proof of the adapter: a
 * vendor's own sensor-bus device takes the number some other way. */
#define I2C_DEV_MAJOR 89
static dev_t i2c_adapter_of_fd(int fd) {
    struct stat st;

    if (fstat(fd, &st) || !S_ISCHR(st.st_mode) ||
        major(st.st_rdev) != I2C_DEV_MAJOR)
        return 0;
    return st.st_rdev;
}
/* A seam: the test has no i2c adapters. */
static dev_t (*i2c_fd_adapter)(int fd) = i2c_adapter_of_fd;

/* Is the bus there at all? A liveness check and nothing more: the probes below
 * (get_sensor_id_i2c) open the adapter again and close what they opened, so the
 * descriptor taken here has no further use.
 *
 * It used to be taken and dropped on the floor. getsensorid() runs afresh on
 * every pipeline reload, so a long-lived caller leaked one /dev/i2c-N
 * descriptor per reload — and up to six, once the fall-through loop below
 * started sweeping the other adapters. Enough of them and open()/accept() start
 * failing process-wide, which for a daemon looks like a camera that is still
 * running and has stopped answering rather than like a descriptor leak.
 * Measured on a lab ssc30kq: exactly one per SIGHUP before, none after.
 *
 * The test is `fd < 0`, not the `!fd` it replaces: open() reports failure as
 * -1, so the old form read a failed open as success and only the impossible
 * descriptor 0 as failure. */
static bool i2c_bus_openable(int adapter_nr, dev_t *dev) {
    int fd = open_i2c_sensor_fd(adapter_nr);
    if (fd < 0)
        return false;

    *dev = i2c_fd_adapter(fd);
    close_sensor_fd(fd);
    return true;
}

/* Before every probe, not just the first one in the process and not just the
 * first bus in the sweep.
 *
 * getchipname() sets the HAL up once and then returns its cached answer
 * forever, so anything the setup did to make the sensor answerable was done
 * once too. On Ingenic that is the sensor's clock, and the vendor SDK gates it
 * off when it tears a pipeline down: a second probe in the same process then
 * found an unclocked sensor and reported that the board has none. A fresh
 * process got it right, which is what made it look like the hardware rather
 * than us.
 *
 * The same used to hold within a single probe. get_sensor_id_i2c() ends in
 * hal_cleanup(), and on HiSilicon V4 and OT that put the sensor CRG back the
 * way it was found -- gating the clock off again, so every bus after the first
 * in the sweep below read an unclocked sensor. That restore is now entitled
 * rather than unconditional: it undoes an ungate this process performed and
 * nothing else, so it no longer fights the sweep, nor a consumer whose
 * pipeline is streaming while we probe (OpenIPC/firmware#2439). */
static bool sensor_armed;

static bool arm_sensor_clock(void) {
    sensor_armed = true;
    if (hal_enable_sensor_clock)
        hal_enable_sensor_clock();
    return !port_addr.clock_on || port_addr.clock_on();
}

/* What the last probe_sensor() already covered, so detect_sensors() does not
 * probe an empty bus twice -- on a SoC with unmuxed adapters every probe of
 * one is a run of controller timeouts. */
static int probed_preferred_adapter = -1;
static bool found_by_sweep;

/* Adapter zero is the process default. If the HAL maps all sensor ports
 * elsewhere, give it the same timeout budget as a bus in the sweep. */
static bool probe_initial_bus(sensor_ctx_t *ctx) {
    if (i2c_adapter_nr == 0 && hal_sensor_buses && hal_sensor_buses[0] >= 0) {
        for (const int *bus = hal_sensor_buses; *bus >= 0; bus++)
            if (*bus == 0)
                return get_sensor_id_i2c(ctx);
        return get_sensor_id_on_swept_bus(ctx);
    }
    return get_sensor_id_i2c(ctx);
}

static bool probe_sensor(sensor_ctx_t *ctx) {
    if (!getchipname())
        return false;

    const int preferred_adapter = i2c_adapter_nr;
    dev_t probed[7] = {0}; /* the preferred bus and the sweep's six */
    int nprobed = 0;
    dev_t dev = 0;
    probed_preferred_adapter = preferred_adapter;
    found_by_sweep = false;

    // Use common settings as default
    ctx->data_width = 1;
    ctx->reg_width = 2;

    /* Try the initial bus first. A missing adapter is no longer the end
     * of the probe: the sweep below can still find the sensor elsewhere. */
    arm_sensor_clock();
    if (i2c_bus_openable(i2c_adapter_nr, &dev)) {
        probed[nprobed++] = dev;
        if (probe_initial_bus(ctx)) {
            strcpy(ctx->control, "i2c");
            return true;
        }
    }

    /* SPI once, not once per i2c bus: open_spi_sensor_fd() takes no adapter
     * number, so every call addresses the very same device. */
    arm_sensor_clock();
    if (get_sensor_id_spi(ctx)) {
        strcpy(ctx->control, "spi");
        return true;
    }

    /* Then the buses the HAL did not nominate. A bus that is not there is not
     * a reason to give up -- this used to `return false` on the first gap in
     * the numbering, and /dev/i2c-1 is missing on most single-bus boards, so
     * the sweep died one iteration in and never reached the buses behind it.
     * The fallback has been dead on that hardware since it was written. */
    for (int i = 0; i <= 5; i++) {
        if (i == preferred_adapter)
            continue;

        i2c_adapter_nr = i;
        if (!i2c_bus_openable(i2c_adapter_nr, &dev))
            continue;

        bool again = false;
        for (int j = 0; dev && j < nprobed; j++)
            again |= probed[j] == dev;
        if (again)
            continue;
        probed[nprobed++] = dev;

        // Use common settings as default
        ctx->data_width = 1;
        ctx->reg_width = 2;

        arm_sensor_clock();
        const bool found = get_sensor_id_on_swept_bus(ctx);
        if (found) {
            strcpy(ctx->control, "i2c");
            found_by_sweep = true;
            return true;
        }
    }

    /* Nothing answered anywhere. Put the adapter number back where the HAL set
     * it: it is process-global and `ipctool i2cget` and friends read it. */
    i2c_adapter_nr = preferred_adapter;

    /* All buses probed, nothing answered. Without this the function fell off
     * the end (UB): the bool came back indeterminate — often true — and the
     * caller then formatted an uninitialised ctx into a garbage name. */
    return false;
}

/* The probe opens sensor descriptors, which quietens the kernel
 * console, and not every way out of it passes a
 * hal_cleanup(): a bus that opens and then has no sensor on it, for one. The
 * console comes back here, on every path, for a consumer that lives on after
 * the probe -- majestic does, and it ran with the console off all along.
 *
 * So does what an arm switched on: the SPI probe, a bus that opened for the
 * arm and not for the probe, and a sweep that ends on an empty bus all return
 * without a cleanup. Only after an arm, which a probe that never got a chip
 * name did not make; after a cleanup that ran this is a no-op, each undo
 * being spent. */
bool getsensorid(sensor_ctx_t *ctx) {
    sensor_armed = false;
    bool found = probe_sensor(ctx);
    if (sensor_armed && hal_cleanup)
        hal_cleanup();
    restore_printk();
    return found;
}

#ifndef STANDALONE_LIBRARY

static bool probe_inventory_sensor(sensor_ctx_t *ctx, int *bus,
                                   bool *kernel_driver) {
    unsigned addr = 0;
    bool suspended = false;
    bool bound = false;
#ifdef IPCHW_VENDOR_ROCKCHIP
    bound = !strcmp(getchipvendor(), VENDOR_ROCKCHIP) &&
            rockchip_bound_imx415(bus, &addr, &suspended);
#endif
    *kernel_driver = false;
    if (!suspended && getsensorid(ctx)) {
        *bus = i2c_adapter_nr;
        return true;
    }
    if (!bound)
        return false;

    strcpy(ctx->sensor_id, "IMX415");
    strcpy(ctx->vendor, "Sony");
    strcpy(ctx->control, "i2c");
    ctx->addr = addr;
    *kernel_driver = true;
    return true;
}

bool inventory_sensor_identity(char *identity, size_t size) {
    sensor_ctx_t ctx = {0};
    int bus;
    bool kernel_driver;
    if (!probe_inventory_sensor(&ctx, &bus, &kernel_driver))
        return false;

    lsnprintf(identity, size, "%s_%s", ctx.sensor_id, ctx.control);
    return true;
}

#endif

/* Parts that answer with the same ID registers, so a probe cannot tell them
 * apart. sensor_id keeps the name it always had -- libipchw consumers pick a
 * driver by it -- and the report says what else it could be. */
static const char *sensor_id_shared_with(const char *sensor_id) {
    /* OS08A10 and OS08A20: 0x300A..C = 53 08 41 and 0x302A = 0xB0 in every
     * revision of both data sheets; the A20 differs only by Nyxel NIR
     * sensitivity, which no register shows. */
    if (!strcmp(sensor_id, "OS08A10"))
        return "OS08A20";
    return NULL;
}

#ifndef STANDALONE_LIBRARY

static void add_sensor_entry(cJSON *j_sensors, sensor_ctx_t *ctx, int bus,
                             bool vi_info) {
    cJSON *j_inner = ctx->j_sensor;
    cJSON_AddItemToArray(j_sensors, j_inner);

    ADD_PARAM("vendor", ctx->vendor);
    ADD_PARAM("model", ctx->sensor_id);
    const char *twin = sensor_id_shared_with(ctx->sensor_id);
    if (twin)
        ADD_PARAM("id_shared_with", twin);
    {
        cJSON *j_inner = cJSON_CreateObject();
        cJSON_AddItemToObject(ctx->j_sensor, "control", j_inner);
        ADD_PARAM_NUM("bus", bus);
        ADD_PARAM("type", ctx->control);
        if (ctx->addr)
            ADD_PARAM_FMT("addr", "0x%x", ctx->addr);
        if (ctx->j_params)
            cJSON_AddItemToObject(ctx->j_sensor, "params", ctx->j_params);

        /* The VI/MIPI state in /proc/umap describes the pipeline, not a bus,
         * so it is reported once, with the first sensor. */
        if (vi_info)
            hisi_vi_information(ctx);
    }
}

/* Every sensor on the board, not just the first one, where the HAL says the
 * board family has more than one (hal_sensor_buses: the Hi3519DV500 reference
 * design's SENSOR0..3 sit on I2C4, I2C5, I2C3 and I2C6). getsensorid() finds
 * the first, as it always has; then only the listed buses are probed.
 *
 * Opt-in, and only the listed buses, because a probe is not a read: the
 * two-byte register address is a write to a one-byte-address part, and some
 * families write page registers. Sweeping every adapter after every hit would
 * do that to whatever codec, PMIC or EEPROM shares a sensor address on any
 * camera. */
cJSON *detect_sensors() {
    sensor_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.j_sensor = cJSON_CreateObject();

    int first_bus;
    bool kernel_driver;
    if (!probe_inventory_sensor(&ctx, &first_bus, &kernel_driver)) {
        cJSON_Delete(ctx.j_sensor);
        return NULL;
    }

    cJSON *j_sensors = cJSON_CreateArray();
    add_sensor_entry(j_sensors, &ctx, first_bus, !kernel_driver);
    if (kernel_driver) {
        cJSON_AddStringToObject(ctx.j_sensor, "source", "kernel-driver");
        return j_sensors;
    }

    /* An SPI sensor leaves i2c_adapter_nr wherever the HAL put it, so there
     * is no i2c bus to sweep around. */
    if (!hal_sensor_buses || strcmp(ctx.control, "i2c"))
        return j_sensors;

    for (int port = 0; hal_sensor_buses[port] >= 0; port++) {
        const int bus = hal_sensor_buses[port];
        set_port_addrs(port);
        /* The first sensor's own port: its bus, unless ports share that bus
         * and the address it answered at is another port's. */
        if (bus == first_bus &&
            (port_addr.only ? port_addr.only == ctx.addr
                            : port_addr.skip != ctx.addr))
            continue;
        /* Found by the fallback sweep: the HAL's own bus and every bus below
         * this one were probed on the way and had nothing. */
        if (found_by_sweep &&
            (bus < first_bus || bus == probed_preferred_adapter))
            continue;

        /* Before the open: the HAL openers take no argument and open the
         * adapter this global names. */
        i2c_adapter_nr = bus;
        dev_t dev;
        if (!i2c_bus_openable(bus, &dev))
            continue;

        sensor_ctx_t more;
        memset(&more, 0, sizeof(more));
        more.data_width = 1;
        more.reg_width = 2;
        more.j_sensor = cJSON_CreateObject();

        if (arm_sensor_clock() && get_sensor_id_i2c(&more)) {
            strcpy(more.control, "i2c");
            add_sensor_entry(j_sensors, &more, bus, false);
        } else {
            /* get_sensor_id_i2c() returns without a cleanup when its own
             * open fails, and what the arm switched must go back. A second
             * cleanup after one that ran is a no-op: each undo is spent. */
            if (hal_cleanup)
                hal_cleanup();
            cJSON_Delete(more.j_sensor);
            if (more.j_params)
                cJSON_Delete(more.j_params);
        }
    }

    port_addr = (sensor_port_addr_t){0};
    /* Process-global, read by `ipctool i2cget` and friends: leave it on the
     * bus the first sensor was found on, as before. */
    i2c_adapter_nr = first_bus;
    restore_printk();
    return j_sensors;
}

#endif

/* getsensorid() drives i2c detection through the process-global i2c_adapter_nr
 * and both entry points below format into one shared sensor_indentity buffer,
 * none of it locked. Two threads calling these at once stomp the adapter number
 * mid-probe (wrong bus -> detection fails -> garbage) and tear the buffer write.
 * Serialise the whole detect-and-format so every returned value is one complete,
 * valid string. */
static pthread_mutex_t sensor_indentity_mtx = PTHREAD_MUTEX_INITIALIZER;
static char sensor_indentity[16];
const char *getsensoridentity() {
    pthread_mutex_lock(&sensor_indentity_mtx);
    sensor_ctx_t ctx;
    const char *ret = NULL;
    if (getsensorid(&ctx)) {
        lsnprintf(sensor_indentity, sizeof(sensor_indentity), "%s_%s",
                  ctx.sensor_id, ctx.control);
        ret = sensor_indentity;
    }
    pthread_mutex_unlock(&sensor_indentity_mtx);
    return ret;
}

const char *getsensorshort() {
    pthread_mutex_lock(&sensor_indentity_mtx);
    sensor_ctx_t ctx;
    const char *ret = NULL;
    if (getsensorid(&ctx)) {
        lsnprintf(sensor_indentity, sizeof(sensor_indentity), "%s",
                  ctx.sensor_id);
        ret = sensor_indentity;
    }
    pthread_mutex_unlock(&sensor_indentity_mtx);
    return ret;
}

/* How many sensor connectors this board family has, where it has more than
 * one and the HAL knows which bus each is on (hal_sensor_buses). Called with
 * the identity lock held: getchipname() sets the HAL up on first use and is
 * not safe to race. */
static int sensor_ports_locked(void) {
    if (!getchipname() || !hal_sensor_buses)
        return 0;
    int n = 0;
    while (hal_sensor_buses[n] >= 0)
        n++;
    return n;
}

int ipchw_sensor_ports(void) {
    pthread_mutex_lock(&sensor_indentity_mtx);
    const int n = sensor_ports_locked();
    pthread_mutex_unlock(&sensor_indentity_mtx);
    return n;
}

/* One connector's bus and nothing else: no fallback to SPI or to the other
 * buses, which getsensorid() does and which would name the sensor on the
 * next connector as this one's. Everything from the HAL's first-use setup to
 * the restore of the process-global adapter number runs under the identity
 * lock, as getsensoridentity() does. */
int ipchw_sensor_probe(int port, ipchw_sensor_t *out) {
    if (!out || port < 0)
        return -1;
    memset(out, 0, sizeof(*out));

    pthread_mutex_lock(&sensor_indentity_mtx);
    if (port >= sensor_ports_locked()) {
        pthread_mutex_unlock(&sensor_indentity_mtx);
        return -1;
    }
    const int bus = hal_sensor_buses[port];
    out->bus = bus;

    const int saved = i2c_adapter_nr;
    set_port_addrs(port);
    /* Before the open: the HAL openers take no argument and open the adapter
     * this global names. */
    i2c_adapter_nr = bus;
    int found = 0;
    dev_t dev;
    if (i2c_bus_openable(bus, &dev)) {
        sensor_ctx_t ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.data_width = 1;
        ctx.reg_width = 2;
        if (arm_sensor_clock() && get_sensor_id_i2c(&ctx)) {
            found = 1;
            lsnprintf(out->model, sizeof(out->model), "%s", ctx.sensor_id);
            const char *twin = sensor_id_shared_with(ctx.sensor_id);
            if (twin)
                lsnprintf(out->twin, sizeof(out->twin), "%s", twin);
        }
        /* Only after an arm: the undo it owes is this probe's. A probe whose
         * own open fails returns without one, and after one that ran this is
         * a no-op, each undo being spent. A bus that would not open was never
         * armed, and a cleanup there would spend a restore somebody else is
         * owed -- the HAL's setup ungates the sensor clock too. */
        if (hal_cleanup)
            hal_cleanup();
    }
    i2c_adapter_nr = saved;
    port_addr = (sensor_port_addr_t){0};
    restore_printk();
    pthread_mutex_unlock(&sensor_indentity_mtx);
    return found;
}
