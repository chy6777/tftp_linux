/*
 * protocol.c - TFTP 报文编解码
 *
 * 所有多字节整数均为网络字节序（大端）；字符串以 '\0' 结尾。
 * 解析函数对输入长度做严格检查，任何截断都返回失败，避免越界。
 */
#include "protocol.h"
#include <stdio.h>
#include <string.h>

/* 从缓冲区读 2 字节大端整数（网络字节序 → 主机值）。
 * p[0] 是高字节，p[1] 是低字节。 
 *p[0] = 0x01
 *p[1] = 0x02
 * 0x0100 | 0x0002→0x0102
 */
static uint16_t get_u16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

/* 把 2 字节大端整数写入缓冲区（主机值 → 网络字节序）。
 * 高字节写 p[0]，低字节写 p[1]。 */
static void put_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFF);
}

/* 把 C 字符串（含结尾 NUL）追加到 buf 的 *off 位置。
 * cap 是 buf 总容量。空间不足返回 -1，成功更新 *off 并返回 0。 */

/*
append_cstr(buf, sizeof buf, &off, "a.txt");   // 文件名
append_cstr(buf, sizeof buf, &off, "octet");   // 模式
偏移:  0  1  2  3  4  5  6  7  8  9 10 11 12 13
内容: ?? ?? 'a' '.' 't' 'x' 't' \0 'o' 'c' 't' 'e' 't' \0
        └操作码┘ └── 文件名 ──┘ └─── 模式 ───┘
off=14
*/
static int append_cstr(uint8_t *buf, size_t cap, size_t *off, const char *s)
{
    size_t n;

    if (!s) return -1;                       /* 空指针拒绝 */
    n = strlen(s) + 1;                       /* 长度含结尾 NUL */
    if (*off + n > cap) return -1;           /* 放不下，拒绝 */
    memcpy(buf + *off, s, n);                /* 拷贝字符串 + NUL */
    *off += n;                               /* 更新写入位置 */
    return 0;
}

/* 从 buf 的 *off 位置读一个 NUL `\0`结尾的字符串到 dst（容量 cap）。
 * 找不到 NUL、或字符串超过 dst 容量，返回 -1；成功更新 *off 并返回 0。 */
static int read_cstr(const uint8_t *buf, size_t len, size_t *off,
                     char *dst, size_t cap)
{
    size_t start = *off;
    size_t i = start;

    while (i < len && buf[i] != 0) i++;      /* 往后找 NUL */
    if (i >= len) return -1;                 /* 缺少结尾 NUL */
    if (i - start >= cap) return -1;         /* 超出本地缓冲上限 */
    if (i > start) memcpy(dst, buf + start, i - start);  /* 拷贝内容（不含 NUL） */
    dst[i - start] = '\0';                   /* 补 NUL */
    *off = i + 1;                            /* 跳过字符串和 NUL */
    return 0;
}

/* 解析选项区：反复读 name/value 对，直到 *off 到达 len。
 * 最多保存 TFTP_MAX_OPTS 个，超出忽略（RFC 2347）。 
 * 报文选项区name1\0 value1\0 name2\0 value2\0 ...
 */
static int parse_options(const uint8_t *buf, size_t len, size_t *off,
                         tftp_pkt_t *pkt)
{
    while (*off < len) {
        char name[TFTP_OPT_NAME_MAX];
        char value[TFTP_OPT_VAL_MAX];

        if (read_cstr(buf, len, off, name, sizeof name) < 0) return -1;   /* 读选项名 */
        if (read_cstr(buf, len, off, value, sizeof value) < 0) return -1; /* 读选项值 */
        if (name[0] == '\0') continue;                                    /* 空名跳过 */
        if (pkt->opt_count < TFTP_MAX_OPTS) {                             /* 未超上限才存 */
            memcpy(pkt->opt[pkt->opt_count].name, name, sizeof name);
            memcpy(pkt->opt[pkt->opt_count].value, value, sizeof value);
            pkt->opt_count++;
        }
        /* 超出上限的选项直接忽略（RFC 2347：不认识的选项必须忽略） */
    }
    return 0;
}

/* 解析一个 TFTP 报文到 pkt。
 * 返回 0 成功，-1 报文非法（截断、未知操作码、字符串缺 NUL 等）。 */
int proto_parse(const uint8_t *buf, size_t len, tftp_pkt_t *pkt)
{
    if (!buf || !pkt || len < 2) return -1;   /* 至少 2 字节操作码 */

    memset(pkt, 0, sizeof *pkt);              /* 先清零，未用字段保持 0/NULL */
    pkt->op = get_u16(buf);                   /* 读操作码 */

    switch (pkt->op) {
    case TFTP_OP_DATA:                        /* DATA：2 操作码 + 2 块号 + 数据 */
        if (len < 4) return -1;               /* 至少 4 字节 */
        pkt->block = get_u16(buf + 2);        /* 块号 */
        pkt->data = buf + 4;                  /* 零拷贝指向数据部分 */
        pkt->len = len - 4;                   /* 数据长度 */
        return 0;

    case TFTP_OP_ACK:                         /* ACK：2 操作码 + 2 块号 */
        if (len < 4) return -1;
        pkt->block = get_u16(buf + 2);
        return 0;

    case TFTP_OP_ERROR: {                     /* ERROR：2 操作码 + 2 错误码 + 错误串 */
        size_t i;
        if (len < 4) return -1;
        pkt->err_code = get_u16(buf + 2);     /* 错误码 */
        /* 从第 4 字节读到 NUL、报文结尾或本地缓冲上限 */
        for (i = 4; i < len && buf[i] != 0 &&
                    (i - 4) < sizeof pkt->err_msg - 1; i++) {
            pkt->err_msg[i - 4] = (char)buf[i];
        }
        pkt->err_msg[i - 4] = '\0';           /* 补 NUL */
        return 0;
    }
    case TFTP_OP_RRQ:
    case TFTP_OP_WRQ: {                       /* 请求：2 操作码 + 文件名 + 模式 + 选项 */
        size_t off = 2;
        if (read_cstr(buf, len, &off, pkt->filename, sizeof pkt->filename) < 0)
            return -1;                        /* 读文件名 */
        if (read_cstr(buf, len, &off, pkt->mode, sizeof pkt->mode) < 0)
            return -1;                        /* 读模式 */
        return parse_options(buf, len, &off, pkt);  /* 解析选项 */
    }

    case TFTP_OP_OACK: {                      /* OACK：2 操作码 + 选项 */
        size_t off = 2;
        return parse_options(buf, len, &off, pkt);
    }

    default:
        return -1;                            /* 未知操作码 */
    }
}

/* 在已解析报文中按名字查找选项值（大小写不敏感）。
 * 找到返回 value 指针，未找到返回 NULL。 */
const char *proto_get_opt(const tftp_pkt_t *pkt, const char *name)
{
    int i;

    if (!pkt || !name) return NULL;
    for (i = 0; i < pkt->opt_count; i++) {
        if (tftp_stricmp(pkt->opt[i].name, name) == 0)  /* 大小写不敏感比较 */
            return pkt->opt[i].value;
    }
    return NULL;
}

/* 构造 RRQ/WRQ 报文：操作码 + 文件名 + 模式 + 若干选项。
 * 返回 0 成功，-1 参数非法或缓冲区不足。 */
int proto_build_req(uint8_t *buf, size_t cap, uint16_t op,
                    const char *filename, const char *mode,
                    const tftp_opt_t *opts, int nopts, size_t *out_len)
{
    size_t off = 0;
    int i;

    if (!buf || !filename || !mode || !out_len || cap < 2) return -1;
    if (op != TFTP_OP_RRQ && op != TFTP_OP_WRQ) return -1;  /* 只允许 RRQ/WRQ */

    put_u16(buf, op);                         /* 写操作码 */
    off = 2;
    if (append_cstr(buf, cap, &off, filename) < 0) return -1;  /* 文件名 */
    if (append_cstr(buf, cap, &off, mode) < 0) return -1;      /* 模式 */
    for (i = 0; i < nopts; i++) {                              /* 选项对 */
        if (!opts) return -1;
        if (append_cstr(buf, cap, &off, opts[i].name) < 0) return -1;
        if (append_cstr(buf, cap, &off, opts[i].value) < 0) return -1;
    }
    *out_len = off;                           /* 输出总长度 */
    return 0;
}

/* 构造 DATA 报文：2 操作码 + 2 块号 + 数据。
 * len 不能超过 TFTP_MAX_BLKSIZE，cap 必须够 4+len。 */
int proto_build_data(uint8_t *buf, size_t cap, uint16_t block,
                     const void *data, size_t len, size_t *out_len)
{
    if (!buf || !out_len || len > TFTP_MAX_BLKSIZE) return -1;
    if (cap < 4 + len) return -1;             /* 缓冲区不够 */

    put_u16(buf, TFTP_OP_DATA);               /* 操作码 */
    put_u16(buf + 2, block);                  /* 块号 */
    if (len) memcpy(buf + 4, data, len);      /* 数据（len=0 不拷贝） */
    *out_len = 4 + len;                       /* 总长度 */
    return 0;
}

/* 构造 ACK 报文：2 操作码 + 2 块号，固定 4 字节。 */
int proto_build_ack(uint8_t *buf, size_t cap, uint16_t block, size_t *out_len)
{
    if (!buf || !out_len || cap < 4) return -1;
    put_u16(buf, TFTP_OP_ACK);
    put_u16(buf + 2, block);
    *out_len = 4;
    return 0;
}

/* 构造 ERROR 报文：2 操作码 + 2 错误码 + 错误消息（NUL 结尾）。 */
int proto_build_error(uint8_t *buf, size_t cap, uint16_t code,
                      const char *msg, size_t *out_len)
{
    size_t off = 4;

    if (!buf || !out_len || !msg || cap < 4) return -1;
    put_u16(buf, TFTP_OP_ERROR);              /* 操作码 */
    put_u16(buf + 2, code);                   /* 错误码 */
    if (append_cstr(buf, cap, &off, msg) < 0) return -1;  /* 错误消息 */
    *out_len = off;
    return 0;
}

/* 构造 OACK 报文：2 操作码 + 若干选项对。 */
int proto_build_oack(uint8_t *buf, size_t cap,
                     const tftp_opt_t *opts, int nopts, size_t *out_len)
{
    size_t off = 0;
    int i;

    if (!buf || !out_len || cap < 2 || nopts < 0) return -1;
    put_u16(buf, TFTP_OP_OACK);               /* 操作码 */
    off = 2;
    for (i = 0; i < nopts; i++) {             /* 选项对 */
        if (!opts) return -1;
        if (append_cstr(buf, cap, &off, opts[i].name) < 0) return -1;
        if (append_cstr(buf, cap, &off, opts[i].value) < 0) return -1;
    }
    *out_len = off;
    return 0;
}

/* 操作码转可读字符串，用于日志。 */
const char *proto_op_name(uint16_t op)
{
    switch (op) {
    case TFTP_OP_RRQ:   return "RRQ";
    case TFTP_OP_WRQ:   return "WRQ";
    case TFTP_OP_DATA:  return "DATA";
    case TFTP_OP_ACK:   return "ACK";
    case TFTP_OP_ERROR: return "ERROR";
    case TFTP_OP_OACK:  return "OACK";
    default:            return "UNKNOWN";
    }
}

/* 错误码转可读字符串，用于日志。 */
const char *proto_err_name(uint16_t code)
{
    switch (code) {
    case TFTP_ERR_UNDEFINED:   return "not defined";
    case TFTP_ERR_NOT_FOUND:   return "file not found";
    case TFTP_ERR_ACCESS:      return "access violation";
    case TFTP_ERR_DISK_FULL:   return "disk full";
    case TFTP_ERR_ILLEGAL:     return "illegal TFTP operation";
    case TFTP_ERR_UNKNOWN_TID: return "unknown transfer ID";
    case TFTP_ERR_EXISTS:      return "file already exists";
    case TFTP_ERR_NO_USER:     return "no such user";
    default:                   return "unknown error";
    }
}