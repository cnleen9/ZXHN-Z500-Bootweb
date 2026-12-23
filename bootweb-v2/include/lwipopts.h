/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_LWIPOPTS_H
#define BW_LWIPOPTS_H

#define NO_SYS                      1
#define LWIP_NETCONN                0
#define LWIP_SOCKET                 0
#define SYS_LIGHTWEIGHT_PROT        0

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define LWIP_ICMP                   1
#define LWIP_RAW                    0
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_DHCP                   1
#define DHCP_DOES_ARP_CHECK         0
#define LWIP_DHCP_DOES_ACD_CHECK    0
#define LWIP_DNS                    0
#define LWIP_IGMP                   0
#define LWIP_AUTOIP                 0
#define LWIP_SNMP                   0
#define LWIP_STATS                  0
#define LWIP_STATS_DISPLAY          0

#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (192 * 1024)
#define MEMP_NUM_PBUF               16
#define PBUF_POOL_SIZE              32
#define PBUF_POOL_BUFSIZE           1536
#define MEMP_NUM_TCP_PCB            4
#define MEMP_NUM_TCP_PCB_LISTEN     2
#define MEMP_NUM_TCP_SEG            128
#define MEMP_NUM_ARP_QUEUE          8
#define MEMP_NUM_SYS_TIMEOUT        8

#define TCP_MSS                     1460
#define TCP_WND                     (16 * TCP_MSS)
#define TCP_SND_BUF                 (64 * TCP_MSS)
#define TCP_SND_QUEUELEN            (2 * TCP_SND_BUF / TCP_MSS)
#define TCP_LISTEN_BACKLOG          2

#define LWIP_NETIF_LINK_CALLBACK    0
#define LWIP_NETIF_STATUS_CALLBACK  0
#define LWIP_NETIF_HOSTNAME         0
#define LWIP_HAVE_LOOPIF            0
#define LWIP_NETIF_LOOPBACK         0
#define LWIP_TCP_TIMESTAMPS         0
#define LWIP_WND_SCALE              0
#define LWIP_TCP_KEEPALIVE          0
#define LWIP_TIMERS                 1
#define LWIP_CHECKSUM_ON_COPY       0
#define LWIP_SINGLE_NETIF           1

#define LWIP_PLATFORM_BYTESWAP      0
#define LWIP_PROVIDE_ERRNO          1

#define LWIP_RAND() bw_rand32()

#define LWIP_PLATFORM_DIAG(x)       do { } while (0)
#define LWIP_PLATFORM_ASSERT(x)     do { } while (0)

#endif