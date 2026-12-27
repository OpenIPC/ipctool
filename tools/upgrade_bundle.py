#!/usr/bin/env python3

import json
import argparse
import os
import hashlib
import struct
import sys
import tarfile
import tempfile


template = {
    "kernelMem": "${osmem}",
    "setTotalMem": True,
    "mtdPrefix": "hi_sfc:",
    "osmem": "32M",
    "partitions": [],
}

valid_parts = {'boot': 0x40000, 'kernel': 0x200000, 'rootfs': 0x500000}

# OpenIPC's NOR layouts. With one of these the bundle names no prefix and
# skips nothing: ipctool keeps whatever the camera has in front of its kernel
# (the bootloader and its environment, under this flash's own names), edits
# bootargs and bootcmd instead of replacing them, and carries the settings
# into the new rootfs_data.
layouts = {
    'nor8m': {'kernel': 0x200000, 'rootfs': 0x500000},
    'nor16m': {'kernel': 0x300000, 'rootfs': 0xa00000},
}
# What OpenIPC publishes now: one firmware.bin, which the kernel in it divides.
# It has no partition sizes to state -- ipctool finds in the image where the
# settings start -- and is the same for every flash size.
SPLIT = 'split'
SPLIT_BLOCK = 0x10000


def split_size(blob):
    """Bytes of flash a firmware.bin takes: its uImage, the squashfs at the
    next 64 KiB boundary, rounded up to where rootfs_data will start."""
    if len(blob) < 64 or blob[:4] != b'\x27\x05\x19\x56':
        raise Exception('firmware.bin does not start with a uImage')
    kernel = -(-(64 + struct.unpack('>I', blob[12:16])[0]) // SPLIT_BLOCK)
    sq = kernel * SPLIT_BLOCK
    if len(blob) < sq + 96 or blob[sq:sq + 4] != b'hsqs':
        raise Exception(f'firmware.bin has no squashfs at {sq:#x}')
    used = struct.unpack('<Q', blob[sq + 40:sq + 48])[0]
    end = sq + -(-used // SPLIT_BLOCK) * SPLIT_BLOCK
    if not sq + used <= len(blob) <= end:
        raise Exception(f'firmware.bin is {len(blob)} bytes, its squashfs '
                        f'ends at {sq + used}')
    return end


def from_firmware(tgz):
    """What an OpenIPC release archive holds: firmware.bin (a -split.tgz), or
    a kernel and a rootfs."""
    found = {}
    with tarfile.open(tgz) as t:
        for m in t.getmembers():
            base = os.path.basename(m.name)
            if base.startswith('uImage.') and not base.endswith('.md5sum'):
                found['kernel'] = t.extractfile(m).read()
            elif base.startswith('rootfs.squashfs.') and \
                    not base.endswith('.md5sum'):
                found['rootfs'] = t.extractfile(m).read()
            elif base.startswith('firmware.bin.') and \
                    not base.endswith('.md5sum'):
                found['firmware'] = t.extractfile(m).read()
    if set(found) not in ({'kernel', 'rootfs'}, {'firmware'}):
        raise Exception(f'{tgz}: neither a firmware.bin.* nor a uImage.* and '
                        'a rootfs.squashfs.* in it')
    return found


def write_layout_bundle(layout, blobs, env, output):
    if layout == SPLIT:
        split_size(blobs['firmware'])
        names, sizes = ('firmware',), {}
    else:
        names, sizes = ('kernel', 'rootfs'), layouts[layout]
    bundle = {'partitions': []}
    if env:
        bundle['env'] = env
    data = []
    for name in names:
        content = blobs[name]
        if sizes and len(content) > sizes[name]:
            raise Exception(f'{name} is {len(content)} bytes, the {layout} '
                            f'partition {sizes[name]}')
        part = {
            'name': name,
            'payloadSize': len(content),
            'sha1': hashlib.sha1(content).hexdigest()[:8],
        }
        if sizes:
            part['partitionSize'] = sizes[name]
        bundle['partitions'].append(part)
        data.append(content)
    with open(output, mode='wb') as o:
        o.write(json.dumps(bundle).encode('utf-8'))
        o.write(b'\0')
        for d in data:
            o.write(d)


def add_additional(original, value):
    if original != '':
        original += ' '
    original += value
    return original


def write_bundle(**kwarg):
    cma = kwarg['cma']
    pack = kwarg['pack']
    if not kwarg['boot']:
        template['skip'] = ['boot', 'env']

    additional = ''
    if kwarg['init']:
        additional = add_additional(additional, 'init=/init')
    if cma:
        additional = add_additional(additional, cma)
        template["kernelMem"] = "${totalmem}"
    if additional != '':
        template['additionalCmdline'] = additional

    parts = dict((k, v) for k, v in kwarg.items() if k in valid_parts and v)

    blobs = []
    for name, filename in parts.items():
        size = os.stat(filename).st_size
        with open(filename, mode='rb') as f:
            filecontent = f.read()
            sha1 = hashlib.sha1()
            sha1.update(filecontent)
            digest = sha1.hexdigest()[:8]
            part = {
                'name': name,
                'payloadSize': size,
                'sha1': digest
            }
            if not pack or name == 'boot':
                pSize = valid_parts[name]
                if size > pSize:
                    raise Exception('binary size exceeds partition')
                part['partitionSize'] = pSize
            template['partitions'].append(part)
            blobs.append(filecontent)

    with open(kwarg['output'], mode='wb') as o:
        o.write(json.dumps(template).encode('utf-8'))
        o.write(b'\0')
        for i in blobs:
            o.write(i)


def selftest():
    def refused(what, f, *a):
        try:
            f(*a)
        except Exception:
            return
        raise SystemExit(f'selftest: {what} accepted')

    def tgz(path, files):
        with tarfile.open(path, 'w:gz') as t:
            for name, content in files.items():
                p = os.path.join(d, 'member')
                with open(p, 'wb') as f:
                    f.write(content)
                t.add(p, name)

    # A uImage one byte over two blocks, so the squashfs starts at the third
    head = b'\x27\x05\x19\x56' + bytes(8) + struct.pack('>I', 0x1ffc1)
    sq = b'hsqs' + bytes(36) + struct.pack('<Q', 0x10001)
    fw = head.ljust(0x30000, b'\0') + sq.ljust(0x10001, b'\1')
    assert split_size(fw) == 0x50000
    assert split_size(fw.ljust(0x50000, b'\xff')) == 0x50000
    refused('a cut image', split_size, fw[:-1])
    refused('an image that goes on', split_size, fw.ljust(0x50001, b'\xff'))
    refused('a kernel alone', split_size, fw[:0x30000])
    refused('a squashfs alone', split_size, fw[0x30000:])

    with tempfile.TemporaryDirectory() as d:
        arc, out = os.path.join(d, 'a.tgz'), os.path.join(d, 'out')
        tgz(arc, {'./firmware.bin.x': fw, './firmware.bin.x.md5sum': b'-'})
        blobs = from_firmware(arc)
        assert blobs == {'firmware': fw}
        write_layout_bundle(SPLIT, blobs, {'a': 'b'}, out)
        with open(out, 'rb') as f:
            desc, data = f.read().split(b'\0', 1)
        assert data == fw
        assert json.loads(desc) == {'env': {'a': 'b'}, 'partitions': [{
            'name': 'firmware', 'payloadSize': len(fw),
            'sha1': hashlib.sha1(fw).hexdigest()[:8]}]}

        tgz(arc, {'uImage.x': b'k', 'rootfs.squashfs.x': b'rr'})
        write_layout_bundle('nor8m', from_firmware(arc), {}, out)
        with open(out, 'rb') as f:
            desc, data = f.read().split(b'\0', 1)
        assert data == b'krr'
        assert [(p['name'], p['partitionSize'])
                for p in json.loads(desc)['partitions']] == \
            [('kernel', 0x200000), ('rootfs', 0x500000)]

        tgz(arc, {'uImage.x': b'k'})
        refused('an archive without a rootfs', from_firmware, arc)
    print('selftest OK')


def main():
    if sys.argv[1:] == ['--selftest']:
        selftest()
        return
    parser = argparse.ArgumentParser()
    parser.add_argument("--selftest", action="store_true",
                        help="check the bundles made of built-in images")
    parser.add_argument("-b", "--boot", help="uboot image file")
    parser.add_argument("-k", "--kernel", help="kernel image file")
    parser.add_argument("-r", "--rootfs", help="rootfs image file")
    parser.add_argument("-o", "--output", help="output filename",
                        required=True)
    parser.add_argument("-c", "--cma", help="cma allocator parameters")
    parser.add_argument("-i", "--init", action="store_true",
                        help="add /init/init")
    parser.add_argument("-p", "--pack", action="store_true",
                        help="pack partitions tightly")
    parser.add_argument("-l", "--layout", choices=[SPLIT] + sorted(layouts),
                        help="move to this OpenIPC NOR layout, keeping the "
                        "bootloader and the settings; 'split' is what "
                        "firmware.bin (a -split.tgz) needs")
    parser.add_argument("-f", "--firmware",
                        help="OpenIPC release .tgz to take the images from")
    parser.add_argument("-e", "--env", action="append", default=[],
                        metavar="KEY=VALUE",
                        help="U-Boot variable to set (repeatable)")
    args = parser.parse_args()
    if args.layout:
        try:
            blobs = from_firmware(args.firmware) if args.firmware else {}
        except Exception as e:
            parser.error(str(e))
        if args.layout == SPLIT:
            if args.kernel or args.rootfs or 'firmware' not in blobs:
                parser.error('--layout split needs the one firmware.bin of an '
                             'openipc.<soc>-nor-<variant>-split.tgz (-f)')
        elif 'firmware' in blobs:
            parser.error(f'{args.firmware} is for the split layout: use '
                         '--layout split')
        for name in ('kernel', 'rootfs'):
            if getattr(args, name):
                with open(getattr(args, name), 'rb') as f:
                    blobs[name] = f.read()
        if args.layout != SPLIT and set(blobs) != {'kernel', 'rootfs'}:
            parser.error('--layout needs a kernel and a rootfs '
                         '(-f, or -k and -r)')
        if args.boot or args.cma or args.init or args.pack:
            parser.error('--layout keeps the bootloader and its bootargs; '
                         '-b, -c, -i and -p do not apply')
        env = {}
        for kv in args.env:
            key, sep, value = kv.partition('=')
            if not sep or not key:
                parser.error(f'--env {kv}: expected KEY=VALUE')
            if key in ('bootargs', 'bootcmd', 'bootcmdnor', 'mtdparts'):
                parser.error(f'--env {key}: ipctool writes it for the new '
                             'layout itself')
            env[key] = value
        write_layout_bundle(args.layout, blobs, env, args.output)
        return
    if args.firmware or args.env:
        parser.error('-f and -e go with --layout')
    write_bundle(**vars(args))


if __name__ == '__main__':
    main()
