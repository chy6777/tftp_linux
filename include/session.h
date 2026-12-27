/*
 * session.h - 服务端传输会话（停止等待 ARQ 状态机）与服务端上下文
 */
#ifndef SESSION_H
#define SESSION_H

#include <stdio.h>

#include "protocol.h"
#include "tftp.h"
#include "udp.h"
#include "util.h"

typedef struct server_ctx server_ctx_t;

typedef struct session {
    /* ========== 一、会话生命周期 / 身份 ========== */

    /* 工位占用标志。1=该槽位正在服务一个传输，0=空闲可分配。
     * session_handle_request 扫描 sessions[] 找第一个 !active 的槽位；
     * session_close 把它清 0 释放工位。select 主循环也靠它跳过空闲槽。 */
    int      active;
    /* 传输编号，建会话时 s->id = ++ctx->next_id。
     * 单调递增、永不重用，仅用于日志里区分不同传输（“传输 #3 下载成功...”），
     * 不进入任何网络报文。 */
    uint64_t id;                 /* 传输编号，仅用于日志 */
    /* 本传输专用的 UDP 套接字（即 RFC 1350 的 TID，临时端口）。
     * 由 udp_open(0,1) 创建（系统分配端口、非阻塞），再 udp_connect 绑定对端。
     * connect 后内核自动过滤非对端主机/端口的报文，后续用 udp_send/udp_recv。
     * 与 ctx->listen_sock（只收请求）是两个不同的套接字。 */
    sock_t   sock;               /* 本传输独立 UDP 套接字（TID），已 connect 对端 *///传输数据端口
    /* 对端（客户端）地址：IP + 端口。
     * 来自监听套接字上收到 RRQ/WRQ 时的 from 地址，用于 udp_connect 和日志。 */
    struct sockaddr_in peer;
    /* 指回全局服务端上下文，便于在 session_* 函数里访问 root、allow_overwrite、
     * read_only、max_transfers、sessions[]、n_active 等。
     * session_close 时需要它来改 n_active、删 .part 文件等。 */
    server_ctx_t *ctx;

    /* ========== 二、传输方向与协商参数 ========== */

    /* 传输方向：1 = RRQ（服务端读文件、发 DATA，即“下载”）；
     *           0 = WRQ（服务端收 DATA、写文件，即“上传”）。
     * 决定 handle_read_packet / handle_write_packet 走哪条状态机。 */
    int      is_read;            /* 1 = RRQ（服务端发送），0 = WRQ（服务端接收） */
    /* 是否 netascii 模式（RRQ/WRQ 的 mode 字段）。
     * 1 时收/发都要过 na_decoder/na_encoder 做 CR/LF 转换；
     * 0 时 octet 二进制原样传输。 */
    int      netascii;
    /* 协商后的块大小（RFC 2348）。默认 512；
     * 若客户端请求 blksize 且服务端接受，则为协商值（8..65464）。
     * 决定 databuf 每次读写多少、以及“短包即 EOF”的判定阈值。 */
    uint16_t blksize;
     /* 协商后的超时毫秒数（RFC 2349 timeout 选项 * 1000）。默认 3000。
     * 用于 next_timer_ms 的计算和重传判定。 */
    int      timeout_ms;
    /* 当前连续超时次数。每次超时 ++，收到有效包清零；
     * 超过 TFTP_MAX_RETRIES(10) 就放弃会话。 */
    int      retries;
    /* 本次传输累计重传次数（只增不清），仅用于结束时日志统计。 */
    int      retrans_total;

    /* ========== 三、停止等待 ARQ 的块号状态 ========== */
    //rrq为下载wrq为上传
    /* 仅 RRQ 用：已发出 OACK、正在等客户端回 ACK(0)。
     * 为 1 时收到 ACK 只认 block==0，确认后转去发第一个 DATA。 */
    int      wait_oack_ack;      /* RRQ：已发 OACK，等待 ACK(0) */
    /* RRQ 用：最近一次发出的 DATA 块号。
     * 收到 ACK 时与它比较：相等则发下一块（或结束），不等视为重复 ACK 忽略。
     * 超时重传时也靠它知道重发哪块（实际重发的是 txbuf 缓存）。 */
    uint16_t last_sent;          /* 最近一次发送的 DATA 块号 */
    /* WRQ 用：期望收到的下一个 DATA 块号，从 1 开始。
     * 收到 pkt->block == expect_block 才写盘并 ++；
     * 收到 expect_block-1 视为重复 DATA，只重发 ACK 不重复写；
     * 其他块号视为乱序，回 ERROR 关闭。 */
    uint16_t expect_block;       /* WRQ：期望收到的下一个块号 */
     /* WRQ 用：最近一次发出的 ACK 块号。
     * 目前主要用于记录/调试，重复 DATA 时按 pkt->block 重发 ACK。 */
    uint16_t last_ack;           /* WRQ：最近一次发送的 ACK 块号 */
    /* RRQ 用：已发送“短包”（len < blksize，含 0 字节包）作为最后一块。
     * 置 1 后，收到该块 ACK 即认为传输成功，session_close(ok=1)；
     * 不再发新 DATA。 */
    int      eof_sent;           /* 已发送短包（含 0 字节包） *///文件结束标志

    /* ========== 四、统计与定时 ========== */

    /* 本次传输累计有效字节数（RRQ 为已发数据字节，WRQ 为已收数据字节），
     * 用于结束日志的速率/大小统计。 */
    uint64_t total_bytes;

    /* 文件大小：RRQ 为本地文件实际大小（tsize 回显用）；
     * WRQ 为客户端在 tsize 选项里声明的大小（仅作参考/日志）。 */
    uint64_t file_size;

    /* 会话建立时刻（now_ms()），用于计算总耗时。 */
    uint64_t start_ms;

    /* 下一次超时重传的绝对时刻（now_ms() 基准）。
     * 每次发包 timer_reset 设为 now+timeout_ms；
     * 主循环算 select 超时、session_on_timeout 判到期都靠它。 */
    uint64_t next_timer_ms;

    /* ========== 五、文件与路径 ========== */

    /* 打开的文件句柄：RRQ 为 "rb" 读源文件；WRQ 为 "wb" 写 .part 临时文件。
     * 会话结束/失败时关闭。WRQ 首块到达前可能为 NULL（延迟创建）。 */
    FILE    *fp;

    /* 净化后拼到 root 下的目标路径（store_sanitize 的结果）。
     * RRQ 读它；WRQ 最终 rename 成它。 */
    char     path[TFTP_PATH_MAX];

    /* WRQ 专用：path + ".part" 临时文件路径。
     * 先写 .part，校验/写完再 rename 到 path，失败则删除，
     * 避免半截文件污染正式文件。RRQ 时为空。 */
    char     part_path[TFTP_PATH_MAX];

    /* 客户端请求里的原始文件名（未净化），仅用于日志显示。 */
    char     remote_name[TFTP_NAME_MAX];

    /* ========== 六、SHA-256 完整性校验 ========== */

    /* 本次传输是否启用 SHA-256 校验。
     * RRQ：服务端在 OACK 回显摘要，客户端自己比对（服务端不算）；
     * WRQ：客户端在 WRQ 带摘要，服务端边收边算并在此比对。 */
    int      has_sha;

    /* WRQ 用：客户端声明的期望摘要（32 字节）。
     * wrq_finish 时与流式计算出的 digest 做 memcmp。 */
    uint8_t  sha_expected[32];

    /* 流式 SHA-256 上下文：WRQ 对收到的每个 DATA 调 sha256_update；
     * RRQ 时服务端不计算，此字段闲置。 */
    sha256_ctx sha;

    /* ========== 七、netascii 流式转换状态 ========== */

    /* 解码器状态（网络字节 -> 本地文本），WRQ 收数据时用。
     * 处理跨块的 pending_cr、文件末尾补的 NUL 等。 */
    na_decoder_t na_dec;

    /* 编码器状态（本地文本 -> 网络字节），RRQ 发数据时用。
     * 处理跨块的 hold 字节、末尾补 NUL 等。 */
    na_encoder_t na_enc;

    /* ========== 八、收发缓冲区 ========== */

    /* 数据区：RRQ 从文件读出的原始数据、WRQ 待写盘的接收数据暂存。
     * 大小 TFTP_MAX_BLKSIZE(65464)，够放最大协商块。 */
    uint8_t  databuf[TFTP_MAX_BLKSIZE];

    /* 发送缓存：最近一次发出的完整报文（OACK/DATA/ACK/ERROR）。
     * 超时重传时直接 udp_send(txbuf, txlen)，无需重新构造；
     * 收到重复请求时也重发它。大小 TFTP_PKT_MAX(65468)=4+最大块。 */
    uint8_t  txbuf[TFTP_PKT_MAX];

    /* txbuf 中有效报文的长度（重传时用）。 */
    size_t   txlen;
} session_t;

struct server_ctx {
/* 监听套接字：绑定在 --port（默认 69）上的主 UDP 套接字。
     * 只负责接收新的 RRQ/WRQ 请求；收到后为每个传输另开临时套接字（TID），
     * 实际数据传输不走这个套接字。由 udp_open(port, 1) 创建（非阻塞）。 */
    sock_t   listen_sock;
/* 监听套接字绑定到的本地地址（INADDR_ANY:port）。
    * udp_open 内部 bind 时构造，保留下来便于日志/调试，运行时不参与收发逻辑。 */
    struct sockaddr_in listen_addr;
/* 服务端根目录（--root，默认 "."）。
     * 客户端请求的文件名经 store_sanitize() 净化后拼到这个目录下，
     * 保证所有文件读写都被限制在 root 内（防目录穿越）。 */
    char     root[TFTP_PATH_MAX];
/* 是否允许覆盖已存在的文件（--overwrite，默认 0）。
     * WRQ 时：若目标已存在且该值为 0，直接回 ERROR(6) file already exists；
     * 为 1 时先 remove 旧文件再 rename .part 成品。 */
    int      allow_overwrite;
/* 只读模式（--ro，默认 0）。
     * 为 1 时拒绝所有 WRQ 上传请求（回 ERROR(2) access violation），
     * 只允许 RRQ 下载。 */
    int      read_only;
/* 最大并发传输数（--max-transfers，默认 TFTP_MAX_TRANSFERS=16）。
     * 同时决定 sessions[] 数组的可用槽位数：n_active 达到该值时
     * 新请求回 ERROR(0) server busy；也是 select 循环遍历会话的上界。 */
    int      max_transfers;
/* 静默模式（--quiet，默认 0）。
     * 为 1 时日志级别设为 LOG_WARN，只输出警告/错误，不打印 INFO。
     * 在 main 里通过 log_set_level(ctx.quiet ? LOG_WARN : LOG_INFO) 生效。 */
    int      quiet;
/* 会话表：固定大小数组，每个元素是一个进行中的传输（停止等待 ARQ 状态机）。
     * session_t 含独立 UDP 套接字、对端地址、文件句柄、收发缓冲区（约 130 KB/个），
     * 16 个合计约 2 MB，因此整个 server_ctx_t 必须放静态区（main 里 static）。
     * 未使用的槽位 active=0；分配时找第一个 !active 的槽位。 
     active == 0：空工位，可以用
    active == 1：有传输正在这个工位上跑*/
    session_t sessions[TFTP_MAX_TRANSFERS];
/* 当前活跃会话数（sessions[] 中 active=1 的个数）。
     * 新建会话时 ++，session_close 时 --；
     * 与 max_transfers 比较用于拒绝超限请求。 */
    int      n_active;
/* 会话编号生成器（单调递增，永不回绕重用）。
     * 每建一个新会话 s->id = ++ctx->next_id，仅用于日志区分不同传输，
     * 不参与协议逻辑。 */
    uint64_t next_id;
};

/* 处理监听套接字上的新 RRQ/WRQ；非法请求直接回 ERROR，不建立会话 */
void session_handle_request(server_ctx_t *ctx, const struct sockaddr_in *peer,
                            const tftp_pkt_t *req);

/* 会话套接字可读 / 定时器到期 */
void session_on_readable(server_ctx_t *ctx, session_t *s);
void session_on_timeout(server_ctx_t *ctx, session_t *s);

/* 关闭会话；ok=0 时删除未完成的 .part 文件并记录失败原因 */
void session_close(server_ctx_t *ctx, session_t *s, int ok, const char *reason);

#endif /* SESSION_H */
