# bcm4350-airdrop-linux

Native iOS / macOS **AirDrop (AWDL)** on Linux using the **built-in Broadcom BCM4350C2 (`14e4:43a3`)** Wi-Fi card — **no external USB Wi-Fi dongle required**.

> **Tested & verified on:** Apple MacBook9,1 (2016 12-inch MacBook) · Broadcom BCM4350C2 (`14e4:43a3` rev 05, `106b:0158`) · Firmware `7.35.180.133` (`FWID 01-c45b39d6`) · Omarchy Linux (`7.3.10-6-omarchy`) · [Owly](https://github.com/t4t5/owly) + [Omdrop](https://github.com/netmojo-systems/omdrop-plugin).

---

## Why This Exists

Broadcom's FullMAC `brcmfmac` Linux driver does not support monitor mode or raw 802.11 frame injection on BCM4350, `seemoo-lab/nexmon` does not support BCM4350C2, and BCM4350's 7.35 firmware has no offloaded firmware AWDL (`awdl*` iovars do not exist — macOS ran AWDL in host software on this chip).

This repository breaks through all three walls with two minimal, clean, fully reversible components:

1. **ARMv7-R Thumb-2 Firmware Patch (`firmware/patch.c`, ~1.6 KB)**
   - Built locally from your system's existing `brcmfmac4350c2-pcie.bin` (**no Broadcom binary is redistributed**).
   - Unlocks **Radiotap Monitor RX** (`WLC_SET_MONITOR(2)`), **zero-copy PCIe SplitRX (`LBF_RX_FRAG`) delivery** for full-size AWDL data frames, and **batched raw 802.11 TX injection** (`IOCTL 401` via `wlc_sendctl`) with Legacy & HT MCS/SGI rates.
2. **Minimal `brcmfmac` Linux Kernel Patch (`kernel/brcmfmac-bcm4350-mon.patch`, ~280 LoC)**
   - Packaged via **DKMS** (`brcmfmac-4350-mon/1.0`) — leaves stock firmware and stock modules cleanly restorable.
   - Auto-probes `BCM4350-MON-V1` at attach time, exposes `NL80211_IFTYPE_MONITOR` (`managed + monitor` for Shared mode and `IBSS + monitor` for Exclusive mode), demuxes tagged Radiotap frames in `msgbuf.c`, and injects queued Radiotap frames via a high-priority workqueue.

```
iPhone / Mac (AirDrop / AWDL)
        ▲  ▼  802.11 AWDL Action + Data (ch 6 / 44 / 149) + BLE wake-up
┌──────────────────────────────────────────────────────────┐
│ BCM4350C2 ARMv7-R Firmware (BCM4350-MON-V1 @ 0x218400)   │
│  • wl_monitor_hook + wlc_recv SplitRX zero-copy RX       │
│  • wlc_ioctl_hook (400 PING / 401 INJECT -> wlc_sendctl) │
└───────────────────────────▲──────────────────────────────┘
                            │ PCIe msgbuf (wlp2s0 Wi-Fi stays up!)
┌───────────────────────────▼──────────────────────────────┐
│ Patched brcmfmac (DKMS)                                  │
│  • owlymon0 (ARPHRD_IEEE80211_RADIOTAP, RX + TX inject)  │
└───────────────────────────▲──────────────────────────────┘
                            │ AF_PACKET Radiotap
┌───────────────────────────▼──────────────────────────────┐
│ Owly (owlyd / owly-awdl) -> awdl0 (fe80::/64)            │
│ Omdrop / owly CLI        -> AirDrop HTTPS/TLS + mDNS     │
└──────────────────────────────────────────────────────────┘
```

---

## Verified Real-World Results

- **RF-air injection proof**: Injected spoofed 802.11 Probe Requests on `owlymon0` -> received live over-the-air Probe Responses from nearby APs.
- **Live Apple AWDL peer sync & bidirectional IPv6**: `ping -6` to a nearby Apple device over `awdl0` -> **10/10 packets, 0% loss** (min RTT 48 ms, `rx_lfrag_ok` zero-copy SplitRX active).
- **Full AirDrop TLS/HTTPS `/Discover` & transfer**: `owly browse` & `omdrop` discover and exchange files with real iOS/macOS devices while **`wlp2s0` stays connected to Wi-Fi** (Shared mode on social channel 6 / 44 / 149).

---

## Prerequisites

- Broadcom **BCM4350C2** (`14e4:43a3`) with stock `linux-firmware` `brcmfmac4350c2-pcie.bin` version **`7.35.180.133` (`FWID 01-c45b39d6`)** (SHA-256 `423c2373faf403ce39c822312f8f4810e63f5b67ea62bfd60552af119591b115`).
  - `firmware/build.py` strictly verifies the exact SHA-256 before patching so incompatible revisions are never touched.
- Build tools: `clang`, `lld`, `llvm`, `python3`, `git`, `patch`, `dkms`, `base-devel`, `zstd`, and headers for your running kernel (`linux-headers` / `linux-omarchy-headers`).
- Userspace AWDL stack: **[Owly](https://github.com/t4t5/owly)** (`owlyd` + `owly-cli` + `omdrop-owl`), and optionally **[Omdrop](https://github.com/netmojo-systems/omdrop-plugin)** for the Omarchy top-bar UI.

---

## Quick Start (Arch / Omarchy)

### 1. Build & Install Patched Firmware + `brcmfmac` DKMS Driver

```bash
git clone https://github.com/EazyLee30/bcm4350-airdrop-linux.git
cd bcm4350-airdrop-linux
./scripts/install.sh
```

Verify in `dmesg`:
```
brcmfmac: brcmf_feat_probe_bcm4350_mon: BCM4350-MON-V1 monitor/injection firmware detected
```

Optional low-level RX/TX self-test:
```bash
sudo python3 scripts/test_monitor_inject.py
```

### 2. Install Owly (+ Omdrop on Omarchy)

Install `owly` / `omdrop-owl` (from AUR `yay -S omdrop-owl` or from source via `cargo build --release --locked -p owlyd -p owly-cli -p omdrop-owl`), then verify:

```bash
owly doctor
```

Expected output:
```
station   wlp2s0 (brcmfmac, 14e4:43a3), tested
mode      shared, channel 6
card      phy0: ad-hoc yes, AP yes, active monitor no, monitor beside the station yes
channels  6 ok, 44 ok, 149 ok
ready
```

On Omarchy, install the top-bar panel:
```bash
omarchy plugin add https://github.com/netmojo-systems/omdrop-plugin.git --enable --yes
~/.config/omarchy/plugins/netmojo.omdrop/bin/install-omdrop
```

### 3. Open Firewall strictly on `awdl0` (if using UFW)

```bash
sudo ufw allow in on awdl0 from fe80::/10 to any port 8771 proto tcp comment 'owly-airdrop-tcp'
sudo ufw allow in on awdl0 from fe80::/10 to any port 5353 proto udp comment 'owly-airdrop-mdns'
```

### 4. Use AirDrop

```bash
# Receive via Omdrop (or click the Omdrop top-bar icon)
omdrop on
omdrop off

# Or use Owly directly
owly radio up
owly browse
owly receive --dir ~/Downloads
owly send --to "My iPhone" photo.jpg
```

---

## Shared Mode vs. Exclusive Mode (Channel Note)

- **Shared mode (default in `config/owly-drivers.toml`)**: Keeps Wi-Fi connected while running AirDrop. Requires your Wi-Fi AP to be on one of Apple's AWDL social channels (**6**, **44**, or **149**).
- **Exclusive mode**: If your AP is on a non-social channel (or you want faster 5 GHz transfers on channel 44/149 while normally on 2.4 GHz), change `mode = "shared"` to `mode = "exclusive"` in `/etc/owly/drivers.toml`. `owlyd` temporarily brings down Wi-Fi during the AirDrop session and restores it automatically on teardown.

---

## Rollback / Uninstall

Your stock firmware and stock `brcmfmac` module are never overwritten. Roll back anytime with:

```bash
./scripts/uninstall.sh
```

---

## Technical Deep Dive

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for the complete BCM4350C2 disassembly map, struct offsets, SplitRX `LBF_RX_FRAG` zero-copy stitching math, and kernel driver hooks.

---

## 中文简介

本项目让搭载 **Broadcom BCM4350C2 (`14e4:43a3`)** 内置网卡的旧款 MacBook（如 MacBook9,1）在 Linux / Omarchy 上**无需任何外接 USB 网卡**即可原生支持 iOS / macOS 隔空投送（AirDrop）：

- **纯源码固件补丁（`firmware/`）**：不分发 Broadcom 闭源二进制，安装脚本自动校验你本机 `linux-firmware` 中的 `7.35.180.133` 固件 SHA-256 并就地编译生成补丁固件到独立目录，解锁 Radiotap 监听、零拷贝 SplitRX AWDL 数据帧直通与原生 802.11 帧注入。
- **DKMS 内核驱动补丁（`kernel/`）**：仅约 280 行改动，自动识别补丁固件、提供 `owlymon0` 监控与注入接口，保留原版驱动一键回滚。
- **即插即用**：运行 `./scripts/install.sh` 后，配合 [Owly](https://github.com/t4t5/owly) 与 [Omdrop](https://github.com/netmojo-systems/omdrop-plugin) 即可直接在 Omarchy 顶部栏或终端收发 AirDrop（连接 6 / 44 / 149 信道 Wi-Fi 时可不断网共存；非社交信道可在 `/etc/owly/drivers.toml` 切至 `exclusive` 模式）。

---

## Credits & License

- Inspired by [seemoo-lab/nexmon](https://github.com/seemoo-lab/nexmon) (Broadcom firmware patching methodology), [t4t5/owly](https://github.com/t4t5/owly) (userspace AWDL & AirDrop), and [netmojo-systems/omdrop-plugin](https://github.com/netmojo-systems/omdrop-plugin).
- Original code and scripts are MIT licensed; the Linux `brcmfmac` patch in `kernel/` is ISC licensed to match upstream `brcmfmac`.
