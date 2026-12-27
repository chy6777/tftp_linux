/*
 * protocol.h - TFTP 报文编解码（纯函数，无全局状态）
 */
#ifndef PROTOCOL_H
#define PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

#include "tftp.h"

/* 解析后的报文；data 指向原始接收缓冲区，零拷贝 */
typedef struct tftp_pkt {
    uint16_t op;                 /* 操作码：RRQ/WRQ/DATA/ACK/ERROR/OACK，所有报文都有 */
    uint16_t block;              /* 块号：DATA 和 ACK 用，1..65535；OACK 的确认是 ACK(0) */
    const uint8_t *data;         /* DATA 的数据部分，零拷贝指向原始接收缓冲区 buf+4 */
    size_t   len;                /* DATA 数据部分的字节数，0 表示 EOF 短包 */

    uint16_t err_code;           /* ERROR 报文的错误码（0..7） */
    char     err_msg[TFTP_ERRMSG_MAX];   /* ERROR 报文的错误文本，NUL 结尾 */

    char     filename[TFTP_NAME_MAX];    /* RRQ/WRQ 的文件名，从报文拷贝进来 */
    char     mode[TFTP_MODE_MAX];        /* RRQ/WRQ 的模式："octet" 或 "netascii" */

    tftp_opt_t opt[TFTP_MAX_OPTS];       /* 选项键值对数组，最多 TFTP_MAX_OPTS(8) 个 */
    int        opt_count;                /* 实际解析到的选项个数，0..TFTP_MAX_OPTS */
} tftp_pkt_t;

/* 返回 0 成功；-1 报文非法（截断、未知操作码、字符串缺 NUL 等） */
int proto_parse(const uint8_t *buf, size_t len, tftp_pkt_t *pkt);

/* 在已解析报文中查找选项，返回 value 指针，未找到返回 NULL */
const char *proto_get_opt(const tftp_pkt_t *pkt, const char *name);

/* 各构造器返回 0 成功，-1 缓冲区不足 */
int proto_build_req(uint8_t *buf, size_t cap, uint16_t op,
                    const char *filename, const char *mode,
                    const tftp_opt_t *opts, int nopts, size_t *out_len);
int proto_build_data(uint8_t *buf, size_t cap, uint16_t block,
                     const void *data, size_t len, size_t *out_len);
int proto_build_ack(uint8_t *buf, size_t cap, uint16_t block, size_t *out_len);
int proto_build_error(uint8_t *buf, size_t cap, uint16_t code,
                      const char *msg, size_t *out_len);
int proto_build_oack(uint8_t *buf, size_t cap,
                     const tftp_opt_t *opts, int nopts, size_t *out_len);

const char *proto_op_name(uint16_t op);
const char *proto_err_name(uint16_t code);

#endif /* PROTOCOL_H */
