#ifndef BLOODOS_NET_H
#define BLOODOS_NET_H

/*
 * BloodOS v0.9.0 Bare-Metal Network Stack (Zero Heap)
 * Driver: Qualcomm Atheros AR8152 / AR8132 Fast Ethernet (PCI 1969:2062 / 2060 / 1062)
 * Stack:  Ethernet -> ARP -> IPv4 -> UDP (DHCP + DNS) -> TCP -> HTTP/1.0 GET
 */

#define NET_MMIO_VBASE 0xFFFFFFFFC0200000ULL
#define NET_RING_CNT   16u
#define NET_BUF_SIZE   2048u

/* AR8152 (atl1c) MMIO Register Offsets (verified against Linux atl1c_hw.h / FreeBSD if_alcreg.h) */
#define ATL_MASTER_CTRL     0x1400u
#define ATL_IDLE_STATUS     0x1410u
#define ATL_MDIO_CTRL       0x1414u
#define ATL_PHY_STATUS      0x1418u
#define ATL_MAC_CTRL        0x1480u
#define ATL_MAC_STA_ADDR0   0x1488u
#define ATL_MAC_STA_ADDR1   0x148Cu
#define ATL_MTU             0x149Cu
#define ATL_LOAD_PTR        0x1534u
#define ATL_RX_BASE_HI      0x1540u
#define ATL_TX_BASE_HI      0x1544u
#define ATL_RFD0_HEAD_LO    0x1550u
#define ATL_RFD_RING_SIZE   0x1560u
#define ATL_RX_BUF_SIZE     0x1564u
#define ATL_RRD0_HEAD_LO    0x1568u
#define ATL_RRD_RING_SIZE   0x1578u
#define ATL_TPD_PRI0_LO     0x1580u
#define ATL_TPD_RING_SIZE   0x1584u
#define ATL_TXQ_CTRL        0x1590u
#define ATL_RXQ_CTRL        0x15A0u
#define ATL_DMA_CTRL        0x15C0u
#define ATL_MB_RFD0_PROD    0x15E0u
#define ATL_MB_PRIO_PROD    0x15F0u
#define ATL_TPD_PRI0_CIDX   0x15F6u
#define ATL_ISR             0x1600u
#define ATL_IMR             0x1604u

struct atl_tpd {
    uint16_t buf_len;
    uint16_t vlan_tag;
    uint32_t word1;
    uint64_t buf_addr;
} __attribute__((packed));

struct atl_rfd {
    uint64_t buf_addr;
} __attribute__((packed));

struct atl_rrd {
    uint32_t word0;
    uint32_t rss_hash;
    uint32_t vlan_tag;
    uint32_t word3;
} __attribute__((packed));

static __attribute__((aligned(4096))) uint64_t g_net_pt[512];
static __attribute__((aligned(4096))) struct atl_tpd g_net_tpd[NET_RING_CNT];
static __attribute__((aligned(4096))) struct atl_rfd g_net_rfd[NET_RING_CNT];
static __attribute__((aligned(4096))) struct atl_rrd g_net_rrd[NET_RING_CNT];
static __attribute__((aligned(4096))) uint8_t g_net_tx_buf[NET_RING_CNT][NET_BUF_SIZE];
static __attribute__((aligned(4096))) uint8_t g_net_rx_buf[NET_RING_CNT][NET_BUF_SIZE];

static volatile uint8_t *g_net_mmio = NULL;
static uint32_t g_net_present = 0;
static uint8_t  g_net_mac[6] = { 0x02, 0x42, 0x4C, 0x4F, 0x4F, 0x44 };
static uint32_t g_net_tx_idx = 0;
static uint32_t g_net_rx_idx = 0;
static uint32_t g_net_rfd_prod = 0;

/* IPv4 state (host byte order: (a<<24)|(b<<16)|(c<<8)|d) */
static uint32_t g_net_ip   = 0;
static uint32_t g_net_mask = 0;
static uint32_t g_net_gw   = 0;
static uint32_t g_net_dns  = 0;
static uint32_t g_net_err  = 0;
static uint16_t g_net_ip_id = 1;
static uint16_t g_net_ephem = 49152;

static inline uint32_t atl_r32(uint32_t off) {
    return *(volatile uint32_t *)(g_net_mmio + off);
}
static inline void atl_w32(uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(g_net_mmio + off) = v;
}
static inline uint16_t atl_r16(uint32_t off) {
    return *(volatile uint16_t *)(g_net_mmio + off);
}
static inline void atl_w16(uint32_t off, uint16_t v) {
    *(volatile uint16_t *)(g_net_mmio + off) = v;
}

static inline uint16_t be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}
static inline uint32_t be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}
static inline void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)(v & 0xFFu);
}
static inline void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu); p[3] = (uint8_t)(v & 0xFFu);
}

static uint16_t net_mdio_read(uint8_t reg) {
    if (!g_net_mmio) return 0;
    uint32_t val = (((uint32_t)reg & 0x1Fu) << 16) | (1u << 21) | (1u << 22) | (1u << 23);
    atl_w32(ATL_MDIO_CTRL, val);
    for (uint32_t i = 0; i < 20000; i++) {
        uint32_t r = atl_r32(ATL_MDIO_CTRL);
        if ((r & ((1u << 23) | (1u << 27))) == 0) return (uint16_t)(r & 0xFFFFu);
        io_wait();
    }
    return 0;
}

static uint32_t net_link_status(void) {
    if (!g_net_present || !g_net_mmio) return 0;
    /* Read BMSR twice (link-down bit is latched low per IEEE 802.3) */
    (void)net_mdio_read(1);
    uint16_t bmsr = net_mdio_read(1);
    return (bmsr != 0xFFFFu && (bmsr & 0x0004u) != 0) ? 1u : 0u;
}

static void net_init(void) {
    g_net_present = 0;
    g_net_mmio = NULL;
    if (g_hhdm_offset == 0 || g_kern_virt == 0) return;

    for (uint32_t i = 0; i < g_pci_count; i++) {
        uint16_t ven = g_pci_devs[i].vendor_id;
        uint16_t dev = g_pci_devs[i].device_id;
        if (ven != 0x1969u) continue;
        if (dev != 0x2062u && dev != 0x2060u && dev != 0x1062u && dev != 0x1073u) continue;

        uint8_t bus = g_pci_devs[i].bus, slot = g_pci_devs[i].slot, func = g_pci_devs[i].func;
        uint32_t bar0 = pci_read32(bus, slot, func, 0x10);
        if ((bar0 & 0x01u) != 0) continue; /* Must be MMIO */
        uint64_t phys = (uint64_t)(bar0 & 0xFFFFFFF0u);
        if (((bar0 >> 1) & 0x03u) == 2u) {
            uint32_t bar1 = pci_read32(bus, slot, func, 0x14);
            phys |= ((uint64_t)bar1 << 32);
        }
        if (phys == 0) continue;

        uint32_t pcmd = pci_read32(bus, slot, func, 0x04);
        pci_write32(bus, slot, func, 0x04, pcmd | 0x06u); /* Memory Space + Bus Master */

        /* Map 32 pages (128 KiB) UC MMIO at NET_MMIO_VBASE via PD[1] */
        volatile uint32_t *mmio = mmio_map_uc(1u, g_net_pt, NET_MMIO_VBASE, phys, 32u);
        if (!mmio) continue;
        g_net_mmio = (volatile uint8_t *)mmio;

        /* Disable interrupts & soft reset MAC */
        atl_w32(ATL_IMR, 0);
        atl_w32(ATL_ISR, 0xFFFFFFFFu);
        atl_w32(ATL_MASTER_CTRL, atl_r32(ATL_MASTER_CTRL) | 0x01u);
        (void)atl_r32(ATL_MASTER_CTRL);
        for (uint32_t ms = 0; ms < 50; ms++) {
            if (atl_r32(ATL_IDLE_STATUS) == 0) break;
            hal_delay_ms(1);
        }

        /* Read permanent MAC from hardware registers */
        uint32_t m0 = atl_r32(ATL_MAC_STA_ADDR0);
        uint32_t m1 = atl_r32(ATL_MAC_STA_ADDR1);
        uint8_t hw_mac[6];
        hw_mac[0] = (uint8_t)((m1 >> 8) & 0xFFu);
        hw_mac[1] = (uint8_t)(m1 & 0xFFu);
        hw_mac[2] = (uint8_t)((m0 >> 24) & 0xFFu);
        hw_mac[3] = (uint8_t)((m0 >> 16) & 0xFFu);
        hw_mac[4] = (uint8_t)((m0 >> 8) & 0xFFu);
        hw_mac[5] = (uint8_t)(m0 & 0xFFu);
        bool valid_mac = false;
        for (int b = 0; b < 6; b++) {
            if (hw_mac[b] != 0x00u && hw_mac[b] != 0xFFu) valid_mac = true;
        }
        if (valid_mac) memcpy(g_net_mac, hw_mac, 6);

        /* Write MAC back & configure MTU */
        atl_w32(ATL_MAC_STA_ADDR0, ((uint32_t)g_net_mac[2] << 24) | ((uint32_t)g_net_mac[3] << 16) |
                                   ((uint32_t)g_net_mac[4] << 8) | (uint32_t)g_net_mac[5]);
        atl_w32(ATL_MAC_STA_ADDR1, ((uint32_t)g_net_mac[0] << 8) | (uint32_t)g_net_mac[1]);
        atl_w32(ATL_MTU, 1522u);

        /* Initialize TX/RX descriptor rings */
        memset(g_net_tpd, 0, sizeof(g_net_tpd));
        memset(g_net_rfd, 0, sizeof(g_net_rfd));
        memset(g_net_rrd, 0, sizeof(g_net_rrd));
        for (uint32_t k = 0; k < NET_RING_CNT; k++) {
            g_net_rfd[k].buf_addr = virt_to_phys(g_net_rx_buf[k]);
        }

        uint64_t tpd_phys = virt_to_phys(g_net_tpd);
        uint64_t rfd_phys = virt_to_phys(g_net_rfd);
        uint64_t rrd_phys = virt_to_phys(g_net_rrd);
        if ((rfd_phys >> 32) != (rrd_phys >> 32)) continue; /* Must share RX_BASE_HI */

        atl_w32(ATL_TX_BASE_HI, (uint32_t)(tpd_phys >> 32));
        atl_w32(ATL_TPD_PRI0_LO, (uint32_t)(tpd_phys & 0xFFFFFFFFu));
        atl_w32(ATL_TPD_RING_SIZE, NET_RING_CNT);

        atl_w32(ATL_RX_BASE_HI, (uint32_t)(rfd_phys >> 32));
        atl_w32(ATL_RFD0_HEAD_LO, (uint32_t)(rfd_phys & 0xFFFFFFFFu));
        atl_w32(ATL_RRD0_HEAD_LO, (uint32_t)(rrd_phys & 0xFFFFFFFFu));
        atl_w32(ATL_RFD_RING_SIZE, NET_RING_CNT);
        atl_w32(ATL_RRD_RING_SIZE, NET_RING_CNT);
        atl_w32(ATL_RX_BUF_SIZE, NET_BUF_SIZE);

        /* Load ring pointers & enable DMA/TXQ/RXQ/MAC */
        atl_w32(ATL_LOAD_PTR, 1u);
        atl_w32(ATL_DMA_CTRL, 0x000004C7u);
        atl_w32(ATL_TXQ_CTRL, (4u << 0) | (1u << 5));
        atl_w32(ATL_RXQ_CTRL, (1u << 31));
        /* TX_EN | RX_EN | TX_FLOW | RX_FLOW | DUPLX | ADD_CRC | PAD | PRMLEN=7 | SPEED=10/100M | BC_EN (bit 26) */
        atl_w32(ATL_MAC_CTRL, 0x04101CEFu);

        g_net_tx_idx = 0;
        g_net_rx_idx = 0;
        g_net_rfd_prod = NET_RING_CNT - 1u;
        atl_w32(ATL_MB_RFD0_PROD, g_net_rfd_prod);
        __asm__ volatile ("mfence" ::: "memory");

        g_net_present = 1;
        return;
    }
}

static bool net_tx_frame(const uint8_t *frame, uint32_t len) {
    if (!g_net_present || !g_net_mmio || len == 0 || len > 1514u) return false;
    uint32_t next_idx = (g_net_tx_idx + 1u) % NET_RING_CNT;
    for (uint32_t i = 0; i < 20000; i++) {
        if (atl_r16(ATL_TPD_PRI0_CIDX) != (uint16_t)next_idx) break;
        __asm__ volatile ("pause");
    }
    if (atl_r16(ATL_TPD_PRI0_CIDX) == (uint16_t)next_idx) return false;

    uint32_t idx = g_net_tx_idx;
    memcpy(g_net_tx_buf[idx], frame, len);
    g_net_tpd[idx].buf_len  = (uint16_t)len;
    g_net_tpd[idx].vlan_tag = 0;
    g_net_tpd[idx].word1    = (1u << 31); /* EOP */
    g_net_tpd[idx].buf_addr = virt_to_phys(g_net_tx_buf[idx]);
    __asm__ volatile ("mfence" ::: "memory");
    g_net_tx_idx = next_idx;
    atl_w16(ATL_MB_PRIO_PROD + 2u, (uint16_t)g_net_tx_idx);
    return true;
}

static uint32_t net_rx_poll(uint8_t *out, uint32_t max_len) {
    if (!g_net_present || !g_net_mmio) return 0;
    volatile struct atl_rrd *rrd = &g_net_rrd[g_net_rx_idx];
    uint32_t w3 = rrd->word3;
    if ((w3 & (1u << 31)) == 0) return 0; /* Not updated */

    uint32_t pkt_len = w3 & 0x3FFFu;
    uint32_t w0 = rrd->word0;
    uint32_t rfd_cnt = (w0 >> 16) & 0x0Fu;
    if (rfd_cnt == 0) rfd_cnt = 1u;
    uint32_t rfd_idx = (w0 >> 20) & 0xFFFu;
    bool err = (w3 & (0x00100000u | (1u << 30))) != 0; /* RRS_RX_ERR_SUM | RRS_802_3_LEN_ERR */

    uint32_t copied = 0;
    if (!err && rfd_cnt == 1u && pkt_len >= 18u && pkt_len <= NET_BUF_SIZE && rfd_idx < NET_RING_CNT) {
        pkt_len -= 4u; /* strip FCS */
        copied = (pkt_len > max_len) ? max_len : pkt_len;
        __asm__ volatile ("mfence" ::: "memory");
        memcpy(out, g_net_rx_buf[rfd_idx], copied);
    }

    rrd->word3 = 0;
    g_net_rx_idx = (g_net_rx_idx + 1u) % NET_RING_CNT;
    g_net_rfd_prod = (g_net_rfd_prod + rfd_cnt) % NET_RING_CNT;
    __asm__ volatile ("mfence" ::: "memory");
    atl_w32(ATL_MB_RFD0_PROD, g_net_rfd_prod);

    /* Passive ARP reply if a peer asks for our IP */
    if (copied >= 42u && g_net_ip != 0 && be16(out + 12) == 0x0806u &&
        be16(out + 20) == 1u && be32(out + 38) == g_net_ip) {
        uint8_t rep[42];
        memcpy(rep, out + 22, 6);
        memcpy(rep + 6, g_net_mac, 6);
        put_be16(rep + 12, 0x0806u);
        put_be16(rep + 14, 1u);
        put_be16(rep + 16, 0x0800u);
        rep[18] = 6; rep[19] = 4;
        put_be16(rep + 20, 2u); /* ARP Reply */
        memcpy(rep + 22, g_net_mac, 6);
        put_be32(rep + 28, g_net_ip);
        memcpy(rep + 32, out + 22, 6);
        memcpy(rep + 38, out + 28, 4);
        (void)net_tx_frame(rep, 42);
    }
    return copied;
}

/* ---- Internet Checksum ---- */
static uint16_t net_cksum(const uint8_t *buf, uint32_t len) {
    uint32_t sum = 0;
    for (uint32_t i = 0; i + 1 < len; i += 2) {
        sum += ((uint32_t)buf[i] << 8) | (uint32_t)buf[i + 1];
    }
    if (len & 1u) sum += ((uint32_t)buf[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

static uint16_t net_tcp_cksum(uint32_t src_ip, uint32_t dst_ip, const uint8_t *seg, uint32_t len) {
    uint32_t sum = (src_ip >> 16) + (src_ip & 0xFFFFu) + (dst_ip >> 16) + (dst_ip & 0xFFFFu) + 6u + len;
    for (uint32_t i = 0; i + 1 < len; i += 2) {
        sum += ((uint32_t)seg[i] << 8) | (uint32_t)seg[i + 1];
    }
    if (len & 1u) sum += ((uint32_t)seg[len - 1] << 8);
    while (sum >> 16) sum = (sum & 0xFFFFu) + (sum >> 16);
    return (uint16_t)(~sum & 0xFFFFu);
}

/* Static work buffers for ARP / UDP / TCP (zero heap, zero huge stack frames) */
static uint8_t g_pkt_tx[1536];
static uint8_t g_pkt_rx[1536];

static bool net_send_ipv4(const uint8_t dst_mac[6], uint32_t dst_ip, uint8_t proto, const uint8_t *payload, uint32_t plen) {
    if (plen > 1480u) return false;
    memcpy(g_pkt_tx, dst_mac, 6);
    memcpy(g_pkt_tx + 6, g_net_mac, 6);
    put_be16(g_pkt_tx + 12, 0x0800u);
    uint8_t *ip = g_pkt_tx + 14;
    memset(ip, 0, 20);
    ip[0] = 0x45u;
    put_be16(ip + 2, (uint16_t)(20u + plen));
    put_be16(ip + 4, g_net_ip_id++);
    ip[6] = 0x40u; /* DF */
    ip[8] = 64u;   /* TTL */
    ip[9] = proto;
    put_be32(ip + 12, g_net_ip);
    put_be32(ip + 16, dst_ip);
    put_be16(ip + 10, net_cksum(ip, 20));
    memcpy(ip + 20, payload, plen);
    return net_tx_frame(g_pkt_tx, 34u + plen);
}

static bool net_arp_resolve(uint32_t target_ip, uint8_t mac_out[6]) {
    uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    for (int attempt = 0; attempt < 3; attempt++) {
        uint8_t pkt[42];
        memcpy(pkt, bcast, 6);
        memcpy(pkt + 6, g_net_mac, 6);
        put_be16(pkt + 12, 0x0806u);
        put_be16(pkt + 14, 1u);
        put_be16(pkt + 16, 0x0800u);
        pkt[18] = 6; pkt[19] = 4;
        put_be16(pkt + 20, 1u); /* ARP Request */
        memcpy(pkt + 22, g_net_mac, 6);
        put_be32(pkt + 28, g_net_ip);
        memset(pkt + 32, 0, 6);
        put_be32(pkt + 38, target_ip);
        (void)net_tx_frame(pkt, 42);

        for (uint32_t ms = 0; ms < 500; ms++) {
            uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
            if (n >= 42u && be16(g_pkt_rx + 12) == 0x0806u && be16(g_pkt_rx + 20) == 2u) {
                if (be32(g_pkt_rx + 28) == target_ip) {
                    memcpy(mac_out, g_pkt_rx + 22, 6);
                    return true;
                }
            }
            if (n == 0) hal_delay_ms(1);
        }
    }
    return false;
}

static bool net_send_dhcp(uint8_t msg_type, uint32_t xid, uint32_t req_ip, uint32_t srv_ip) {
    uint8_t udp[320];
    memset(udp, 0, sizeof(udp));
    put_be16(udp + 0, 68u);
    put_be16(udp + 2, 67u);
    uint8_t *d = udp + 8;
    d[0] = 1; d[1] = 1; d[2] = 6;
    put_be32(d + 4, xid);
    put_be16(d + 10, 0x8000u); /* Broadcast */
    memcpy(d + 28, g_net_mac, 6);
    put_be32(d + 236, 0x63825363u); /* DHCP magic cookie */
    uint32_t o = 240;
    d[o++] = 53; d[o++] = 1; d[o++] = msg_type;
    if (msg_type == 3u) {
        d[o++] = 50; d[o++] = 4; put_be32(d + o, req_ip); o += 4;
        d[o++] = 54; d[o++] = 4; put_be32(d + o, srv_ip); o += 4;
    }
    d[o++] = 55; d[o++] = 3; d[o++] = 1; d[o++] = 3; d[o++] = 6;
    d[o++] = 255;
    uint32_t ulen = 8u + o;
    put_be16(udp + 4, (uint16_t)ulen);
    put_be16(udp + 6, 0); /* UDP checksum optional for IPv4 */
    uint8_t bcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    uint32_t saved_ip = g_net_ip;
    g_net_ip = 0;
    bool ok = net_send_ipv4(bcast, 0xFFFFFFFFu, 17u, udp, ulen);
    g_net_ip = saved_ip;
    return ok;
}

uint32_t hal_net_dhcp(void) {
    if (!g_net_present) { g_net_err = 1; return 0; }
    if (!net_link_status()) { g_net_err = 2; return 0; }

    uint32_t xid = 0xB100D090u ^ (uint32_t)(g_ticks_ms & 0xFFFFu);
    uint32_t offer_ip = 0, srv_ip = 0, mask = 0xFFFFFF00u, gw = 0, dns = 0x01010101u;

    for (int attempt = 0; attempt < 3 && offer_ip == 0; attempt++) {
        (void)net_send_dhcp(1u, xid, 0, 0); /* DISCOVER */
        for (uint32_t ms = 0; ms < 1000 && offer_ip == 0; ms++) {
            uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
            if (n >= 282u && be16(g_pkt_rx + 12) == 0x0800u && (g_pkt_rx[14] >> 4) == 4u && g_pkt_rx[23] == 17u) {
                uint32_t ihl = (uint32_t)(g_pkt_rx[14] & 0x0Fu) * 4u;
                if (ihl >= 20u && 14u + ihl + 8u + 240u <= n && be16(g_pkt_rx + 14u + ihl + 2u) == 68u) {
                    const uint8_t *d = g_pkt_rx + 14u + ihl + 8u;
                    if (d[0] == 2u && be32(d + 4) == xid && be32(d + 236) == 0x63825363u) {
                        uint32_t o = 240u, dlen = n - (14u + ihl + 8u);
                        uint8_t mtype = 0;
                        while (o < dlen && d[o] != 255u) {
                            uint8_t opt = d[o++];
                            if (opt == 0) continue;
                            if (o >= dlen) break;
                            uint8_t olen = d[o++];
                            if (o + olen > dlen) break;
                            if (opt == 53u && olen >= 1u) mtype = d[o];
                            else if (opt == 54u && olen >= 4u) srv_ip = be32(d + o);
                            else if (opt == 1u && olen >= 4u) mask = be32(d + o);
                            else if (opt == 3u && olen >= 4u) gw = be32(d + o);
                            else if (opt == 6u && olen >= 4u) dns = be32(d + o);
                            o += olen;
                        }
                        if (mtype == 2u) offer_ip = be32(d + 16);
                    }
                }
            }
            if (n == 0) hal_delay_ms(1);
        }
    }
    if (offer_ip == 0) { g_net_err = 3; return 0; }

    /* Send REQUEST and wait for ACK */
    bool acked = false;
    for (int attempt = 0; attempt < 2 && !acked; attempt++) {
        (void)net_send_dhcp(3u, xid, offer_ip, srv_ip);
        for (uint32_t ms = 0; ms < 1000 && !acked; ms++) {
            uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
            if (n >= 282u && be16(g_pkt_rx + 12) == 0x0800u && (g_pkt_rx[14] >> 4) == 4u && g_pkt_rx[23] == 17u) {
                uint32_t ihl = (uint32_t)(g_pkt_rx[14] & 0x0Fu) * 4u;
                if (ihl >= 20u && 14u + ihl + 8u + 240u <= n && be16(g_pkt_rx + 14u + ihl + 2u) == 68u) {
                    const uint8_t *d = g_pkt_rx + 14u + ihl + 8u;
                    if (d[0] == 2u && be32(d + 4) == xid && be32(d + 236) == 0x63825363u) {
                        uint32_t o = 240u, dlen = n - (14u + ihl + 8u);
                        while (o < dlen && d[o] != 255u) {
                            uint8_t opt = d[o++];
                            if (opt == 0) continue;
                            if (o >= dlen) break;
                            uint8_t olen = d[o++];
                            if (o + olen > dlen) break;
                            if (opt == 53u && olen >= 1u && d[o] == 5u) acked = true;
                            o += olen;
                        }
                    }
                }
            }
            if (n == 0) hal_delay_ms(1);
        }
    }
    if (!acked) { g_net_err = 3; return 0; }
    g_net_ip = offer_ip;
    g_net_mask = mask;
    g_net_gw = gw;
    g_net_dns = dns;
    g_net_err = 0;
    return 1;
}

static bool net_parse_ipv4(const char *s, uint32_t len, uint32_t *out) {
    uint32_t parts[4] = {0, 0, 0, 0};
    uint32_t p = 0, digits = 0;
    for (uint32_t i = 0; i < len; i++) {
        char c = s[i];
        if (c >= '0' && c <= '9') {
            parts[p] = parts[p] * 10u + (uint32_t)(c - '0');
            if (parts[p] > 255u) return false;
            digits++;
        } else if (c == '.') {
            if (digits == 0 || p >= 3u) return false;
            p++; digits = 0;
        } else {
            return false;
        }
    }
    if (p != 3u || digits == 0) return false;
    *out = (parts[0] << 24) | (parts[1] << 16) | (parts[2] << 8) | parts[3];
    return true;
}

static bool net_dns_resolve(const char *host, uint32_t hlen, uint32_t *ip_out) {
    if (net_parse_ipv4(host, hlen, ip_out)) return true;
    uint32_t dns_ip = (g_net_dns != 0) ? g_net_dns : 0x01010101u;
    uint32_t hop_ip = ((dns_ip & g_net_mask) == (g_net_ip & g_net_mask) || g_net_gw == 0) ? dns_ip : g_net_gw;
    uint8_t hop_mac[6];
    if (!net_arp_resolve(hop_ip, hop_mac)) return false;

    uint8_t udp[160];
    memset(udp, 0, sizeof(udp));
    uint16_t sport = g_net_ephem++;
    if (g_net_ephem < 49152u) g_net_ephem = 49152u;
    put_be16(udp + 0, sport);
    put_be16(udp + 2, 53u);
    uint8_t *q = udp + 8;
    uint16_t qid = (uint16_t)(0x4200u ^ (g_ticks_ms & 0xFFu));
    put_be16(q + 0, qid);
    put_be16(q + 2, 0x0100u); /* RD=1 */
    put_be16(q + 4, 1u);      /* QDCOUNT=1 */

    uint32_t o = 12u, ls = 0;
    for (uint32_t i = 0; i <= hlen; i++) {
        if (i == hlen || host[i] == '.') {
            uint32_t ll = i - ls;
            if (ll == 0 || ll > 63u || o + 1u + ll + 5u > 140u) return false;
            q[o++] = (uint8_t)ll;
            for (uint32_t k = 0; k < ll; k++) q[o++] = (uint8_t)host[ls + k];
            ls = i + 1u;
        }
    }
    q[o++] = 0;
    put_be16(q + o, 1u); o += 2; /* QTYPE=A */
    put_be16(q + o, 1u); o += 2; /* QCLASS=IN */
    put_be16(udp + 4, (uint16_t)(8u + o));

    for (int attempt = 0; attempt < 2; attempt++) {
        (void)net_send_ipv4(hop_mac, dns_ip, 17u, udp, 8u + o);
        for (uint32_t ms = 0; ms < 1000; ms++) {
            uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
            if (n >= 54u && be16(g_pkt_rx + 12) == 0x0800u && (g_pkt_rx[14] >> 4) == 4u && g_pkt_rx[23] == 17u) {
                uint32_t ihl = (uint32_t)(g_pkt_rx[14] & 0x0Fu) * 4u;
                if (ihl >= 20u && 14u + ihl + 20u <= n && be16(g_pkt_rx + 14u + ihl + 2u) == sport) {
                    const uint8_t *r = g_pkt_rx + 14u + ihl + 8u;
                    uint32_t rlen = n - (14u + ihl + 8u);
                    if (rlen >= 12u && be16(r) == qid && (r[2] & 0x80u) != 0 && (r[3] & 0x0Fu) == 0) {
                        uint16_t ancount = be16(r + 6);
                        uint32_t pos = 12u;
                        /* Skip question */
                        while (pos < rlen && r[pos] != 0) {
                            if ((r[pos] & 0xC0u) == 0xC0u) { pos += 2; goto q_done; }
                            pos += 1u + r[pos];
                        }
                        if (pos < rlen && r[pos] == 0) pos++;
                        q_done:
                        pos += 4u;
                        /* Scan answers for first A record */
                        for (uint16_t a = 0; a < ancount && pos + 12u <= rlen; a++) {
                            while (pos < rlen && r[pos] != 0) {
                                if ((r[pos] & 0xC0u) == 0xC0u) { pos += 2u; goto a_done; }
                                pos += 1u + r[pos];
                            }
                            if (pos < rlen && r[pos] == 0) pos++;
                            a_done:
                            if (pos + 10u > rlen) break;
                            uint16_t rtype = be16(r + pos);
                            uint16_t rdlen = be16(r + pos + 8u);
                            pos += 10u;
                            if (pos + rdlen > rlen) break;
                            if (rtype == 1u && rdlen == 4u) {
                                *ip_out = be32(r + pos);
                                return true;
                            }
                            pos += rdlen;
                        }
                    }
                }
            }
            if (n == 0) hal_delay_ms(1);
        }
    }
    return false;
}

static bool net_send_tcp(const uint8_t mac[6], uint32_t dst_ip, uint16_t sport, uint16_t dport,
                         uint32_t seq, uint32_t ack, uint8_t flags, const uint8_t *data, uint32_t dlen) {
    uint8_t seg[540];
    if (dlen > 512u) return false;
    memset(seg, 0, 20);
    put_be16(seg + 0, sport);
    put_be16(seg + 2, dport);
    put_be32(seg + 4, seq);
    put_be32(seg + 8, ack);
    seg[12] = 0x50u; /* 20-byte header */
    seg[13] = flags;
    put_be16(seg + 14, 8192u);
    if (dlen > 0) memcpy(seg + 20, data, dlen);
    put_be16(seg + 16, net_tcp_cksum(g_net_ip, dst_ip, seg, 20u + dlen));
    return net_send_ipv4(mac, dst_ip, 6u, seg, 20u + dlen);
}

uint32_t hal_net_present(void)  { return g_net_present; }
uint32_t hal_net_link_up(void)  { return net_link_status(); }
uint32_t hal_net_ip(void)       { return g_net_ip; }
uint32_t hal_net_gw(void)       { return g_net_gw; }
uint32_t hal_net_last_err(void) { return g_net_err; }
uint32_t hal_net_mac_byte(uint32_t i) { return (i < 6u) ? (uint32_t)g_net_mac[i] : 0; }

/* Fetch http://host[:port]/path into g_scratch_mem[dst_off..dst_off+dst_cap]. Returns bytes or 0xFFFFFFFF on error. */
uint32_t hal_net_http_get(uint32_t url_off, uint32_t url_len, uint32_t dst_off, uint32_t dst_cap) {
    if (!g_net_present) { g_net_err = 1; return 0xFFFFFFFFu; }
    if (!net_link_status()) { g_net_err = 2; return 0xFFFFFFFFu; }
    if (url_off > sizeof(g_scratch_mem) || url_len > sizeof(g_scratch_mem) - url_off ||
        dst_off > sizeof(g_scratch_mem) || dst_cap > sizeof(g_scratch_mem) - dst_off) {
        g_net_err = 7; return 0xFFFFFFFFu;
    }
    if (g_net_ip == 0 && !hal_net_dhcp()) return 0xFFFFFFFFu;

    /* Strip "http://" prefix */
    const uint8_t *u = &g_scratch_mem[url_off];
    uint32_t pos = 0;
    if (url_len > 7u && (u[0] == 'h' || u[0] == 'H') && u[4] == ':' && u[5] == '/' && u[6] == '/') pos = 7u;
    else { g_net_err = 7; return 0xFFFFFFFFu; }

    char host[64];
    uint32_t hlen = 0;
    uint16_t port = 80u;
    while (pos < url_len && u[pos] != '/' && u[pos] != ':' && hlen < 63u) {
        host[hlen++] = (char)u[pos++];
    }
    host[hlen] = '\0';
    if (hlen == 0) { g_net_err = 7; return 0xFFFFFFFFu; }
    if (pos < url_len && u[pos] == ':') {
        pos++;
        uint32_t pv = 0;
        while (pos < url_len && u[pos] >= '0' && u[pos] <= '9' && pv < 65535u) {
            pv = pv * 10u + (uint32_t)(u[pos++] - '0');
        }
        if (pv > 0 && pv <= 65535u) port = (uint16_t)pv;
    }
    char path[64];
    uint32_t plen = 0;
    if (pos < url_len && u[pos] == '/') {
        while (pos < url_len && plen < 63u) path[plen++] = (char)u[pos++];
    } else {
        path[plen++] = '/';
    }
    path[plen] = '\0';

    uint32_t dst_ip = 0;
    if (!net_dns_resolve(host, hlen, &dst_ip)) { g_net_err = 4; return 0xFFFFFFFFu; }

    uint32_t hop_ip = ((dst_ip & g_net_mask) == (g_net_ip & g_net_mask) || g_net_gw == 0) ? dst_ip : g_net_gw;
    uint8_t hop_mac[6];
    if (!net_arp_resolve(hop_ip, hop_mac)) { g_net_err = 5; return 0xFFFFFFFFu; }

    uint16_t sport = g_net_ephem++;
    if (g_net_ephem < 49152u) g_net_ephem = 49152u;
    uint32_t seq = 0x10000000u ^ (uint32_t)(g_ticks_ms * 131u);
    uint32_t ack = 0;

    /* TCP SYN -> SYN-ACK */
    bool connected = false;
    (void)net_send_tcp(hop_mac, dst_ip, sport, port, seq, 0, 0x02u, NULL, 0);
    for (uint32_t ms = 0; ms < 2500 && !connected; ms++) {
        uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
        if (n >= 54u && be16(g_pkt_rx + 12) == 0x0800u && (g_pkt_rx[14] >> 4) == 4u && g_pkt_rx[23] == 6u) {
            uint32_t ihl = (uint32_t)(g_pkt_rx[14] & 0x0Fu) * 4u;
            if (be32(g_pkt_rx + 26) == dst_ip && ihl >= 20u && 14u + ihl + 20u <= n) {
                const uint8_t *t = g_pkt_rx + 14u + ihl;
                if (be16(t) == port && be16(t + 2) == sport && (t[13] & 0x12u) == 0x12u) {
                    seq += 1u;
                    ack = be32(t + 4) + 1u;
                    connected = true;
                }
            }
        }
        if (n == 0) hal_delay_ms(1);
    }
    if (!connected) { g_net_err = 6; return 0xFFFFFFFFu; }

    /* Send ACK + HTTP/1.0 GET request */
    uint8_t req[256];
    uint32_t rlen = 0;
    const char *p1 = "GET ";
    for (int i = 0; p1[i]; i++) req[rlen++] = (uint8_t)p1[i];
    for (uint32_t i = 0; i < plen; i++) req[rlen++] = (uint8_t)path[i];
    const char *p2 = " HTTP/1.0\r\nHost: ";
    for (int i = 0; p2[i]; i++) req[rlen++] = (uint8_t)p2[i];
    for (uint32_t i = 0; i < hlen; i++) req[rlen++] = (uint8_t)host[i];
    const char *p3 = "\r\nConnection: close\r\nUser-Agent: BloodWeb/0.9\r\n\r\n";
    for (int i = 0; p3[i]; i++) req[rlen++] = (uint8_t)p3[i];

    (void)net_send_tcp(hop_mac, dst_ip, sport, port, seq, ack, 0x18u, req, rlen);
    seq += rlen;

    /* Receive response, strip HTTP headers (\r\n\r\n), write body to g_scratch_mem[dst_off..] */
    uint32_t out_len = 0;
    bool in_body = false;
    uint32_t crlf_state = 0;
    bool closed = false;
    for (uint32_t ms = 0; ms < 3500 && !closed && out_len < dst_cap; ms++) {
        uint32_t n = net_rx_poll(g_pkt_rx, sizeof(g_pkt_rx));
        if (n >= 54u && be16(g_pkt_rx + 12) == 0x0800u && (g_pkt_rx[14] >> 4) == 4u && g_pkt_rx[23] == 6u) {
            uint32_t ihl = (uint32_t)(g_pkt_rx[14] & 0x0Fu) * 4u;
            uint32_t ip_tot = be16(g_pkt_rx + 16);
            if (ip_tot > n - 14u) ip_tot = n - 14u;
            if (be32(g_pkt_rx + 26) == dst_ip && ihl >= 20u && ihl + 20u <= ip_tot) {
                const uint8_t *t = g_pkt_rx + 14u + ihl;
                uint32_t thl = (uint32_t)((t[12] >> 4) & 0x0Fu) * 4u;
                if (be16(t) == port && be16(t + 2) == sport && thl >= 20u && ihl + thl <= ip_tot) {
                    uint32_t seg_seq = be32(t + 4);
                    uint32_t dlen = ip_tot - ihl - thl;
                    if (seg_seq == ack && dlen > 0) {
                        const uint8_t *d = t + thl;
                        for (uint32_t k = 0; k < dlen && out_len < dst_cap; k++) {
                            uint8_t b = d[k];
                            if (!in_body) {
                                if ((crlf_state == 0 || crlf_state == 2) && b == '\r') crlf_state++;
                                else if ((crlf_state == 1 || crlf_state == 3) && b == '\n') {
                                    crlf_state++;
                                    if (crlf_state == 4) in_body = true;
                                } else crlf_state = (b == '\r') ? 1u : 0u;
                            } else {
                                g_scratch_mem[dst_off + out_len++] = b;
                            }
                        }
                        ack += dlen;
                        (void)net_send_tcp(hop_mac, dst_ip, sport, port, seq, ack, 0x10u, NULL, 0);
                    }
                    if (t[13] & 0x05u) { /* FIN or RST */
                        if (t[13] & 0x01u) { ack += 1u; (void)net_send_tcp(hop_mac, dst_ip, sport, port, seq, ack, 0x11u, NULL, 0); }
                        closed = true;
                    }
                }
            }
        }
        if (n == 0) hal_delay_ms(1);
    }

    g_net_err = 0;
    return out_len;
}

#endif
