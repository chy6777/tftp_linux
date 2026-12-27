/*
 * session.c - 服务端传输会话：停止等待 ARQ 状态机
 *
 * 每个会话拥有独立的 UDP 套接字（临时端口，即 RFC 1350 的 TID），
 * 并用 connect() 绑定对端，内核会自动过滤其他主机/端口的报文。
 */
#include "session.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "protocol.h"
#include "store.h"

/* 选项协商的中间结果：解析客户端请求的选项，生成要回给客户端的 OACK 选项。 */
typedef struct negative_result {
    uint16_t blksize;              /* 协商后的块大小，默认 512 */
    int      timeout_sec;          /* 协商后的超时秒数，默认 3 */
    int      has_tsize;            /* 是否协商了 tsize */
    uint64_t tsize;                /* tsize 值：RRQ 为文件大小，WRQ 为客户端声明的大小 */
    int      has_sha;              /* WRQ 是否带了合法的 sha256 摘要 */
    uint8_t  sha[32];              /* WRQ 客户端声明的期望摘要 */
    tftp_opt_t reply[TFTP_MAX_OPTS]; /* 要放进 OACK 的选项对 */
    int        nreply;             /* reply 中有效选项个数 */
} neg_t;

/* 重置会话的超时定时器：下次到期 = 现在 + timeout_ms。 */
static void timer_reset(session_t *s)
{
    s->next_timer_ms = now_ms() + (uint64_t)s->timeout_ms;
}

/* 把 sockaddr_in 格式化成 "ip:port" 字符串，用于日志。 */
static const char *peer_str(const struct sockaddr_in *p, char *buf, size_t cap)
{
    uint32_t ip = ntohl(p->sin_addr.s_addr);
    snprintf(buf, cap, "%u.%u.%u.%u:%u",
             (unsigned)((ip >> 24) & 0xFF), (unsigned)((ip >> 16) & 0xFF),
             (unsigned)((ip >> 8) & 0xFF), (unsigned)(ip & 0xFF),
             (unsigned)ntohs(p->sin_port));
    return buf;
}

/* 用监听套接字向 peer 回一个 ERROR 报文（还没建会话时用）。 */
static void send_error_to(server_ctx_t *ctx, const struct sockaddr_in *peer,
                          uint16_t code, const char *msg)
{
    uint8_t buf[TFTP_ERRMSG_MAX + 8];
    size_t n = 0;

    if (proto_build_error(buf, sizeof buf, code, msg, &n) == 0) {
        udp_sendto(ctx->listen_sock, buf, (int)n, peer);
    }
}

/* 用会话自己的套接字向对端回 ERROR，并把报文存进 txbuf 作为重传缓存。 */
static void session_error(session_t *s, uint16_t code, const char *msg)
{
    size_t n = 0;

    if (proto_build_error(s->txbuf, sizeof s->txbuf, code, msg, &n) == 0) {
        udp_send(s->sock, s->txbuf, (int)n);
        s->txlen = n;
    }
}

/* 构造并发送 ACK，存入 txbuf 作为重传缓存，更新 last_ack，重置定时器。 */
static void session_send_ack(session_t *s, uint16_t block)
{
    size_t n = 0;

    if (proto_build_ack(s->txbuf, sizeof s->txbuf, block, &n) == 0) {
        udp_send(s->sock, s->txbuf, (int)n);
        s->txlen = n;
    }
    s->last_ack = block;
    timer_reset(s);
}

/* 把字符串解析成无符号长整数。要求整个字符串都是数字，成功返回 0。 */
static int parse_num(const char *s, unsigned long *out)
{
    char *end = NULL;
    unsigned long v;

    if (!s || !*s || !out) return -1;
    v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') return -1;   /* 非数字或有多余字符 */
    *out = v;
    return 0;
}

/* 往协商回复数组追加一个选项对，超过上限忽略。 */
static void neg_add(neg_t *neg, const char *name, const char *value)
{
    if (neg->nreply >= TFTP_MAX_OPTS) return;
    snprintf(neg->reply[neg->nreply].name, TFTP_OPT_NAME_MAX, "%s", name);
    snprintf(neg->reply[neg->nreply].value, TFTP_OPT_VAL_MAX, "%s", value);
    neg->nreply++;
}

/*
 * 选项协商：遍历客户端请求的选项，逐个处理 blksize/timeout/tsize/sha256，
 * 把服务端接受的值放进 neg->reply（用于构造 OACK）。
 * is_read=1 表示 RRQ（服务端发文件），0 表示 WRQ（服务端收文件）。
 * netascii=1 时忽略 sha256（文本转换后摘要语义不一致）。
 */
static void negotiate(const tftp_pkt_t *req, int is_read, int netascii,
                      const char *path, uint64_t file_size, neg_t *neg)
{
    int i;

    memset(neg, 0, sizeof *neg);
    neg->blksize = TFTP_DEFAULT_BLKSIZE;
    neg->timeout_sec = TFTP_DEFAULT_TIMEOUT_SEC;

    for (i = 0; i < req->opt_count; i++) {
        const char *name = req->opt[i].name;
        const char *val  = req->opt[i].value;
        unsigned long v;
        char tmp[32];

        /* blksize：合法范围 8..65464，超上限截断到 65464。 */
        if (tftp_stricmp(name, "blksize") == 0) {
            if (parse_num(val, &v) == 0 && v >= TFTP_MIN_BLKSIZE) {
                if (v > TFTP_MAX_BLKSIZE) v = TFTP_MAX_BLKSIZE;
                neg->blksize = (uint16_t)v;
                snprintf(tmp, sizeof tmp, "%lu", v);
                neg_add(neg, "blksize", tmp);
            }
        /* timeout：合法范围 1..255 秒。 */
        } else if (tftp_stricmp(name, "timeout") == 0) {
            if (parse_num(val, &v) == 0 && v >= 1 && v <= TFTP_MAX_TIMEOUT_SEC) {
                neg->timeout_sec = (int)v;
                snprintf(tmp, sizeof tmp, "%lu", v);
                neg_add(neg, "timeout", tmp);
            }
        /* tsize：RRQ 时回真实文件大小；WRQ 时记下客户端声明的大小。 */
        } else if (tftp_stricmp(name, "tsize") == 0) {
            if (is_read) {
                neg->has_tsize = 1;
                neg->tsize = file_size;
                snprintf(tmp, sizeof tmp, "%llu", (unsigned long long)file_size);
                neg_add(neg, "tsize", tmp);
            } else if (parse_num(val, &v) == 0) {
                neg->has_tsize = 1;
                neg->tsize = (uint64_t)v;
                snprintf(tmp, sizeof tmp, "%lu", v);
                neg_add(neg, "tsize", tmp);
            }
        /* sha256：netascii 下忽略；RRQ 时服务端算文件摘要回显；WRQ 时解析客户端摘要。 */
        } else if (tftp_stricmp(name, "sha256") == 0) {
            if (netascii) continue;
            if (is_read) {
                uint8_t dig[32];
                char hex[65];
                if (sha256_file(path, dig, NULL) == 0) {
                    hex_encode(dig, 32, hex, sizeof hex);
                    neg_add(neg, "sha256", hex);
                }
            } else if (strlen(val) == 64 && hex_decode32(val, 64, neg->sha) == 0) {
                neg->has_sha = 1;
                neg_add(neg, "sha256", val);
            }
        }
        /* 未识别选项：按 RFC 2347 直接忽略 */
    }
}

/*
 * RRQ：读取下一块数据并发送 DATA。
 * 发 DATA #1 → 等 ACK #1 → 发 DATA #2 → 等 ACK #2 → ... → 发最后一块 → 等 ACK → 结束
 * 读文件（或 netascii 编码）到 databuf，构造 DATA 存入 txbuf，发送，
 * 更新 last_sent/total_bytes，短包时置 eof_sent，重置定时器。
 * 返回 0 成功，-1 失败（失败时会话已关闭）。
 */
static int session_send_next_data(session_t *s)
{
    uint16_t block = (uint16_t)(s->last_sent + 1);// 这次要发的块号
    size_t n = 0;// 这一块读了多少字节
    size_t out = 0;// 构造出的 DATA 报文总长度

    //检查文件指针
    if (!s->fp) {
        session_error(s, TFTP_ERR_UNDEFINED, "internal error");
        session_close(s->ctx, s, 0, "no file");
        return -1;
    }

    /* 读一块：netascii 用编码器（LF→CR LF 等），octet 用 fread 原样读。 */
    if (s->netascii) {
    //netascii（文本）：用 na_encode_file 读文件并做 LF → CR LF 转换，结果放进 databuf，返回转换后的字节数 n。
        n = na_encode_file(&s->na_enc, s->fp, s->databuf, s->blksize);
    } else {//octet（二进制）
        n = fread(s->databuf, 1, s->blksize, s->fp);
    }
    if (n < s->blksize && ferror(s->fp)) {//检查读文件有没有出错
        session_error(s, TFTP_ERR_UNDEFINED, "read error");
        session_close(s->ctx, s, 0, "read error");
        return -1;
    }
    /* 构造 DATA(block, databuf, n) 到 txbuf。 */
    if (proto_build_data(s->txbuf, sizeof s->txbuf, block,
                         s->databuf, n, &out) < 0) {
        session_error(s, TFTP_ERR_UNDEFINED, "packet build error");
        session_close(s->ctx, s, 0, "packet build error");
        return -1;
    }
    /* 发送 DATA。 */
    if (udp_send(s->sock, s->txbuf, (int)out) < 0) {
        session_close(s->ctx, s, 0, "send failed");
        return -1;
    }

    //更新会话状态
    s->txlen = out;                              /* 重传缓存长度 */
    s->last_sent = block;                        /* 记录已发块号 */
    s->total_bytes += (uint64_t)n;               /* 累计字节 */
    s->retries = 0;                              /* 重置重传计数 */
    if (n < s->blksize) s->eof_sent = 1;         /* 短包 → 最后一块 */
    timer_reset(s);                              /* 重置定时器 */

    if (s->eof_sent) {
        log_msg(LOG_DEBUG, "传输 #%llu 发送最后一块 DATA #%u (%llu 字节)",
                (unsigned long long)s->id, (unsigned)block,
                (unsigned long long)n);
    }
    return 0;
}

/*
 * WRQ 收尾：收到最后一块 DATA 后调用。
 * 补 netascii 残留 CR、flush/关闭文件、SHA-256 校验、rename .part 到正式文件、
 * 回最后一个 ACK、关闭会话。
收完最后一块
   │
补 netascii 残留
   │
flush + 关闭 .part 文件
   │
SHA-256 校验（若启用）
   │
删除旧文件（若允许覆盖）
   │
rename .part → 正式文件
   │
回最后一个 ACK
   │
关闭会话（成功）
 */
static void wrq_finish(server_ctx_t *ctx, session_t *s, uint16_t last_block)
{
    uint8_t digest[32];
    char hex[65];

    if (s->fp) {
        /* netascii：文件以孤立 CR 结尾时补写。 */
        /*
        解码器 na_dec 里如果还有挂起的 CR（pending_cr=1），
        说明文件以孤立 CR 结尾（网络上的 CR NUL 中 CR 收到了但 NUL 还没来，或文件就这么结束）。
        补写一个 \r 到文件，清标志。
        */
        if (s->netascii && s->na_dec.pending_cr) {
            fputc('\r', s->fp);
            s->na_dec.pending_cr = 0;
        }
        /* 刷盘失败 → 磁盘满错误。 */
        /*
        fflush：fwrite 只是写到 stdio 缓冲区，不保证落盘。
        fclose 内部也会 flush，但这里显式 flush 是为了能区分“写盘失败”和“关闭失败”，并在失败时及时处理。
        */
        if (fflush(s->fp) != 0) {
            session_error(s, TFTP_ERR_DISK_FULL, "write failed");
            fclose(s->fp);
            s->fp = NULL;
            remove(s->part_path);
            session_close(ctx, s, 0, "write failed");
            return;
        }
        fclose(s->fp);
        s->fp = NULL;
    }

    /* SHA-256 校验：与客户端声明的摘要比对。 */
    if (s->has_sha) {
        sha256_final(&s->sha, digest);
        hex_encode(digest, 32, hex, sizeof hex);
        if (memcmp(digest, s->sha_expected, 32) != 0) {
            log_msg(LOG_ERROR, "传输 #%llu SHA-256 校验失败，实际 %s",
                    (unsigned long long)s->id, hex);
            session_error(s, TFTP_ERR_UNDEFINED, "sha256 mismatch");
            remove(s->part_path);
            session_close(ctx, s, 0, "sha256 mismatch");
            return;
        }
        log_msg(LOG_INFO, "传输 #%llu SHA-256 校验通过: %s",
                (unsigned long long)s->id, hex);
    }

    /* 允许覆盖则先删旧文件，再把 .part 改名成正式文件。 */
    if (ctx->allow_overwrite) remove(s->path);
    if (rename(s->part_path, s->path) != 0) {
        session_error(s, TFTP_ERR_UNDEFINED, "rename failed");
        remove(s->part_path);
        session_close(ctx, s, 0, "rename failed");
        return;
    }

    /* 回最后一块的 ACK，然后关闭会话（成功）。 */
    session_send_ack(s, last_block);
    session_close(ctx, s, 1, "success");
}

/*
 * WRQ：处理收到的 DATA。
 * 块号正确 → 写盘、算 SHA、回 ACK，短包时 wrq_finish 收尾。
 * 重复块   → 不重复写盘，只重发 ACK。
 * 其他块号 → 回 ERROR 并关闭会话。
 */
static void wrq_handle_data(server_ctx_t *ctx, session_t *s,
                            const tftp_pkt_t *pkt)
{
    if (pkt->block == s->expect_block) {         /* 期望的下一块 */
        /* 首次收到数据时延迟创建 .part 文件。 */
        if (!s->fp) {
            s->fp = fopen(s->part_path, "wb");
            if (!s->fp) {
                session_error(s, errno == ENOSPC ? TFTP_ERR_DISK_FULL
                                                 : TFTP_ERR_ACCESS,
                              "cannot create file");
                session_close(ctx, s, 0, "cannot create file");
                return;
            }
        }
        /* 写盘：netascii 先解码，octet 直接写。 */
        if (s->netascii) {
            uint8_t tmp[TFTP_MAX_BLKSIZE + 1];
            size_t dn = na_decode(&s->na_dec, pkt->data, pkt->len,
                                  tmp, sizeof tmp);
            if (dn > 0 && fwrite(tmp, 1, dn, s->fp) != dn) {//写失败
                session_error(s, TFTP_ERR_DISK_FULL, "write failed");
                session_close(ctx, s, 0, "write failed");
                return;
            }
        } else if (pkt->len > 0 &&
                   fwrite(pkt->data, 1, pkt->len, s->fp) != pkt->len) {
            session_error(s, TFTP_ERR_DISK_FULL, "write failed");
            session_close(ctx, s, 0, "write failed");
            return;
        }
        /* 边收边算 SHA-256（用原始数据）。 */
        if (s->has_sha) sha256_update(&s->sha, pkt->data, pkt->len);

        //更新状态
        s->total_bytes += (uint64_t)pkt->len;
        s->expect_block++;
        s->retries = 0;

        /* 短包即 EOF：先落盘/校验/改名，再回最后一个 ACK。 */
        if (pkt->len < s->blksize) {
            wrq_finish(ctx, s, pkt->block);
        } else {
            session_send_ack(s, pkt->block);
        }
        return;
    }

    if (pkt->block == (uint16_t)(s->expect_block - 1)) {
        /* 重复 DATA：不重复写盘，只重发 ACK。 */
        log_msg(LOG_DEBUG, "传输 #%llu 收到重复 DATA #%u，重发 ACK",
                (unsigned long long)s->id, (unsigned)pkt->block);
        s->retries = 0;
        session_send_ack(s, pkt->block);
        return;
    }

    /* 块号乱序：非法，回 ERROR 并关闭。 */
    session_error(s, TFTP_ERR_ILLEGAL, "unexpected block number");
    session_close(ctx, s, 0, "unexpected block number");
}

/*
 * RRQ 会话收到包：只应是 ACK（或 ERROR）。
 * 握手阶段等 ACK(0)；正常阶段 ACK 匹配 last_sent 就发下一块或结束。
 */
 /*
 收到包
 ├─ 是 ACK？
 │   ├─ 握手阶段（wait_oack_ack=1）？
 │   │   └─ ACK(0) → 握手完成，发第一个 DATA
 │   ├─ ACK 匹配 last_sent（正常确认）？
 │   │   ├─ eof_sent=1 → 最后一块已确认，关闭会话（成功）
 │   │   └─ eof_sent=0 → 发下一块 DATA
 │   └─ 其他 ACK → 重复/旧 ACK，忽略
 ├─ 是 ERROR？ → 对端报错，关闭会话（失败）
 └─ 其他 → 非法报文，回 ERROR 并关闭
 */
static void handle_read_packet(server_ctx_t *ctx, session_t *s,
                               const tftp_pkt_t *pkt)
{
    //收到 ACK
    if (pkt->op == TFTP_OP_ACK) {
        /* 已发 OACK，等 ACK(0) 确认。 */
        if (s->wait_oack_ack) {
            if (pkt->block == 0) {
                s->wait_oack_ack = 0;
                s->retries = 0;
                session_send_next_data(s);      /* 握手完成，发第一个 DATA */
            }
            return;
        }
        /* 正常阶段：ACK 匹配刚发的 DATA。 */
        if (pkt->block == s->last_sent) {
            s->retries = 0;
            if (s->eof_sent) {
                session_close(ctx, s, 1, "success");  /* 最后一块已确认，结束 */
            } else {
                session_send_next_data(s);            /* 发下一块 */
            }
            return;
        }
        /* 重复/旧 ACK：忽略。 */
        log_msg(LOG_DEBUG, "传输 #%llu 忽略重复 ACK #%u（当前 #%u）",
                (unsigned long long)s->id, (unsigned)pkt->block,
                (unsigned)s->last_sent);
        return;
    }

    /* 对端报错：关闭会话。 */
    if (pkt->op == TFTP_OP_ERROR) {
        log_msg(LOG_WARN, "传输 #%llu 对端返回错误 %u: %s",
                (unsigned long long)s->id, (unsigned)pkt->err_code,
                pkt->err_msg);
        session_close(ctx, s, 0, "peer error");
        return;
    }

    /* 其他报文非法。 */
    session_error(s, TFTP_ERR_ILLEGAL, "illegal operation");
    session_close(ctx, s, 0, "illegal operation");
}

/*
 * WRQ 会话收到包：只应是 DATA（或 ERROR）。
 * DATA 交给 wrq_handle_data 处理。
 */
static void handle_write_packet(server_ctx_t *ctx, session_t *s,
                                const tftp_pkt_t *pkt)
{
    //收到 DATA → 交给 wrq_handle_data
    if (pkt->op == TFTP_OP_DATA) {
        wrq_handle_data(ctx, s, pkt);
        return;
    }
    //收到 ERROR → 记日志、关闭会话
    if (pkt->op == TFTP_OP_ERROR) {
        log_msg(LOG_WARN, "传输 #%llu 对端返回错误 %u: %s",
                (unsigned long long)s->id, (unsigned)pkt->err_code,
                pkt->err_msg);
        session_close(ctx, s, 0, "peer error");
        return;
    }
    //第 3 段：其他报文 → 非法，回 ERROR 并关闭
    session_error(s, TFTP_ERR_ILLEGAL, "illegal operation");
    session_close(ctx, s, 0, "illegal operation");
}

/*
 * 会话套接字可读：收一个包、解析、按方向分发。
 * 解析失败回 ERROR 并关闭会话。
 */
void session_on_readable(server_ctx_t *ctx, session_t *s)
{
    uint8_t buf[TFTP_PKT_MAX];
    tftp_pkt_t pkt;
    int n;

    //检查会话是否还活着
    if (!s->active) return;
    //收一个包
    n = udp_recv(s->sock, buf, sizeof buf);      /* 已 connect，只收对端的包 */
    if (n <= 0) return;                          /* 非阻塞无数据 */

    //解析报文
    if (proto_parse(buf, (size_t)n, &pkt) < 0) { /* 畸形报文 */
        session_error(s, TFTP_ERR_ILLEGAL, "malformed packet");
        session_close(ctx, s, 0, "malformed packet");
        return;
    }

    //按方向分发
    if (s->is_read) handle_read_packet(ctx, s, &pkt);   /* RRQ：处理 ACK */
    else            handle_write_packet(ctx, s, &pkt);  /* WRQ：处理 DATA */
}

/*
 * 会话超时检查：到期就重传 txbuf 里缓存的上一包。
 * 连续超时超过 TFTP_MAX_RETRIES 次则放弃会话。
 */
void session_on_timeout(server_ctx_t *ctx, session_t *s)
{
    uint64_t now;

    //检查会话是否活跃、是否到期
    if (!s->active) return;
    now = now_ms();
    if (now < s->next_timer_ms) return;          /* 还没到期 */

    //到期了，重传计数 +1
    s->retries++;

    //超过最大重传次数，放弃
    if (s->retries > TFTP_MAX_RETRIES) {         /* 重传超限，放弃 */
        log_msg(LOG_WARN, "传输 #%llu 超过最大重传次数，放弃",
                (unsigned long long)s->id);
        if (!s->is_read) session_error(s, TFTP_ERR_UNDEFINED, "transfer timeout");
        session_close(ctx, s, 0, "timeout");
        return;
    }

    //没超限，重传上一包
    s->retrans_total++;
    log_msg(LOG_WARN, "传输 #%llu 超时，重传 %d/%d",
            (unsigned long long)s->id, s->retries, TFTP_MAX_RETRIES);
    if (s->txlen > 0) {
        udp_send(s->sock, s->txbuf, (int)s->txlen);  /* 重发上一包 */
    }
    s->next_timer_ms = now + (uint64_t)s->timeout_ms;  /* 重置定时器 */
}

/*
 * 关闭会话：关文件、失败时删 .part、关套接字、释放工位、记日志。
 * ok=1 表示成功结束，ok=0 表示失败。
 */
void session_close(server_ctx_t *ctx, session_t *s, int ok, const char *reason)
{
    char sz[32];
    char rate[32];
    uint64_t elapsed;
    double secs;

    //防重复关闭
    if (!s->active) return;

    //关闭文件
    if (s->fp) {
        fclose(s->fp);
        s->fp = NULL;
    }
    /* WRQ 失败：删掉未完成的 .part 文件。 */
    if (!s->is_read && !ok) remove(s->part_path);

    //关闭套接字、释放工位
    udp_close(s->sock);
    s->sock = SOCK_INVALID;
    s->active = 0;
    if (ctx->n_active > 0) ctx->n_active--;

    /* 统计并记日志：大小、耗时、速率、重传次数、原因。 */
    elapsed = now_ms() - s->start_ms;
    secs = (double)elapsed / 1000.0;
    fmt_size(s->total_bytes, sz, sizeof sz);
    snprintf(rate, sizeof rate, "%.2f MB/s",
             secs > 0.0 ? ((double)s->total_bytes / (1024.0 * 1024.0)) / secs
                        : 0.0);
    log_msg(ok ? LOG_INFO : LOG_WARN,
            "传输 #%llu %s %s: %s, %s, 用时 %.3f s, %s, 重传 %d, 原因: %s",
            (unsigned long long)s->id, s->is_read ? "下载" : "上传",
            s->remote_name, ok ? "成功" : "失败", sz, secs, rate,
            s->retrans_total, reason);
}

/*
 * 处理监听套接字上的新 RRQ/WRQ：
 * 校验模式/文件名 → 查重 → 限并发 → 打开文件/准备 .part → 分配工位 →
 * 建独立套接字并 connect → 协商选项 → 回 OACK 或首包（DATA#1 / ACK(0)）。
 */
void session_handle_request(server_ctx_t *ctx, const struct sockaddr_in *peer,
                            const tftp_pkt_t *req)
{
    char path[TFTP_PATH_MAX];        // 净化后的完整路径
    char part[TFTP_PATH_MAX] = "";   // WRQ 的 .part 临时路径
    char errbuf[128];                // store_sanitize 的错误原因
    char peerbuf[64];                // peer 格式化字符串，日志用
    uint64_t fsize = 0;              // 文件大小
    FILE *fp = NULL;                 // 打开的文件（RRQ 读 / WRQ 先不打开）
    session_t *s = NULL;             // 分配到的工位
    neg_t neg;                       // 选项协商结果
    int is_read;                     // 1=RRQ 下载，0=WRQ 上传
    int netascii;                    // 1=netascii，0=octet
    int i;

    /* 只处理 RRQ/WRQ。 */
    if (req->op != TFTP_OP_RRQ && req->op != TFTP_OP_WRQ) {
        send_error_to(ctx, peer, TFTP_ERR_ILLEGAL, "request expected");
        return;
    }
    is_read = (req->op == TFTP_OP_RRQ);

    /* 模式校验：octet / netascii / mail（不支持）/ 其他。 */
    if (tftp_stricmp(req->mode, "octet") == 0) {
        netascii = 0;
    } else if (tftp_stricmp(req->mode, "netascii") == 0) {
        netascii = 1;
    } else if (tftp_stricmp(req->mode, "mail") == 0) {
        send_error_to(ctx, peer, TFTP_ERR_NO_USER, "mail mode not supported");
        return;
    } else {
        send_error_to(ctx, peer, TFTP_ERR_ILLEGAL, "unsupported mode");
        return;
    }

    /* 文件名净化：只允许落在 root 内。 */
    if (store_sanitize(ctx->root, req->filename, path, sizeof path,
                       errbuf, sizeof errbuf) != 0) {
        log_msg(LOG_WARN, "拒绝非法文件名 '%s': %s", req->filename, errbuf);
        send_error_to(ctx, peer, TFTP_ERR_ACCESS, errbuf);
        return;
    }

    /* 重复请求：同一 peer + 同方向 + 同路径已有会话，重发上次确认包。 */
    /*
    客户端发的 RRQ/WRQ 如果丢了，会超时重发。
    服务端收到同一个请求（同 peer + 同方向 + 同路径），说明是重发，不建新会话，
    而是把已有会话上次发的确认包（OACK/ACK(0)/DATA#1）重发一遍。
    */
    for (i = 0; i < ctx->max_transfers; i++) {
        session_t *d = &ctx->sessions[i];
        if (!d->active || d->is_read != is_read) continue;
        if (d->peer.sin_port != peer->sin_port ||
            d->peer.sin_addr.s_addr != peer->sin_addr.s_addr) continue;
        if (strcmp(d->path, path) != 0) continue;
        log_msg(LOG_INFO, "收到重复请求 %s，重发上一确认包",
                req->filename);
        if (d->txlen > 0) udp_send(d->sock, d->txbuf, (int)d->txlen);
        return;
    }

    /* 并发上限检查。 */
    if (ctx->n_active >= ctx->max_transfers) {
        send_error_to(ctx, peer, TFTP_ERR_UNDEFINED, "server busy");
        return;
    }

    /* 按方向打开文件 / 准备 .part 路径，并做权限/存在性检查。 */
    if (is_read) {//RRQ（下载）
        int r = util_file_size(path, &fsize);
        if (r == -1) {//不存在
            send_error_to(ctx, peer, TFTP_ERR_NOT_FOUND, "file not found");
            return;
        }
        if (r == -2) {//是目录等非普通文件
            send_error_to(ctx, peer, TFTP_ERR_ACCESS, "not a regular file");
            return;
        }
        fp = fopen(path, "rb");
        if (!fp) {//打开失败（权限）→ ERROR(2)
            send_error_to(ctx, peer, TFTP_ERR_ACCESS, "cannot open file");
            return;
        }
    } else {//WRQ（上传）
        int r = util_file_size(path, &fsize);
        if (ctx->read_only) {//--ro 只读模式 → ERROR(2)
            send_error_to(ctx, peer, TFTP_ERR_ACCESS, "server is read-only");
            return;
        }
        if (r == 0 && !ctx->allow_overwrite) {
            //文件已存在且不允许覆盖 → ERROR(6) file already exists。
            send_error_to(ctx, peer, TFTP_ERR_EXISTS, "file already exists");
            return;
        }
        if (r == -2) {
            //是目录 → ERROR(2)。
            send_error_to(ctx, peer, TFTP_ERR_ACCESS, "not a regular file");
            return;
        }
        /* 临时文件名 = 正式路径 + ".part"。 */
        if (snprintf(part, sizeof part, "%s.part", path) >= (int)sizeof part) {
            //生成 .part 临时路径（正式路径 + .part），太长 → ERROR(2)。
            send_error_to(ctx, peer, TFTP_ERR_ACCESS, "path too long");
            return;
        }
    }

    /* 分配一个空闲工位。 */
    /*
    扫描 sessions[] 找第一个 active=0 的工位。
    前面已经检查过 n_active < max_transfers，正常能找到；
    找不到说明状态不一致，回 busy 并关掉已打开的文件。
    */
    for (i = 0; i < ctx->max_transfers; i++) {
        if (!ctx->sessions[i].active) {
            s = &ctx->sessions[i];
            break;
        }
    }
    if (!s) {
        if (fp) fclose(fp);
        send_error_to(ctx, peer, TFTP_ERR_UNDEFINED, "server busy");
        return;
    }

    /* 建会话独立套接字（临时端口 TID），并 connect 对端。 */
    memset(s, 0, sizeof *s);//清空工位所有字段。
    s->sock = udp_open(0, 1);//建 UDP 套接字，端口 0 由系统分配（这就是 TID），非阻塞。
    if (s->sock == SOCK_INVALID) {
        if (fp) fclose(fp);
        send_error_to(ctx, peer, TFTP_ERR_UNDEFINED, "cannot create socket");
        return;
    }
    if (udp_connect(s->sock, peer) != 0) {
        //绑定到客户端地址。之后 udp_recv/udp_send 只和这个对端通信，内核过滤杂包。
        //失败都关文件、回 busy。
        udp_close(s->sock);
        s->sock = SOCK_INVALID;
        if (fp) fclose(fp);
        send_error_to(ctx, peer, TFTP_ERR_UNDEFINED, "cannot connect socket");
        return;
    }

    /* 初始化会话字段。 */
    s->active = 1;
    s->ctx = ctx;
    s->peer = *peer;
    s->id = ++ctx->next_id;
    s->is_read = is_read;
    s->netascii = netascii;
    s->fp = fp;
    s->file_size = fsize;
    s->start_ms = now_ms();
    s->expect_block = 1;
    s->last_sent = 0;
    s->last_ack = 0;
    snprintf(s->path, sizeof s->path, "%s", path);
    snprintf(s->part_path, sizeof s->part_path, "%s", part);
    snprintf(s->remote_name, sizeof s->remote_name, "%s", req->filename);
    na_decoder_init(&s->na_dec);
    na_encoder_init(&s->na_enc);
    sha256_init(&s->sha);
    ctx->n_active++;

    /* 选项协商，应用结果到会话。 */
    negotiate(req, is_read, netascii, path, fsize, &neg);
    s->blksize = neg.blksize;
    s->timeout_ms = neg.timeout_sec * 1000;
    s->has_sha = neg.has_sha;
    if (s->has_sha) memcpy(s->sha_expected, neg.sha, 32);
    if (!is_read && neg.has_tsize) s->file_size = neg.tsize;

    log_msg(LOG_INFO, "收到来自 %s 的%s请求: %s (模式: %s, blksize=%u, timeout=%d)",
            peer_str(peer, peerbuf, sizeof peerbuf),
            is_read ? "读" : "写", req->filename,
            netascii ? "netascii" : "octet", (unsigned)s->blksize,
            neg.timeout_sec);

    /* 回首个包：有选项回 OACK，否则 RRQ 直接发 DATA#1、WRQ 回 ACK(0)。 */
    if (is_read) {//rrq
        if (neg.nreply > 0) {
            size_t out = 0;
            if (proto_build_oack(s->txbuf, sizeof s->txbuf, neg.reply,
                                 neg.nreply, &out) == 0) {
                udp_send(s->sock, s->txbuf, (int)out);
                s->txlen = out;
                s->wait_oack_ack = 1;            /* 等客户端 ACK(0) */
            }
        } else {
            session_send_next_data(s);           /* 无选项，直接发 DATA#1 */
        }
    } else {//wrq
        if (neg.nreply > 0) {
            size_t out = 0;
            if (proto_build_oack(s->txbuf, sizeof s->txbuf, neg.reply,
                                 neg.nreply, &out) == 0) {
                udp_send(s->sock, s->txbuf, (int)out);
                s->txlen = out;
            }
        } else {
            session_send_ack(s, 0);              /* 无选项，回 ACK(0) */
        }
    }
    timer_reset(s);
}