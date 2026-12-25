#!/usr/bin/env python3
"""
Compile, link, and patch stock Broadcom BCM4350C2 firmware (7.35.180.133 / FWID 01-c45b39d6)
to add Radiotap Monitor RX, zero-copy SplitRX AWDL data delivery, and raw 802.11 TX injection.

Does NOT redistribute Broadcom's proprietary binary: reads the stock firmware already
installed on your Linux system (/usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin[.zst|.xz]),
verifies its exact SHA-256 checksum, and writes the patched image to --output.
"""
import argparse
import hashlib
import lzma
import os
import shutil
import struct
import subprocess
import sys
import tempfile

EXPECTED_SHA256 = "423c2373faf403ce39c822312f8f4810e63f5b67ea62bfd60552af119591b115"
EXPECTED_SIZE = 623304

RAMBASE = 0x180000
PATCH_VMA = 0x218400
PATCH_END = 0x219400
PATCH_MAX = PATCH_END - PATCH_VMA  # 4096 bytes

ARENA_LITERAL_VMA = 0x1ddf7c
ARENA_ORIG_VAL = 0x002181c0

IOCTL_REG_VMA = 0x1e7264
IOCTL_ORIG_VAL = 0x00015ed5

WL_MON_CALL_VMA = 0x1917ba
WL_MON_ORIG_BYTES = bytes.fromhex("fcf745fa")  # Thumb-2: f7fc fa45 (bl 0x18dc48)

WLC_RECV_MON_CALL_VMA = 0x19cd5a
WLC_RECV_MON_ORIG_BYTES = bytes.fromhex("f4f73dfb")  # Thumb-2: f7f4 fb3d (bl 0x1913d8)

DEFAULT_FW_CANDIDATES = [
    "/usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin.zst",
    "/usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin.xz",
    "/usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin",
    "/lib/firmware/brcm/brcmfmac4350c2-pcie.bin.zst",
    "/lib/firmware/brcm/brcmfmac4350c2-pcie.bin.xz",
    "/lib/firmware/brcm/brcmfmac4350c2-pcie.bin",
]


def run(cmd):
    print("+", " ".join(cmd))
    subprocess.check_call(cmd)


def encode_thumb2_bl(src_vma: int, dst_vma: int) -> bytes:
    """Encode a 32-bit Thumb-2 BL instruction from src_vma to dst_vma (even target)."""
    dst_vma &= ~1
    offset = dst_vma - (src_vma + 4)
    if offset % 2 != 0 or not (-0x1000000 <= offset < 0x1000000):
        raise ValueError(f"BL offset out of range: {offset:#x}")
    u = offset & 0x1ffffff
    S = (u >> 24) & 1
    I1 = (u >> 23) & 1
    I2 = (u >> 22) & 1
    J1 = (~(I1 ^ S)) & 1
    J2 = (~(I2 ^ S)) & 1
    imm10 = (u >> 12) & 0x3ff
    imm11 = (u >> 1) & 0x7ff
    hw1 = 0xF000 | (S << 10) | imm10
    hw2 = 0xD000 | (J1 << 13) | (J2 << 11) | imm11
    return struct.pack("<HH", hw1, hw2)


def load_stock_firmware(path: str | None) -> bytearray:
    if path is None:
        for cand in DEFAULT_FW_CANDIDATES:
            if os.path.isfile(cand):
                path = cand
                break
        if path is None:
            raise FileNotFoundError(
                "Could not find stock brcmfmac4350c2-pcie.bin[.zst|.xz]. "
                "Install linux-firmware or pass --input /path/to/brcmfmac4350c2-pcie.bin"
            )

    print(f"Reading stock firmware: {path}")
    if path.endswith(".zst"):
        if not shutil.which("zstd"):
            raise RuntimeError("zstd is required to decompress .zst firmware")
        raw = subprocess.check_output(["zstd", "-dc", path])
    elif path.endswith(".xz"):
        with lzma.open(path, "rb") as f:
            raw = f.read()
    else:
        with open(path, "rb") as f:
            raw = f.read()

    digest = hashlib.sha256(raw).hexdigest()
    if len(raw) != EXPECTED_SIZE or digest != EXPECTED_SHA256:
        raise RuntimeError(
            f"Firmware mismatch!\n"
            f"  Expected: {EXPECTED_SIZE} bytes, sha256={EXPECTED_SHA256} (7.35.180.133 / FWID 01-c45b39d6)\n"
            f"  Got:      {len(raw)} bytes, sha256={digest}\n"
            f"Refusing to patch an unrecognized firmware revision."
        )
    print(f"Verified stock firmware SHA-256: {digest} (7.35.180.133 / 01-c45b39d6)")
    return bytearray(raw)


def main():
    parser = argparse.ArgumentParser(description="Build patched BCM4350C2 monitor/injection firmware")
    parser.add_argument("-i", "--input", default=None, help="Path to stock brcmfmac4350c2-pcie.bin[.zst|.xz]")
    parser.add_argument("-o", "--output", default="build/brcmfmac4350c2-pcie.bin", help="Output patched firmware path")
    args = parser.parse_args()

    for tool in ("clang", "ld.lld", "llvm-nm", "llvm-objcopy"):
        if not shutil.which(tool):
            sys.exit(f"Missing required build tool: {tool} (install clang, lld, llvm)")

    # Self-test BL encoder against known original callsites
    assert encode_thumb2_bl(WL_MON_CALL_VMA, 0x18dc48) == WL_MON_ORIG_BYTES
    assert encode_thumb2_bl(WLC_RECV_MON_CALL_VMA, 0x1913d8) == WLC_RECV_MON_ORIG_BYTES

    script_dir = os.path.dirname(os.path.abspath(__file__))
    patch_c = os.path.join(script_dir, "patch.c")
    patch_ld = os.path.join(script_dir, "patch.ld")

    fw = load_stock_firmware(args.input)

    with tempfile.TemporaryDirectory(prefix="bcm4350-fw-") as tmp:
        obj = os.path.join(tmp, "patch.o")
        elf = os.path.join(tmp, "patch.elf")
        pbin = os.path.join(tmp, "patch.bin")

        run([
            "clang",
            "--target=thumbv7r-none-eabi",
            "-mthumb",
            "-mcpu=cortex-r4",
            "-O2",
            "-ffreestanding",
            "-fno-builtin",
            "-fno-pic",
            "-fno-pie",
            "-fno-stack-protector",
            "-Wall",
            "-Wextra",
            "-c", patch_c,
            "-o", obj,
        ])
        run([
            "ld.lld",
            "-T", patch_ld,
            "--gc-sections",
            "-o", elf,
            obj,
        ])

        undef = subprocess.check_output(["llvm-nm", "-u", elf], text=True).strip()
        if undef:
            raise RuntimeError(f"Undefined symbols in patch.elf:\n{undef}")

        syms = {}
        for line in subprocess.check_output(["llvm-nm", elf], text=True).splitlines():
            parts = line.split()
            if len(parts) == 3:
                syms[parts[2]] = int(parts[0], 16)

        wl_mon_addr = syms["wl_monitor_hook"]
        wlc_ioctl_addr = syms["wlc_ioctl_hook"]
        wlc_recv_tramp_addr = syms["wlc_recv_mon_trampoline"]
        print(f"wl_monitor_hook         = {wl_mon_addr:#010x}")
        print(f"wlc_ioctl_hook          = {wlc_ioctl_addr:#010x}")
        print(f"wlc_recv_mon_trampoline = {wlc_recv_tramp_addr:#010x}")

        run(["llvm-objcopy", "-O", "binary", elf, pbin])
        patch_bytes = open(pbin, "rb").read()
        print(f"patch.bin size          = {len(patch_bytes)} bytes (limit {PATCH_MAX})")
        if len(patch_bytes) > PATCH_MAX:
            raise RuntimeError("patch.bin exceeds 4 KB patch region!")

    orig_end_vma = RAMBASE + len(fw)
    assert orig_end_vma <= PATCH_VMA, "Stock FW overlaps PATCH_VMA!"

    # Pad to PATCH_VMA, append patch_bytes, zero-pad to PATCH_END (covers .bss)
    fw.extend(b"\x00" * (PATCH_VMA - orig_end_vma))
    fw.extend(patch_bytes)
    fw.extend(b"\x00" * (PATCH_END - (RAMBASE + len(fw))))
    assert RAMBASE + len(fw) == PATCH_END

    # 1. Bump heap arena_start literal at 0x1ddf7c: 0x002181c0 -> 0x00219400
    off_arena = ARENA_LITERAL_VMA - RAMBASE
    cur_arena = struct.unpack_from("<I", fw, off_arena)[0]
    assert cur_arena == ARENA_ORIG_VAL, f"Unexpected arena_start: {cur_arena:#x}"
    struct.pack_into("<I", fw, off_arena, PATCH_END)

    # 2. Replace ROM wlc_ioctl pointer literal at 0x1e7264
    off_ioctl = IOCTL_REG_VMA - RAMBASE
    cur_ioctl = struct.unpack_from("<I", fw, off_ioctl)[0]
    assert cur_ioctl == IOCTL_ORIG_VAL, f"Unexpected wlc_ioctl ptr: {cur_ioctl:#x}"
    struct.pack_into("<I", fw, off_ioctl, wlc_ioctl_addr | 1)

    # 3. Hook `bl wl_monitor` at 0x1917ba inside wlc_monitor
    off_mon = WL_MON_CALL_VMA - RAMBASE
    assert bytes(fw[off_mon:off_mon + 4]) == WL_MON_ORIG_BYTES
    fw[off_mon:off_mon + 4] = encode_thumb2_bl(WL_MON_CALL_VMA, wl_mon_addr)

    # 4. Hook `bl wlc_monitor` at 0x19cd5a inside wlc_recv (zero-copy SplitRX AWDL)
    off_rmon = WLC_RECV_MON_CALL_VMA - RAMBASE
    assert bytes(fw[off_rmon:off_rmon + 4]) == WLC_RECV_MON_ORIG_BYTES
    fw[off_rmon:off_rmon + 4] = encode_thumb2_bl(WLC_RECV_MON_CALL_VMA, wlc_recv_tramp_addr)

    out_dir = os.path.dirname(os.path.abspath(args.output))
    os.makedirs(out_dir, exist_ok=True)
    with open(args.output, "wb") as f:
        f.write(fw)
    print(f"Wrote patched firmware: {args.output} ({len(fw)} bytes, sha256={hashlib.sha256(fw).hexdigest()})")


if __name__ == "__main__":
    main()
