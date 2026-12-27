/*
 * udp.c - UDP 套接字薄封装
 *
 * 把 Windows Winsock 和 POSIX socket 的差异包起来，
 * 上层（client.c / server.c / session.c）只用这套 API，不关心平台。
 */
#include "udp.h"

#include <string.h>
#include <stdio.h>

#ifndef _WIN32
#  include <fcntl.h>
#  include <errno.h>
#endif

/* 初始化网络库。
 * Windows：必须调 WSAStartup 才能用 socket，失败返回 -1。
 * POSIX：无需初始化，直接返回 0。
 * 服务端 main 和客户端 main 启动时都调一次。 */
int net_init(void)
{
#ifdef _WIN32
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
#else
    return 0;
#endif
}

/* 清理网络库。
 * Windows：WSACleanup 与 WSAStartup 配对，程序退出前调。
 * POSIX：空操作。
 * 服务端/客户端退出前调一次。 */
void net_cleanup(void)
{
#ifdef _WIN32
    WSACleanup();
#endif
}

/* 取上一次 socket 操作的错误码。
 * Windows：WSAGetLastError()。
 * POSIX：errno。
 * 用于日志和判断“是不是非阻塞无数据”。 */
int udp_last_error(void)
{
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

/* 判断上一次 recv 失败是否因为“非阻塞下暂时无数据”。
 * Windows：WSAEWOULDBLOCK。
 * POSIX：EAGAIN 或 EWOULDBLOCK（两者通常同值）。
 * 用于非阻塞套接字收包时区分“真错误”和“没数据了”。 */
int udp_last_wouldblock(void)
{
    int e = udp_last_error();
#ifdef _WIN32
    return e == WSAEWOULDBLOCK;
#else
    return e == EAGAIN || e == EWOULDBLOCK;
#endif
}

/* 创建 UDP 套接字并绑定到指定端口。
 * port=0：由系统分配临时端口（RFC 1350 的 TID，服务端每个传输用）。
 * port=69：监听端口（服务端主套接字）。
 * nonblock=1：设为非阻塞（select 循环需要）。
 * 返回套接字句柄，失败返回 SOCK_INVALID。
 * 步骤：socket() → SO_REUSEADDR → bind() → 可选设非阻塞。 */
sock_t udp_open(uint16_t port, int nonblock)
{
    sock_t s;
    int yes = 1;
    struct sockaddr_in addr;

    s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);   /* 创建 IPv4 UDP 套接字 */
    if (s == SOCK_INVALID) return SOCK_INVALID;

    setsockopt(s, SOL_SOCKET, SO_REUSEADDR,          /* 允许端口复用，重启服务端时避免 TIME_WAIT 占用 */
               (const char *)&yes, (int)sizeof yes);

    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);        /* 绑定所有网卡 */
    addr.sin_port = htons(port);                     /* 端口，0 表示系统分配 */

    if (bind(s, (struct sockaddr *)&addr, (int)sizeof addr) != 0) {
        udp_close(s);                                /* 绑定失败，关掉套接字 */
        return SOCK_INVALID;
    }
    if (nonblock) udp_set_nonblock(s, 1);            /* select 循环需要非阻塞 */
    return s;
}

/* 关闭套接字。
 * Windows：closesocket。
 * POSIX：close。
 * 对 SOCK_INVALID 安全（直接返回）。 */
void udp_close(sock_t s)
{
    if (s == SOCK_INVALID) return;
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

/* 设置/取消套接字非阻塞模式。
 * Windows：ioctlsocket(FIONBIO)。
 * POSIX：fcntl 取 flags，加/去 O_NONBLOCK，再设回。
 * on=1 非阻塞，on=0 阻塞。成功 0，失败 -1。
 * udp_open 内部会调它；上层一般不用直接调。 */
int udp_set_nonblock(sock_t s, int on)
{
#ifdef _WIN32
    u_long mode = on ? 1UL : 0UL;
    return ioctlsocket(s, FIONBIO, &mode) == 0 ? 0 : -1;
#else
    int flags = fcntl(s, F_GETFL, 0);                /* 取当前文件状态标志 */
    if (flags < 0) return -1;
    if (on) flags |= O_NONBLOCK;                     /* 加非阻塞位 */
    else    flags &= ~O_NONBLOCK;                    /* 去非阻塞位 */
    return fcntl(s, F_SETFL, flags) == 0 ? 0 : -1;   /* 设回 */
#endif
}

/* 收一个 UDP 数据报，并返回发送方地址。
 * Windows：地址长度是 int。
 * POSIX：地址长度是 socklen_t。
 * peer 输出发送方 IP + 端口，用于建会话（udp_connect）。
 * 返回收到的字节数；非阻塞下无数据返回 -1（EAGAIN/EWOULDBLOCK）。 */
int udp_recvfrom(sock_t s, void *buf, int len, struct sockaddr_in *peer)
{
#ifdef _WIN32
    int plen = (int)sizeof(struct sockaddr_in);
#else
    socklen_t plen = (socklen_t)sizeof(struct sockaddr_in);
#endif
    return recvfrom(s, (char *)buf, len, 0,
                    (struct sockaddr *)peer, &plen);
}

/* 向指定地址发一个 UDP 数据报。
 * 用于监听套接字回 ERROR、以及未 connect 的会话套接字（本实现会话套接字都 connect 了，主要用 udp_send）。
 * 返回发送字节数，失败 -1。 */
int udp_sendto(sock_t s, const void *buf, int len, const struct sockaddr_in *peer)
{
    return sendto(s, (const char *)buf, len, 0,
                  (const struct sockaddr *)peer,
                  (int)sizeof(struct sockaddr_in));
}

/* 把 UDP 套接字 connect 到对端地址。
 * UDP 的 connect 不发包，只是在内核里记下对端，
 * 之后 recv/send 只和这个对端通信，内核自动过滤其他主机/端口的报文。
 * 服务端每个会话套接字建好后调它，实现 RFC 1350 的 TID 过滤。
 * 成功 0，失败 -1。 */
int udp_connect(sock_t s, const struct sockaddr_in *peer)
{
    return connect(s, (const struct sockaddr *)peer,
                   (int)sizeof(struct sockaddr_in)) == 0 ? 0 : -1;
}

/* 在已 connect 的套接字上收一个数据报。
 * 内核只放行 connect 时指定的对端发来的包，其他包被丢弃。
 * 返回字节数；非阻塞无数据返回 -1。 */
int udp_recv(sock_t s, void *buf, int len)
{
    return recv(s, (char *)buf, len, 0);
}

/* 在已 connect 的套接字上发一个数据报。
 * 目标地址就是 connect 时指定的对端，不用再传地址。
 * 返回发送字节数，失败 -1。 */
int udp_send(sock_t s, const void *buf, int len)
{
    return send(s, (const char *)buf, len, 0);
}