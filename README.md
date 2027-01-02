![OpenIPC Logo](https://cdn.themactep.com/images/logo_openipc.png)

# IP camera hardware checking tool

[![Build](https://github.com/OpenIPC/ipctool/actions/workflows/release-arm32.yml/badge.svg)](https://github.com/OpenIPC/ipctool/actions/workflows/release-arm32.yml)
[![Build](https://github.com/OpenIPC/ipctool/actions/workflows/release-mips32.yml/badge.svg)](https://github.com/OpenIPC/ipctool/actions/workflows/release-mips32.yml)
[![CI status](https://img.shields.io/github/downloads/OpenIPC/ipctool/total.svg)](https://github.com/OpenIPC/ipctool/releases)
![GitHub repo size](https://img.shields.io/github/repo-size/OpenIPC/ipctool)
![GitHub issues](https://img.shields.io/github/issues/OpenIPC/ipctool)
![GitHub pull requests](https://img.shields.io/github/issues-pr/OpenIPC/ipctool)
[![License](https://img.shields.io/github/license/OpenIPC/ipctool)](https://opensource.org/licenses/MIT)

This basic concept belongs to [Maxim Chertov](http://github.com/chertov) (thank you for
your original utility) and [Nikita Orlov](https://github.com/nikitos1550/) (for
cute YAML format for describing hardware). A warm welcome also to [Igor
Zalatov](https://github.com/ZigFisher) (for suggestions for new features and
describing ways to do them).

-----

## Download

Use [the link](https://github.com/OpenIPC/ipctool/releases/download/latest/ipctool)
to download latest build (even directly to your camera). The build uses `musl`
C library to work on vast majority of hardware.

### Alternative launch methods

* *Your own NFS server* (in case your camera firmware includes NFS client
    support, proven to work on XM cameras):

    ```console
    $ mount -o nolock 10.0.0.1:/srv/ro /utils/
    $ /utils/ipctool
    ```

   As an alternative, you may run your own NFS server, putting ipctool on it.

* *Using UART and rx busybox applet on camera side*. This option was described in [@themactep blog post](https://themactep.com/notes/how-to-upload-a-file-onto-ip-camera-via-serial-uart-conection).

* *Using telnet/console and uget utility*: basically convert small `uget` binary
  into `echo`/`printf` chunks and deploy to `/tmp` partition. Read
  [more in documentation](https://github.com/widgetii/uget)

* *TFTP*, since some cameras have tftp clients and/or servers by default. Assuming
  you have the `ipctool-mips32` binary ready under `/directory/to/serve`:

  **On a desktop computer:**
  ```
  $ pip install ptftpd
  $ ptftpd -p 6969 en0 /directory/to/serve
  ```
  Other option, better for Debian/Ubuntu:
  ```
  $ sudo apt install tftpd-hpa
  ```
  then edit config `/etc/default/tftpd-hpa`
  ```
  # /etc/default/tftpd-hpa
    TFTP_USERNAME="tftp"
    TFTP_DIRECTORY="/directory/to/serve"
    TFTP_ADDRESS=":6969"
    TFTP_OPTIONS="--secure --create"
  ```
  and restart the service
  ```
  sudo systemctl restart tftpd-hpa
  ```
  **On the camera:**
  ```
   # tftp -g -r ipctool-mips32 <your.tftp.server.ip> 6969

     46% |**************                 | 61952   0:00:01 ETA
  ```

* *From an SD card*, if the camera has a slot and mounts it. Copy the binary
  onto the card from a desktop, put the card in the camera and find the mount
  point (`mount | grep -iE "mmc|sd"`, commonly `/mnt/mmc`, `/mnt/sdcard` or
  `/media/mmcblk0p1`), then **copy it to `/tmp` before running it**:

  ```console
  # cp /mnt/mmc/ipctool /tmp/ && chmod +x /tmp/ipctool
  # /tmp/ipctool
  ```

  The copy is not optional in practice. SD cards are nearly always FAT, which
  cannot store a permission bit, and the card is often mounted `noexec`
  besides — so running it in place fails with `Permission denied` however many
  times you `chmod +x` it. `/tmp` is tmpfs and always executable.

* *Using telnet/console only*: uses a python script to transfer ipctool via
  telnet/echo to the camera.

  **On a desktop computer:**
  ```
  $ tools/telnet_upload.py 192.168.1.10
  ```
  **On the shell:**
  ```
  # transfer
  ```

## Usage

```console
# ipctool -h
Usage: ipctool [OPTIONS] [COMMANDS]
Where:
  -c, --chip-name           read chip name
  -s, --sensor-name         read sensor model and control line
  -t, --temp                read chip temperature (where supported)

  backup <filename>         save backup into a file
  upload [--backup [--public] | --no-backup] [--yes]
                            send this report to openipc.org's board
                            catalogue; reviewed before publishing.
                            Asks whether to add a flash backup,
                            private or public (ipctool upload -h)
  restore <filename>        restore from a backup file
     [-s, --skip-env]       skip environment
     [-f, --force]          enforce
     [--raw]                the file is a plain image of the whole
                            NOR flash, not a backup; must match the
                            flash size exactly
  upgrade <bundle>          upgrade to OpenIPC firmware
                            (experimental! use only on cameras with UART)
     [-f, --force]          enforce
  printenv                  drop-in replacement for fw_printenv
  setenv <key> <value>      drop-in replacement for fw_setenv
  dmesg                     drop-in replacement for dmesg
  i2cget <device address> <register>
  spiget <register>
                            read data from I2C/SPI device
  i2cset <device address> <register> <new value>
  spiset <register> <new value>
                            write a value to I2C/SPI device
  i2cdump [--script] [-b, --bus] <device address> <from register> <to register>
  spidump [--script] <from register> <to register>
                            dump data from I2C/SPI device
  i2cdetect [-b, --bus]     attempt to detect devices on I2C bus
  reginfo [--script]        dump current status of pinmux registers
  gpio (dump|scan|mux)      GPIO utilities; dump [--json] prints
                            every pin's mux and level, read-only
  trace [--skip=usleep] <full/path/to/executable> [program arguments]
                            dump original firmware calls and data structures
  -h, --help                this help
```

When run without parameters utility produces YAML with all hardware-specific
information about given IP-camera or DVR:

```yaml
---
board:
  vendor: Xiongmai
  model: 50H20L
  cloudId: 3beae2b40d84f889
chip:
  vendor: HiSilicon
  model: 3516CV300
ethernet:
  mac: "00:12:89:12:88:e1"
  u-mdio-phyaddr: 1
  phy-id: 0x001cc816
  d-mdio-phyaddr: 0
rom:
  - type: nor
    block: 64K
    chip:
      name: "w25q128"
      id: 0xef4018
    partitions:
      - name: boot
        size: 0x30000
        sha1: 7a7a83e9
        contains:
          - name: xmcrypto
            offset: 0x1fc00
          - name: uboot-env
            offset: 0x20000
      - name: romfs
        size: 0x2e0000
        path: /,squashfs
        sha1: 62529dab
      - name: user
        size: 0x300000
        path: /usr,squashfs
        sha1: cbb7e9ca
      - name: web
        size: 0x160000
        path: /mnt/custom/data/Fonts,squashfs
        sha1: 48140b3b
      - name: custom
        size: 0x40000
        path: /mnt/custom,cramfs
        sha1: fb72a5f5
      - name: mtd
        size: 0x50000
        path: /mnt/mtd,jffs2,rw
    size: 8M
    addr-mode: 3-byte
ram:
  total: 128M
  media: 72M
firmware:
  u-boot: "2010.06-svn1098 (Jun 11 2018 - 13:17:42)"
  kernel: "3.18.20 (Thu Jul 5 14:44:19 CST 2018)"
  toolchain: gcc version 4.9.4 20150629 (prerelease) (Hisilicon_v500_20170922) 
  libc: uClibc 0.9.33.2
  sdk: "Hi3516CV300_MPP_V1.0.0.0 B010 Release (Jun 22 2018, 19:22:22)"
  main-app: /usr/bin/Sofia
sensors:
- vendor: Sony
  model: IMX291
  control:
    bus: 0
    type: i2c
    addr: 0x34
  params:
    bitness: 12
    databus: LVDS 4 ch
    fps: 30
  data:
    type: LVDS
    lane-id:
    - 0
    - 1
    - 2
    - 3
    lvds-wdr-en: 0
    lvds-wdr-mode: 0
    lvds-wdr-num: 0
    raw-data-type: RAW_DATA_12BIT
    sync-mode: LVDS_SYNC_MODE_SAV
    data-endian: LVDS_ENDIAN_BIG
    sync-code-endian: LVDS_ENDIAN_BIG
    sync-code:
    - 
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
    - 
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
    - 
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
    - 
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
      - 0xab0, 0xb60, 0x800, 0x9d0
  clock: 37.125MHz
```

### In your own scripts

* Determine chip name:

    ```console
    # ipctool --chip-name
    hi3516cv300
    ```

* Determine sensor model and control line:

    ```console
    # ipctool --sensor-name
    imx291_i2c
    ```

* Get temperature from chip's internal sensor (not all devices supported):

    ```console
    # ipctool --temp
    50.69
    ```

### As backup/restore tool

* Save full backup with YAML metadata into specific file:

    ```console
    # mount -o nolock mynfsserver:/srv /var/utils
    # ipctool backup /var/utils/mybackup-00:12:17:83:d6:39
    # sync
    ```

  On a camera whose flash is eMMC there is no MTD to read, so the backup
  takes the chip's GPT instead and stores the partitions it names, streamed
  from their nodes. The table is read the way the kernel reads it -- the
  protective MBR, its 0xEE entry looked for in all four slots of the MBR
  once before either header is tried, the header's and the entries' CRCs,
  and when the primary header does not read, the alternate at the chip's
  end, said out loud. The YAML's `rom` entry lists every partition by name
  and size, and, for each one the backup stores, how many bytes of it are
  in the file, so each block can be matched to its partition.

  There are no knobs: the only limit is what openipc.org takes from one
  report, a 256 MB backup, and the tool fits itself to it. `userdata` and
  `update` are left out -- the vendor's stash and the owner's data say
  nothing about the camera -- and so are the unnamed partitions. The
  chip's hardware boot areas (`mmcblk0boot0/1`, 4 MB each here) have no
  GPT entry to name them; they are appended to the plan by their own
  nodes -- planned only when the node is there and opens -- and stored
  whole with the settings. What fits is stored whole: the bootloaders,
  kernels and settings are the minimum a backup must carry, they are MBs,
  and their not fitting the limit is a refusal, not a truncation. Every
  partition over 64 MB is a firmware slot -- `system_a`, a stock Rockchip
  `rootfs`, whatever the vendor named it -- and the slots share what the
  limit has left, handed out smallest first, each taking what it is or an
  even cut of what is left, the remainder carried to the next. Every
  choice prints as the backup is written:

    ```console
    # ipctool backup /var/utils/mybackup-00:12:17:83:d6:39
      /dev/mmcblk0: 13 partitions, backing up 11
      /dev/mmcblk0p1 (uboot_a): 4 MB
      /dev/mmcblk0p6 (system_a): 64 of 736 MB, truncated
      /dev/mmcblk0boot0 (boot0): 4 MB
      ...
      left out: update userdata
    The backup holds 11 of the flash's partitions: 2 left out, named above
    ```

  Before a partition is streamed, the kernel's own word on its node -- where
  it starts, how long it is -- is checked against the GPT, and sysfs not
  answering at all refuses the backup: the file is only made of bytes whose
  place somebody vouches for. A node that disagrees with the table, and a
  planned partition whose node will not open, both refuse the whole backup
  -- the `rom` entry, of the same plan, has already promised that
  partition's bytes, and a file without them would put every block after
  it under the wrong name.

  `restore` reads the file's YAML head and refuses an eMMC backup, and
  refuses a camera with no MTD, before any of the camera's services are
  stopped: neither refusal needs more than the file's first bytes and
  `/proc/mtd`, and a camera told no is a camera left as it was. Restore
  stays a writer of MTD flash only: an eMMC chip has no `/dev/mtdN` to
  write back through, and an eMMC backup refuses to be written to an MTD
  camera.

* Write a plain image of the whole NOR flash, from a programmer or `dd`:

    ```console
    # ipctool restore --raw /tmp/flash.bin
    ```

  A raw image describes nothing and carries no checksums, so `--raw` prints
  its SHA1 to compare by hand, and checks that SHA1 again just before erasing.
  It refuses before anything is stopped unless the image is exactly the size
  the partitions cover, each byte by one partition. `--force` skips the
  question, not those checks. NAND is refused: a raw NAND image has no answer
  for bad blocks or UBI.

  Partitions are placed by where they really lie, so one that overlaps the
  others whole, such as `all`, is left out. Kernels before 4.4 do not report
  that, so it comes from `mtdparts=` on the command line or the boot log. If
  both have nothing, reboot and run it again while the log still has it.

### Moving a NOR camera to another layout

`upgrade` writes firmware in a new partition layout over the running system.
OpenIPC's NOR firmware is now one image, `firmware.bin`, on the [split
layout](https://github.com/OpenIPC/wiki/blob/master/en/nor-split-layout.md).
This moves a camera that still has fixed `kernel` and `rootfs` partitions to
it, from lite to ultimate for one. The bundle comes from the release archive:

```console
$ tools/upgrade_bundle.py --layout split \
    --firmware openipc.hi3516ev300-nor-ultimate-split.tgz \
    --env upgrade=https://github.com/OpenIPC/builder/releases/download/latest/<profile>-nor-split.tgz \
    -o ultimate.bundle
# ipctool upgrade /tmp/ultimate.bundle
```

A split bundle needs an `ipctool` as new as this script; an older one refuses
it and writes nothing. So does a camera already on the split layout: upgrade
that one with `sysupgrade`. `--layout nor8m` and `--layout nor16m` are the
retired fixed layouts, for an archive with a separate `uImage` and
`rootfs.squashfs`.

What a `--layout` bundle does on the camera:

* keeps every partition in front of the kernel as it is, under this flash's
  own names -- the bootloader, its environment and whatever a vendor put
  there (`wtf` on XiongMai);
* edits `bootargs` and `bootcmd` rather than replacing them: only `root=`,
  `mtdparts=` and the size of the kernel read change, so a vendor
  bootloader's other arguments survive. With OpenIPC's own bootloader the
  partitions live in a `mtdparts` variable that `bootargs` refers to
  (`mtdparts=${mtdparts}`), and the kernel read in `bootcmdnor` as well:
  those are edited the same way. For a split bundle `mtdparts=` ends in
  `-(firmware)`, `root=` stays as it is (the kernel finds its own), and the
  kernel read changes only if it is too short;
* carries the settings: the jffs2 overlay is copied, once it is read-only,
  into a jffs2 image written where the new `rootfs_data` starts. The camera
  comes back with its passwords, keys and configuration. `--wipe-settings`
  starts it from defaults instead;
* sets the U-Boot variables given with `--env`, such as the address the new
  firmware upgrades itself from.

The images are written straight from the bundle, so the bundle itself is
the memory it needs: put it in `/tmp` (a 10 MB ultimate bundle wants that
much free there), or on an SD card.

Everything that can be refused is refused before any process is stopped:
an image larger than its partition, settings that will not fit the new
`rootfs_data`, a bootloader environment with no literal `mtdparts=` or no
single `sf read` to edit. After that every other process is stopped, the
flash filesystems go read-only, and the camera reboots when done. Keep a
backup and a UART at hand: a power cut mid-write leaves no kernel to boot.

### Sending a board to openipc.org

A camera nobody has reported yet reaches the [board
catalogue](https://openipc.org/cameras/boards) this way:

```console
# ipctool upload
```

It prints the report, says where it goes, asks whether to send a backup of
the flash with it, sends it, and answers with a receipt address. Nothing
leaves the camera unless you run this. OpenIPC's maintainers review each
report before any of it is published, and the public copy of the report
replaces the MAC, the chip's die ID and the cloud ID with hashes.

The backup is what the people porting OpenIPC to the board start from. It
holds everything the camera stores: settings, Wi-Fi keys, passwords. Answer
`no` (or just Enter) to send the report alone, `private` to send the backup
for the maintainers only, or `public` to let it be published with the report.
A public backup is the flash as it is: the MAC, die ID and cloud ID are in it
in clear, along with everything else. The flash is read only after you answer.
If any partition cannot be read, nothing is sent: a backup missing a partition
is not the whole flash.

Without a terminal, or with `--yes`, nothing is asked and only the report is
sent. Scripts and agents choose up front:

```console
# ipctool upload --no-backup              # the report only, no question
# ipctool upload --backup                 # private: asks you to type yes
# ipctool upload --backup --public --yes  # public, without asking
```

### As reverse engineering tool

* Drop-in replacement of `dmesg` command:

    ```console
    # ipctool dmesg
    ```

* Drop-in replacement of `fw_printenv` and `fw_setenv` commands:

    ```console
    # ipctool printenv | grep bootargs
    # ipctool setenv bootargs "mem=\${osmem} mtdparts=hi_sfc:256k(boot),64k(env),2048k(kernel),5120k(rootfs),-(rootfs_data)"
    ```

* Drop-in replacement of `i2cget`, `i2cset` and `i2cdump` commands from
  `i2c-tools` package:

    ```console
    # ipctool i2cget 0x34 0x3000
    # ipctool i2cset 0x34 0x3000 1
    # ipctool i2cdump 0x34 0x3000 0x31ff
    # ipctool i2cdump --script 0x34 0x3000 0x31ff
    ```

* The same approach is to manipulate SPI sensor registers:

    ```console
    # ipctool spiget 0x200
    # ipctool spiset 0x200 1
    # ipctool spidump 0x200 0x300
    # ipctool spidump --script 0x200 0x300
    ```

* Dump the state of pinmux registers in human- and machine-readable format or
  shell script ready to be applied on another system:

    ```console
    # ipctool reginfo
    # ipctool --script reginfo
    ```

* Advanced replacement of `strace`, with sensor-aware decoding of I2C/SPI
  ioctls and HiSilicon MIPI/VI structs:

    ```console
    # ipctool trace --output=/tmp/sofia-trace.log /usr/bin/Sofia
    ```

    For a complete recipe — building a portable binary, capturing on
    OpenIPC/Majestic and XiongMai/Sofia firmwares, and converting the
    trace into a buildable sensor driver scaffold — see
    [docs/sensor-driver-extraction.md](docs/sensor-driver-extraction.md).

### To help the researcher

On Ingenic devices, the original Sensor I2C address needs to be right shifted by 1bit, example:

```
IMX335: (0x34 >> 1) = 0x1A
SC2230: (0x60 >> 1) = 0x30
GC2053: (0x6E >> 1) = 0x37
```

## Supported SoCs

Tested on:

|Manufacturer|Models|
|---|---|
|[HiSilicon](https://github.com/openIPC/camerasrnd/#chip-families-information)|Hi3516CV100/200/300, Hi3516EV100/200/300, Hi3516DV300, Hi3518EV100|
|[SigmaStar](http://linux-chenxing.org/)|SSC335|
|[Xiongmai](http://www.xiongmaitech.com/product)|XM510, XM530, XM550|
|[Rockchip](https://www.rock-chips.com/)|RV1109|
|[Goke](http://www.goke.com/en/)|GK7205v200/210/300|

Please test on your device to help us extend the list.

## Supported boards

Tested on:

|Manufacturer|Models|
|---|---|
|Xiongmai| Various models |
|Hankvision | V6202IR-IMX327 |
|Ruision | RS-H649F-A0, RS-H651JAI-AO, RS-H656S-AO |
|TP-Link | NC210 |

## Supported sensors

Tested on:

|Manufacturer           |Models                                 |
|-----------------------|---------------------------------------|
|Silicon Optronics, Inc.|JX-F22, JX-F23, JX-F37, JX-H62, JX-H65, JX-K05 |
|Sony                   |IMX224, IMX290, IMX291, IMX307, IMX322, IMX323, IMX327, IMX335, IMX415, IMX585, IMX662, IMX664, IMX675, IMX676, IMX678, IMX832 |
|ON Semiconductor       |AR0130, AR0237                         |
|SmartSens              |SC2135, SC223A, SC2232 (SC2235P), SC2235, SC2239, SC2315e (SC307E, SC4239Р), SC335E (SC5300) |
|OmniVision             |OV9712                                 |
|GalaxyCore             |GC2053                                 |
|CVSENS                 |CV2003                                 |

Please test on your device to help us extend the list.

-----

### Support

OpenIPC offers two levels of support.

- Free support through the community (via [chat](https://openipc.org/#telegram-chat-groups)).
- Paid commercial support (from the team of developers).

Please consider subscribing for paid commercial support if you intend to use our product for business.
As a paid customer, you will get technical support and maintenance services directly from our skilled team.
Your bug reports and feature requests will get prioritized attention and expedited solutions. It's a win-win
strategy for both parties, that would contribute to the stability your business, and help core developers
to work on the project full-time.

If you have any specific questions concerning our project, feel free to [contact us](mailto:dev@openipc.org).

### Participating and Contribution

If you like what we do, and willing to intensify the development, please consider participating.

You can improve existing code and send us patches. You can add new features missing from our code.

You can help us to write a better documentation, proofread and correct our websites.

You can just donate some money to cover the cost of development and long-term maintaining of what we believe
is going to be the most stable, flexible, and open IP Network Camera Framework for users like yourself.

You can make a financial contribution to the project at [Open Collective](https://opencollective.com/openipc/contribute/backer-14335/checkout).

Thank you.

<p align="center">
<a href="https://opencollective.com/openipc/contribute/backer-14335/checkout" target="_blank"><img src="https://opencollective.com/webpack/donate/button@2x.png?color=blue" width="375" alt="Open Collective donate button"></a>
</p>
