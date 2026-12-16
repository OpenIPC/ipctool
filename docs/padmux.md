# Pad multiplexing

Every SoC pad can be several things, and which one it is right now is a
hardware register. `libipchw` publishes that through five calls in
`include/ipchw.h` -- three lookups over constant tables, and two accessors
that touch `/dev/mem`:

```c
int ipchw_padmux_by_func(const char *func_name, ipchw_padmux_t *out, int max);
int ipchw_padmux_by_prefix(const char *prefix, ipchw_padmux_t *out, int max);
int ipchw_padmux_by_pad(int pad, ipchw_padmux_t *out, int max);
int ipchw_padmux_get(int pad, ipchw_padmux_t *out);
int ipchw_padmux_set(int pad, const char *func_name);
```

`ipctool reginfo --pads` is all five in one command, and is what to run first
on a board of a family whose table has just been entered. `ipctool gpio mux
<pad>` asks about one pad and `ipctool gpio mux <pad> <function>` changes it;
`<function>` may be a name or a selector value, and `GPIO` is the name that
puts the pad back.

> Until 2026-09 the bare `gpio mux <pad>` form did **not** ask -- it muxed the
> pad to GPIO. A pad that a MISC-style table drop hides from `reginfo --pads`
> still answers here, which is the one place to see it.

## Six vendors, four mechanisms

This is the thing to understand before touching any of it. The API looks like
one question, and underneath it is four different pieces of silicon.

### HiSilicon and Goke -- a selector per pad

One register per pad; a field in its low nibble picks which function the pad
carries. `src/reginfo.c` holds 1333 rows of it as `muxctrl_reg_t`, where
`funcs[]` is **indexed by the selector value** and `"reserved"` fills the
holes so the later indices stay right:

```c
MUXCTRL(EV200_iocfg_reg4, 0x100C0010, "GPIO0_4", "PWM1", "UART1_RXD",
        "I2C1_SDA")
```

Everything the API promises is true here and only here: one register write
selects a function (`IPCHW_PADMUX_F_RMW`), and every alternative of the pad is
in that same field, so one read says which is live
(`IPCHW_PADMUX_F_SHARED_REG`).

**The holes are load-bearing, and a data sheet states them twice.** These rows
are hand-entered, and the document says the same thing in two chapters that do
not agree:

| chapter | shape | for `muxctrl_reg4` |
|---|---|---|
| 2.3 Pin Multiplexing Control Registers | the bit field, value by value | `000: GPIO2_0`, `001: RMII_CLK`, `011: VO_CLK`, `100: SDIO1_CCLK_OUT` |
| 2.4 Software Multiplexed Pins | columns headed "Multiplexed Signal 0", "Signal 1", "Signals 2-4" | `GPIO2_0`, `RMII_CLK`, `VO_CLK`, `SDIO1_CCLK_OUT` |

Chapter 2.3 is the encoding: `010` is not assigned, so `VO_CLK` is 3 and
`SDIO1_CCLK_OUT` is 4. Chapter 2.4 lists the alternatives by **position**,
with the holes closed up, and its last column is a *range* (`2-4`) that never
says which is which. Transcribe that one and every function after a hole is
off by one -- which is what happened to Hi3518EV20X and Hi3516CV200, on 19
registers each, and cost the reporter of issue #135 a working WiFi module
until they read the registers off their own stock firmware.

`tools/check_hisi_padmux.py` diffs a table against chapter 2.3 and will
`--fix` a missing hole (only a hole -- a renamed function makes it refuse, on
the grounds that the parse is then more likely wrong than the table). Data
sheets are not in this repo, so CI cannot run that; `--selftest` runs the
parsing and the row verdicts against a built-in fixture instead, and
`tools/test_pipeline.sh` runs it. The fixture is written in the shape
`pdftotext -layout` actually emits, because every case in it is one that has
silently produced a wrong answer: a value list split by a page break, a
one-bit field, a slashed name, a spelled-out `11: reserved`, and a bit
diagram whose clipped label reads `muxctrl_reg2` when it means `muxctrl_reg22`.

Where it has been run:

**The chapter moves house at Hi3516CV300.** Up to Hi3518EV20X it is chapter
2.3 of the data sheet PDF; from Hi3516CV300 onwards the PDF only mentions
`iocfg_reg55` in passing and the definitions live in the chip's
`<chip>_PINOUT_*.xlsx` instead -- sheet `3.muxctrl_reg Description` on
Hi3516CV300, `3. Pin Control Registers` after it, `3.管脚控制寄存器` in the
Chinese editions, which for Hi3516DV200/EV200/EV300 and Hi3518EV300 are the
only editions shipped -- and `3.管脚复用寄存器` in the older Chinese
Hi3516CV300, Hi3516EV100 and Hi3536D workbooks, and `3.Pin MUX Registers` on
Hi3536C. Two sheets sit next to it and are not the mux: the drive-strength
list (`4. Pin Drive Registers`, `4. pad_ctrl_reg Description`,
`4.管脚驱动能力寄存器`) and, on the Hi3536 parts, `5. Hardware MUX
Relationship`. `pick_sheet()` refuses rather than choose when more than one
name could be it, and `--sheet` settles it. Pass a workbook with `--pinout` and a PDF with
`--datasheet`. The workbook is the better source: it states absolute
addresses, so there is no `--base` to get wrong and a table spread over
several banks needs no special handling.

| table | SoC | rows | result | source |
|---|---|---|---|---|
| `CV100` | Hi3518E V100 | 87 | agrees | PDF, SPC081 + SPC0B0 |
| `AV100` | Hi3516A/D V100 | 123 | 2 holes restored | PDF, SPC050 + SPC080 |
| `EV20X` | Hi3518E V20X | 66 | 19 holes restored | PDF, SPC040 + SPC050 |
| `CV200` | Hi3516C V200 | 66 | 19 holes restored | PDF, SPC040 + SPC050 |
| `CV300` | Hi3516C V300 | 66 | agrees | workbook, EN + CN + SPC010 |
| `EV200` | Hi3516E V200 | 52 | agrees | workbook, SPC011 + SPC012 |
| `EV300` | Hi3516E V300 | 93 | agrees | workbook, SPC011 + SPC012 |
| `_8EV300` | Hi3518E V300 | 56 | agrees | workbook, SPC011 + SPC012 |
| `DV200` | Hi3516D V200 | 99 | agrees | workbook, SPC011 + SPC012 |
| `CV500` | Hi3516C V500 | 104 | agrees | workbook, EN + CN |
| `DV300` | Hi3516D V300 | 113 | agrees | workbook, EN + CN |
| `RCV100` | Hi3536C V100 | 77 | agrees | workbook, EN + CN |
| `DV100` | Hi3536D V100 | 47 | agrees | workbook, EN + CN |
| `AV200` | Hi3519 V101, Hi3516A V200 (+Hi3559/Hi3556 V100) | 106 | agrees | workbook, 4 editions |

Every one was run against at least two independent editions -- two data sheet
revisions, or an English and a Chinese workbook, or two SDK releases -- and
agrees on every selector value, with the checker exiting 0. The only
difference anywhere is a name
(`muxctrl_reg93` on AV100 is `RMII_CLK` in SPC050 and
`RMII_CLK_OUT/MII_TX_CLK` in SPC080, and the table carries the newer
spelling). `CV300`'s count is 66 against 65 registers because
`CV300_muxctrl_reg66` is the `IPCHW_PADMUX_ADDR_NONE` sentinel, which no
document has and is not supposed to.

Two tables still disagree with their documents, and they are not the same
kind of problem. **Incomplete is fine; wrong is not.** A pad a table does not
describe is simply not offered -- `ipchw_padmux_by_pad()` returns nothing for
it, `get()` says nothing, `set()` refuses -- which is exactly how every pad
behaves on a family that has no table at all. A row that names the wrong
function does not degrade, it misleads.

- **`CV610`** (76 rows) is right for one package and wrong for another, and
  `chip_generation == HISI_OT` covers more parts than the name suggests.

  `regs_by_chip()` hands `CV610regs` to everything under `HISI_OT` that is not
  a DV500, which is Hi3516CV608, Hi3516CV610 and Hi3516CV613. And
  "Hi3516CV610" is itself five orderable parts in two packages -- the data
  sheet says so outright: *"Hi3516CV610-10B/20S/20G uses the QFN package,
  while Hi3516CV610-00S/00G uses the TFBGA package."*

  **The ids are per SKU, not per die.** `0x3516C613` is not a separate chip:
  the commit that added it says so -- *"Add id 0x3516c613 for HI3516CV610
  mod. 20S"* -- and `-20S` is one of the QFN parts. So two SKUs of the same
  silicon already report two different ids, which is the useful fact here.

  | part | package | mux map | the table |
  |---|---|---|---|
  | Hi3516CV608 | QFN 9x9, only package | same as CV610 QFN, register for register | correct, 52 of 52 |
  | Hi3516CV610-10B/-20S/-20G | QFN 9x9 | QFN map | correct, 52 of 52 |
  | Hi3516CV610-00S/-00G | TFBGA 12x13.3 | **differs on 25 of the 52 common registers** | wrong on those 25 |
  | Hi3516CV613 | QFN 9x9 -- it *is* Hi3516CV610-20S | QFN map | correct, 52 of 52 |

  The two packages really do encode differently, not just expose different
  pads: on QFN the eMMC data lines share the SDIO0 selector
  (`1: SDIO0_CDATA1/EMMC_DATA1`, value 2 reserved), while on TFBGA they are
  separate values (`1: SDIO0_CDATA1`, `2: EMMC_DATA0`). What reads like
  functions "merged into one slashed entry" is simply the QFN encoding,
  correctly transcribed.

  The table also carries 24 rows for pads only the TFBGA package brings out,
  entered partially -- no GPIO name, and `USB_OVRCUR` where the TFBGA sheet
  says `USB2_OVRCUR`. On a QFN part those describe pads that are not bonded
  out; they are noise rather than a hazard.

  **How bad the TFBGA case is depends on what those parts report**, and no
  one here has one. `CHIP_ID` (SC_CTRL `0x0EE0`, which `hisi_detect_cpu()`
  already reads) is an OTP readback, and `-20S` proving to be `0x3516C613`
  says the fusing does vary by SKU. So a `-00S`/`-00G` most likely reports an
  id of its own, which this build does not know: `get_hisi_chip_id()` would
  print `Got unexpected ID` and return `"unknown"`, `chip_generation` would
  not be set to `HISI_OT`, and `regs_by_chip()` would return NULL. **No table
  rather than the wrong one** -- the safe failure.

  **One 00S turned up, and it is QFN.** An H5SVX-50PSD-V2 with OTP version
  `0x240107` (00S, per the SDK's `svb.h`) reports `0x3516C616`, and every
  sign on that board says QFN, against the data sheet's "00S is TFBGA": its
  factory DDR table is `..._00S_DDR3_128MB_16bit-A7_QFN`, its vendor kernel
  boots `board=dmeb_qfn`, and with OpenIPC's QFN pin setup it found its
  IMX335 on i2c-0 and gave video (OpenIPC/firmware#3186). So `0x3516C616`
  maps to 3516CV610 and gets this table; the SKU letters do not fix the
  package. The SDK's own drivers do not trust them either: its eMMC code
  asks OTP, bit 17 of `0x101E001C` (`EMMC_INPUT_SEL`, set on BGA). That bit
  is the check to add if a TFBGA part ever reports one of these ids.

  The 25 wrong registers only land if a TFBGA part reports `0x3516C610`
  or `0x3516C616`. If one turns up, the fix is a second table selected on its id, and
  the id is the thing to capture from the board. Until then this is left
  alone: changing `CV610regs` to the TFBGA map would break the three QFN SKUs
  and the CV608 it is currently right about.
- **`DV500`** is partial and nothing in it is wrong -- `--pinout` exits 2 on
  it, not 1. It was entered against **Hi3519DV500**, which fits it far better
  than Hi3516DV500 (the two parts differ on 26 of their 131 registers, the
  same SKU split as CV610). 131 registers in the workbook against 102 rows,
  29 absent entirely, and 44 of the rows present carry `"reserved"` at
  selector 0 where the document names the GPIO. Every one of the 96 differing
  rows is a strict **subset** of the document: each function it names sits at
  the right selector value, so nothing is shifted the way the V2 tables were.
  Filling it in is additive, a register at a time. Two different releases of
  the workbook give the same verdict, so it is the table that is short and
  not the document that is stale.

  Five rows used to be genuinely wrong and are now fixed: the table called
  `SVB_PWM0/1/2` plain `PWM0/1/2`, and spelled `MDCK` and `MDIO` as `MDCLK0`
  and `MDIO0`. The document has **no** plain PWM on this part at all, so
  those three were not a harmless abbreviation -- `ipchw_padmux_by_prefix
  ("PWM")` matched them, which is exactly the `SVB_PWM` versus `PWM`
  confusion this file warns about further down.
`AV200` serves four SoCs and there are workbooks for all of them, in two
places that do not look like each other:

- `Hi3519 V101_PINOUT_*` and `Hi3516A V200_PINOUT_*` are in the Hi3519 V101
  **SPC040** release -- and only there. SPC050, the newer one, ships no
  workbook at all, so checking the latest release first finds nothing.
- `Hi3559 V100／Hi3556 V100_PINOUT_*` is in the plain Hi3559 V100 release.

**Hi3519 V101 and Hi3516A V200 have identical mux maps** -- all 106
registers, every selector value, in both the English and Chinese editions of
each -- and the table agrees with all four. Hi3559/Hi3556 V100 differ from
them in exactly 15 registers, and only by lacking an Ethernet function
(`RGMII_*`, `RMII_CLK`, `MDIO`, `EPHY_CLK`, `EPHY_RSTN`) where the others
have one: they are *HD Mobile Camera* parts with no Ethernet brought out.
One table serving all four is right, because the Ethernet-capable pair is a
superset and nothing else differs.

SDK source is no substitute for either: it shows the values a driver
*writes*, and a hole is exactly the value nobody writes.

### SigmaStar -- a selector per peripheral

There is no per-pad selector at all. A field belongs to a *peripheral* and its
value picks which **group of pads** carries it. `reg_fuart_mode` is three bits
of one chip-top register on Infinity6B0:

| value | pads that become FUART |
|---|---|
| 1 | `PAD_FUART_RX`, `PAD_FUART_TX`, `PAD_FUART_CTS`, `PAD_FUART_RTS` |
| 2 | `PAD_GPIO0`, `PAD_GPIO1`, `PAD_GPIO2`, `PAD_GPIO3` |
| 4 | `PAD_SD1_IO0`..`PAD_SD1_IO3` |

So one pad's alternatives are fields in *different* registers, the groups
overlap, and a pad is plain GPIO when nothing claims it. Consequences:

- Rows carry `IPCHW_PADMUX_F_RMW` but not `F_SHARED_REG`, and `gpio_func` is
  -1 on every one of them: getting back to GPIO means dropping every claim,
  which is not one write. Use `ipchw_padmux_set(pad, IPCHW_PADMUX_GPIO)`.
- The field is **in place** and several share a register. I2C0 and I2C1 are
  `[2:0]` and `[5:4]` of `0x1f203c24`; a mask applied at the wrong offset
  takes away an I2C0 routed to a completely different pad.
- A claim is dropped only when it is actually asserted, because the field is
  shared with the rest of its group.
- A handful of modes are selected by a **zero** field (the boot SPI and IR
  pads), which is also what an idle field reads as. `get()` believes a
  positive claim first; `set()` drops those by writing the whole field.
- The registers are 16-bit RIU ports in four-byte slots whose upper half is
  **not mapped**, so every access uses `OP_*_16`. A 32-bit store there writes
  two bytes that do not exist.

- **`m_stPadMuxTbl` is not the whole truth.** Some pads are muxed from banks
  the table never names -- an Ethernet pair by `REG_ETH_GPIO_EN` in ALBANY2, a
  USB pair by the UTMI0 power-down bits -- and the vendor routes exactly those
  through `HalPadSetMode_MISC()`. Their rows are still in the table, and on
  infinity6e they are copy-paste from the pad above them: `PAD_ETH_RN`
  through `PAD_USB2_DP` each claim `SPIHOLDN_MODE` and `EMMC0_8B_MODE_1`
  through **`PAD_SPI_HLD`'s own fields**. Believing them reports six pads as
  carrying whatever the flash HOLD pin carries, and offers to put eMMC data
  lines on the Ethernet magnetics. The generator now reads the MISC dispatch
  and drops a pad's rows when they share no register with what MISC actually
  writes for it -- overlap, not containment, because the vendor is also
  inconsistent about which of a group's modes it lists. Such a pad is listed
  with no modes at all: `by_pad()` returns nothing, `get()` says "cannot say"
  and `set()` refuses.

`src/hal/sstar_reginfo.h` is *not* this. It is the per-pad OEN/OUT/IN
registers of the GPIO controller, which is what `reginfo` dumps on SigmaStar
and what it has always been. Bit 0 of those per-pad registers is the **live
input level**, so a pad's register legitimately changes value with no one
writing it -- do not treat a diff there as a failed restore.

### Ingenic -- four bits in four registers

Pad-centric again, but there is no field: `INT`, `MSK`, `PAT1` and `PAT0`
carry one bit each at the pin's own position, and the nibble they spell is
`enum gpio_function` -- 0..3 the four device functions, 4 and 5 GPIO driven
low and high, 6 GPIO input, 8..11 an interrupt source.

So no register write selects a function. Rows carry no `IPCHW_PADMUX_F_RMW`,
`address` is `IPCHW_PADMUX_ADDR_NONE` and `func_mask` is 0 -- which is
deliberately the safe encoding, because a consumer that composes
`(old & ~0) | func` from such a row writes the register back unchanged rather
than aiming somewhere wrong.

Writes go through the set and clear aliases at `+4` and `+8` of each register,
so one pin changes without reading the other thirty-one, and then the port's
group number goes to `PZGID2LD` at `+0xF0`, which commits the four bits
together. Skipping that commit walks the pad through every intermediate
nibble, half of which are other device functions.

Direction is part of the same nibble as the mux, so "make this GPIO" has to
pick one: a pad already held as GPIO keeps what it had, one coming off a
peripheral becomes an input.

### Novatek -- a field per peripheral, and a gate per pad

NA51089 (NT98560, NT98562, NT98566), NA51055 (NT9852x) and NA51084 (NT98528,
NT98529) are SigmaStar's arrangement with a second lock on it. In the TOP block at `0xF0010000` each peripheral has a location field --
`REG5[7:6]` is I2C3, and 1, 2 and 3 put it on `P_GPIO21/22`, `C_GPIO11/12`
or `DSI_GPIO8/9` -- and each pad has a **gate bit** in one of eight bitmaps
at `TOP + 0xA0..0xE8`, where 1 keeps the pad a GPIO whatever any field says.
The vendor's `pinmux_config_*()` sets both, every time: the field, then
`GPIO_ID_EMUM_FUNC` into the gate of each pad it uses. NA51055 and NA51084
have the same TOP layout without the DSI group, and more S, L and D pads.

Which die it is comes from the TOP chip-ID word (`/proc/nvt_info/nvt_pinmux/
chip_id`), and it names the die rather than the part. NT98560, NT98562 and
NT98566 are all `0x7021` and differ in an eFuse package word whose decoding
the SDK ships as a binary, so the name comes from the banner of the loader
at the start of the flash (`560_DRAM1_...`, built per part), or else from
the DRAM in the package (64 MB is an NT98562, more an NT98566), and is
NT98566 when neither says;
`0x5021` is NA51084, which
u-boot's clock code shows to be the NT98528/NT98529 die (the 529 told apart
by OTP), and reports as NT98528. `0x4821` (NA51055, under which the SDK
mentions both NT98520 and NT98525) and `0xBC21` (NA51090, NT98636) take their
name from the device tree, as before; NA51103 (`0x8B20`) is NT98332G. The
last two have no table: see below.

So a pad's alternatives are **claims**: a name and the field values under
which the pad carries it. `get()` takes the first claim that holds, with the
table sorted most specific first; `set()` writes a claim's fields and clears
the gate. Consequences:

- No row carries `IPCHW_PADMUX_F_RMW` except a GPIO row. A function is a field
  in one register and a bit in another, and a consumer that writes only the
  field leaves the pad a GPIO -- harmless, which is why the row's
  `address`/`func_mask`/`func` still describe the field.
- **Moving a peripheral orphans its old pads.** Put I2C3 on `P_GPIO21` while
  `C_GPIO11` had it and `C_GPIO11` keeps its gate cleared with nothing
  claiming it: `get()` says it cannot name it, which is the truth. The vendor
  code does the same and never gives those gates back.
- `set()` changes as little as it can. Several claims can spell one name --
  `ETH_RMII` on `DSI_GPIO9` is one claim alone and another when `ETH_MDIO` is
  also set -- and the one needing the fewest field changes from what is there
  now wins. A competitor that still wins afterwards is dropped by zeroing a
  field the target does not need: `ETH_MDIO` on `DSI_GPIO9`, the internal
  PHY's management pin, clears `ETH` and so ends RMII.
- **The parallel and CCIR sensor modes ignore the gate.** They put pixel data
  on the HSI pads while the vendor writes those gates to GPIO, so those claims
  hold through it (`NVT_UNGATED` in the table), and `set()` writes the gate to
  GPIO for them as the vendor does -- otherwise a gated claim under the same
  fields would win, CCIR8 sync over CCIR8 data on NA51055's `P_GPIO9`. `gpio mux H_GPIO4 GPIO` on such
  a board has to zero `SENSOR` to mean anything, and does -- the whole parallel
  bus goes with it. The MIPI lanes on the same pads are the opposite: the gate
  cleared and no field at all.
- **The primary LCD** is muxed by `pinmux_select_primary_lcd()`, which the
  display driver reaches through `pinmux_set_host()`: `REG2` `LCD_TYPE` and
  the L and DSI gates. Its claims are named by type -- `LCD_PARALLE_RGB565`
  on the colour pins, `LCD_DE_ENABLE` on the DE pin. TV and HDMI have no pads
  to mux on these parts; `pinmux_set_host()` answers `E_ID` for both.
- Pads are the kernel's GPIO numbers and names: `C_GPIO(n)` is `n`,
  `P_GPIO(n)` is `0x20 + n`, and so on through S, L, D, H, A and DSI. `gpio`
  takes the number or the name (`P_GPIO22`, and the vendor's `MC17` and
  `HSI_GPIO9` as well); the HiSilicon `5_2` form is refused, because it would
  land on a different pad.

Function names are the vendor's, from the `@PAD[NAME]` annotations in
`plat-na51089/top.h` and then `top.csv`: `I2C3_2_SCL`, `UART2_2_RTS`, `SB_CK`
for SIF. Where neither names a pad the name is the option's own -- `SENSOR_12BITS`,
`MIPI_LVDS_CLK0`, `ETH_RMII` -- which, like SigmaStar's `I2C1_MODE_3`, names a
bus and not a wire.

### Xiongmai -- an enable bit per alternative

XM510 and XM530/XM550 keep a pad's mux in the GPIO block at `0x10020000`, as
one enable bit per alternative with all bits clear meaning GPIO. They differ
only in where the bits live:

| part | register | a pad's field |
|---|---|---|
| XM530/XM550 | `0x10020000 + 4 * pad`, one per pad, pads 0..99 | bits 1-3, MUX1..MUX3 (`GPIO_MUX1_EN`..`GPIO_MUX3_EN` in the vendor's `mach-xm530/platform.h`); the same word holds the drive strength and GPIO state |
| XM510 | `0x10020000 + 4 * port`, one per port of eight pins, ports 0..8 (`GPIOn_MULT_USE_EN`) | pin `b`'s bits `b`, `8 + b` and `16 + b` |

So it is HiSilicon's shape -- one register, one field, every row a plain
read-modify-write that leaves the rest of the word alone -- with a bit per
function where HiSilicon has a selector nibble. Hence `func` for MUX1 on
XM530 is `0x2`, and `gpio mux 6 2` and `gpio mux 6 FUNC1` mean the same.

Xiongmai publishes no table of what each pad's alternatives carry, so rows are
named after the selector -- `FUNC1`, `FUNC2`, `FUNC3` -- except where the
vendor's own code says what it puts there, under its own names:

| part | pads | alternative | names | source |
|---|---|---|---|---|
| XM530/XM550 | 9..14 | MUX2 | `FLASH_CLK`, `FLASH_CSN`, `FLASH_DI`, `FLASH_DO`, `FLASH_WPN`, `FLASH_HOLD` | `platform.h` `GPIO_FLASH_*`, `xmsfc_v2.c` |
| XM530/XM550 | 43..50, 52 | MUX1 | `SDIO0_CLK`, `SDIO0_CMD`, `SDIO0_DATA0`..`3`, `SDIO0_DETECT`, `SDIO0_PWSV`, `SDIO0_LENON` | `sdio0_sd.c` `sdio0_powerup()` |
| XM510 | `5_0`..`5_3` | 1st | `SDIO1` | `sdio1_sd.c`, port 5's word |
| XM510 | `6_0`..`6_3` | 1st | `SDIO2` | `sdio2_wifi.c`, port 6's word |

XM510's SD and Wi-Fi drivers write a port's whole word and never say which pin
is clock, command or data, so those pads carry the bus's name, as SigmaStar's
modes do. `chip_generation` is `CHIP_XM510` or `CHIP_XM530` (XM550 is the
XM530 die), set by `xm_detect_cpu()`.

### Fullhan -- a selector per pad, addressed by GPIO number

FH8852, FH8856 and FH8858, V100, V200 and V210, are HiSilicon's shape exactly:
one register per pad in the PMU block at `0xF0000080 + 4 * pad`, and a four-bit
selector (`mfs`) in bits 24..27 of it. The functions each pad offers are the
vendor kernel's own `iopad.h` -- `PINCTRL_FUNC(SSI0_D2, 46, FUNC0, ...)` --
generated into `src/hal/fh_padmux.h`.

Two things are not HiSilicon's:

- **The register is indexed by the vendor's pad id, but a pad is addressed by
  its GPIO number**, which is what the kernel exports (`/sys/class/gpio/GPIO9`
  is pad 46 on V200, pad 44 on V100). Every call takes and returns the GPIO
  number. The few pads with no GPIO function have no number to pass, so they
  appear in a walk of the whole table and nowhere else. A plain number is a
  GPIO number, never a pad id, and the `5_2` spelling is refused.
- **A mux write sets four fields, not one.** The kernel's own mux
  (`fh_pinctrl_func_select()`) writes the selector together with the pad's
  input, output and Schmitt enables, and clears both enables on a pad no
  device claims at boot. A write here does the same as the kernel's.
  `func_mask` covers all four, so a composed read-modify-write does what the
  kernel does; `get()` reads the selector alone. Pull and drive strength are
  left as they are.

The six V200/V210 parts share one table and the two V100 parts another; the
generator proves that by parsing each file rather than assuming it from the
names. FH8856V201 and FH8858V201 are recognised but answer "no table": the
vendor kernel ships none for them. `chip_generation` is one of the
`CHIP_FH*` values in `hal/fh.h`, set by `fh_detect_cpu()`.

Several pads double as boot-flash lines -- on V200, GPIO7..GPIO10 are also
`SSI0_TXD`, `SSI0_RXD`, `SSI0_D2` and `SSI0_D3` -- and neither the table nor
the hardware says whether a board's flash is using them: the pad enables do not
tell (input enable reads set on every pad, output enable reads clear on every
pad). So `ipchw_padmux_set()` refuses, with `IPCHW_PADMUX_IN_USE` and nothing
written, to move a pad off any `SSI0_*` function. `ipchw_padmux_set_forced()`
and `gpio mux <pad> <function> --force` are for whoever knows the board.

### Anyka -- three bits per pad in shared registers

The AK3918AV100 family (AV100, AV100X, EV300L) selects a pad's function with a
three-bit field in one of the SYSCTRL share-pin registers, `0x08000178 + 4 *
reg`, ten pads to a word. Which register and offset belong to a pad is the
vendor kernel's `ak_sharepin[]` (`drivers/pinctrl/anyka/ak_3918av100_pinctrl.c`),
and what each value selects is the device-tree binding header the board trees
use (`XGPIO_016_FUNC_PWM0` is 2). Both are generated into
`src/hal/anyka_padmux.h`, one table per machine, because the driver picks its
rows with `#ifdef CONFIG_MACH_*`: the EV300L package has 59 of the AV100's 93
muxable pads.

- **A pad is addressed by its GPIO number**, which is also its pad number:
  pad 16 is `/sys/class/gpio/gpio16`. The `5_2` spelling is refused.
- **GPIO is not always selector 0.** Pad 22 boots as `CSI0_SCLK` with GPIO at
  3; pad 98 is `SYS_RSTN_OUT` with GPIO at 1. The GPIO row is found by name.
- **GPIO37 and GPIO50 have no field**: the driver writes nothing for them. Their
  row has no address and no `IPCHW_PADMUX_F_RMW`, and writing GPIO to them is a
  no-op. GPIO80/81 belong to the power-management block and are not in the
  table.
- **Only the selector is written.** Input enable, pull and drive strength are
  left as the kernel set them from the device tree.

The serial NOR is on SPI0 (`SPI0_*` on GPIO42..47) and the Ethernet MAC on
`RMII_*` (GPIO1..8, GPIO11) with its reference clock on `OPCLK1` (GPIO0), so
moving those takes the flash or the network away -- on a camera at the end of
an SSH session that looks like a hang. A board also hands pads to drivers
that the mux cannot see: the MAC owns GPIO23 muxed as a GPIO, the PHY's
`reset-gpios` is GPIO71, the SD card's detect GPIO37. `anyka_gpio_owner()`
finds those in the kernel's own reports -- debugfs `pinctrl/*/pinmux-pins`,
debugfs `gpio` (a pad the user exported through sysfs does not count) and the
`*-gpio`/`*-gpios` properties of the enabled device-tree nodes.
`ipchw_padmux_set()` refuses to move a pad on any `SPI0_*`, `RMII_*` or
`OPCLK*` function, or one the kernel holds, as it does for Fullhan's flash
lines; `gpio set` refuses to drive a held pad without `--force`.

On every backend that guards pads (Anyka and Fullhan), a pad whose selector
the table has no name for is not moved without `--force` either: nobody can
say what it is carrying.

The GPIO controller is at `0x20170000`: `DIR` (1 is output), `OUT` and `IN`
banks at `+0x00`, `+0x14` and `+0x28`, a word per 32 pads. `gpio get`, `gpio
set` and `gpio scan` use it on the two chips with a table, and only for pads
muxed to GPIO; `gpio scan` says which of those the kernel holds, and the
IR-cut guess leaves them out. `chip_generation` is `AK39_AV100` or `AK39_EV300L`; the other
Anyka generations have other pinctrl drivers and answer "no table".

### Axera -- a selector per pad, addressed by GPIO number

The AX620E family (AX620Q, AX630C) is Fullhan's shape: one register per pad at
`0x02300000 + offset`, the selector in bits 16..18, eight values. The offsets
are the vendor kernel's `enum ax620e_pin_base_offset`; the Ethernet, SD and
SDIO pads sit at `0x104F0000`, which is the same arithmetic. The functions are
its `pinctrl-ax620e.c` table, 111 pads and 551 functions, generated into
`src/hal/axera_padmux.h`.

- **A pad is addressed by its Linux GPIO number**, `32 * bank + line` over the
  four controllers at `0x04800000`, `0x04801000`, `0x06000000` and
  `0x06001000`. The vendor spells it `GPIO1_A6` (bank 1, line 6, GPIO 38), and
  `gpio` takes either. Which pad a line is comes from the `gpio-ranges` of the
  SoC device tree; the generator refuses a pad whose GPIO function and range
  disagree. The MIPI receive lanes, `SD_PWR_SW` and `SYS_RSTN_OUT` have no GPIO
  and appear only in a walk of the whole table and in `reginfo`.
- **GPIO is selector 6, except on bank 3**, whose three lines are selector 0.
- **Only the selector is written**, as the kernel's `ax_set_mux()` does;
  drive strength, pull and Schmitt are left alone.
- The vendor writes `__` for `/` in three names (`NULL__MICP_L_D`), and the
  name pool prints those as `/`.

A serial-NOR board boots from `SFC_*` on the eMMC pads with its chip select a
GPIO (`cs-gpios`, GPIO 93 on the IVG-A6), so `ipchw_padmux_set()` refuses to
move a pad off `SFC_*`, `EMMC_*`, the Ethernet functions, `UART0_*`, the
sensor's `I2C6_*`, `MCLK0`, `VI_*`, `CDRX_*`, `SD_*` or `SDIO_*`, or one the
kernel holds: `axera_gpio_owner()` reads debugfs `gpio` when it is mounted and
the `*-gpio(s)` properties of the enabled device-tree nodes, resolving each
controller by its phandle. `gpio set` refuses a held pad without `--force`.

The GPIO controller has a register per line at `bank + 4 * (line + 1)`, bit 0
the driven level and bit 1 the direction, and the input levels at `bank +
0x8C`. `gpio get/set/scan/dump` use it for pads muxed to GPIO. A write sets
level and direction in one store. `chip_generation` is `AXERA_AX620E`;
`AXERA_AX620U` is recognised and answers "no table".

Running the vendor's camera pipeline re-muxes `VI_D2`..`VI_D9` and `VI_CLK0`
to `VI_*` (measured after `ax_snapshot` on the IVG-A6), which on that board is
where `I2S0` was. `reginfo` reports what the registers hold, so run it against
the state you mean to inspect.

## Pad numbers and names

`gpio_pad` is the number the kernel uses, and it is the number to speak to
every consumer:

| vendor | pad number | `gpio_name` |
|---|---|---|
| HiSilicon/Goke | `bank * 8 + pin`, parsed out of the `GPIO<b>_<p>` entry | `"GPIO5_2"` |
| SigmaStar | the vendor pad id, which is the gpiochip index (base 0) | `"PAD_SR_IO03"` |
| Ingenic | `port * 32 + pin` | `"PB25"` |
| Novatek | the Linux GPIO number, `group * 32 + pin` | `"P_GPIO22"` |
| Xiongmai XM530/XM550 | the pad, as the vendor's `GPIO N` | `"GPIO43"` |
| Xiongmai XM510 | `port * 8 + pin` | `"GPIO8_1"` |
| Fullhan | the GPIO number the kernel exports, not the pad id | `"GPIO9"` |
| Anyka | the GPIO number, which is the pad number | `"GPIO16"` |
| Axera | the Linux GPIO number, `32 * bank + line` | `"GPIO1_A6"` |

Function names are the vendor's own and are **not portable**, not even within
HiSilicon: `PWM_OUT0` on V1, `PWM0` from V2, `PWM0_OUT1` on V5. `"PWM"` also
prefixes `SVB_PWM` and `PMC_PWM`, which are different controllers, so match
anchored. Across vendors it is worse: SigmaStar names a bus and not a wire
(`I2C1_MODE_3` claims two pads and does not say which is SCL), and Ingenic
calls I2C `SMB` and SPI `SSI`. Where the function name does not say which line
a pad carries, `gpio_name` often does -- `PAD_I2C1_SCL`, `PAD_SPI0_DI`.

## Regenerating the tables

The HiSilicon rows are hand-entered from datasheets and stay that way. The
other two are generated, because 2900 rows is past the point where
transcription is honest -- and because the generator can *check* things a
reader cannot, such as the fact that every row of a SigmaStar mode carries the
same register, mask and value.

```sh
# SigmaStar: from the vendor kernel's drivers/sstar/gpio/<family>/
tools/gen_sstar_padmux.py \
    --kernel /path/to/sstar/kernel --kernel /path/to/other/kernel \
    --family infinity6b0 --family infinity6e --family infinity6c \
    > src/hal/sstar_padmux.h

# Ingenic: one --spec per --soc, and each SoC says which KIND of source it
# takes -- see the table below
tools/gen_ingenic_padmux.py \
    --soc T31 --spec T31_H.3_gpio_spec.pdf \
    --soc T21 --spec .../soc-t21/include/mach/platform.h \
    --soc T23 --spec .../soc-t23/include/mach/platform.h \
    --soc T40 --spec .../boot/dts/ingenic/t40-pinctrl.dtsi \
    --soc T41 --spec '.../T41_IP Camera Solution GPIO Recommended Allocation Table_V1.3_20230107.xlsx' \
    > src/hal/ingenic_padmux.h
```

Each generated header carries the exact command that made it, so the recipe
above is only the shape; the header is the record.

Fullhan, from the vendor kernel's per-chip `iopad.h`, one `--table` per
distinct layout; files under one tag must parse to the same rows:

```sh
tools/gen_fh_padmux.py \
    --table V200=<fullhan-fh8852v200>/arch/arm/mach-fh/fh8852v200/iopad.h,... \
    --table V100=<fullhan-fh8852v100>/arch/arm/mach-fh/include/mach/fh8852_iopad.h,... \
    > src/hal/fh_padmux.h
```

Anyka, from the vendor kernel's pinctrl driver and binding headers, one
`--table` per machine the driver's `#ifdef`s distinguish:

```sh
tools/gen_anyka_padmux.py \
    --table AV100=AK3918AV100:<anyka-ak3918av100>/drivers/pinctrl/anyka/ak_3918av100_pinctrl.c:<anyka-ak3918av100>/include/dt-bindings/pinctrl/ak3918av100_pinctrl.h \
    --table EV300L=AK3918EV300L:<anyka-ak3918av100>/drivers/pinctrl/anyka/ak_3918av100_pinctrl.c:<anyka-ak3918av100>/include/dt-bindings/pinctrl/ak3918ev300l_pinctrl.h \
    > src/hal/anyka_padmux.h
```

Axera, from the vendor kernel's pin table and header and the SoC device tree
(OpenIPC/linux, branch `axera-ax620e`):

```sh
tools/gen_axera_padmux.py \
    --table AX620E=<linux>/drivers/pinctrl/axera/pinctrl-ax620e.c:<linux>/drivers/pinctrl/axera/pinctrl-ax620e.h:<linux>/arch/arm64/boot/dts/axera/AX620E.dtsi \
    > src/hal/axera_padmux.h
```

Novatek is generated differently, because its source is code and not a table:

```sh
# Novatek: the SDK root, which has BSP/linux-kernel and build/nvt-tools
tools/gen_novatek_padmux.py --sdk /path/to/na51089_linux_sdk \
    > src/hal/novatek_padmux.h
```

There is no datasheet and no pin list in the NA51089 SDK, and
`na51089_pinmux_host.c` is 2200 lines of nested `if`/`else if`/`switch` with
the conflict checks interleaved. So the generator **runs** it: it cuts the
`pinmux_config_*()` functions and `pinmux_select_primary_lcd()` out, wraps
every `top_regN.bit.FIELD = value` in a macro that logs the write, compiles
that on the host against the SDK's own `top_reg.h`/`top.h`, and calls every
function with every combination of up to four of its options -- the LCD as
each type with every set of feature flags. A combination the vendor refuses
is retried after one option of another group, which is the only way MIPI data
lanes 1-3 appear at all: `pinmux_config_mipi_lvds()` refuses them until the
sensor group is in CSI mode.

The same SDK carries the NA51055 driver, which serves NA51055 and NA51084 and
branches on `nvt_get_chip_id()` -- NA51084 alone has I2C4/5, SPI4/5 and an
RGMII. The harness answers that call with a constant, so the driver is run
once as each die and each gets its own table: about 260,000 calls for the
three, a minute and a half.

The source is read for one thing: which braces enclose each write, and which
options the `& PIN_...` test or `case` opening each brace names. A gate
write's conditions are the field writes the same call made in the blocks
around it -- `SEN_MCLK=1` for `S_GPIO0`, not the sensor mode a sibling block
of the same call selected. A field an enclosing block wrote and a nested
block overwrote before the gate write takes the nested value:
`pinmux_select_primary_lcd()` resets `LCD_TYPE` at its top and sets it per
type in a `switch` before handing the pads over. Every state the vendor code produced is then
replayed against the table, and three answers are acceptable: the pad reads
as what the code meant; it reads as nothing because a later write of the same
call moved its field away; or two claims hold, and the table carries a more
specific claim for the one the code meant. Anything else is fatal.

`top.h` and `top.csv` disagree with the code, and `ANNOTATION_ERRATA` in the
generator says, per driver, which side wins and why. On NA51089: the csv's
`P_GPIO29` for SIF CH2_2 (no such pad, the code uses `P_GPIO19`), `top.h`'s
`P_GPIO14` for PICNT2_1 (the code and the csv use `L_GPIO1`), and
`PIN_MISC_CFG_SP2CLK_3RD`, which does nothing at all, because
`pinmux_config_misc()` tests `PIN_SENSOR_CFG_SP2CLK_3RD` in its place. On
NA51055 the MISC annotations are NA51089's, copied, and name pads its code
does not use; PWM8..11's HSI location is commented out of the driver ("52x
compatible - donot support this function"); and `P_GPIO14` for PICNT2_1 is
right there, which is why the errata are per driver.

Both generators take `--verify <header>`, which re-derives and diffs instead
of writing. That needs the SDK, so CI cannot run it;
`tools/gen_sstar_padmux.py --selftest` runs the vendor-source parsing against
a built-in fixture instead, needs nothing, and is what `tools/test_pipeline.sh`
runs. The fixture is not decorative -- every shape in it is one that has
already gone wrong, the nested register offset
`REG_FUART_RX_GPIO_MODE+(u32PadID-PAD_FUART_RX)` included: a lazy regex stops
at its inner `)` and yields an expression that will not evaluate, and a
register dropped that way shrinks a pad's MISC set until the pad stops being
checked at all.

Ingenic parts do not share a source, and the four kinds are not equally good:

| kind | source | names | covers |
|---|---|---|---|
| `spec` (T31) | the GPIO spec's port summary tables | per **wire** -- `UART1_RXD` | every pad the package brings out |
| `sheet` (T41) | the "T41 IO function list" sheet of the HDK's GPIO Recommended Allocation Table | per **wire** -- `UART2_TXD` | every pad it names: 88, less PA00..PA05 (analog MIPI) and PA10/PA11 |
| `dt` (T40) | `boot/dts/ingenic/<soc>-pinctrl.dtsi` | per **device and port** -- `UART0_PC` | every routing the devicetree describes |
| `platform` (T21, T23) | `soc-<x>/include/mach/platform.h` | per **device** -- `UART0_PORTB` | only what the board file wires up |

Only T31 has a GPIO spec; only T40 has a pinctrl devicetree. `T40GPIO.xlsx`,
which sits beside the T40 SDK and looks like the T31 spec, is a net list for
one reference board and is not a source for this.

T41's workbook is the other kind: it ships in the T41 HDK
(`Hardware design guide/Design guide Files/`), and its "T41 IO function list"
sheet gives FUNC0..FUNC3 for every pad of the SoC. T41 has a pinctrl
devicetree too, and the sheet is preferred to it: the devicetree names a
device and a port rather than a wire, and its three `vic_pa_*` nodes put the
DVP bus on FUNCTION0, where both the sheet and the T41L data sheet have it on
FUNCTION1 (FUNCTION0 is the static-memory bus) -- a T40 copy. Every other
routing in `t41-pinctrl.dtsi` agrees with the sheet, 152 pins of them. The
sheet leaves FUNCTION0 of PA06..PA19 blank where the data sheet has that
static-memory bus, and skips PA10/PA11; the header says so.

Both take `--verify <header>` to re-derive and diff without writing, so a
maintainer with the sources can prove the checked-in file still matches. Both
refuse rather than guess: a value with bits outside its field, a pad the SoC's
`gpio.h` does not name, a mode with two different register tuples, a row under
the wrong port's table.

CI has neither an SDK nor a datasheet and does not try to regenerate. What
stands in for it is `src/reginfo_test.c`, which sweeps every compiled-in
family for structural invariants and then sets every function of every pad and
reads it back, against a fabricated register file installed through the
`padmux_io_t` seam in `src/padmux.h`. Breaking one of Ingenic's four writes
fails 84 checks.

The generated headers are in `.clang-format-hook-exclude`, because reformatting
them would make `--verify` disagree with the generator forever after. That file
is read by the pre-commit hook and **not** by `scripts/apply-format` run by
hand, which is how a regeneration recipe once ended up wrapped mid-option and
no longer runnable. Use `scripts/format-changed`, which passes the exclusions
in.

## What is not covered

- **SigmaStar's MISC pads.** `PAD_PM_GPIO4` and the SAR, ETH and USB pads need
  several banks and a `0xBABE` PM unlock, and the vendor's own driver handles
  them in a hand-written switch rather than from the table. Three infinity6c
  modes that name a different register on each of those pads are dropped by
  the generator and named in the header, as are the six infinity6e ETH and USB
  pads whose rows describe `PAD_SPI_HLD`. Reading these would mean teaching
  the backend ALBANY and UTMI0; nothing needs it yet.
- **Ingenic pads the package does not bring out** are absent from the table
  rather than present and empty.
- **Other Ingenic parts.** T21, T23, T31, T40 and T41 have tables. T10, T20 and
  T30 do not, and would each need a source of one of the three kinds above --
  which, for the parts checked so far, does not exist in the vendor releases.
- **NA51090 (NT98636) and NA51103 (NT98332G).** Recognised, no table. Neither
  driver is in the NA51089 SDK nor anywhere public that was found; u-boot
  carries NA51090's sensor pinmux and nothing else, and its registers sit at
  `0x2F0000000`, past what a 32-bit `mem_reg()` reaches. NA51068 (NT98321,
  an NVR part) is in the SDK and is a per-pad selector like HiSilicon's,
  which this backend is not; it has no chip ID in this tree and gets no
  table.
- **NT98560, NT98562 and NT98566, NT98528 against NT98529.** One die each,
  told apart by eFuse or OTP words the SDK decodes only in binaries. The pad
  tables are per die, so they are not affected; only the reported name is,
  and for NA51089 the loader's banner, or the package's DRAM, stands in for
  the eFuse word.
- **Novatek states two options create at once.** In about a fifth of the
  replayed calls some pad is claimed twice -- a 12-bit sensor's pixel clock
  and MCLK2 both on `S_GPIO1`, say. The vendor code checks for neither and no
  board does it. The table answers by the vendor's last write, which is the
  best evidence there is and not a measurement; each table's banner in the
  header gives the counts.
- **Hardware.** Every claim here is verified against vendor source and on a
  host. On top of that, HiSilicon, SigmaStar infinity6/6b0/6c, and Ingenic
  T21, T23, T31 and SigmaStar infinity6e have been run on real cameras and
  checked against an independent decode of their live registers. Ingenic T40
  and T41 have not: nobody has had one.

  Novatek NA51089 has, on the reporter's NT98566 in #237: `reginfo --pads`
  agreed on every pad with `/proc/nvt_info/nvt_pinmux/pinmux_summary`, the
  kernel's own decode of the same registers -- SPI NAND, a MIPI sensor on four
  lanes with MCLK, three I2C buses, three UARTs (one on its 2nd location),
  four PWMs, the internal PHY's LED2 -- and claimed no pad the kernel had not
  configured. That is the comparison to run on any Novatek part. The same
  reporter found `gpio get/set/scan` working on that board, with the Linux GPIO
  numbering ipctool speaks (`P_GPIO8` is 40) matching the stock firmware's;
  that is their report, without posted output. NA51055 and NA51084 have not
  been run at all.

  Xiongmai has, on a lab XM510 + JX-H62 and a lab XM550:
  - **XM510:** `reginfo --pads` agreed with every port's mux word read
    through `devmem`: `0_4`/`0_5` and `1_0`/`1_2` on their 2nd function,
    `1_4`/`1_5` on their 3rd, `5_0`..`5_3` as `SDIO1`, `7_0` on its 1st,
    everything else GPIO. `gpio mux 3_0 FUNC1` set port 3's bit 0 and
    nothing else, and `gpio mux 3_0 GPIO` cleared it.
  - **XM550:** all 100 pads agreed with their registers, compared by
    script. The SPI flash pads showed as `FLASH_*`; the SD pads 43..48 and
    52 as `SDIO0_*`. `gpio mux 51 FUNC3` took pad 51 from `0x80` (8 mA
    drive) to `0x88` and `gpio mux 51 GPIO` back to `0x80`.

  Axera AX620E has, on a Xiongmai IVG-A6 (AX620Q + SC450AI) with OpenIPC's
  4.19 kernel: every one of the 111 pad registers read by `reginfo --script`
  equals `devmem`, and every selector decodes to the function the stock
  SPL's pin setup names for the 61 pads it names. The board's known wiring
  reads back: `UART0_*`, the sensor's `I2C6_*` and `MCLK0`, `SFC_*` with
  GPIO 93 as the flash chip select, `I2S0_*`, the codec's mic pads as GPIO
  36..39. `gpio get` agreed with sysfs on ten lines, inputs and outputs, and
  `gpio mux 26 I2C1_SCL` / `gpio mux 26 GPIO` changed bits 16..18 alone.

- **Most Xiongmai alternatives are unnamed.** Only the pads above are named,
  because nothing public says what MUX1..3 carry anywhere else. Two groups
  are left as selectors on purpose, though the vendor touches them:
  - XM510 `0_4`/`0_5`, which `mach-xm510/core.c` moves from their 1st to
    their 2nd function at boot, beside the UART clock setup, without saying
    what it is;
  - XM510 `5_4`..`5_7`, which `sdio1_sd.c` puts on their 1st function for
    card detect, power save, write protect and LED -- but its two branches
    disagree on which pin is which.

  XM510's port 8 word at `+0x20` is inferred from the layout of the other
  eight; the vendor only ever names `GPIO78_MULT_USE_EN` (`+0x1C`), and on
  the lab board `+0x20` reads zero.

## Adding a family

1. Find the vendor's tables and check which of the three mechanisms it is.
   Getting this wrong is how both non-HiSilicon tables came to be GPIO
   controller registers labelled as pin-mux.
2. Either add a `MUXCTRL` table and an arm in `regs_by_chip()`, or write a
   backend: a `padmux_ops_t` with `walk`, `get` and `set`, plus an arm in
   `padmux_ops()` in `src/padmux.c`.
3. Add the token to `IPCHW_PADMUX_FAMILIES` in `CMakeLists.txt`. Vendor HALs
   and pad tables are separate knobs on purpose -- one answers "can this build
   detect the SoC", the other "does it carry the SoC's pad table".
4. Add the generation to the `chips[]` sweep in `src/reginfo_test.c`. The
   round trip there is the only proof the data is self-consistent until
   someone has the board.
