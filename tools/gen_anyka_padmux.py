#!/usr/bin/env python3
"""Turn Anyka vendor kernels' pin tables into src/hal/anyka_padmux.h.

Two layouts, one table each per machine.

The AK3918AV100 family (AV100, AV100X, EV300L) selects a pad's function with
a three-bit field in one of the SYSCTRL share-pin registers at 0x08000178 +
4 * reg_no, at a bit offset of its own. The vendor kernel's pinctrl driver
(drivers/pinctrl/anyka/ak_3918av100_pinctrl.c) lists, per pad,

    /* PIN funcmux_reg_no funcmux_reg_offset gpio_func_no
     * pad_drv_offset pad_ie_offset pupd_en_offset pupd_sel_offset
     * pad_sl_offset func_mux_max gpio_cfg */
    {16, 1, 21, 0, 0, 16, 16, 16, 16, 4, AK_PIN_CFG_ALL_ENABLE},

and the device-tree binding header (include/dt-bindings/pinctrl/<soc>_pinctrl.h)
names each selector value:

    #define XGPIO_016_FUNC_PWM0 2

This script reads the first five and the tenth columns of the one, and every
XGPIO_nnn_FUNC_name of the other. The driver picks its rows with
#ifdef CONFIG_MACH_<SOC>, so --table names the machine to evaluate them for.

Usage:
    gen_anyka_padmux.py \\
        --table AV100=AK3918AV100:<driver.c>:<ak3918av100_pinctrl.h> \\
        --table EV300L=AK3918EV300L:<driver.c>:<ak3918ev300l_pinctrl.h> \\
        > src/hal/anyka_padmux.h
    gen_anyka_padmux.py ... --verify src/hal/anyka_padmux.h

The AK3918EV200 is laid out otherwise (drivers/pinctrl/anyka/
ak_ev200_pinctrl.c): a pad's field is one or two bits wide, in one of four
share-pin registers that are not contiguous (SHAREPIN_CON0..2 at 0x08000074..
0x7C, CON3 at 0x080000DC), and four pairs of pads share one field. Its rows
are

    {pin, reg0, reg0_mask, reg1, reg1_mask, reg2, reg2_mask,
     func0, func0_reg, func0_mask, func0_value, func1..., func2...,
     pupd_en_reg, sel_bit, is_pullup}

where reg0/reg0_mask is the field and the selector is written into its bits
(set_reg0_sel()). Pads 6..9 have no reg0: their field is func0's, and func0's
value is their GPIO. Pads 64..75 take GPIO at 1 (gpio_set_share()); every
other pad at 0. The binding header (ak_39ev200_pinctrl.h, from the vendor's
U-Boot) names the values. It files two functions under the wrong pad number
(XGPIO_006_FUNC_JTAG_TDI in pad 8's section), so for this layout a function
belongs to the section it is in, and every such slip is listed in the output.

    gen_anyka_padmux.py ... --ev200 EV200=<ak_ev200_pinctrl.c>:<header.h>

The script refuses rather than guesses: a selector the driver says the pad
does not have (>= func_mux_max), one wider than the field, a pad whose GPIO
function is not GPIO<pad> at the driver's gpio_func_no, a pad given the same
selector twice, a function for a pad the driver has no row for, or a
preprocessor line it does not understand all exit non-zero.
"""

import argparse
import hashlib
import re
import sys

SEL_BITS = 3
PIN_CON0 = 0x08000178
SYSCTRL = 0x08000000
# Pads the driver drives from the power-management block, not the share-pin
# registers or the GPIO controller (pin_pmc()).
PMC_PADS = {80, 81}

ROW = re.compile(r"\{\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)\s*,"
                 r"\s*-?\d+\s*,\s*-?\d+\s*,\s*-?\d+\s*,\s*-?\d+\s*,"
                 r"\s*-?\d+\s*,\s*(\w+)\s*,")
FUNC = re.compile(r"^\s*#define\s+XGPIO_(\d+)_FUNC_(\w+)\s+(\d+)\s*$", re.M)


class Refusal(Exception):
    pass


def strip_comments(text):
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def pmx(name):
    """The PMX_ identifier for a name, mangled as tools/gen_padmux_names.py
    does."""
    ident = re.sub(r"[^A-Za-z0-9_]", "__", name)
    if not ident or ident[0].isdigit():
        ident = "_" + ident
    return "PMX_" + ident


def preprocess(text, mach, path):
    """The lines of `text` that CONFIG_MACH_<mach> compiles, for the forms the
    driver uses: #ifdef X, #if defined(X), #elif defined(X), #else, #endif.
    Anything else in a conditional is refused."""
    defined = {"CONFIG_MACH_" + mach}
    out, stack = [], []  # stack of (taking, taken_any)

    def active():
        return all(t for t, _ in stack)

    for line in text.split("\n"):
        s = line.strip()
        m = (re.fullmatch(r"#\s*ifdef\s+(\w+)", s)
             or re.fullmatch(r"#\s*if\s+defined\s*\(\s*(\w+)\s*\)", s))
        if m:
            take = m.group(1) in defined
            stack.append((take, take))
            continue
        m = re.fullmatch(r"#\s*elif\s+defined\s*\(\s*(\w+)\s*\)", s)
        if m:
            if not stack:
                raise Refusal("%s: #elif without #if" % path)
            _, any_ = stack.pop()
            take = not any_ and m.group(1) in defined
            stack.append((take, any_ or take))
            continue
        if re.fullmatch(r"#\s*else", s):
            if not stack:
                raise Refusal("%s: #else without #if" % path)
            _, any_ = stack.pop()
            stack.append((not any_, True))
            continue
        if re.fullmatch(r"#\s*endif.*", s):
            if not stack:
                raise Refusal("%s: #endif without #if" % path)
            stack.pop()
            continue
        if re.match(r"#\s*(if|ifndef|elif)\b", s):
            raise Refusal("%s: cannot evaluate %r" % (path, s))
        if active():
            out.append(line)
    if stack:
        raise Refusal("%s: unterminated #if" % path)
    return "\n".join(out)


def parse_driver(path, mach):
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = strip_comments(handle.read())
    m = re.search(r"struct\s+gpio_sharepin\s+ak_sharepin\s*\[[^\]]*\]\s*=\s*\{",
                  text)
    if not m:
        raise Refusal("%s: no ak_sharepin table" % path)
    end = text.find("\n};", m.end())
    body = preprocess(text[m.end():end], mach, path)
    pads = {}
    for pin, reg, off, gsel, fmax in ROW.findall(body):
        pin, reg, off, gsel = int(pin), int(reg), int(off), int(gsel)
        if pin in pads:
            raise Refusal("%s: pad %d has two rows for %s" % (path, pin, mach))
        if fmax == "AK_GPIO_CONF_INVALID" or pin in PMC_PADS:
            pads[pin] = None
            continue
        fmax = int(fmax)
        if fmax > 1 and off + SEL_BITS > 32:
            raise Refusal("%s: pad %d's field at bit %d runs past the "
                          "register" % (path, pin, off))
        pads[pin] = (reg, off, gsel, fmax)
    if not pads:
        raise Refusal("%s: no rows for %s" % (path, mach))
    return pads


def parse_names(path):
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = strip_comments(handle.read())
    names = {}
    for pin, name, sel in FUNC.findall(text):
        names.setdefault(int(pin), []).append((int(sel), name))
    if not names:
        raise Refusal("%s: no XGPIO_nnn_FUNC_ defines" % path)
    return names


def build(driver, header, mach):
    pads = parse_driver(driver, mach)
    names = parse_names(header)
    rows = []
    for pin in sorted(names):
        if pin not in pads:
            raise Refusal("%s: XGPIO_%03d has functions, but %s has no row "
                          "for it" % (header, pin, driver))
        conf = pads[pin]
        if conf is None:
            continue  # this machine does not have the pad, or no mux
        reg, off, gsel, fmax = conf
        seen, gpio = {}, None
        for sel, name in sorted(names[pin]):
            if sel >= fmax or sel >= 1 << SEL_BITS:
                raise Refusal("%s: XGPIO_%03d_FUNC_%s is selector %d; the "
                              "driver gives the pad %d" % (header, pin, name,
                                                           sel, fmax))
            if sel in seen:
                raise Refusal("%s: pad %d selector %d is both %s and %s"
                              % (header, pin, sel, seen[sel], name))
            seen[sel] = name
            if re.fullmatch(r"GPIO\d+", name):
                if name != "GPIO%d" % pin or sel != gsel:
                    raise Refusal("%s: pad %d's GPIO is %s at %d; the driver "
                                  "says GPIO%d at %d" % (header, pin, name,
                                                         sel, pin, gsel))
                gpio = sel
        if gpio is None:
            raise Refusal("%s: pad %d has no GPIO function" % (header, pin))
        # func_mux_max of 1 is a pad with GPIO alone and no field at all
        # (the driver writes nothing for it: GPIO37, GPIO50).
        fixed = fmax <= 1
        for sel in sorted(seen):
            rows.append((pin, 0xFF if fixed else reg, 0 if fixed else off,
                         0 if fixed else SEL_BITS, sel, seen[sel]))
    return rows


EV200_FIELDS = ("pin", "reg0", "mask0", "reg1", "mask1", "reg2", "mask2",
                "func0", "f0reg", "f0mask", "f0val",
                "func1", "f1reg", "f1mask", "f1val",
                "func2", "f2reg", "f2mask", "f2val")


def cint(expr, path):
    """A C integer expression of the forms the table uses: 0, (1<<3),
    (0x3<<12), 1<<29."""
    e = expr.strip()
    if not re.fullmatch(r"[\s()0-9a-fA-FxX<|]*", e):
        raise Refusal("%s: cannot evaluate %r" % (path, expr))
    return int(eval(e, {"__builtins__": {}}))  # digits, <<, | and () only


def parse_ev200_driver(path):
    """{pad: (reg_index, shift, bits, gpio_value)} with reg_index None for a
    pad with no field; and the register addresses, by index."""
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = strip_comments(handle.read())
    regs = {}
    for name, off in re.findall(
            r"#define\s+AK_SHAREPIN_CON(\d)\s+\(AK_VA_SYSCTRL\s*\+\s*"
            r"(0x[0-9a-fA-F]+)\)", text):
        regs["AK_SHAREPIN_CON" + name] = (int(name), SYSCTRL + int(off, 16))
    if sorted(i for i, _ in regs.values()) != [0, 1, 2, 3]:
        raise Refusal("%s: want AK_SHAREPIN_CON0..3" % path)
    m = re.search(r"if\s*\(\s*(\d+)\s*<=\s*offset\s*&&\s*offset\s*<=\s*"
                  r"(\d+)\s*\)\s*sel\s*=\s*(\d+)\s*;\s*else\s*sel\s*=\s*0\s*;",
                  text)
    if not m:
        raise Refusal("%s: no GPIO selector rule in gpio_set_share()" % path)
    lo, hi, gsel_hi = int(m.group(1)), int(m.group(2)), int(m.group(3))

    m = re.search(r"struct\s+gpio_sharepin\s+ak_sharepin\s*\[[^\]]*\]\s*=\s*\{",
                  text)
    if not m:
        raise Refusal("%s: no ak_sharepin table" % path)
    body = text[m.end():text.find("\n};", m.end())]
    pads = {}
    for row in re.findall(r"\{([^{}]*)\}", body):
        cells = [c.strip() for c in row.split(",")]
        if len(cells) < len(EV200_FIELDS):
            raise Refusal("%s: short row {%s}" % (path, row.strip()))
        c = dict(zip(EV200_FIELDS, cells))
        pin = int(c["pin"])
        if pin in pads:
            raise Refusal("%s: pad %d has two rows" % (path, pin))
        for k in ("reg1", "reg2", "f1reg", "f2reg"):
            if c[k] != "NULL":
                raise Refusal("%s: pad %d writes %s, which this layout does "
                              "not model" % (path, pin, k))
        if c["reg0"] != "NULL":
            reg, mask = c["reg0"], cint(c["mask0"], path)
            gpio = gsel_hi if lo <= pin <= hi else 0
            if c["f0reg"] != "NULL":
                raise Refusal("%s: pad %d has both reg0 and func0" % (path, pin))
        elif c["f0reg"] != "NULL":
            # The driver writes func0's value for selector func0; that it is
            # the pad's GPIO is gpio_set_share()'s sel == 0 for these pads.
            if int(c["func0"]) != 0 or lo <= pin <= hi:
                raise Refusal("%s: pad %d's func0 is not its GPIO" % (path, pin))
            reg, mask = c["f0reg"], cint(c["f0mask"], path)
            val = cint(c["f0val"], path)
            if val & ~mask:
                raise Refusal("%s: pad %d's func0 value is outside its field"
                              % (path, pin))
            gpio = val >> ((mask & -mask).bit_length() - 1)
        else:
            pads[pin] = (None, 0, 0, 0)  # GPIO alone
            continue
        if reg not in regs:
            raise Refusal("%s: pad %d's register %s" % (path, pin, reg))
        shift = (mask & -mask).bit_length() - 1
        bits = bin(mask).count("1")
        if mask != ((1 << bits) - 1) << shift:
            raise Refusal("%s: pad %d's field %#x is not contiguous"
                          % (path, pin, mask))
        if gpio >= 1 << bits:
            raise Refusal("%s: pad %d's GPIO value %d does not fit its field"
                          % (path, pin, gpio))
        pads[pin] = (regs[reg][0], shift, bits, gpio)
    if not pads:
        raise Refusal("%s: no rows" % path)
    return pads, [a for _, a in sorted(regs.values())]


def parse_names_by_section(path):
    """{pad: [(sel, name)]}, a function belonging to the XGPIO_nnn section it
    sits in; and the defines whose own number disagrees with it."""
    with open(path, encoding="utf-8", errors="replace") as handle:
        text = strip_comments(handle.read())
    names, slips, pad = {}, [], None
    for line in text.split("\n"):
        m = re.fullmatch(r"\s*#define\s+XGPIO_(\d+)\s+(\d+)\s*", line)
        if m:
            if int(m.group(1)) != int(m.group(2)):
                raise Refusal("%s: %r" % (path, line.strip()))
            pad = int(m.group(2))
            names.setdefault(pad, [])
            continue
        m = FUNC.match(line)
        if m:
            if pad is None:
                raise Refusal("%s: %r before any pad" % (path, line.strip()))
            if int(m.group(1)) != pad:
                slips.append("XGPIO_%s_FUNC_%s is in pad %d's section"
                             % (m.group(1), m.group(2), pad))
            names[pad].append((int(m.group(3)), m.group(2)))
    if not any(names.values()):
        raise Refusal("%s: no XGPIO_nnn_FUNC_ defines" % path)
    return names, slips


def build_ev200(driver, header):
    pads, regs = parse_ev200_driver(driver)
    names, notes = parse_names_by_section(header)
    rows = []
    for pin in sorted(set(names) - set(pads)):
        raise Refusal("%s: XGPIO_%03d has functions, but %s has no row for "
                      "it" % (header, pin, driver))
    for pin in sorted(pads):
        reg, shift, bits, gsel = pads[pin]
        gpio_name = "GPIO%d" % pin
        seen = {}
        for sel, name in sorted(names.get(pin, [])):
            if sel in seen:
                raise Refusal("%s: pad %d selector %d is both %s and %s"
                              % (header, pin, sel, seen[sel], name))
            if re.fullmatch(r"GPIO\d+", name) and (name != gpio_name or
                                                   sel != gsel):
                raise Refusal("%s: pad %d's GPIO is %s at %d; the driver "
                              "says %s at %d" % (header, pin, name, sel,
                                                 gpio_name, gsel))
            if reg is None:
                if name != gpio_name:
                    notes.append("pad %d: %s at %d dropped, the driver has "
                                 "no field for the pad" % (pin, name, sel))
                    continue
            elif sel >= 1 << bits:
                raise Refusal("%s: XGPIO_%03d_FUNC_%s is selector %d; the "
                              "pad's field is %d bit(s)" % (header, pin, name,
                                                            sel, bits))
            seen[sel] = name
        if gsel not in seen:
            if names.get(pin):
                raise Refusal("%s: pad %d has no GPIO function" % (header, pin))
            notes.append("pad %d: the header names nothing; GPIO only" % pin)
            seen[gsel] = gpio_name
        for sel in sorted(seen):
            rows.append((pin, 0xFF if reg is None else reg, shift,
                         bits, sel, seen[sel]))
    # A field two pads share has to mean the same thing on both.
    fields = {}
    for pin, reg, shift, bits, sel, name in rows:
        if reg != 0xFF:
            fields.setdefault((reg, shift), {}).setdefault(pin, set()).add(sel)
    for (reg, shift), byp in fields.items():
        if len(byp) > 1 and len({frozenset(s) for s in byp.values()}) != 1:
            raise Refusal("%s: pads %s share a field but not its selectors"
                          % (header, sorted(byp)))
    return rows, regs, notes


def digest(path):
    with open(path, "rb") as handle:
        return hashlib.sha256(handle.read()).hexdigest()[:16]


def emit(tables, sources):
    out = []
    w = out.append
    w("/* Generated by tools/gen_anyka_padmux.py -- do not edit.")
    w(" *")
    w(" * Anyka pad functions, one row per (pad, selector), from the vendor")
    w(" * kernel's pinctrl driver and device-tree binding header. A pad's field")
    w(" * is `bits` wide at `shift` in share-pin register `reg`: on the AV100")
    w(" * family 0x%08X + 4 * reg, on the EV200 AK_EV200_regs[reg]. reg"
      % PIN_CON0)
    w(" * 0xFF is a pad with GPIO alone and no field. See")
    w(" * src/hal/anyka_padmux.c.")
    w(" *")
    w(" * Regenerate with:")
    w(" *   tools/gen_anyka_padmux.py \\")
    w(" *       " + " \\\n *       ".join(opt for opt, _ in sources))
    w(" *")
    w(" * As <repository>@<commit>/<path>; the AV100 family's from")
    w(" * OpenIPC/linux, the EV200's driver from OpenIPC/linux and its binding")
    w(" * header from the vendor's U-Boot (AnyCloud39AV100 SDK V1.12):")
    done = set()
    for _, paths in sources:
        for path in paths:
            if path not in done:
                done.add(path)
                w(" *   %s  %s" % (digest(path), path))
    w(" */")
    w("")
    w("#ifndef HAL_ANYKA_PADMUX_H")
    w("#define HAL_ANYKA_PADMUX_H")
    w("")
    w('#include "hal/anyka_padmux_types.h"')
    for tag, rows, regs, notes in tables:
        pads = len({r[0] for r in rows})
        w("")
        if regs:
            w("/* %s's share-pin registers, by `reg`. */" % tag)
            w("static const uint32_t AK_%s_regs[] = {%s};" % (
                tag, ", ".join("0x%08X" % a for a in regs)))
            w("")
        w("/* %s: %d pads, %d functions." % (tag, pads, len(rows)))
        for note in notes:
            w(" *   %s" % note)
        out[-1] += " */" if not notes else ""
        if notes:
            w(" */")
        w("static const ak_func_t AK_%s_funcs[] = {" % tag)
        for pin, reg, off, bits, sel, name in rows:
            w("    {%d, %s, %d, %d, %d, %s}," % (
                pin, "0xFF" if reg == 0xFF else str(reg), off, bits, sel,
                pmx(name)))
        w("};")
    w("")
    w("#endif /* HAL_ANYKA_PADMUX_H */")
    return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--table", action="append", default=[],
                    metavar="TAG=MACH:DRIVER:HEADER")
    ap.add_argument("--ev200", action="append", default=[],
                    metavar="TAG=DRIVER:HEADER")
    ap.add_argument("--verify", metavar="HEADER",
                    help="exit 1 if HEADER is not what this would write")
    opts = ap.parse_args()

    tables, sources = [], []
    try:
        if not opts.table and not opts.ev200:
            raise Refusal("nothing to do: give --table or --ev200")
        for spec in opts.table:
            tag, _, rest = spec.partition("=")
            parts = rest.split(":")
            if not re.fullmatch(r"[A-Z0-9_]+", tag) or len(parts) != 3:
                raise Refusal("--table %r: want TAG=MACH:DRIVER:HEADER" % spec)
            mach, drv, hdr = parts
            tables.append((tag, build(drv, hdr, mach), None, []))
            sources.append(("--table " + spec, (drv, hdr)))
        for spec in opts.ev200:
            tag, _, rest = spec.partition("=")
            parts = rest.split(":")
            if not re.fullmatch(r"[A-Z0-9_]+", tag) or len(parts) != 2:
                raise Refusal("--ev200 %r: want TAG=DRIVER:HEADER" % spec)
            drv, hdr = parts
            rows, regs, notes = build_ev200(drv, hdr)
            tables.append((tag, rows, regs, notes))
            sources.append(("--ev200 " + spec, (drv, hdr)))
    except (Refusal, OSError) as err:
        print("gen_anyka_padmux: %s" % err, file=sys.stderr)
        return 2

    text = emit(tables, sources)
    if opts.verify:
        with open(opts.verify, encoding="utf-8") as handle:
            if handle.read() != text:
                print("gen_anyka_padmux: %s is stale" % opts.verify,
                      file=sys.stderr)
                return 1
        return 0
    sys.stdout.write(text)
    return 0


if __name__ == "__main__":
    sys.exit(main())
