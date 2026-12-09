#!/usr/bin/env python3
"""
Package Mainline Linux Image.lz4 + DTB into Android boot v4 images matching
Xiaomi Redmi Note 14 5G (beryl) bootloader expectations.

Outputs:
  out/boot-mainline.img                 (slimmed Mainline 7.4.0-rc6 Image.lz4)
  out/vendor_boot-mainline.img          (stock-based DTB + SimpleFB, 100% dtbo_a compatible)
  out/vendor_boot-mainline-minimal.img  (minimal mainline mt6855-xiaomi-beryl.dtb)
"""

import os
import struct
import subprocess
import sys

BASE = "/Users/no22/.gemini/antigravity/scratch/mt6855-mainline"
OUT = os.path.join(BASE, "out")
MKBOOTIMG = "/Users/no22/.gemini/antigravity/scratch/beryl-linux/downloads/mkbootimg.py"

IMAGE_LZ4 = os.path.join(OUT, "Image.lz4")
STOCK_SIMPLEFB_DTB = os.path.join(OUT, "stock_mt6855_beryl_simplefb.dtb")
MINIMAL_DTB = os.path.join(OUT, "mt6855-xiaomi-beryl.dtb")
BOOTCONFIG = os.path.join(OUT, "bootconfig")
EMPTY_RAMDISK = os.path.join(OUT, "empty_vendor_ramdisk.cpio.lz4")


def wrap_dt_table(dtb_path: str, out_path: str) -> None:
    """Wrap raw FDT blob in Android DT_TABLE_MAGIC (0xd7b7ab1e) header matching stock vendor_boot."""
    dtb = open(dtb_path, "rb").read()
    assert dtb[:4] == b"\xd0\x0d\xfe\xed", f"{dtb_path} is not a valid FDT!"

    header_size = 32
    entry_size = 32
    dt_offset = header_size + entry_size  # 0x40
    total_size = dt_offset + len(dtb)

    dt_table_header = struct.pack(
        ">8I",
        0xD7B7AB1E,  # magic
        total_size,  # total_size
        header_size, # header_size (0x20)
        entry_size,  # dt_entry_size (0x20)
        1,           # dt_entry_count
        header_size, # dt_entries_offset (0x20)
        0x800,       # page_size (2048, matches stock)
        0,           # version
    )
    dt_table_entry = struct.pack(
        ">8I",
        len(dtb),    # dt_size
        dt_offset,   # dt_offset (0x40)
        0, 0, 0, 0, 0, 0,
    )

    with open(out_path, "wb") as f:
        f.write(dt_table_header)
        f.write(dt_table_entry)
        f.write(dtb)
    print(f"Wrapped DTB -> {out_path} ({total_size} bytes, raw FDT {len(dtb)} bytes)")


def build_vendor_boot(dtb_path: str, dtimg_path: str, out_img: str) -> None:
    wrap_dt_table(dtb_path, dtimg_path)
    vendor_cmdline = (
        "bootopt=64S3,32N2,64N2 bootconfig "
        "console=tty0 clk_ignore_unused pd_ignore_unused ignore_loglevel "
        "ramoops.mem_address=0x48090000 ramoops.mem_size=0xe0000 "
        "ramoops.pmsg_size=0x80000 ramoops.console_size=0x40000"
    )
    subprocess.run(
        [
            sys.executable,
            MKBOOTIMG,
            "--header_version", "4",
            "--pagesize", "0x00001000",
            "--base", "0x00000000",
            "--kernel_offset", "0x40000000",
            "--ramdisk_offset", "0x66f00000",
            "--tags_offset", "0x47c80000",
            "--dtb_offset", "0x0000000047c80000",
            "--vendor_cmdline", vendor_cmdline,
            "--board", "",
            "--dtb", dtimg_path,
            "--vendor_bootconfig", BOOTCONFIG,
            "--ramdisk_type", "1",
            "--ramdisk_name", "",
            "--vendor_ramdisk_fragment", EMPTY_RAMDISK,
            "--ramdisk_type", "2",
            "--ramdisk_name", "recovery",
            "--vendor_ramdisk_fragment", EMPTY_RAMDISK,
            "--vendor_boot", out_img,
        ],
        check=True,
    )
    print(f"Created {out_img} ({os.path.getsize(out_img)} bytes)")


def main() -> None:
    for p in (IMAGE_LZ4, STOCK_SIMPLEFB_DTB, MINIMAL_DTB, MKBOOTIMG):
        if not os.path.exists(p):
            sys.exit(f"Missing required file: {p}")

    # 1. Create boot-mainline.img (header v4, kernel=Image.lz4)
    boot_out = os.path.join(OUT, "boot-mainline.img")
    subprocess.run(
        [
            sys.executable,
            MKBOOTIMG,
            "--header_version", "4",
            "--kernel", IMAGE_LZ4,
            "--cmdline", "",
            "-o", boot_out,
        ],
        check=True,
    )
    print(f"Created {boot_out} ({os.path.getsize(boot_out)} bytes)")

    # 2. Create uncompressed 512-byte empty cpio (TRAILER!!! + NUL padding).
    #    Using uncompressed cpio avoids concatenated-LZ4-stream corruption in
    #    lib/decompress_unlz4.c when LK appends init_boot's ramdisk.lz4!
    cpio_trailer = subprocess.check_output(
        ["sh", "-c", "printf '' | cpio -o -H newc --quiet"]
    )
    pad = (-len(cpio_trailer)) % 512
    with open(EMPTY_RAMDISK, "wb") as f:
        f.write(cpio_trailer + b"\x00" * pad)

    # 3. Stock bootconfig
    with open(BOOTCONFIG, "w") as f:
        f.write(
            "kernel.rcu_nocbs=all\n"
            "kernel.rcutree.enable_rcu_lazy=1\n"
            "kernel.rcupdate.rcu_cpu_stall_cputime=1\n"
        )

    # 4. Build stock-DTB + SimpleFB vendor_boot-mainline.img (recommended for test #3)
    build_vendor_boot(
        STOCK_SIMPLEFB_DTB,
        os.path.join(OUT, "stock_mt6855_beryl_simplefb.dtimg"),
        os.path.join(OUT, "vendor_boot-mainline.img"),
    )

    # 5. Also build minimal-DTB vendor_boot-mainline-minimal.img
    build_vendor_boot(
        MINIMAL_DTB,
        os.path.join(OUT, "mt6855-xiaomi-beryl.dtimg"),
        os.path.join(OUT, "vendor_boot-mainline-minimal.img"),
    )


if __name__ == "__main__":
    main()
