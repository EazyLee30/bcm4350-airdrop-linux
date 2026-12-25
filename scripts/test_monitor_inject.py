#!/usr/bin/env python3
"""
Standalone live verification of BCM4350C2 monitor RX + Radiotap TX injection
on a running patched brcmfmac + BCM4350-MON-V1 system.

Usage:
  sudo python3 scripts/test_monitor_inject.py [station_iface]
"""
import os
import socket
import struct
import subprocess
import sys
import time
import zlib

MON = "owlymon0"


def find_station() -> str:
    if len(sys.argv) > 1:
        return sys.argv[1]
    for name in sorted(os.listdir("/sys/class/net")):
        drv_link = f"/sys/class/net/{name}/device/driver"
        if os.path.islink(drv_link) and os.path.basename(os.readlink(drv_link)) == "brcmfmac":
            return name
    sys.exit("Could not find a brcmfmac Wi-Fi interface; pass interface name explicitly.")


def sh(cmd: str, check: bool = True):
    print("+", cmd)
    return subprocess.run(cmd, shell=True, check=check, text=True, capture_output=True)


def main():
    sta = find_station()
    phy = open(f"/sys/class/net/{sta}/phy80211/name").read().strip()
    mac = open(f"/sys/class/net/{sta}/address").read().strip()
    print(f"Station: {sta} (phy={phy}, mac={mac})")

    sh(f"iw dev {MON} del", check=False)
    sh(f"iw phy {phy} interface add {MON} type monitor")
    try:
        sh(f"ip link set {MON} address {mac}")
        sh(f"ip link set {MON} up")

        sock = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0003))
        sock.bind((MON, 0))
        sock.settimeout(0.1)

        # 1. Capture live Radiotap frames for 1.5s
        total = 0
        fcs_ok = 0
        awdl_cnt = 0
        t0 = time.monotonic()
        while time.monotonic() - t0 < 1.5:
            try:
                pkt = sock.recv(4096)
            except socket.timeout:
                continue
            if len(pkt) < 24 + 10:
                continue
            ver, _, rtlen, present = struct.unpack_from("<BBHI", pkt, 0)
            if ver != 0 or rtlen != 24:
                continue
            total += 1
            dot11 = pkt[rtlen:]
            if len(dot11) >= 14:
                calc = struct.pack("<I", zlib.crc32(dot11[:-4]) & 0xffffffff)
                if calc == dot11[-4:]:
                    fcs_ok += 1
            if len(dot11) >= 28 and dot11[0] == 0xd0 and dot11[24:28] == bytes([0x7f, 0x00, 0x17, 0xf2]):
                awdl_cnt += 1

        print(f"RX (1.5s): total={total}, crc32_valid={fcs_ok}, awdl_action_frames={awdl_cnt}")

        # 2. Inject test Probe Request with locally-administered SA and verify RF-air Probe Responses
        fake_sa = bytes.fromhex("02de00be0042")
        probe_req = (
            struct.pack("<HH", 0x0040, 0x0000)
            + b"\xff\xff\xff\xff\xff\xff"
            + fake_sa
            + b"\xff\xff\xff\xff\xff\xff"
            + struct.pack("<H", 0x0100)
            + bytes([0x00, 0x00, 0x01, 0x04, 0x82, 0x84, 0x8b, 0x96])
        )
        # Radiotap: Legacy 6 Mbps (rate=12), TX_NOACK
        rt_6m = bytes([0, 0, 12, 0, 0x04, 0x80, 0, 0, 12, 0, 0x08, 0])
        for _ in range(5):
            sock.send(rt_6m + probe_req)
            time.sleep(0.03)

        probe_resps = 0
        t1 = time.monotonic()
        while time.monotonic() - t1 < 0.8:
            try:
                pkt = sock.recv(4096)
            except socket.timeout:
                continue
            if len(pkt) < 40:
                continue
            rtlen = struct.unpack_from("<H", pkt, 2)[0]
            d = pkt[rtlen:]
            if len(d) >= 16 and (d[0] & 0xfc) == 0x50 and d[4:10] == fake_sa:
                probe_resps += 1

        print(f"TX RF-air check: injected 5 Probe Requests (SA={fake_sa.hex(':')}), heard {probe_resps} Probe Responses")
        print(sh(f"ip -s link show {MON}").stdout)
        sock.close()
    finally:
        sh(f"iw dev {MON} del", check=False)


if __name__ == "__main__":
    main()
