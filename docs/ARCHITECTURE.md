# BCM4350C2 (`7.35.180.133`) Reverse Engineering & Architecture Notes

## Why Firmware-Native AWDL Does Not Exist on BCM4350

On Apple Silicon Macs (BCM4387/BCM4388) and T2 Macs (BCM4364), Apple offloaded AWDL into firmware (`awdl*` iovars + `interface_create v3`). On the 2015–2016 **BCM4350C2** (`14e4:43a3`, Apple `106b:0158`), macOS ran AWDL in host software (`AirPortBrcmNIC.kext`). Although `wlc_get_cap` (`0x18f988`) prints the literal token `"awdl "`, live iovar probing and disassembly of `fw_4350c2.bin` confirm **zero `awdl*` iovars exist in RAM or ROM**.

Instead, this project unlocks **Radiotap Monitor Mode RX + Zero-Copy SplitRX AWDL Data Delivery + Raw 802.11 Frame Injection TX** directly inside the BCM4350C2 ARMv7-R firmware, paired with a minimal `brcmfmac` Linux driver patch so userspace AWDL ([Owly](https://github.com/t4t5/owly) + [Omdrop](https://github.com/netmojo-systems/omdrop-plugin)) runs natively on the built-in card.

---

## Verified Firmware Memory Map (`7.35.180.133`, FWID `01-c45b39d6`)

- Architecture: ARMv7-R Thumb-2, uncompressed, unsigned
- TCM RAM: `0x180000 .. 0x240000` (`768 KB`)
- Stock firmware image: `0x180000 .. 0x2182c8` (`623,304` bytes)
- Firmware footer / FWID (`01-c45b39d6`): `0x2181c0 .. 0x2182c8` (referenced by `0x1dfb30` via literal at `0x1dfb4c` — **must not be overwritten**)
- Reclaim regions (`0x18257c`): `[0x1dd818, 0x200e88)` and `[0x209b24, 0x2181c0)` (left untouched)
- Heap `arena_start` literal: `0x1ddf7c` (stock `0x002181c0` -> patched to **`0x00219400`**)
- Patch region: **`0x218400 .. 0x219400`** (`4 KB`, zero-padded to cover `.bss`, ~`155 KB` free heap remains)

No ucode compression or flashpatches are required.

---

## Verified Function Addresses & Struct Offsets

| Symbol | Address | Notes |
|---|---|---|
| `wl_monitor` | `0x18dc48` | Stock monitor delivery (`bl` site in `wlc_monitor` at `0x1917ba`) |
| `wlc_monitor` | `0x1913d8` | Called from `wlc_recv` (`0x19ccb8`) at `0x19cd5a` |
| `wl_sendup` | `0x18db12` | Hands `lbuf` to `osl_pkt_frmnative` -> `chained->funcs->xmit` |
| `wlc_ioctl` (ROM) | `0x00015ed5` | Registered via literal pool at `0x1e7264` |
| `wlc_sendctl` | `0x196350` | Raw 802.11 TX (`wlc, p, qi, scb, fifo, rspec, commit`); frees `p` on return `0` |
| `pkt_buf_get_skb` | `0x18a93c` | Allocates `lbuf` (max `lbuf_alloc` total `0x83c` = 2108 B) |
| `pkt_buf_free_skb` | `0x18a980` | Frees `lbuf` and decrements `osh->pktalloced` |
| `osl_pkt_frmnative` | `0x18a9f8` | Decrements `osh->pktalloced` before `chained->funcs->xmit` |
| `lbuf_free` | `0x182f24` | Frees `lbuf` on nonzero `chained->funcs->xmit` return |
| `memcpy` / `memset` | `0x182142` / `0x000049dc` | Firmware / ROM helpers |

Key verified struct offsets (note `wlc->active_queue` differs from BCM4356!):

- `wlc`: `pub=+0x00`, `osh=+0x04`, `wl=+0x08`, `hw=+0x10`, `band=+0x20`, `monitor=+0x208`, **`active_queue=+0x5cc`**
- `wlc->band`: `bandtype=+0x00` (`1`=5G, `2`=2G), `hwrs_scb=+0x18`
- `scb`: `bsscfg=+0x10`
- `wl`: `pub=+0x04` (`pub->osh=+0x14`), `wlc=+0x08`, `dev=+0x10` (`dev->chained=+0x24`, `chained->funcs=+0x10`, `funcs->xmit=+0x0c`)
- `sk_buff` (`lbuf`): `head_lo21=+0x04`, `data=+0x08`, `len=+0x0c` (`u16`), `flags=+0x0e` (`u16`, bit 13 `0x2000` = `LBF_RX_FRAG`), `frag_len=+0x54` (`u16`)
- `wl_rxsts`: `pkterror=+0x00`, `chanspec=+0x08`, `datarate=+0x0a`, `mactime=+0x18`, `signal=+0x20`, `noise=+0x24`

---

## Solving Broadcom PCIe SplitRX (`LBF_RX_FRAG`) for AWDL Data Frames

On Broadcom PCIe `msgbuf` chips, D11 SplitRX splits every incoming 802.11 Data frame across two DMA paths:
- **Dongle TCM (`p->data`)**: only the first 92 bytes (6 B PLCP + 86 B MAC/LLC/AWDL/IPv6 header).
- **Host PCIe RX buffer (`host_buf + 0x84`)**: the remaining payload (`frag_len` bytes at `p+0x54`), already DMA'd directly into host RAM.

A naive monitor hook that copies `p->data[6..p->len]` into a fresh `pkt_buf_get_skb()` loses the host `lfrag`, truncating every AWDL IPv6 packet at 54 bytes (0 bytes of ICMPv6/TCP payload).

Disassembling `pciedev` (`0x185ac8` / `0x186d02`) reveals how `pciedev_xmit` stitches `LBF_RX_FRAG` packets:
```
data_offset = 0x84 - p->len
dma_dst     = host_addr_lo - p->len - rx_metadata_offset
total_len   = p->len + frag_len
```

For AWDL Data frames (identified by AWDL's fixed BSSID `00:25:00:ff:94:73`):
1. `wlc_recv` (`0x19ccb8`) pushed `{r4..r10, lr}` with zero local stack allocation and already advanced `p->data` past `wlc->hwrxoff` (~40 B) of headroom.
2. Stripping 6 B PLCP and prepending our 32 B header (`8 B magic + 24 B Radiotap`) requires only `26 B` of headroom (`26 <= 40 B`) and produces `p->len = 86 + 32 = 118 <= 132 (0x84)`.
3. `wl_monitor_hook` modifies `p` in place, calls `osl_pkt_frmnative` + `chained->funcs->xmit` directly on `p` (so `pciedev` stitches the Radiotap+802.11 head with the zero-copy host payload!), and sets `stole_pkt = 1`.
4. Our naked trampoline at `0x19cd5a` (`wlc_recv_mon_trampoline`) sees `stole_pkt == 1` and pops `{r4..r10, pc}` directly out of `wlc_recv`, skipping double-free while leaving all normal Wi-Fi (`wlp2s0`) SplitRX traffic completely untouched.

---

## Host Driver Protocol (`brcmfmac`)

- **Auto-detection**: `feature.c` sends `IOCTL 400 (PING)`. Only when firmware replies `"BCM4350-MON-V1"` does `brcmfmac` enable `BRCMF_FEAT_MONITOR | BRCMF_FEAT_MONITOR_FLAG | BRCMF_FEAT_MONITOR_FMT_RADIOTAP` (stock firmware remains 100% unchanged).
- **RX demux (`msgbuf.c`)**: Frames starting with the 8-byte tag `ff fe 4d 4f 4e 52 88 b5` (`\xff\xfeMONR\x88\xb5`) have the tag stripped and route straight to `brcmf_netif_mon_rx(drvr->mon_if, skb)`.
- **TX injection (`core.c`)**: `brcmf_net_mon_start_xmit` queues Radiotap frames onto a `system_highpri_wq` worker that parses `RATE` / `MCS` / `TX_FLAGS` into Broadcom `ratespec_t`, batches frames up to **1516 bytes** (strictly within `BRCMF_TX_IOCTL_MAX_MSG_SIZE` = 1518 B so `brcmf_msgbuf_tx_ioctl` never truncates multi-frame bursts), retries transient firmware TCM `lbuf` exhaustion (`tx_err_alloc`) with bounded pacing (`12 × 1.5–3 ms`) from an immutable copy buffer, and submits them via `IOCTL 401` (`BCM4350_IOCTL_INJECT`).
- **Interface combinations (`cfg80211.c`)**: Exposes `managed + monitor` (Shared mode) and `IBSS + monitor` (Exclusive mode), with `.ndo_set_mac_address = eth_mac_addr` and `mtu/max_mtu = 1524` (`1508` B max 802.11 frame + `16` B Radiotap header, matching Owly's `RADIOTAP_MAX`) on the monitor netdev.
