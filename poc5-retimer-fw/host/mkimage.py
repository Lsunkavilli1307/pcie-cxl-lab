#!/usr/bin/env python3
"""
mkimage.py - wrap a raw firmware binary into a bootable slot image.

    mkimage.py --in fw.bin --out fw.img --version 1.2.0 --slot B [--flags 0]

Layout (256-byte header, then the payload):
    0x00 magic "RTFW"   0x04 hdr_size (256)   0x08 fw_version
    0x0C payload_size   0x10 payload_crc32     0x14 flags
    0x18 load_addr      0x1C hdr_crc32 (over bytes 0x00..0x1B)
The firmware is NOT position independent: an image linked for slot A must
be written to slot A. The bootloader refuses an image whose load_addr does
not match the slot it sits in.
"""
import argparse, struct, sys, zlib

SLOT_ADDR = {"A": 0x08004000, "B": 0x08020000}
SLOT_SIZE = 0x1C000
HDR_SIZE = 256


def build(payload: bytes, version: str, slot: str, flags: int = 0) -> bytes:
    maj, mi, pa = (int(x) for x in version.split("."))
    ver = maj << 16 | mi << 8 | pa
    if len(payload) > SLOT_SIZE - HDR_SIZE:
        sys.exit(f"payload too big: {len(payload)} > {SLOT_SIZE - HDR_SIZE}")
    head = struct.pack("<7I", 0x57465452, HDR_SIZE, ver, len(payload),
                       zlib.crc32(payload) & 0xffffffff, flags, SLOT_ADDR[slot])
    head += struct.pack("<I", zlib.crc32(head) & 0xffffffff)
    return head.ljust(HDR_SIZE, b"\xff") + payload


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="inp", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--version", required=True)
    ap.add_argument("--slot", choices="AB", required=True)
    ap.add_argument("--flags", type=lambda x: int(x, 0), default=0)
    a = ap.parse_args()
    img = build(open(a.inp, "rb").read(), a.version, a.slot, a.flags)
    open(a.out, "wb").write(img)
    print(f"{a.out}: version {a.version}, slot {a.slot}, {len(img)} bytes")


if __name__ == "__main__":
    main()
