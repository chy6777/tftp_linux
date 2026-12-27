/*
 * client.c - TFTP 命令行客户端（GET / PUT）
 *
 * 用法:
 *   tftp_cli get <host> <remote-file> [local-file] [选项]
 *   tftp_cli put <host> <local-file> [remote-file] [选项]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "protocol.h"
#include "tftp.h"
#include "udp.h"
#include "util.h"

#ifndef _WIN32
#  include <netdb.h>
#endif

typedef struct client {
    sock_t sock;                  /* 本地 UDP 套接字（系统分配端口） */
    struct sockaddr_in server;    /* 服务端地址（IP + 监听端口） */
    struct sockaddr_in tid;       /* 服务端为本次传输分配的 TID（临时端口） */
    int    have_tid;              /* 是否已锁定 TID：0=还没收到服务端包，1=已锁定 */
    int    timeout_ms;            /* 超时毫秒数 */
    int    req_blksize;           /* 用户请求的 blksize，0 表示不请求 */
    int    blksize;               /* 协商后实际使用的块大小 */
    int    retrans_total;         /* 累计重传次数，仅用于统计 */
} client_t;

//--help
static void usage(const char *prog)
{
    printf("用法:\n");
    printf("  %s get <host> <remote-file> [local-file] [选项]\n", prog);
    printf("  %s put <host> <local-file> [remote-file] [选项]\n", prog);
    printf("选项:\n");
    printf("  --port N       服务端端口（默认 %d）\n", TFTP_PORT);
    printf("  --blksize N    请求的块大小（8..%d）\n", TFTP_MAX_BLKSIZE);
    printf("  --timeout N    超时秒数（1..%d，默认 %d）\n",
           TFTP_MAX_TIMEOUT_SEC, TFTP_DEFAULT_TIMEOUT_SEC);
    printf("  --no-sha       关闭 SHA-256 完整性校验选项\n");
    printf("  --netascii     使用 netascii 文本模式（默认 octet）\n");
    printf("  --quiet        只输出警告与错误\n");
    printf("  --help         显示本帮助\n");
}

//选项数组追加一对
static int add_opt(tftp_opt_t *opts, int *n, const char *name, const char *value)
{
    if (*n >= TFTP_MAX_OPTS) return -1;
    snprintf(opts[*n].name, TFTP_OPT_NAME_MAX, "%s", name);
    snprintf(opts[*n].value, TFTP_OPT_VAL_MAX, "%s", value);
    (*n)++;
    return 0;
}

//用 select 等 s 可读，最多等 ms 毫秒。
//返回 >0 可读、0 超时、<0 出错。客户端只有一个套接字，不需要像服务端那样构建多个 fd。
static int wait_readable(sock_t s, int ms)
{
    fd_set rf;
    struct timeval tv;

    FD_ZERO(&rf);
    FD_SET(s, &rf);
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    return select(SEL_NFDS(s), &rf, NULL, NULL, &tv);
}

//发一个包到服务端
static int client_send(client_t *c, const void *buf, size_t len)
{
    int n;
    if (c->have_tid) {/* 已锁定 TID，发给 TID */
        n = udp_sendto(c->sock, buf, (int)len, &c->tid);
    } else {/* 还没锁定，发给监听端口 */
        n = udp_sendto(c->sock, buf, (int)len, &c->server);
    }
    return n == (int)len ? 0 : -1;
}

//构造并发送 ACK
//把 ACK 构造进 last_tx（重传缓存），记下长度，发出去。
//last_tx/last_len 用于超时重传——和服端 session_t.txbuf/txlen 同理。
static int client_send_ack(client_t *c, uint8_t *last_tx, size_t *last_len,
                           uint16_t block)
{
    size_t n = 0;

    if (proto_build_ack(last_tx, TFTP_PKT_MAX, block, &n) < 0) return -1;
    *last_len = n;
    return client_send(c, last_tx, n);
}

/* 等待一个来自服务端的报文；忽略其他主机/端口 */
/*
1.select 等可读，超时返回 -2，出错 -1。
2.收到包后检查来源：
    IP 必须等于 server.sin_addr（同一个服务端主机）。
    如果已锁定 TID，端口必须等于 tid.sin_port。
    如果还没锁定，这次就锁定（记住 from 的端口），之后只认这个端口。
3.不满足条件的包丢弃并继续收（continue），直到收到合法包或超时。
这就是 RFC 1350 的 TID 机制：客户端防止被第三方伪造的包干扰。
*/
static int client_wait_once(client_t *c, uint8_t *buf, int cap)
{
    int w = wait_readable(c->sock, c->timeout_ms);
    if (w == 0) return -2;          /* 超时 */
    if (w < 0) return -1;           /* 出错 */

    for (;;) {//丢弃无关包后继续收，直到拿到合法包
        struct sockaddr_in from;
        int n = udp_recvfrom(c->sock, buf, cap, &from);

        if (n < 0) {
            if (udp_last_wouldblock()) continue;  /* 非阻塞暂时无数据，继续等（但 select 已说可读，通常不会） */
            return -1;
        }
        if (from.sin_addr.s_addr != c->server.sin_addr.s_addr) continue;  /* 不是服务端 IP，丢弃 */
        if (c->have_tid && from.sin_port != c->tid.sin_port) continue;    /* 已锁 TID，端口不对丢弃 */
        if (!c->have_tid) {
            c->tid = from;          /* 第一次收到服务端包，锁定 TID */
            c->have_tid = 1;
        }
        return n;
    }
}

/*
 * 等待响应，超时则重发 last_tx。
 * 返回 0 收到并解析成功，-1 致命错误，-2 重传超限。
 */
/*
停止等待 ARQ 的客户端侧：
超时 → retries++，超过 TFTP_MAX_RETRIES(10) 返回 -2 放弃；否则重发 last_tx（上次发的 RRQ/WRQ/ACK/DATA）。
收到包 → proto_parse 解析；失败继续等；成功重置 retries 并返回 0。
调用方约定：每次发包后把包存进 last_tx，再调 wait_packet。超时它会自动重发。
 */
static int wait_packet(client_t *c, uint8_t *rbuf, int cap,
                       uint8_t *last_tx, size_t *last_len,
                       int *retries, tftp_pkt_t *pkt)
{
    for (;;) {
        int n = client_wait_once(c, rbuf, cap);

        if (n == -2) {
            (*retries)++;
            if (*retries > TFTP_MAX_RETRIES) {
                log_msg(LOG_ERROR, "等待超时，重传次数超过 %d 次",
                        TFTP_MAX_RETRIES);
                return -2;
            }
            c->retrans_total++;
            log_msg(LOG_WARN, "等待超时，重传 %d/%d",
                    *retries, TFTP_MAX_RETRIES);
            if (client_send(c, last_tx, *last_len) < 0) return -1;
            continue;
        }
        if (n < 0) {
            log_msg(LOG_ERROR, "接收失败，错误码 %d", udp_last_error());
            return -1;
        }
        if (proto_parse(rbuf, (size_t)n, pkt) < 0) {
            log_msg(LOG_WARN, "收到无法解析的报文，已忽略");
            continue;
        }
        *retries = 0;
        return 0;
    }
}

//用 \r 回到行首覆盖刷新。每 10% 才更新一次，避免刷屏。total 来自 OACK 的 tsize（下载）或本地文件大小（上传）。
static void show_progress(const char *label, uint64_t done, uint64_t total,
                          int *last)
{
    int pct;

    if (total == 0) return;
    pct = (int)(done * 100ULL / total);
    if (pct > 99) pct = 99;
    if (pct / 10 > *last / 10) {
        *last = pct;
        printf("\r  %s %3d%%", label, pct);
        fflush(stdout);
    }
}

//打印“100%”和统计：总字节、块数、重传次数、耗时、速率（MB/s）。
static void print_result(const char *label, uint64_t bytes, uint64_t blocks,
                         int retrans, uint64_t start_ms)
{
    double secs = (double)(now_ms() - start_ms) / 1000.0;
    char sz[32];
    double rate = secs > 0.0 ? ((double)bytes / (1024.0 * 1024.0)) / secs : 0.0;

    fmt_size(bytes, sz, sizeof sz);
    printf("\r  %s 100%%\n", label);
    log_msg(LOG_INFO,
            "%s完成: %s, %llu 块, 重传 %d, 用时 %.3f s, %.2f MB/s",
            label, sz, (unsigned long long)blocks, retrans, secs, rate);
}


//下载（RRQ）
/*
打开本地文件
   │
构造 RRQ（tsize=0, timeout, [blksize], [sha256=1]）
   │
发送 RRQ，存入 last_tx
   │
┌─► while (!done):
│     wait_packet（超时重发 last_tx）
│     ├─ ERROR → 失败
│     ├─ 握手阶段:
│     │    ├─ OACK → 解析 blksize/timeout/tsize/sha256，回 ACK(0)，handshake=1
│     │    └─ DATA → blksize=512，handshake=1，have_pkt=1（本轮处理）
│     └─ DATA:
│          ├─ 块号正确 → 解码/写盘、算 SHA、回 ACK、expect++、短包则 done=1
│          ├─ 重复块   → 重发 ACK，不写盘
│          └─ 乱序     → 失败
└─
   │
netascii 残留 CR 补写
关闭文件
SHA-256 比对（若服务端回了摘要）
print_result
返回 0
*/
static int do_get(client_t *c, const char *remote, const char *local,
                  int want_sha, int netascii)
{
    FILE *fp;                        /* 本地文件，下载内容写这里 */
    tftp_opt_t opts[5];              /* 要请求的选项：tsize/timeout/blksize/sha256，最多 5 个 */
    int nopt = 0;                    /* 已添加的选项个数 */
    char tmp[32];                    /* 把数字转字符串的临时缓冲 */
    uint8_t req[TFTP_NAME_MAX + 512];/* RRQ 报文缓冲 */
    size_t reqlen = 0;               /* RRQ 长度 */
    uint8_t last_tx[TFTP_PKT_MAX];   /* 最近一次发送的包（RRQ 或 ACK），用于超时重传 */
    size_t last_len = 0;             /* last_tx 的有效长度 */
    uint8_t rbuf[TFTP_PKT_MAX];      /* 接收缓冲 */
    tftp_pkt_t pkt;                  /* 解析后的报文 */
    int retries = 0;                 /* 连续超时重传次数 */
    int handshake = 0;               /* 是否已完成握手（OACK 或第一个 DATA） */
    int have_pkt = 0;                /* 是否已收到包但还没处理（用于“无 OACK 直接收 DATA”） */
    int done = 0;                    /* 是否下载完成 */
    uint16_t expect = 1;             /* 期望收到的下一个 DATA 块号，从 1 开始 */
    uint64_t bytes = 0;              /* 累计收到的数据字节数 */
    uint64_t blocks = 0;             /* 累计收到的块数 */
    uint64_t total_hint = 0;         /* 服务端 OACK 里 tsize 给的文件总大小，用于进度条 */
    int lastpct = -1;                /* 上次显示的进度百分比，避免重复刷新 */
    uint64_t t0;                     /* 开始时间，用于算耗时和速率 */
    na_decoder_t dec;                /* netascii 解码状态 */
    sha256_ctx rxsha;                /* 边收边算的 SHA-256 上下文 */
    char sha_hex[65] = "";           /* 服务端 OACK 里回显的 SHA-256 摘要（64 字符 + NUL） */

    //打开本地文件
    fp = fopen(local, "wb");
    if (!fp) {
        log_msg(LOG_ERROR, "无法创建本地文件: %s", local);
        return -1;
    }

    //下载时 tsize 发 "0"，意思是“请告诉我文件多大”。
    //服务端会在 OACK 里回真实大小，客户端用 total_hint 接住做进度条。
    add_opt(opts, &nopt, "tsize", "0");
    //请求超时秒数（timeout_ms 转秒）。
    snprintf(tmp, sizeof tmp, "%d", c->timeout_ms / 1000);
    add_opt(opts, &nopt, "timeout", tmp);
    //只有用户在命令行给了 --blksize（req_blksize > 0）才请求，否则不加这个选项，用默认 512。
    if (c->req_blksize > 0) {
        snprintf(tmp, sizeof tmp, "%d", c->req_blksize);
        add_opt(opts, &nopt, "blksize", tmp);
    }
    if (want_sha && !netascii) add_opt(opts, &nopt, "sha256", "1");

    //构造并发送 RRQ
    //构造 RRQ：操作码 RRQ、文件名 remote、模式 octet/netascii、选项数组。
    if (proto_build_req(req, sizeof req, TFTP_OP_RRQ, remote,
                        netascii ? "netascii" : "octet",
                        opts, nopt, &reqlen) < 0) {
        fclose(fp);
        return -1;
    }
    //把 RRQ 存进 last_tx（重传缓存），发出去。此时 have_tid=0，client_send 会发到服务端监听端口。
    memcpy(last_tx, req, reqlen);
    last_len = reqlen;
    if (client_send(c, last_tx, last_len) < 0) {
        log_msg(LOG_ERROR, "发送 RRQ 失败");
        fclose(fp);
        return -1;
    }
    log_msg(LOG_INFO, "请求下载 %s -> %s", remote, local);

    //把 RRQ 存进 last_tx（重传缓存），发出去。此时 have_tid=0，client_send 会发到服务端监听端口。
    na_decoder_init(&dec);
    sha256_init(&rxsha);
    t0 = now_ms();

    //主循环：等包、握手、收数据
    /* 下载主循环：直到 done（收到短包）才退出。 */
    while (!done) {

        /* 如果本轮没有已收到的包，就等一个包。
         * wait_packet 内部：select 等可读 → 收包 → 过滤非服务端来源 → 解析；
         * 超时自动重发 last_tx（RRQ 或上次 ACK），超过 10 次返回 -2。 */
        if (!have_pkt) {
            if (wait_packet(c, rbuf, sizeof rbuf, last_tx, &last_len,
                            &retries, &pkt) != 0) {
                fclose(fp);
                return -1;
            }
        }
        have_pkt = 0;/* 包已取出，清标志 */

        /* 任何阶段收到 ERROR，打印错误码和消息，失败返回。 */
        if (pkt.op == TFTP_OP_ERROR) {
            log_msg(LOG_ERROR, "服务端返回错误 %u: %s",
                    (unsigned)pkt.err_code, pkt.err_msg);
            fclose(fp);
            return -1;
        }

        /* 握手阶段：还没收到 OACK 或第一个 DATA。 */
        if (!handshake) {
            /* 收到 OACK：服务端接受了选项。 */
            if (pkt.op == TFTP_OP_OACK) {
                const char *v;
                int blk_seen = 0;
                /* 解析 blksize 选项：合法范围 8..65464 才采用，否则后面回退 512。 */
                if ((v = proto_get_opt(&pkt, "blksize")) != NULL) {
                    int b = atoi(v);
                    if (b >= TFTP_MIN_BLKSIZE && b <= TFTP_MAX_BLKSIZE) {
                        c->blksize = b;
                        blk_seen = 1;
                    }
                }
                /* 服务端没给合法 blksize，用默认 512。 */
                if (!blk_seen) c->blksize = TFTP_DEFAULT_BLKSIZE;
                /* 解析 timeout 选项：合法范围 1..255 才更新超时。 */
                if ((v = proto_get_opt(&pkt, "timeout")) != NULL) {
                    int t = atoi(v);
                    if (t >= 1 && t <= TFTP_MAX_TIMEOUT_SEC)
                        c->timeout_ms = t * 1000;
                }
                /* 解析 tsize：服务端告知的文件总大小，用于进度条。 */
                if ((v = proto_get_opt(&pkt, "tsize")) != NULL)
                    total_hint = strtoull(v, NULL, 10);
                /* 解析 sha256：服务端回显的文件摘要，最后用来比对。 */
                if ((v = proto_get_opt(&pkt, "sha256")) != NULL)
                    snprintf(sha_hex, sizeof sha_hex, "%s", v);
                /* OACK 的确认是 ACK(0)。失败关闭文件返回。 */
                if (client_send_ack(c, last_tx, &last_len, 0) < 0) {
                    fclose(fp);
                    return -1;
                }
                handshake = 1;/* 握手完成 */
                continue;/* 等第一个 DATA */
            }
            /* 握手阶段收到 DATA：服务端忽略了所有选项，直接发数据。 */
            if (pkt.op == TFTP_OP_DATA) {
                /* 没有 OACK 说明服务端忽略了所有选项，回到默认块大小 */
                c->blksize = TFTP_DEFAULT_BLKSIZE;
                handshake = 1;
                have_pkt = 1;/* 这个 DATA 留到本轮处理，不重复收 */
            } else {/* 握手阶段收到其他报文，意外，失败。 */
                log_msg(LOG_ERROR, "握手阶段收到意外报文: %s",
                        proto_op_name(pkt.op));
                fclose(fp);
                return -1;
            }
        }
        /* 处理 DATA 报文。 */
        if (pkt.op == TFTP_OP_DATA) {
            /* 块号正好是期望的下一块。 */
            if (pkt.block == expect) {
                if (netascii) {
                    /* netascii：先解码（CR LF→LF、CR NUL→CR），再写文件。 */
                    uint8_t conv[TFTP_MAX_BLKSIZE + 1];
                    size_t dn = na_decode(&dec, pkt.data, pkt.len,
                                          conv, sizeof conv);
                    if (dn > 0 && fwrite(conv, 1, dn, fp) != dn) {
                        log_msg(LOG_ERROR, "写本地文件失败");
                        fclose(fp);
                        return -1;
                    }
                } else if (pkt.len > 0 &&
                           fwrite(pkt.data, 1, pkt.len, fp) != pkt.len) {
                    /* octet：直接把数据写文件。len=0 的空包不写。 */
                    log_msg(LOG_ERROR, "写本地文件失败");
                    fclose(fp);
                    return -1;
                }
                if (want_sha && !netascii)
                    sha256_update(&rxsha, pkt.data, pkt.len);

                bytes += (uint64_t)pkt.len;/* 累计字节 */
                blocks++;/* 累计块数 */
                /* 回 ACK(块号)，并存入 last_tx 作为重传缓存。 */
                if (client_send_ack(c, last_tx, &last_len, pkt.block) < 0) {
                    fclose(fp);
                    return -1;
                }
                expect++;/* 期望下一块 */
                show_progress("下载", bytes, total_hint, &lastpct);/* 更新进度 */
                /* 短包（len < blksize，含 0 字节包）→ 最后一块，结束。 */
                if (pkt.len < (size_t)c->blksize) done = 1;
            } else if (blocks > 0 && pkt.block == (uint16_t)(expect - 1)) {
                /* 重复 DATA（服务端没收到 ACK 重发了上一块）：不重复写盘，只重发 ACK。 */
                log_msg(LOG_WARN, "收到重复 DATA #%u，重发 ACK",
                        (unsigned)pkt.block);
                if (client_send_ack(c, last_tx, &last_len, pkt.block) < 0) {
                    fclose(fp);
                    return -1;
                }
            } else {
                /* 既不是期望块也不是上一块，块号乱序，状态机出错，失败。 */
                log_msg(LOG_ERROR, "块号乱序: 期望 %u, 收到 %u",
                        (unsigned)expect, (unsigned)pkt.block);
                fclose(fp);
                return -1;
            }
        } else if (pkt.op == TFTP_OP_OACK) {
            /* 重复的 OACK：再确认一次 ACK(0) */
            if (client_send_ack(c, last_tx, &last_len, 0) < 0) {
                fclose(fp);
                return -1;
            }
        }
    }

    //netascii 模式下如果最后挂起了一个 CR（文件以孤立 CR 结尾），补写一个 \r。
    if (netascii && dec.pending_cr) fputc('\r', fp);
    //关闭文件，检查错误。
    if (fclose(fp) != 0) {
        log_msg(LOG_ERROR, "关闭本地文件失败");
        return -1;
    }

    //SHA-256 校验
    if (want_sha && !netascii) {
        uint8_t dig[32];
        char hex[65];
        /* 结束流式 SHA-256，得到 32 字节摘要，转成十六进制字符串。 */
        sha256_final(&rxsha, dig);
        hex_encode(dig, 32, hex, sizeof hex);
        if (sha_hex[0] != '\0') {//服务端回了摘要：与本地边收边算的比对，不一致失败。
            /* 服务端在 OACK 里回了摘要，与本地算出的比对（大小写不敏感）。 */
            if (tftp_stricmp(hex, sha_hex) == 0) {
                log_msg(LOG_INFO, "SHA-256 校验通过: %s", hex);
            } else {
                log_msg(LOG_ERROR, "SHA-256 校验失败: 期望 %s, 实际 %s",
                        sha_hex, hex);
                print_result("下载", bytes, blocks, c->retrans_total, t0);
                return -1;
            }
        } else {//服务端没回：只打印本地摘要，不失败（兼容不支持 SHA 的服务端）。
            log_msg(LOG_INFO, "服务端未返回 SHA-256，本地摘要: %s", hex);
        }
    }

    print_result("下载", bytes, blocks, c->retrans_total, t0);
    return 0;
}


//上传（WRQ）
/*
打开本地文件、取文件大小
   │
算文件 SHA-256（若启用且非 netascii）
   │
构造 WRQ（tsize=真实大小, timeout, [blksize], [sha256=摘要]）
   │
发送 WRQ，存入 last_tx
   │
┌─► 握手循环（while (!handshake)）:
│     wait_packet（超时重发 last_tx）
│     ├─ ERROR → 失败
│     ├─ OACK  → 解析 blksize/timeout，检查 sha256 是否回显，handshake=1
│     ├─ ACK(0)→ 无 OACK，用默认 512，handshake=1
│     └─ 其他  → 意外报文，失败
└─
   │
┌─► 数据循环（while (!done)）:
│     读一块（netascii 用编码器，octet 用 fread）
│     构造 DATA(block, databuf, n)，存入 last_tx，发送
│     ┌─► 等该块 ACK:
│     │     wait_packet（超时重发 DATA）
│     │     ├─ ERROR → 失败
│     │     ├─ ACK 且块号匹配 → break
│     │     └─ 旧/重复 ACK → 忽略，继续等
│     └─
│     bytes += n, blocks++
│     短包（n < blksize）→ done=1；否则 block++
└─
   │
关闭文件
报告 SHA-256 是否启用
print_result
返回 0
*/
static int do_put(client_t *c, const char *local, const char *remote,
                  int want_sha, int netascii)
{
    FILE *fp;                        /* 本地文件，上传内容从这里读 */
    tftp_opt_t opts[5];              /* 要请求的选项：tsize/timeout/blksize/sha256，最多 5 个 */
    int nopt = 0;                    /* 已添加的选项个数 */
    char tmp[64];                    /* 把数字转字符串的临时缓冲（64 位够放文件大小） */
    uint8_t req[TFTP_NAME_MAX + 512];/* WRQ 报文缓冲 */
    size_t reqlen = 0;               /* WRQ 长度 */
    uint8_t last_tx[TFTP_PKT_MAX];   /* 最近一次发送的包（WRQ 或 DATA），用于超时重传 */
    size_t last_len = 0;             /* last_tx 的有效长度 */
    uint8_t rbuf[TFTP_PKT_MAX];      /* 接收缓冲 */
    uint8_t databuf[TFTP_MAX_BLKSIZE];/* 待发送的数据块缓冲 */
    tftp_pkt_t pkt;                  /* 解析后的报文 */
    int retries = 0;                 /* 连续超时重传次数 */
    int handshake = 0;               /* 是否已完成握手（OACK 或 ACK(0)） */
    int done = 0;                    /* 是否上传完成 */
    int server_sha = 0;              /* 服务端是否在 OACK 里回显了 sha256 选项 */
    uint16_t block = 1;              /* 当前要发送的 DATA 块号，从 1 开始 */
    uint64_t bytes = 0;              /* 累计发送的数据字节数 */
    uint64_t blocks = 0;             /* 累计发送的块数 */
    uint64_t fsize = 0;              /* 本地文件大小，用于 tsize 和进度条 */
    int lastpct = -1;                /* 上次显示的进度百分比，避免重复刷新 */
    uint64_t t0;                     /* 开始时间，用于算耗时和速率 */
    na_encoder_t enc;                /* netascii 编码状态 */
    uint8_t digest[32];              /* 整个文件的 SHA-256 摘要（二进制） */
    char hex[65] = "";               /* 摘要转十六进制字符串（64 字符 + NUL） */

    //打开本地文件、取文件大小
    fp = fopen(local, "rb");
    if (!fp) {
        log_msg(LOG_ERROR, "无法打开本地文件: %s", local);
        return -1;
    }
    if (util_file_size(local, &fsize) != 0) fsize = 0;

    //算文件 SHA-256（若启用且非 netascii）
    //上传时是整个文件先算好摘要，放进 WRQ 让服务端边收边校验。
    if (want_sha && !netascii) {
        if (sha256_file(local, digest, NULL) == 0)
            hex_encode(digest, 32, hex, sizeof hex);
    }

    //构造 WRQ 选项
    //上传时 tsize 发真实文件大小，让服务端知道要收多少。
    snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)fsize);
    add_opt(opts, &nopt, "tsize", tmp);
    //请求超时秒数（timeout_ms 转秒）。
    snprintf(tmp, sizeof tmp, "%d", c->timeout_ms / 1000);
    add_opt(opts, &nopt, "timeout", tmp);
    //只有用户在命令行给了 --blksize（req_blksize > 0）才请求，否则不加这个选项，用默认 512。
    if (c->req_blksize > 0) {
        snprintf(tmp, sizeof tmp, "%d", c->req_blksize);
        add_opt(opts, &nopt, "blksize", tmp);
    }
    //把文件摘要放进 WRQ，让服务端校验。
    if (want_sha && !netascii && hex[0] != '\0')
        add_opt(opts, &nopt, "sha256", hex);

    //构造并发送 WRQ
    //构造 WRQ：操作码 WRQ、文件名 remote、模式 octet/netascii、选项数组。
    if (proto_build_req(req, sizeof req, TFTP_OP_WRQ, remote,
                        netascii ? "netascii" : "octet",
                        opts, nopt, &reqlen) < 0) {
        fclose(fp);
        return -1;
    }
    //把 WRQ 存进 last_tx（重传缓存），发出去。此时 have_tid=0，client_send 会发到服务端监听端口。
    memcpy(last_tx, req, reqlen);
    last_len = reqlen;
    if (client_send(c, last_tx, last_len) < 0) {
        log_msg(LOG_ERROR, "发送 WRQ 失败");
        fclose(fp);
        return -1;
    }
    log_msg(LOG_INFO, "请求上传 %s -> %s", local, remote);

    t0 = now_ms();

    //握手：等待 OACK 或 ACK(0)
    //服务端接受选项 → 回 OACK；忽略选项 → 回 ACK(0)。
    while (!handshake) {
        //收包，超时重发 last_tx（WRQ）。
        if (wait_packet(c, rbuf, sizeof rbuf, last_tx, &last_len,
                        &retries, &pkt) != 0) {
            fclose(fp);
            return -1;
        }
        if (pkt.op == TFTP_OP_ERROR) {
            log_msg(LOG_ERROR, "服务端返回错误 %u: %s",
                    (unsigned)pkt.err_code, pkt.err_msg);
            fclose(fp);
            return -1;
        }
        if (pkt.op == TFTP_OP_OACK) {
            const char *v;
            int blk_seen = 0;
            //解析 blksize：合法范围才采用，否则回退 512。
            if ((v = proto_get_opt(&pkt, "blksize")) != NULL) {
                int b = atoi(v);
                if (b >= TFTP_MIN_BLKSIZE && b <= TFTP_MAX_BLKSIZE) {
                    c->blksize = b;
                    blk_seen = 1;
                }
            }
            if (!blk_seen) c->blksize = TFTP_DEFAULT_BLKSIZE;
            //解析 timeout：合法范围才更新超时。
            if ((v = proto_get_opt(&pkt, "timeout")) != NULL) {
                int t = atoi(v);
                if (t >= 1 && t <= TFTP_MAX_TIMEOUT_SEC)
                    c->timeout_ms = t * 1000;
            }
            //检查服务端是否回显 sha256（表示启用了校验）。
            if (proto_get_opt(&pkt, "sha256") != NULL) server_sha = 1;
            handshake = 1;
        } else if (pkt.op == TFTP_OP_ACK) {
            //没有 OACK，服务端忽略选项，用默认块大小。
            if (pkt.block != 0) {
                log_msg(LOG_ERROR, "握手收到非 0 ACK: %u",
                        (unsigned)pkt.block);
                fclose(fp);
                return -1;
            }
            c->blksize = TFTP_DEFAULT_BLKSIZE;
            handshake = 1;
        } else {
            log_msg(LOG_ERROR, "握手阶段收到意外报文: %s",
                    proto_op_name(pkt.op));
            fclose(fp);
            return -1;
        }
    }

    na_encoder_init(&enc);

    //数据循环：逐块读文件、发 DATA、等 ACK
    while (!done) {
        size_t n;
        size_t out = 0;

        //读一块：netascii 用编码器（LF→CR LF 等），octet 用 fread 原样读。
        if (netascii) {
            n = na_encode_file(&enc, fp, databuf, (size_t)c->blksize);
        } else {
            n = fread(databuf, 1, (size_t)c->blksize, fp);
            if (n < (size_t)c->blksize && ferror(fp)) {
                log_msg(LOG_ERROR, "读取本地文件失败");
                fclose(fp);
                return -1;
            }
        }

        //构造 DATA(block, databuf, n)，存入 last_tx（重传缓存），发送。
        if (proto_build_data(last_tx, TFTP_PKT_MAX, block,
                             databuf, n, &out) < 0) {
            fclose(fp);
            return -1;
        }
        last_len = out;
        if (client_send(c, last_tx, last_len) < 0) {
            fclose(fp);
            return -1;
        }

        //等待该块的 ACK（重复/旧 ACK 忽略）
        for (;;) {
            //收包，超时重发 last_tx（当前 DATA）。
            if (wait_packet(c, rbuf, sizeof rbuf, last_tx, &last_len,
                            &retries, &pkt) != 0) {
                fclose(fp);
                return -1;
            }
            if (pkt.op == TFTP_OP_ERROR) {
                log_msg(LOG_ERROR, "服务端返回错误 %u: %s",
                        (unsigned)pkt.err_code, pkt.err_msg);
                fclose(fp);
                return -1;
            }
            if (pkt.op == TFTP_OP_ACK) {
                if (pkt.block == block) break;   // 期望的 ACK，继续下一块
                log_msg(LOG_DEBUG, "忽略旧 ACK #%u（当前 #%u）",
                        (unsigned)pkt.block, (unsigned)block);
                continue;                        // 旧/重复 ACK，忽略
            }
            log_msg(LOG_WARN, "等待 ACK 时收到 %s，已忽略",
                    proto_op_name(pkt.op));       // 其他报文，忽略
        }

        bytes += (uint64_t)n;
        blocks++;
        show_progress("上传", bytes, fsize, &lastpct);

        //短包（n < blksize）→ 最后一块，done=1；否则块号加 1。
        if (n < (size_t)c->blksize) {
            done = 1;
        } else {
            block++;
        }
    }

    //关闭文件
    fclose(fp);

    //报告 SHA-256 是否启用
    if (want_sha && !netascii) {
        if (server_sha) {
            log_msg(LOG_INFO, "服务端已启用 SHA-256 校验，提交摘要: %s", hex);
        } else {
            log_msg(LOG_WARN, "服务端未回显 SHA-256 选项，本次未做校验");
        }
    }

    //打印统计（大小、块数、重传、耗时、速率），返回成功
    print_result("上传", bytes, blocks, c->retrans_total, t0);
    return 0;
}

int main(int argc, char **argv)
{
    client_t c;
    const char *pos[3];
    int npos = 0;
    const char *cmd;
    uint16_t port = TFTP_PORT;
    int timeout_sec = TFTP_DEFAULT_TIMEOUT_SEC;
    int req_blksize = 0;
    int want_sha = 1;
    int netascii = 0;
    int i;
    int rc;
    char portstr[16];
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    //初始化终端
    console_init();

    //参数解析
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        usage(argv[0]);
        return 0;
    }
    cmd = argv[1];/* 第一个参数是子命令，记下来，后面校验必须是 get 或 put */

    for (i = 2; i < argc; i++) {
        /* --port：需要后跟一个值，解析成端口号并校验 1..65535 */
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v <= 0 || v > 65535) {
                fprintf(stderr, "端口非法: %s\n", argv[i]);
                return 1;
            }
            port = (uint16_t)v;
        /* --port：需要后跟一个值，解析成端口号并校验 1..65535 */
        } else if (strcmp(argv[i], "--blksize") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v < TFTP_MIN_BLKSIZE || v > TFTP_MAX_BLKSIZE) {
                fprintf(stderr, "blksize 应在 %d..%d 之间\n",
                        TFTP_MIN_BLKSIZE, TFTP_MAX_BLKSIZE);
                return 1;
            }
            req_blksize = (int)v;
        /* --timeout：超时秒数，校验 1..255 */
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            long v = strtol(argv[++i], NULL, 10);
            if (v < 1 || v > TFTP_MAX_TIMEOUT_SEC) {
                fprintf(stderr, "timeout 应在 1..%d 之间\n",
                        TFTP_MAX_TIMEOUT_SEC);
                return 1;
            }
            timeout_sec = (int)v;
        /* --no-sha：关闭 SHA-256 校验 */
        } else if (strcmp(argv[i], "--no-sha") == 0) {
            want_sha = 0;
        /* --netascii：使用 netascii 文本模式 */
        } else if (strcmp(argv[i], "--netascii") == 0) {
            netascii = 1;
        /* --quiet：日志只输出警告与错误 */
        } else if (strcmp(argv[i], "--quiet") == 0) {
            log_set_level(LOG_WARN);
        /* --help：打印用法，正常退出 */
        } else if (strcmp(argv[i], "--help") == 0) {
            usage(argv[0]);
            return 0;
        /* 以 '-' 开头但不是已知选项：未知参数，报错退出 */
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "未知参数: %s\n", argv[i]);
            usage(argv[0]);
            return 1;
        /* 非选项参数：作为位置参数收进 pos[]，最多 3 个 */
        } else if (npos < 3) {
            pos[npos++] = argv[i];//位置参数指的是文件名或者路径
        /* 位置参数超过 3 个：参数过多，报错退出 */
        } else {
            fprintf(stderr, "参数过多: %s\n", argv[i]);
            return 1;
        }
    }

    /* 校验子命令必须是 get 或 put */
    if (strcmp(cmd, "get") != 0 && strcmp(cmd, "put") != 0) {
        fprintf(stderr, "未知命令: %s\n", cmd);
        usage(argv[0]);
        return 1;
    }
    if (npos < 2) {//至少 host + 一个文件 
        fprintf(stderr, "缺少必要参数\n");
        usage(argv[0]);
        return 1;
    }

    ///* 初始化网络库：Windows WSAStartup，POSIX 空操作；失败退出 */
    if (net_init() != 0) {
        fprintf(stderr, "Winsock 初始化失败\n");
        return 1;
    }

    /* 清零客户端上下文，设置超时和块大小 */
    memset(&c, 0, sizeof c);
    c.timeout_ms = timeout_sec * 1000;
    c.req_blksize = req_blksize;/* 用户请求的 blksize（0 表示不请求） */
    c.blksize = req_blksize > 0 ? req_blksize : TFTP_DEFAULT_BLKSIZE;/* 实际块大小初值 */

    //解析主机地址
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;/* 只要 IPv4 */
    hints.ai_socktype = SOCK_DGRAM;/* UDP */
    snprintf(portstr, sizeof portstr, "%u", (unsigned)port);/* 端口转字符串 */
    /* 把主机名/IP + 端口解析成 sockaddr；失败退出 */
    if (getaddrinfo(pos[0], portstr, &hints, &res) != 0 || !res) {
        fprintf(stderr, "无法解析主机: %s\n", pos[0]);
        net_cleanup();
        return 1;
    }
    /* 取第一个解析结果，拷进 c.server（服务端监听地址） */
    memcpy(&c.server, res->ai_addr, sizeof(struct sockaddr_in));
    freeaddrinfo(res);

    //创建本地套接字
    c.sock = udp_open(0, 1);
    if (c.sock == SOCK_INVALID) {
        fprintf(stderr, "创建 UDP 套接字失败\n");
        net_cleanup();
        return 1;
    }

    //分发到 do_get / do_put
    if (strcmp(cmd, "get") == 0) {
        const char *remote = pos[1];
        const char *local = (npos >= 3) ? pos[2] : base_name(remote);
        rc = do_get(&c, remote, local, want_sha, netascii);
        /* 失败时 do_get 已把本地文件建好并截断，留下空/半截文件会被误当成下载成功 */
        if (rc != 0) remove(local);
    } else {
        const char *local = pos[1];
        const char *remote = (npos >= 3) ? pos[2] : base_name(local);
        rc = do_put(&c, local, remote, want_sha, netascii);
    }

    //清理退出
    udp_close(c.sock);
    net_cleanup();
    return rc == 0 ? 0 : 1;
}
