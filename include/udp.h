/*
 * udp.h - UDP 套接字薄封装（Windows Winsock2 / POSIX）
 */
#ifndef UDP_H
#define UDP_H

#include <stdint.h>

#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0601
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET sock_t;
#  define SOCK_INVALID INVALID_SOCKET
#else
#  include <sys/types.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <arpa/inet.h>
#  include <unistd.h>
typedef int sock_t;
#  define SOCK_INVALID (-1)
#endif

/* select 的第一个参数：Windows 忽略，POSIX 需要最大 fd + 1 */
#ifdef _WIN32
#  define SEL_NFDS(s) 0
#else
#  define SEL_NFDS(s) ((s) + 1)
#endif

int  net_init(void);
void net_cleanup(void);

/* 创建并绑定 UDP 套接字；port=0 表示由系统分配临时端口（TID） */
sock_t udp_open(uint16_t port, int nonblock);
void   udp_close(sock_t s);
int    udp_set_nonblock(sock_t s, int on);

int udp_recvfrom(sock_t s, void *buf, int len, struct sockaddr_in *peer);
int udp_sendto(sock_t s, const void *buf, int len, const struct sockaddr_in *peer);

/* 已 connect 的会话套接字使用 send/recv，内核自动过滤非对端报文 */
int udp_connect(sock_t s, const struct sockaddr_in *peer);
int udp_recv(sock_t s, void *buf, int len);
int udp_send(sock_t s, const void *buf, int len);

/* 上一次 recv 是否因非阻塞而无数据 */
int udp_last_wouldblock(void);
int udp_last_error(void);

#endif /* UDP_H */
