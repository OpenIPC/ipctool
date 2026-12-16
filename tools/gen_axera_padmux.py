#!/usr/bin/env python3
"""Turn the Axera vendor kernel's pin table into src/hal/axera_padmux.h.

Axera muxes per pad, the HiSilicon way: every pad has one register in the
pin-control block, at 0x02300000 + offset (the vendor's second window at
0x104F0000 is the same arithmetic, offset 0x0E1F0000 and up), and bits
16..18 of it select which of the pad's functions it carries. The vendor
kernel (drivers/pinctrl/axera/pinctrl-ax620e.c) lists those functions as

    AX_PINCTRL_PIN(VI_D0, VI_D0_OFFSET, 8,
                   AX_PINCTRL_MUX(0, "VI_D0"),
                   ...
                   AX_PINCTRL_MUX(6, "GPIO0_A0"), ...),

and pinctrl-ax620e.h gives each pad's number (enum ax620e_pin) and offset
(enum ax620e_pin_base_offset). Which GPIO line a pad is comes from the
gpio-ranges of the four controllers in the SoC's device tree (AX620E.dtsi):
`<&pinctrl_ax 11 79 1>` under ax_gpio0 makes pad 79 line 11 of bank 0, which
Linux numbers 32 * bank + line, GPIO 11. The vendor spells that GPIO0_A11;
the script refuses a pad whose GPIO function and gpio-range disagree.

Usage:
    gen_axera_padmux.py --table AX620E=<pinctrl-ax620e.c>:<pinctrl-ax620e.h>:<AX620E.dtsi> \\
        > src/hal/axera_padmux.h
    gen_axera_padmux.py ... --verify src/hal/axera_padmux.h
    gen_axera_padmux.py --selftest
"""

import argparse
import hashlib
import re
import sys

PAD_BASE = 0x02300000
SEL_BITS = 3

PIN = re.compile(r"AX_PINCTRL_PIN\(\s*(\w+)\s*,\s*(\w+)\s*,\s*(\d+)\s*,(.*?\))\s*\)\s*,",
                 re.S)
MUX = re.compile(r'AX_PINCTRL_MUX\(\s*(\d+)\s*,\s*"([^"]+)"\s*\)')
ENUM_ITEM = re.compile(r"^\s*(\w+)\s*=\s*(0[xX][0-9a-fA-F]+|\d+)\s*,", re.M)
GPIO_FUNC = re.compile(r"GPIO(\d)_A(\d+)")
GPIO_NODE = re.compile(r"(ax_gpio(\d+))\s*:\s*gpio@([0-9a-fA-F]+)\s*\{(.*?)\};", re.S)
RANGE = re.compile(r"<\s*&pinctrl_ax\s+(\d+)\s+(\d+)\s+(\d+)\s*>")


class Refusal(Exception):
    pass


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def pmx(name):
    ident = re.sub(r"[^A-Za-z0-9_]", "__", name)
    if not ident or ident[0].isdigit():
        ident = "_" + ident
    return "PMX_" + ident


def enum_body(text, name):
    m = re.search(r"enum\s+%s\s*\{(.*?)\};" % name, text, re.S)
    if not m:
        raise Refusal("no enum %s" % name)
    return {k: int(v, 0) for k, v in ENUM_ITEM.findall(m.group(1))}


def parse(src_c, src_h, src_dts):
    """(pads, rows): pads[n] = (name, offset, gpio or -1); rows sorted
    (pad, sel, name)."""
    numbers = enum_body(src_h, "ax620e_pin")
    offsets = enum_body(src_h, "ax620e_pin_base_offset")

    gpio_of_pad = {}
    for label, bank, _addr, body in GPIO_NODE.findall(src_dts):
        bank = int(bank)
        for line, pad, count in RANGE.findall(body):
            line, pad, count = int(line), int(pad), int(count)
            for k in range(count):
                if pad + k in gpio_of_pad:
                    raise Refusal("pad %d is in two gpio-ranges" % (pad + k))
                gpio_of_pad[pad + k] = 32 * bank + line + k
    if not gpio_of_pad:
        raise Refusal("no gpio-ranges under ax_gpio<n> nodes")

    pads = {}
    rows = []
    for name, off_name, count, body in PIN.findall(src_c):
        if name not in numbers:
            raise Refusal("pad %s has no number in enum ax620e_pin" % name)
        if off_name not in offsets:
            raise Refusal("pad %s: offset %s not in the offset enum"
                          % (name, off_name))
        pad = numbers[name]
        if pad in pads:
            raise Refusal("pad %d listed twice" % pad)
        muxes = [(int(s), f) for s, f in MUX.findall(body)]
        if len(muxes) != int(count):
            raise Refusal("pad %s says %s functions and lists %d"
                          % (name, count, len(muxes)))
        seen = {}
        gpio_fn = None
        for sel, func in muxes:
            if sel >= 1 << SEL_BITS:
                raise Refusal("%s: selector %d wider than the field" % (name, sel))
            if sel in seen:
                raise Refusal("%s: selector %d is both %s and %s"
                              % (name, sel, seen[sel], func))
            if func in seen.values():
                raise Refusal("%s: %s on two selectors" % (name, func))
            seen[sel] = func
            m = GPIO_FUNC.fullmatch(func)
            if m:
                if gpio_fn is not None:
                    raise Refusal("%s: two GPIO functions" % name)
                gpio_fn = 32 * int(m.group(1)) + int(m.group(2))
            rows.append((pad, sel, func))
        gpio = gpio_of_pad.get(pad, -1)
        if gpio_fn is not None and gpio_fn != gpio:
            raise Refusal("%s: its GPIO function names GPIO %d, gpio-ranges "
                          "say %d" % (name, gpio_fn, gpio))
        if gpio_fn is None and gpio >= 0:
            raise Refusal("%s: in gpio-ranges as GPIO %d with no GPIO "
                          "function" % (name, gpio))
        pads[pad] = (name, offsets[off_name], gpio)

    if sorted(pads) != list(range(len(pads))):
        raise Refusal("pad numbers are not 0..%d" % (len(pads) - 1))
    stray = sorted(set(gpio_of_pad) - set(pads))
    if stray:
        raise Refusal("gpio-ranges name pads %s that the table lacks" % stray)
    by_offset = {}
    for pad, (name, off, _) in pads.items():
        if off in by_offset:
            raise Refusal("%s and %s share offset %#x"
                          % (by_offset[off], name, off))
        by_offset[off] = name
    rows.sort()
    return [pads[p] for p in range(len(pads))], rows


def read(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        return strip_comments(handle.read())


def digest(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()[:16]


def emit(tables, specs):
    out = []
    w = out.append
    w("/* Generated by tools/gen_axera_padmux.py -- do not edit.")
    w(" *")
    w(" * Axera pad functions, one row per (pad, selector), from the vendor")
    w(" * kernel's pinctrl table and the SoC device tree's gpio-ranges. A pad's")
    w(" * register is 0x%08X + its offset, and the selector is bits 16..18;"
      % PAD_BASE)
    w(" * see src/hal/axera_padmux.c.")
    w(" *")
    w(" * Regenerate with:")
    w(" *   tools/gen_axera_padmux.py \\")
    w(" *       %s" % " \\\n *       ".join(
        "--table %s=%s" % (tag, ":".join(paths)) for tag, paths in specs))
    w(" *")
    w(" * Sources, by sha256 prefix, OpenIPC/linux as <branch>@<commit>/<path>:")
    for _, paths in specs:
        for p in paths:
            w(" *   %s  %s" % (digest(p), p))
    w(" */")
    w("")
    w("#ifndef HAL_AXERA_PADMUX_H")
    w("#define HAL_AXERA_PADMUX_H")
    w("")
    w('#include "hal/axera_padmux_types.h"')
    for tag, (pads, rows) in tables:
        ngpio = sum(1 for _, _, g in pads if g >= 0)
        w("")
        w("/* %s: %d pads, %d functions, %d of the pads a GPIO. */"
          % (tag, len(pads), len(rows), ngpio))
        w("static const ax_pad_t AX_%s_pads[] = {" % tag)
        for name, off, gpio in pads:
            w("    {0x%07x, %d}, /* %s */" % (off, gpio, name))
        w("};")
        w("")
        w("static const ax_func_t AX_%s_funcs[] = {" % tag)
        for pad, sel, name in rows:
            w("    {%d, %d, %s}," % (pad, sel, pmx(name)))
        w("};")
    w("")
    w("#endif /* HAL_AXERA_PADMUX_H */")
    return "\n".join(out) + "\n"


FIXTURE_H = """
enum ax620e_pin_base_offset {
	VI_D0_OFFSET = 0xc,
	MICN_R_D_OFFSET = 0x5024,
	CDRX_L0N_OFFSET = 0x300c,
};
enum ax620e_pin {
	VI_D0 = 0,
	MICN_R_D = 1,
	CDRX_L0N = 2,
};
"""
FIXTURE_C = """
static const struct pinctrl_pin_desc ax620e_pins[] = {
	AX_PINCTRL_PIN(VI_D0, VI_D0_OFFSET, 3,
		       AX_PINCTRL_MUX(0, "VI_D0"),
		       AX_PINCTRL_MUX(4, "I2S0_DIN0"),
		       AX_PINCTRL_MUX(6, "GPIO0_A0")),
	AX_PINCTRL_PIN(MICN_R_D, MICN_R_D_OFFSET, 3,
		       AX_PINCTRL_MUX(0, "NULL__MICN_R_D"),
		       AX_PINCTRL_MUX(2, "SEN_HSYNC_D1__MICN_R_D"),
		       AX_PINCTRL_MUX(6, "GPIO1_A6")),
	AX_PINCTRL_PIN(CDRX_L0N, CDRX_L0N_OFFSET, 2,
		       AX_PINCTRL_MUX(0, "CDRX_L0N"),
		       AX_PINCTRL_MUX(1, "VI_D10")),
};
"""
FIXTURE_DTS = """
		ax_gpio0: gpio@4800000 {
			gpio-ranges = <&pinctrl_ax 0 0 1>;
		};
		ax_gpio1: gpio@4801000 {
			gpio-ranges = <&pinctrl_ax 6 1 1>;
		};
"""


def selftest():
    pads, rows = parse(FIXTURE_C, FIXTURE_H, FIXTURE_DTS)
    assert pads == [("VI_D0", 0xc, 0), ("MICN_R_D", 0x5024, 38),
                    ("CDRX_L0N", 0x300c, -1)], pads
    assert rows[0] == (0, 0, "VI_D0") and rows[2] == (0, 6, "GPIO0_A0"), rows
    assert pmx("SEN_HSYNC_D1__MICN_R_D") == "PMX_SEN_HSYNC_D1__MICN_R_D"
    bad = [
        FIXTURE_DTS.replace("<&pinctrl_ax 6 1 1>", "<&pinctrl_ax 7 1 1>"),
        FIXTURE_DTS.replace("<&pinctrl_ax 0 0 1>", "<&pinctrl_ax 0 2 1>"),
    ]
    for dts in bad:
        try:
            parse(FIXTURE_C, FIXTURE_H, dts)
        except Refusal:
            continue
        raise AssertionError("accepted a bad gpio-range")
    try:
        parse(FIXTURE_C.replace('(4, "I2S0_DIN0")', '(0, "I2S0_DIN0")'),
              FIXTURE_H, FIXTURE_DTS)
    except Refusal:
        pass
    else:
        raise AssertionError("accepted a selector given twice")
    print("gen_axera_padmux: selftest ok")
    return 0


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--table", action="append", metavar="TAG=C:H:DTSI")
    ap.add_argument("--verify", metavar="HEADER",
                    help="exit 1 if HEADER is not what this would write")
    ap.add_argument("--selftest", action="store_true",
                    help="check the parsing against a built-in fixture")
    opts = ap.parse_args()
    if opts.selftest:
        return selftest()
    if not opts.table:
        ap.error("--table is required")

    tables, specs = [], []
    try:
        for spec in opts.table:
            tag, _, files = spec.partition("=")
            paths = files.split(":")
            if not re.fullmatch(r"[A-Z0-9_]+", tag) or len(paths) != 3:
                raise Refusal("--table %r: want TAG=C:H:DTSI" % spec)
            tables.append((tag, parse(*(read(p) for p in paths))))
            specs.append((tag, paths))
    except (Refusal, OSError) as err:
        print("gen_axera_padmux: %s" % err, file=sys.stderr)
        return 2

    text = emit(tables, specs)
    if opts.verify:
        with open(opts.verify, encoding="utf-8") as handle:
            if handle.read() != text:
                print("gen_axera_padmux: %s is stale" % opts.verify,
                      file=sys.stderr)
                return 1
        return 0
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
