#ifndef LWIP_HDR_LWIPOPTS_H
#define LWIP_HDR_LWIPOPTS_H

#define NO_SYS                      1
#define LWIP_SOCKET                 0
#define LWIP_NETCONN                0
#define LWIP_TCP                    1
#define LWIP_UDP                    1
#define LWIP_RAW                    1
#define LWIP_DHCP                   1
#define LWIP_DNS                    1
#define LWIP_ICMP                   1
#define LWIP_ARP                    1
#define IP_FORWARD                  0
#define IP_REASSEMBLY               0
#define IP_FRAG                     0

#define MEM_LIBC_MALLOC             0
#define MEM_SIZE                    (128 * 1024)
#define MEM_ALIGNMENT               8
#define MEMP_OVERFLOW_CHECK         0
#define MEMP_NUM_TCP_PCB            8
#define MEMP_NUM_TCP_PCB_LISTEN     8
#define MEMP_NUM_TCP_SEG            32
#define MEMP_NUM_UDP_PCB            8
#define MEMP_NUM_RAW_PCB            4
#define MEMP_NUM_PBUF               32
#define PBUF_POOL_SIZE              32
#define PBUF_POOL_BUFSIZE           1560

#define TCP_MSS                     1460
#define TCP_WND                     (4 * TCP_MSS)
#define TCP_SND_BUF                 (4 * TCP_MSS)
#define TCP_QUEUE_OOSEQ             0

#define ARP_TABLE_SIZE              16
#define ARP_MAXAGE                  300

#define LWIP_TCPIP_CORE_LOCKING     0
#define SYS_LIGHTWEIGHT_PROT        0
#define LWIP_EVENT_API              0
#define LWIP_CALLBACK_API           1
#define LWIP_NETIF_STATUS_CALLBACK  1
#define LWIP_NETIF_LOOPBACK         1
#define LWIP_PROVIDE_ERRNO          0
#define LWIP_DEBUG                  0
#define LWIP_STATS                  0
#define ETHARP_SUPPORT_VLAN         0
#define LWIP_CHKSUM_ALGORITHM       3

#endif
