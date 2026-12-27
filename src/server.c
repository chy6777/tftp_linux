/*
 * server.c - TFTP 服务端：单线程 select 事件循环 + 每传输一个临时 UDP 套接字
 */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "protocol.h"
#include "session.h"
#include "tftp.h"
#include "udp.h"
#include "util.h"

/*
                tftp.h（常量/类型）
                         │
        ┌────────────────┼────────────────┐
        ▼                ▼                ▼
   protocol.h/c      udp.h/c          util.h/c
   （报文编解码）    （套接字封装）    （日志/SHA/netascii/文件）
        │                │                │
        ├────────────────┼────────────────┤
        ▼                ▼                ▼
   client.c          session.h/c        store.h/c
   （客户端）        （会话状态机）      （路径净化）
                         │
                         ▼
                     server.c
                     （服务端入口/事件循环）
*/

//按下 Ctrl+C 时自动被调用的函数，它的唯一作用是告诉主循环“该退出了”。它本身几乎什么都不做，只改一个标志。
static volatile sig_atomic_t g_stop = 0;

static void on_sigint(int sig)
{
    (void)sig;
    g_stop = 1;
}

//tftp_server --help
static void usage(const char *prog)
{
    printf("用法: %s [选项]\n", prog);
    printf("  --port N           监听端口（默认 %d）\n", TFTP_PORT);
    printf("  --root DIR         服务端根目录（默认当前目录）\n");
    printf("  --overwrite        允许覆盖已存在的文件（默认禁止）\n");
    printf("  --ro               只读模式（拒绝 WRQ 上传）\n");
    printf("  --max-transfers N  最大并发传输数（默认 %d）\n", TFTP_MAX_TRANSFERS);
    printf("  --log FILE         日志文件（默认 tftp_server.log）\n");
    printf("  --no-log           不写日志文件\n");
    printf("  --quiet            只输出警告与错误\n");
    printf("  --help             显示本帮助\n");
}


int main(int argc, char **argv)
{
    /* 会话表含大缓冲区（每个会话约 130 KB），放静态区避免栈溢出 */
    static server_ctx_t ctx;
    uint16_t port = TFTP_PORT;
    const char *root = ".";
    const char *logfile = "tftp_server.log";
    int i;

    console_init();
    memset(&ctx, 0, sizeof ctx);
    ctx.max_transfers = TFTP_MAX_TRANSFERS;

    //命令行解析
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v <= 0 || v > 65535) {
                fprintf(stderr, "端口非法: %s\n", argv[i]);
                return 1;
            }
            port = (uint16_t)v;
        } else if (strcmp(argv[i], "--root") == 0 && i + 1 < argc) {
            root = argv[++i];
        } else if (strcmp(argv[i], "--overwrite") == 0) {
            ctx.allow_overwrite = 1;
        } else if (strcmp(argv[i], "--ro") == 0) {
            ctx.read_only = 1;
        } else if (strcmp(argv[i], "--max-transfers") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v < 1 || v > TFTP_MAX_TRANSFERS) {
                fprintf(stderr, "并发上限应在 1..%d 之间\n", TFTP_MAX_TRANSFERS);
                return 1;
            }
            ctx.max_transfers = (int)v;
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            logfile = argv[++i];
        } else if (strcmp(argv[i], "--no-log") == 0) {
            logfile = NULL;
        } else if (strcmp(argv[i], "--quiet") == 0) {
            ctx.quiet = 1;
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "未知参数: %s\n", argv[i]);
            usage(argv[0]);
            return 1;
        }
    }

    //网络与日志初始化
    if (net_init() != 0) {
        fprintf(stderr, "Winsock 初始化失败\n");
        return 1;
    }
    log_set_level(ctx.quiet ? LOG_WARN : LOG_INFO);
    if (log_open(logfile) != 0) {
        fprintf(stderr, "无法打开日志文件: %s\n", logfile);
    }

    //根目录校验与监听套接字
    if (!util_is_dir(root)) {
        log_msg(LOG_ERROR, "根目录不存在或不是目录: %s", root);
        log_close();
        net_cleanup();
        return 1;
    }
    snprintf(ctx.root, sizeof ctx.root, "%s", root);

    ctx.listen_sock = udp_open(port, 1);
    if (ctx.listen_sock == SOCK_INVALID) {
        log_msg(LOG_ERROR, "绑定 UDP 端口 %u 失败（端口被占用或权限不足）",
                (unsigned)port);
        log_close();
        net_cleanup();
        return 1;
    }

    signal(SIGINT, on_sigint);

    log_msg(LOG_INFO, "TFTP 服务端已启动: 端口 %u, 根目录 %s, 最大并发 %d",
            (unsigned)port, ctx.root, ctx.max_transfers);
    log_msg(LOG_INFO, "按 Ctrl+C 退出");


    /*
    while (!g_stop) {
        1. 算：构建 fd_set，算出 select 最多该睡多久（wait_ms）
        2. 等：select 阻塞，直到有 fd 可读 / 超时 / 被 Ctrl+C 打断
        3. 收新请求：监听套接字可读 → 循环收 RRQ/WRQ，建会话
        4. 推进会话语义：会话套接字可读 → 收 ACK/DATA，推进状态机
        5. 查超时：遍历所有活跃会话，到期就重传，超限就放弃
    }*/
    //主循环：select 事件驱动
    while (!g_stop) {
        fd_set rf;
        struct timeval tv;
        uint64_t now = now_ms();// 本轮统一时间基准
        int wait_ms = 3000;// select 兜底最多睡 3 秒
        int maxfd = (int)ctx.listen_sock;
        int nready;

        //构建 fd_set 并计算超时
        FD_ZERO(&rf);
        FD_SET(ctx.listen_sock, &rf);// 监听套接字永远关注

        /*
        收集要监视的 fd：监听套接字 + 所有活跃会话套接字。每轮重建，因为会话会动态增减。
        把 wait_ms 压到“最近一个会话的到期时间”：比如某会话 50ms 后该重传，select 最多只能睡 50ms，否则重传就晚了。
        如果已经有会话过期（d=0），wait_ms=0，select 立即返回，马上去处理超时。
        */
        for (i = 0; i < ctx.max_transfers; i++) {
            session_t *s = &ctx.sessions[i];
            int64_t d;
            if (!s->active) continue;
            FD_SET(s->sock, &rf);// 活跃会话套接字也关注
            if ((int)s->sock > maxfd) maxfd = (int)s->sock;
            if (s->next_timer_ms <= now) {
                d = 0;
            } else {
                d = (int64_t)(s->next_timer_ms - now);
            }
            if (d < wait_ms) wait_ms = (int)d;// 取最近到期时间
        }

        //select 等待
        tv.tv_sec = wait_ms / 1000;
        tv.tv_usec = (wait_ms % 1000) * 1000;
        nready = select(SEL_NFDS(maxfd), &rf, NULL, NULL, &tv);//阻塞调用，直到有 fd 可读 / 超时 / 被 Ctrl+C 打断

        if (nready < 0) {
            if (g_stop) break;// Ctrl+C 打断，正常退出
            log_msg(LOG_ERROR, "select 失败，错误码 %d", udp_last_error());
            break;
        }

        //处理监听套接字上的新请求
        if (nready > 0 && FD_ISSET(ctx.listen_sock, &rf)) {//一个就绪 fd
            for (;;) {
                uint8_t buf[TFTP_PKT_MAX];
                struct sockaddr_in peer;
                tftp_pkt_t pkt;
                int n/*n为这次收包收到了多少字节*/ = udp_recvfrom(ctx.listen_sock, buf, sizeof buf, &peer);//非阻塞套接字

                if (n <= 0) break;
                if (proto_parse(buf, (size_t)n, &pkt) < 0) {//解析失败
                    /*
                    构造 ERROR(4) illegal operation，消息 "malformed packet"。
                    用监听套接字回给 peer。
                    continue 收下一个包，不建会话。*/
                    uint8_t ebuf[TFTP_ERRMSG_MAX + 8];
                    size_t elen = 0;
                    if (proto_build_error(ebuf, sizeof ebuf, TFTP_ERR_ILLEGAL,
                                          "malformed packet", &elen) == 0) {
                        udp_sendto(ctx.listen_sock, ebuf, (int)elen, &peer);
                    }
                    continue;
                }
                session_handle_request(&ctx, &peer, &pkt);//解析成功
            }
        }

        //处理各会话可读事件
        if (nready > 0) {
            for (i = 0; i < ctx.max_transfers; i++) {//遍历所有工位。
                session_t *s = &ctx.sessions[i];
                if (!s->active) continue;//空闲工位跳过
                if (FD_ISSET(s->sock, &rf)) session_on_readable(&ctx, s);//这个会话的套接字本轮是否就绪。
            }
        }

        //处理超时
        for (i = 0; i < ctx.max_transfers; i++) {
            session_t *s = &ctx.sessions[i];
            if (s->active) session_on_timeout(&ctx, s);
        }
    }

    //退出清理
    log_msg(LOG_INFO, "正在关闭服务端...");
    for (i = 0; i < ctx.max_transfers; i++) {
        if (ctx.sessions[i].active) {
            session_close(&ctx, &ctx.sessions[i], 0, "server shutdown");
        }
    }
    udp_close(ctx.listen_sock);
    log_close();
    net_cleanup();
    return 0;
}
