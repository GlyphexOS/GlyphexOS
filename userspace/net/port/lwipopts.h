/*
 * GlyphexOS - lwIP configuration (third_party/lwip, docs/wifi.md).
 * IPv4 only, sockets API for the FTP server, DHCP + DNS, one Wi-Fi netif.
 */
#ifndef GLYPHEX_LWIPOPTS_H
#define GLYPHEX_LWIPOPTS_H

#define NO_SYS                      0
#define SYS_LIGHTWEIGHT_PROT        1
#define LWIP_TCPIP_CORE_LOCKING     1
#define LWIP_TCPIP_CORE_LOCKING_INPUT 0

#define MEM_ALIGNMENT               4
#define MEM_SIZE                    (384 * 1024)
#define MEMP_NUM_PBUF               64
#define MEMP_NUM_TCP_PCB            16
#define MEMP_NUM_TCP_PCB_LISTEN     8           /* FTP + KDE Connect (server + file offers) */
#define MEMP_NUM_TCP_SEG            128
#define MEMP_NUM_NETBUF             32
#define MEMP_NUM_NETCONN            24
#define MEMP_NUM_UDP_PCB            12          /* DHCP, DNS, the Downloads DHT, KDE Connect discovery */
#define MEMP_NUM_SYS_TIMEOUT        (LWIP_NUM_SYS_TIMEOUT_INTERNAL + 8)
#define PBUF_POOL_SIZE              96
#define PBUF_POOL_BUFSIZE           1600

#define LWIP_IPV4                   1
#define LWIP_IPV6                   0
#define LWIP_ARP                    1
#define LWIP_ETHERNET               1
#define ETHARP_SUPPORT_STATIC_ENTRIES 0
#define LWIP_ICMP                   1
#define LWIP_RAW                    0
#define LWIP_UDP                    1
#define LWIP_TCP                    1
#define LWIP_DHCP                   1
#define DHCP_DOES_ARP_CHECK         0
#define LWIP_AUTOIP                 0
#define LWIP_DNS                    1
#define LWIP_IGMP                   0
#define LWIP_NETIF_HOSTNAME         1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LINK_CALLBACK    1
#define LWIP_NETIF_API              1
#define LWIP_SO_BINDTODEVICE        1

#define TCP_MSS                     1460
#define TCP_WND                     (16 * TCP_MSS)
#define TCP_SND_BUF                 (16 * TCP_MSS)
#define TCP_SND_QUEUELEN            ((4 * TCP_SND_BUF + TCP_MSS - 1) / TCP_MSS)
#define TCP_LISTEN_BACKLOG          1
#define LWIP_TCP_KEEPALIVE          1

#define LWIP_NETCONN                1
#define LWIP_SOCKET                 1
#define LWIP_COMPAT_SOCKETS         1
#define LWIP_POSIX_SOCKETS_IO_NAMES 0
#define LWIP_SO_RCVTIMEO            1
#define LWIP_SO_SNDTIMEO            1
#define LWIP_SO_RCVBUF              0
#define SO_REUSE                    1
#define LWIP_SOCKET_SELECT          1
#define LWIP_SOCKET_POLL            1
#define LWIP_TIMEVAL_PRIVATE        0
#define LWIP_ERRNO_STDINCLUDE       1

#define TCPIP_THREAD_NAME           "tcpip"
#define TCPIP_THREAD_STACKSIZE      2048
#define TCPIP_THREAD_PRIO           5
#define TCPIP_MBOX_SIZE             32
#define DEFAULT_THREAD_STACKSIZE    2048
#define DEFAULT_THREAD_PRIO         3
#define DEFAULT_RAW_RECVMBOX_SIZE   8
#define DEFAULT_UDP_RECVMBOX_SIZE   16
#define DEFAULT_TCP_RECVMBOX_SIZE   32
#define DEFAULT_ACCEPTMBOX_SIZE     4

#define LWIP_STATS                  0
#define LWIP_STATS_DISPLAY          0
#define CHECKSUM_GEN_IP             1
#define CHECKSUM_GEN_UDP            1
#define CHECKSUM_GEN_TCP            1
#define CHECKSUM_CHECK_IP           1
#define CHECKSUM_CHECK_UDP          1
#define CHECKSUM_CHECK_TCP          1

/* random numbers (DHCP xid, TCP ports/ISN): userspace/net/lwip_port.c */
unsigned int gx_net_random(void);
#define LWIP_RAND()                 gx_net_random()

#ifdef GX_LWIP_DEBUG
#define LWIP_DEBUG                  1
#define DHCP_DEBUG                  LWIP_DBG_ON
#endif

#endif
