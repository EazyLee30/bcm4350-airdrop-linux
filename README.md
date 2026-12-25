<p align="center">
  <img src="docs/banner.png" alt="bcm4350-airdrop-linux banner" width="100%">
</p>

<div align="center">
  <img src="docs/icon.png" alt="bcm4350-airdrop-linux icon" width="112" height="112">
  <h1>bcm4350-airdrop-linux</h1>
  <p><strong>Native iOS / macOS AirDrop for Broadcom BCM4350C2 MacBooks on Linux.</strong></p>
  <p>BCM4350C2 (14e4:43a3) · ARMv7-R firmware patch · brcmfmac DKMS · Owly &amp; Omdrop</p>
  <p>
    <img alt="Firmware patch" src="https://img.shields.io/badge/firmware-BCM4350--MON--V1-a9dc62?style=flat-square">
    <img alt="Driver" src="https://img.shields.io/badge/driver-brcmfmac%20DKMS-7aa2f7?style=flat-square">
    <img alt="Target" src="https://img.shields.io/badge/target-7.35.180.133-c0caf5?style=flat-square">
    <a href="LICENSE"><img alt="Code license" src="https://img.shields.io/badge/code-MIT%20%2F%20ISC-9ece6a?style=flat-square"></a>
  </p>
  <p><a href="#what-it-unlocks">Capabilities</a> · <a href="#verified-on-hardware">Hardware test</a> · <a href="#architecture">Architecture</a> · <a href="#build-and-install">Build &amp; install</a> · <a href="#current-limits">Limits</a> · <a href="docs/ARCHITECTURE.md">Reverse engineering</a></p>
</div>

**bcm4350-airdrop-linux** runs native AirDrop (AWDL) directly on the built-in Broadcom BCM4350C2 Wi-Fi card of Intel MacBooks under Linux. A small ARMv7-R Thumb-2 firmware patch unlocks Radiotap monitor RX, zero-copy SplitRX AWDL data delivery and raw 802.11 frame injection; a matching `brcmfmac` DKMS module exposes `owlymon0` so [Owly](https://github.com/t4t5/owly) and [Omdrop](https://github.com/netmojo-systems/omdrop-plugin) talk to nearby iPhones, iPads and Macs **with no external USB Wi-Fi dongle and without disconnecting Wi-Fi on social channels 6, 44 or 149.**

本项目为搭载 **Broadcom BCM4350C2 (`14e4:43a3`)** 内置网卡的 MacBook 提供 Linux 原生隔空投送（AirDrop）支持：通过 1.6 KB ARMv7-R 固件补丁与约 280 行 `brcmfmac` DKMS 驱动补丁，解锁 Radiotap 监听、PCIe SplitRX 零拷贝 AWDL 数据帧直通与 802.11 原始帧注入，直接对接 Owly 与 Omarchy 顶部栏 Omdrop，在 6 / 44 / 149 信道下可不断网收发文件，且不分发任何 Broadcom 闭源二进制。

## What it unlocks

On BCM4350C2, macOS ran AWDL in host software rather than offloading it into Wi-Fi firmware (`awdl*` iovars do not exist in RAM or ROM). Stock `brcmfmac` has no monitor or injection support on this chip, and `nexmon` does not cover BCM4350C2. This repository bridges that gap cleanly from source:

| Layer | Provided on the built-in BCM4350C2 |
| --- | --- |
| Radiotap monitor RX | `WLC_SET_MONITOR(2)` outputs tagged 24-byte Radiotap headers (TSF, flags, rate, primary 20 MHz channel frequency, RSSI, noise) and full 802.11 frames with FCS |
| Zero-copy SplitRX AWDL | Intercepts Broadcom PCIe `LBF_RX_FRAG` data frames carrying AWDL BSSID (`00:25:00:ff:94:73`) in place, stitching the Radiotap+802.11 header onto the host DMA payload without truncating IPv6/TCP segments |
| Raw 802.11 TX injection | Batched `IOCTL 401` (`BCM4350_IOCTL_INJECT`) via `wlc_sendctl` (`0x196350`) with Legacy and HT MCS/SGI `ratespec_t` encoding over a high-priority kernel workqueue |
| Wi-Fi coexistence | `managed + monitor` (Shared mode on channels 6, 44, 149) keeps normal Wi-Fi traffic on full SplitRX untouched; `IBSS + monitor` is also advertised for Exclusive 5 GHz sessions |
| Safe firmware detection | `brcmfmac` probes `IOCTL 400` (`BCM4350-MON-V1`) at attach time; booting stock firmware leaves driver behavior completely unchanged |
| Local-only patching | `firmware/build.py` reads your local `linux-firmware` image, verifies its exact SHA-256, and writes the patched copy to `/usr/lib/firmware/omdrop-4350/` without touching stock files |

## Verified on hardware

Exercised on an **Apple MacBook9,1** (2016 12-inch MacBook, Broadcom BCM4350C2 `14e4:43a3` rev 05 / `106b:0158`, stock firmware `7.35.180.133` `FWID 01-c45b39d6`) running **Omarchy Linux (`7.3.10-6-omarchy`)**:

```text
station   wlp2s0 (brcmfmac, 14e4:43a3), tested
mode      shared, channel 6
card      phy5: ad-hoc yes, AP yes, active monitor no, monitor beside the station yes
regdom    CN
channels  6 ok, 44 ok, 149 ok
ready
```

- **RF-air injection check**: Spoofed 802.11 Probe Requests injected through `owlymon0` produced live over-the-air Probe Responses from nearby access points.
- **Bidirectional AWDL IPv6**: `ping -6` against a nearby Apple device over `awdl0` returned **10/10 replies with 0% loss** (`48.1 ms` min RTT, zero-copy `rx_lfrag_ok` active, zero firmware drops or traps).
- **End-to-end AirDrop**: `owly browse` completed TCP + TLS + HTTPS `/Discover` against a real Apple peer, and `omdrop` sent and received files while `wlp2s0` remained associated at full link rate.

## Architecture

```text
iPhone / iPad / Mac (AirDrop / AWDL + BLE wake-up)
                       │
      802.11 AWDL Action & Data (ch 6 / 44 / 149)
                       │
    BCM4350C2 ARMv7-R firmware (BCM4350-MON-V1)
    0x218400..0x219400 · arena_start -> 0x219400
       ┌───────────────┴───────────────┐
  wl_monitor_hook               wlc_ioctl_hook
  wlc_recv SplitRX              400 PING / 401 INJECT
  zero-copy LBF_RX_FRAG         -> wlc_sendctl (0x196350)
       └───────────────┬───────────────┘
                  PCIe msgbuf
        (wlp2s0 Wi-Fi SplitRX untouched)
                       │
          Patched brcmfmac (DKMS)
     msgbuf.c demux · core.c TX workqueue
       owlymon0 (ARPHRD_IEEE80211_RADIOTAP)
                       │
           AF_PACKET Radiotap RX / TX
                       │
            Owly (owlyd / owly-awdl)
               awdl0 (fe80::/64)
                       │
          Omdrop / owly CLI (HTTPS/TLS + mDNS)
```

The firmware patch compiles with freestanding `clang --target=thumbv7r-none-eabi` + `ld.lld` into a 1.6 KB flat binary appended after the original FWID footer (`0x2181c0..0x2182c8`), moving only the heap `arena_start` literal at `0x1ddf7c` to `0x219400`. Three 4-byte hooks (`0x1917ba`, `0x19cd5a`, `0x1e7264`) wire RX, zero-copy SplitRX AWDL, and TX injection without ucode compression or flashpatches.

On Broadcom PCIe `msgbuf`, D11 SplitRX splits incoming Data frames into 86 bytes in dongle TCM (`p->data`) plus the remaining payload already DMA'd into host memory (`host_buf + 0x84`). For AWDL BSSID (`00:25:00:ff:94:73`) frames, `wl_monitor_hook` prepends the 32-byte tag+Radiotap header directly in `p`'s 40-byte `hwrxoff` headroom (`86 + 32 = 118 <= 0x84`), hands `p` straight to `pciedev` to stitch head + host payload zero-copy, and returns cleanly out of `wlc_recv` via a naked Thumb-2 trampoline. Full disassembly addresses, struct offsets and math are documented in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

## Build and install

Requires `clang`, `lld`, `llvm`, `python3`, `git`, `patch`, `dkms`, `base-devel`, `zstd`, kernel headers for your running kernel, and stock `linux-firmware` (`brcmfmac4350c2-pcie.bin[.zst|.xz]`, version `7.35.180.133`).

```sh
git clone https://github.com/EazyLee30/bcm4350-airdrop-linux.git
cd bcm4350-airdrop-linux
./scripts/install.sh
```

Outputs and installed files:

- `/usr/lib/firmware/omdrop-4350/brcm/brcmfmac4350c2-pcie.bin` — locally patched firmware image (stock `/usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin*` is never modified).
- `/etc/modprobe.d/brcmfmac-4350-airdrop.conf` — sets `options brcmfmac alternative_fw_path=omdrop-4350`.
- `/usr/src/brcmfmac-4350-mon-1.0/` — registered DKMS source (`brcmfmac`, `brcmfmac-wcc`, `brcmfmac-cyw`, `brcmfmac-bca`, automatically MOK-signed if DKMS signing is configured).
- `/etc/owly/drivers.toml` — enables `14e4:43a3` in `shared` mode for Owly.

Verify that the patched firmware and driver are active, then run the standalone RX/TX check:

```sh
dmesg | grep BCM4350-MON
sudo python3 scripts/test_monitor_inject.py
```

### Pair with Owly and Omdrop

Install [Owly](https://github.com/t4t5/owly) (`owlyd`, `owly`, `omdrop-owl`) and optionally [Omdrop](https://github.com/netmojo-systems/omdrop-plugin) on Omarchy:

```sh
# Firewall rules strictly scoped to awdl0 link-local (if using UFW)
sudo ufw allow in on awdl0 from fe80::/10 to any port 8771 proto tcp comment 'owly-airdrop-tcp'
sudo ufw allow in on awdl0 from fe80::/10 to any port 5353 proto udp comment 'owly-airdrop-mdns'

# Verify radio & AirDrop readiness
owly doctor
omdrop doctor
```

| Mode in `/etc/owly/drivers.toml` | Behavior |
| --- | --- |
| `mode = "shared"` (default) | Keeps Wi-Fi connected while AirDrop runs; requires your Wi-Fi AP to be on AWDL social channel **6**, **44**, or **149** |
| `mode = "exclusive"` | Works regardless of your AP's channel and prefers 5 GHz (**44** / **149**) for higher throughput; takes Wi-Fi down during the AirDrop session and restores it automatically on teardown |

Day-to-day usage:

```sh
# Omdrop (or toggle the top-bar icon on Omarchy)
omdrop on
omdrop off
omdrop send /path/to/photo.jpg

# Owly CLI directly
owly radio up
owly browse
owly receive --dir ~/Downloads
owly send --to "My iPhone" /path/to/photo.jpg
```

### Uninstall / rollback

```sh
./scripts/uninstall.sh
```

This removes the DKMS module, deletes `/etc/modprobe.d/brcmfmac-4350-airdrop.conf` and `/usr/lib/firmware/omdrop-4350/`, and reloads the untouched stock `brcmfmac` driver and firmware.

## Current limits

- **Firmware revision pinned**: `firmware/build.py` checks for exact stock `brcmfmac4350c2-pcie.bin` version `7.35.180.133` (`FWID 01-c45b39d6`, `623304` bytes, SHA-256 `423c2373faf403ce39c822312f8f4810e63f5b67ea62bfd60552af119591b115`) and refuses other revisions to prevent jumping into mismatched ROM/RAM addresses.
- **No firmware-offloaded AWDL**: AWDL timing, election, sync and `awdl0` run in userspace via `owly-awdl`. This matches macOS's own host-software architecture on BCM4350.
- **Channel constraint in Shared mode**: Apple devices only visit AWDL social channels **6**, **44**, and **149**. On a non-social Wi-Fi channel, switch `/etc/owly/drivers.toml` to `mode = "exclusive"`.
- **2.4 GHz throughput**: On channel 6, iPhones spend only 1–2 of every 16 AWDL slots on 2.4 GHz; large transfers are significantly faster on a 5 GHz AP on channel 44 or 149 (or in `exclusive` mode).
- **SplitRX zero-copy scope**: The zero-copy `LBF_RX_FRAG` fast path intentionally targets AWDL Data frames (`BSSID 00:25:00:ff:94:73`) so normal `wlp2s0` Wi-Fi frames are never stolen from `wlc_recvdata`. Non-AWDL data frames captured on `owlymon0` remain limited to the 86-byte TCM head fragment.
- **Monitor MTU**: `owlymon0` caps `mtu` and `max_mtu` at `1524` bytes (`1508` B max 802.11 frame + `16` B Radiotap header, keeping `IOCTL 401` batches within `brcmfmac`'s `BRCMF_TX_IOCTL_MAX_MSG_SIZE = 1518` B PCIe `msgbuf` DMA buffer without truncation). Standard `awdl0` MTU `1450` frames (`1492` B over the air) fit cleanly; multi-frame A-MSDUs (`tx_amsdu = true`) are bounded to `1508` bytes.
- **Kernel updates**: `kernel/brcmfmac-bcm4350-mon.patch` is generated against Linux `7.3.10`. Minor 7.3.x updates rebuild automatically via DKMS; future major kernel releases that change `brcmfmac` internals may require rebasing the ~280-line patch.

## Credits

- [Nexmon](https://github.com/seemoo-lab/nexmon) — Broadcom FullMAC firmware patching methodology and BCM4356/4358 reference structures.
- [Owly](https://github.com/t4t5/owly) — userspace AWDL (`owly-awdl`), radio daemon (`owlyd`) and AirDrop protocol implementation.
- [Omdrop](https://github.com/netmojo-systems/omdrop-plugin) — AirDrop receiver service and Omarchy top-bar integration.
- Linux `brcmfmac` — upstream Broadcom FullMAC driver (`drivers/net/wireless/broadcom/brcm80211/brcmfmac`).

Original firmware patch source, scripts and documentation are [MIT licensed](LICENSE). The unified patch against Linux `brcmfmac` in `kernel/` follows upstream's ISC license. No Broadcom firmware binary is included in this repository.
