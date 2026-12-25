/*
 * BCM4350C2 (7.35.180.133 / FWID 01-c45b39d6) Monitor RX + Raw 802.11 TX Injection Patch
 *
 * Linked at VMA 0x218400..0x219400 (after firmware footer at 0x2181c0..0x2182c8).
 * Heap arena_start at 0x1ddf7c is bumped from 0x002181c0 -> 0x00219400.
 *
 * Hooks:
 *   1. 0x1917ba (inside wlc_monitor): bl wl_monitor (0x18dc48) -> bl wl_monitor_hook
 *   2. 0x1e7264 (wlc_ioctl reg table): 0x00015ed5 -> wlc_ioctl_hook | 1
 */

#include <stdint.h>

/* ---- Verified BCM4350C2 firmware function addresses (Thumb mode: bit 0 = 1) ---- */
typedef void (*wl_monitor_fn_t)(void *wl, void *sts, void *p);
typedef void (*wlc_monitor_fn_t)(void *wlc, void *rxh, void *p, void *wlif);
typedef int (*wlc_ioctl_fn_t)(void *wlc, int cmd, char *arg, int len, void *wlc_if);
typedef int (*wlc_sendctl_fn_t)(void *wlc, void *p, void *qi, void *scb,
                                unsigned int fifo, unsigned int rate, unsigned int commit);
typedef void *(*pkt_buf_get_skb_fn_t)(void *osh, unsigned int len);
typedef void (*pkt_buf_free_skb_fn_t)(void *osh, void *p, int send);
typedef void *(*osl_pkt_frmnative_fn_t)(void *osh, void *p);
typedef void (*lbuf_free_fn_t)(void *p);
typedef void *(*fw_memcpy_fn_t)(void *dst, const void *src, unsigned int n);
typedef void *(*fw_memset_fn_t)(void *dst, int c, unsigned int n);
typedef int (*dev_xmit_fn_t)(void *src_dev, void *dst_dev, void *lb);

#define wl_monitor_orig   ((wl_monitor_fn_t)     (0x0018dc48u | 1u))
#define wlc_monitor_orig  ((wlc_monitor_fn_t)    (0x001913d8u | 1u))
#define wlc_ioctl_orig    ((wlc_ioctl_fn_t)      (0x00015ed5u))
#define wlc_sendctl_fw    ((wlc_sendctl_fn_t)    (0x00196350u | 1u))
#define pkt_buf_get_skb   ((pkt_buf_get_skb_fn_t)(0x0018a93cu | 1u))
#define pkt_buf_free_skb  ((pkt_buf_free_skb_fn_t)(0x0018a980u | 1u))
#define osl_pkt_frmnative ((osl_pkt_frmnative_fn_t)(0x0018a9f8u | 1u))
#define lbuf_free_fw      ((lbuf_free_fn_t)      (0x00182f24u | 1u))
#define fw_memcpy         ((fw_memcpy_fn_t)      (0x00182142u | 1u))
#define fw_memset         ((fw_memset_fn_t)      (0x000049dcu | 1u))

/* ---- Custom IOCTL numbers (safe range >= 400) ---- */
#define BCM4350_IOCTL_PING   400
#define BCM4350_IOCTL_INJECT 401
#define BCM4350_IOCTL_CFG    402

/* Monitor modes */
#define MONITOR_IEEE80211    1u
#define MONITOR_RADIOTAP     2u

/* Radiotap constants */
#define RTAP_PRESENT_RX \
    ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 3) | (1u << 5) | (1u << 6))
#define RTAP_F_FCS           0x10u
#define RTAP_F_BADFCS        0x40u
#define RTAP_CHAN_OFDM       0x0040u
#define RTAP_CHAN_2GHZ       0x0080u
#define RTAP_CHAN_5GHZ       0x0100u

/* 8-byte monitor frame tag checked by patched brcmfmac/msgbuf.c */
#define MON_MAGIC_LEN        8u
#define RTAP_HDR_LEN         24u
#define MON_TOTAL_HDR_LEN    (MON_MAGIC_LEN + RTAP_HDR_LEN) /* 32 bytes */

/* TX headroom for wlc_d11hdrs (d11txh_t + alignment) */
#define TX_HEADROOM          204u
#define TX_MAX_FRAME_LEN     1800u
#define RX_MAX_TOTAL_LEN     2000u

/* ---- Byte-offset struct accessors ---- */
static inline uint8_t rd8(const void *p, uint32_t off)
{
    return *((const volatile uint8_t *)p + off);
}

static inline uint16_t rd16(const void *p, uint32_t off)
{
    return *(const volatile uint16_t *)((const uint8_t *)p + off);
}

static inline uint32_t rd32(const void *p, uint32_t off)
{
    return *(const volatile uint32_t *)((const uint8_t *)p + off);
}

static inline void *rdptr(const void *p, uint32_t off)
{
    return (void *)(uintptr_t)rd32(p, off);
}

static inline void wr8(void *p, uint32_t off, uint8_t v)
{
    *((volatile uint8_t *)p + off) = v;
}

static inline void wr16(void *p, uint32_t off, uint16_t v)
{
    *(volatile uint16_t *)((uint8_t *)p + off) = v;
}

static inline void wr32(void *p, uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)((uint8_t *)p + off) = v;
}

static inline void wrptr(void *p, uint32_t off, void *v)
{
    wr32(p, off, (uint32_t)(uintptr_t)v);
}

static inline uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

/* ---- Radiotap header (24 bytes, all fields naturally aligned) ---- */
struct mon_radiotap_hdr {
    uint8_t  it_version;    /* 0 */
    uint8_t  it_pad;        /* 0 */
    uint16_t it_len;        /* 24 */
    uint32_t it_present;    /* RTAP_PRESENT_RX = 0x0000006f */
    uint32_t tsf_l;         /* sts->mactime (+0x18) */
    uint32_t tsf_h;         /* 0 */
    uint8_t  flags;         /* F_FCS | (crc_err ? F_BADFCS : 0) */
    uint8_t  rate;          /* sts->datarate (+0x0a) in 500kbps */
    uint16_t chan_freq;     /* primary 20MHz channel freq in MHz */
    uint16_t chan_flags;    /* 2GHz/5GHz | OFDM */
    int8_t   dbm_antsignal; /* sts->signal (+0x20) */
    int8_t   dbm_antnoise;  /* sts->noise (+0x24) */
} __attribute__((packed));

/* ---- Live status returned by BCM4350_IOCTL_PING (400) ---- */
struct bcm4350_mon_status {
    char     magic[16];     /* "BCM4350-MON-V1\0\0" */
    uint32_t rx_ok;
    uint32_t rx_badfcs;
    uint32_t rx_drop_big;
    uint32_t rx_drop_nomem;
    uint32_t rx_drop_xmit;
    uint32_t tx_ok;
    uint32_t tx_err_alloc;
    uint32_t tx_err_sendctl;
    uint32_t tx_err_state;
    uint32_t monitor_val;
    uint32_t bandtype;
    uint32_t active_queue;
    uint32_t hwrs_scb;
    uint32_t hwrs_bsscfg;
    uint32_t cfg_flags;
    uint32_t rx_lfrag_ok;
};

/* Global counters and config (live in .bss, pre-zeroed in patched RAM image) */
static struct {
    uint32_t rx_ok;
    uint32_t rx_badfcs;
    uint32_t rx_drop_big;
    uint32_t rx_drop_nomem;
    uint32_t rx_drop_xmit;
    uint32_t tx_ok;
    uint32_t tx_err_alloc;
    uint32_t tx_err_sendctl;
    uint32_t tx_err_state;
    uint32_t cfg_flags;     /* bit 0: drop bad-FCS frames in firmware */
    uint32_t rx_lfrag_ok;   /* zero-copy splitRX AWDL data frames delivered */
    uint8_t  in_wlc_recv_mon;
    uint8_t  stole_pkt;
} g_st;

/*
 * Decode D11AC chanspec (7.35 rev2) -> primary 20 MHz channel number.
 *   bits 0..7   = center channel
 *   bits 8..10  = ctl sideband (sb)
 *   bits 11..13 = bandwidth (0x1000=20M, 0x1800=40M, 0x2000=80M)
 */
static uint32_t chanspec_to_pri_chan(uint16_t chspec)
{
    int ch = (int)(chspec & 0xffu);
    uint16_t bw = chspec & 0x3800u;
    int sb = (int)((chspec >> 8) & 0x7u);

    if (bw == 0x1800u) {
        /* 40 MHz: sb 0 = lower (-2), sb 1 = upper (+2) */
        ch += (sb == 0) ? -2 : 2;
    } else if (bw == 0x2000u) {
        /* 80 MHz: sb 0..3 -> -6, -2, +2, +6 */
        static const int8_t off80[4] = { -6, -2, 2, 6 };
        ch += off80[sb & 3];
    }
    return (ch > 0) ? (uint32_t)ch : 0u;
}

static uint16_t chan_to_freq(uint32_t ch)
{
    if (ch == 14u)
        return 2484u;
    if (ch >= 1u && ch <= 13u)
        return (uint16_t)(2407u + ch * 5u);
    if (ch >= 32u && ch <= 196u)
        return (uint16_t)(5000u + ch * 5u);
    return 0u;
}

static void fill_mon_header(uint8_t *dst, void *sts, uint32_t pkterr)
{
    /* 8-byte monitor magic: ff fe 4d 4f 4e 52 88 b5 ("\xff\xfeMONR\x88\xb5") */
    dst[0] = 0xffu;
    dst[1] = 0xfeu;
    dst[2] = 0x4du;
    dst[3] = 0x4fu;
    dst[4] = 0x4eu;
    dst[5] = 0x52u;
    dst[6] = 0x88u;
    dst[7] = 0xb5u;

    struct mon_radiotap_hdr *rt = (struct mon_radiotap_hdr *)(dst + MON_MAGIC_LEN);
    uint16_t chspec = rd16(sts, 0x08);
    uint32_t pri_ch = chanspec_to_pri_chan(chspec);
    uint16_t freq = chan_to_freq(pri_ch);

    rt->it_version = 0;
    rt->it_pad = 0;
    rt->it_len = RTAP_HDR_LEN;
    rt->it_present = RTAP_PRESENT_RX;
    rt->tsf_l = rd32(sts, 0x18);
    rt->tsf_h = 0;
    rt->flags = (uint8_t)(RTAP_F_FCS | ((pkterr & 1u) ? RTAP_F_BADFCS : 0u));
    rt->rate = (uint8_t)rd16(sts, 0x0a);
    rt->chan_freq = freq;
    rt->chan_flags = (uint16_t)((pri_ch <= 14u ? RTAP_CHAN_2GHZ : RTAP_CHAN_5GHZ) | RTAP_CHAN_OFDM);
    rt->dbm_antsignal = (int8_t)(int32_t)rd32(sts, 0x20);
    rt->dbm_antnoise = (int8_t)(int32_t)rd32(sts, 0x24);
}

/*
 * Check if 802.11 frame (at src + 6, after 6-byte PLCP) carries AWDL BSSID 00:25:00:ff:94:73.
 */
static int is_awdl_bssid(const uint8_t *dot11, uint32_t frame_len)
{
    if (frame_len < 22u)
        return 0;
    return dot11[16] == 0x00u && dot11[17] == 0x25u && dot11[18] == 0x00u &&
           dot11[19] == 0xffu && dot11[20] == 0x94u && dot11[21] == 0x73u;
}

/*
 * Hook replacing `bl wl_monitor` at 0x1917ba inside wlc_monitor.
 */
__attribute__((used, noinline))
void wl_monitor_hook(void *wl, void *sts, void *p)
{
    void *wlc = rdptr(wl, 0x08);
    uint32_t mon = wlc ? (rd32(wlc, 0x208) & 0xffu) : 0u;

    if (mon == MONITOR_IEEE80211) {
        wl_monitor_orig(wl, sts, p);
        return;
    }

    if (mon != MONITOR_RADIOTAP) {
        return;
    }

    uint32_t pkterr = rd32(sts, 0x00);
    if (pkterr & 1u) {
        g_st.rx_badfcs++;
        if (g_st.cfg_flags & 1u)
            return;
    }

    uint16_t raw_len = rd16(p, 0x0c);
    if (raw_len <= 6u)
        return;

    uint32_t frame_len = (uint32_t)raw_len - 6u;
    void *pub = rdptr(wl, 0x04);
    void *osh = rdptr(pub, 0x14);
    uint8_t *src = (uint8_t *)rdptr(p, 0x08);

    /*
     * Zero-copy SplitRX fast path for AWDL Data frames (LBF_RX_FRAG = 0x2000, frag_len > 0):
     * D11 hardware split the payload into host PCIe RX buffer at host_buf + 0x84.
     * Prepend our 32-byte [8B magic][24B Radiotap] directly onto p (in its 40B hwrxoff
     * headroom) and hand p straight to pciedev xmit so pciedev stitches head + full host
     * payload together. Signal wlc_recv_mon_trampoline (g_st.stole_pkt = 1) to skip freeing p.
     */
    if (g_st.in_wlc_recv_mon && !(pkterr & 1u) &&
        (rd16(p, 0x0e) & 0x2000u) && rd16(p, 0x54) > 0u &&
        frame_len + MON_TOTAL_HDR_LEN <= 0x84u &&
        is_awdl_bssid(src + 6, frame_len)) {
        uint32_t src_addr = (uint32_t)(uintptr_t)src;
        uint32_t head_addr = (src_addr & ~0x1fffffu) | (rd32(p, 0x04) & 0x1fffffu);
        uint32_t new_addr = src_addr + 6u - MON_TOTAL_HDR_LEN;
        void *dev = rdptr(wl, 0x10);
        void *chained = dev ? rdptr(dev, 0x24) : (void *)0;

        if (chained && new_addr >= head_addr) {
            uint8_t *dst = (uint8_t *)(uintptr_t)new_addr;
            fill_mon_header(dst, sts, pkterr);
            wrptr(p, 0x08, dst);
            wr16(p, 0x0c, (uint16_t)(frame_len + MON_TOTAL_HDR_LEN));

            void *lb = osl_pkt_frmnative(osh, p);
            void *funcs = rdptr(chained, 0x10);
            dev_xmit_fn_t xmit = (dev_xmit_fn_t)rdptr(funcs, 0x0c);
            if (xmit(dev, chained, lb) != 0) {
                lbuf_free_fw(lb);
                g_st.rx_drop_xmit++;
            } else {
                g_st.rx_ok++;
                g_st.rx_lfrag_ok++;
            }
            g_st.stole_pkt = 1;
            return;
        }
    }

    uint32_t total_len = MON_TOTAL_HDR_LEN + frame_len;
    if (total_len > RX_MAX_TOTAL_LEN) {
        g_st.rx_drop_big++;
        return;
    }

    void *p_new = pkt_buf_get_skb(osh, total_len);
    if (!p_new) {
        g_st.rx_drop_nomem++;
        return;
    }

    uint8_t *dst = (uint8_t *)rdptr(p_new, 0x08);
    fill_mon_header(dst, sts, pkterr);

    /* Copy 802.11 payload after 6-byte PLCP header */
    fw_memcpy(dst + MON_TOTAL_HDR_LEN, src + 6, frame_len);

    /* Preserve pkttag fields just like stock wl_monitor (0x18dc6e..0x18dc84) */
    wr8(p_new, 0x24, rd8(p, 0x24));
    wr8(p_new, 0x27, rd8(p, 0x27));
    wr32(p_new, 0x30, rd32(p, 0x30));

    /* Hand off to PCIe msgbuf chained->funcs->xmit (exact match to wl_sendup 0x18dc0e..0x18dc30) */
    void *dev = rdptr(wl, 0x10);
    void *chained = dev ? rdptr(dev, 0x24) : (void *)0;
    if (!chained) {
        pkt_buf_free_skb(osh, p_new, 0);
        g_st.rx_drop_xmit++;
        return;
    }

    void *lb = osl_pkt_frmnative(osh, p_new);
    void *funcs = rdptr(chained, 0x10);
    dev_xmit_fn_t xmit = (dev_xmit_fn_t)rdptr(funcs, 0x0c);
    if (xmit(dev, chained, lb) != 0) {
        lbuf_free_fw(lb);
        g_st.rx_drop_xmit++;
    } else {
        g_st.rx_ok++;
    }
}

__attribute__((used, noinline))
int wlc_recv_mon_helper(void *wlc, void *rxh, void *p, void *wlif)
{
    g_st.in_wlc_recv_mon = 1;
    g_st.stole_pkt = 0;
    wlc_monitor_orig(wlc, rxh, p, wlif);
    g_st.in_wlc_recv_mon = 0;
    if (g_st.stole_pkt) {
        g_st.stole_pkt = 0;
        return 1;
    }
    return 0;
}

/*
 * Hook replacing `bl wlc_monitor` at 0x19cd5a inside wlc_recv (0x19ccb8).
 * wlc_recv pushes {r4..r10, lr} with zero local stack allocation.
 * If wlc_recv_mon_helper stole p (zero-copy AWDL LBF_RX_FRAG), return directly
 * from wlc_recv so p is never touched or double-freed.
 */
__attribute__((used, naked, noinline))
void wlc_recv_mon_trampoline(void)
{
    __asm__ volatile (
        "push {r3, lr}\n"
        "bl wlc_recv_mon_helper\n"
        "cbnz r0, 1f\n"
        "pop {r3, pc}\n"
        "1:\n"
        "add sp, #8\n"
        "pop.w {r4, r5, r6, r7, r8, r9, r10, pc}\n"
    );
}

/*
 * Inject one or more packed 802.11 frames from BCM4350_IOCTL_INJECT (401).
 * Wire format (repeating, 4-byte padded):
 *   u16 frame_len (10..1800, 802.11 MAC hdr + body, NO FCS)
 *   u16 flags     (bits 8..10 = fifo 0..7, default 1 if 0)
 *   u32 rspec     (Broadcom ratespec_t; 0 = auto)
 *   u8  frame[frame_len]
 *   u8  pad[0..3]
 */
static int handle_inject(void *wlc, const uint8_t *buf, int len)
{
    if (!buf || len < 18)
        return -1;

    void *osh = rdptr(wlc, 0x04);
    void *qi = rdptr(wlc, 0x5cc);       /* wlc->active_queue (verified 0x196188) */
    void *band = rdptr(wlc, 0x20);      /* wlc->band */
    void *scb = band ? rdptr(band, 0x18) : (void *)0;       /* band->hwrs_scb */
    void *bsscfg = scb ? rdptr(scb, 0x10) : (void *)0;      /* scb->bsscfg */

    if (!osh || !qi || !band || !scb || !bsscfg) {
        g_st.tx_err_state++;
        return -1;
    }

    uint32_t bandtype = rd32(band, 0x00); /* 1 = 5G, 2 = 2G */
    int off = 0;
    int sent = 0;

    while (off + 8 <= len) {
        uint16_t frame_len = get_le16(buf + off);
        uint16_t flags = get_le16(buf + off + 2);
        uint32_t rspec = get_le32(buf + off + 4);

        if (frame_len < 10u || frame_len > TX_MAX_FRAME_LEN)
            break;
        if (off + 8 + (int)frame_len > len)
            break;

        /* On 5 GHz (bandtype == 1), clamp legacy CCK rates (< 6 Mbps) to 6 Mbps (12) */
        if (bandtype == 1u && rspec != 0u && (rspec & 0x03000000u) == 0u && (rspec & 0xffu) < 12u) {
            rspec = 12u;
        }

        void *p = pkt_buf_get_skb(osh, (unsigned int)frame_len + TX_HEADROOM);
        if (!p) {
            g_st.tx_err_alloc++;
            break;
        }

        /* Reserve TX_HEADROOM bytes before p->data for wlc_d11hdrs */
        uint8_t *data = (uint8_t *)rdptr(p, 0x08) + TX_HEADROOM;
        wrptr(p, 0x08, data);
        wr16(p, 0x0c, frame_len);
        fw_memcpy(data, buf + off + 8, frame_len);

        uint32_t fifo = ((uint32_t)flags >> 8) & 0x7u;
        if (fifo == 0u)
            fifo = 1u; /* TX_AC_BE_FIFO */

        /* wlc_sendctl frees p internally on error (return 0) */
        if (wlc_sendctl_fw(wlc, p, qi, scb, fifo, rspec, 0u)) {
            g_st.tx_ok++;
            sent++;
        } else {
            g_st.tx_err_sendctl++;
        }

        int step = (8 + (int)frame_len + 3) & ~3;
        off += step;
    }

    return (sent > 0) ? 0 : -1;
}

/*
 * Hook replacing ROM wlc_ioctl (0x00015ed5) in registration pool at 0x1e7264.
 */
__attribute__((used, noinline))
int wlc_ioctl_hook(void *wlc, int cmd, char *arg, int len, void *wlc_if)
{
    if (cmd == BCM4350_IOCTL_PING) {
        struct bcm4350_mon_status st;
        static const char tag[16] = "BCM4350-MON-V1";
        void *band = rdptr(wlc, 0x20);
        void *scb = band ? rdptr(band, 0x18) : (void *)0;

        fw_memset(&st, 0, sizeof(st));
        fw_memcpy(st.magic, tag, 16);
        st.rx_ok = g_st.rx_ok;
        st.rx_badfcs = g_st.rx_badfcs;
        st.rx_drop_big = g_st.rx_drop_big;
        st.rx_drop_nomem = g_st.rx_drop_nomem;
        st.rx_drop_xmit = g_st.rx_drop_xmit;
        st.tx_ok = g_st.tx_ok;
        st.tx_err_alloc = g_st.tx_err_alloc;
        st.tx_err_sendctl = g_st.tx_err_sendctl;
        st.tx_err_state = g_st.tx_err_state;
        st.monitor_val = rd32(wlc, 0x208);
        st.bandtype = band ? rd32(band, 0x00) : 0u;
        st.active_queue = (uint32_t)(uintptr_t)rdptr(wlc, 0x5cc);
        st.hwrs_scb = (uint32_t)(uintptr_t)scb;
        st.hwrs_bsscfg = scb ? (uint32_t)(uintptr_t)rdptr(scb, 0x10) : 0u;
        st.cfg_flags = g_st.cfg_flags;
        st.rx_lfrag_ok = g_st.rx_lfrag_ok;

        if (arg && len > 0) {
            unsigned int n = (unsigned int)len;
            if (n > sizeof(st))
                n = sizeof(st);
            fw_memcpy(arg, &st, n);
        }
        return 0;
    }

    if (cmd == BCM4350_IOCTL_INJECT) {
        return handle_inject(wlc, (const uint8_t *)arg, len);
    }

    if (cmd == BCM4350_IOCTL_CFG) {
        if (arg && len >= 4) {
            uint32_t val = get_le32((const uint8_t *)arg);
            g_st.cfg_flags = val & 1u;
            if (val & 2u) {
                g_st.rx_ok = 0;
                g_st.rx_badfcs = 0;
                g_st.rx_drop_big = 0;
                g_st.rx_drop_nomem = 0;
                g_st.rx_drop_xmit = 0;
                g_st.tx_ok = 0;
                g_st.tx_err_alloc = 0;
                g_st.tx_err_sendctl = 0;
                g_st.tx_err_state = 0;
                g_st.rx_lfrag_ok = 0;
            }
            return 0;
        }
        return -1;
    }

    return wlc_ioctl_orig(wlc, cmd, arg, len, wlc_if);
}
