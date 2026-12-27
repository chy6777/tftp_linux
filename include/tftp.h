/*
 * tftp.h - TFTP (RFC 1350 / RFC 2347 / RFC 2348 / RFC 2349) 公共常量与类型
 */
#ifndef TFTP_H
#define TFTP_H

#include <stddef.h>
#include <stdint.h>

/* 协议默认端口与传输参数 */
#define TFTP_PORT                 69        /* TFTP 标准服务端口（RFC 1350） */
#define TFTP_DEFAULT_BLKSIZE      512       /* 默认块大小（RFC 1350），未协商或协商失败时回退到它 */
#define TFTP_MIN_BLKSIZE          8         /* blksize 选项允许的最小值（RFC 2348 规定下限） */
#define TFTP_MAX_BLKSIZE          65464     /* blksize 选项允许的最大值（RFC 2348 上限） */
#define TFTP_DEFAULT_TIMEOUT_SEC  3         /* 默认超时秒数，未协商 timeout 选项时使用 */
#define TFTP_MAX_TIMEOUT_SEC      255       /* timeout 选项允许的最大秒数（1 字节能表示的上限） */
#define TFTP_MAX_RETRIES          10        /* 连续超时重传次数上限，超过则放弃该传输 */
#define TFTP_MAX_TRANSFERS        16        /* 服务端最大并发传输数，决定 sessions[] 数组大小 */

/* 报文与解析缓冲区上限 */
#define TFTP_NAME_MAX             512       /* 客户端请求文件名的最大长度（tftp_pkt_t.filename） */
#define TFTP_MODE_MAX             16        /* 模式字符串最大长度（"octet"/"netascii"，含 NUL） */
#define TFTP_OPT_NAME_MAX         32        /* 选项名最大长度（如 "blksize"、"timeout"） */
#define TFTP_OPT_VAL_MAX          256       /* 选项值最大长度（sha256 摘要 64 字符、tsize 大数字都够） */
#define TFTP_MAX_OPTS             8         /* 最多解析/保存的选项个数，超出的按 RFC 2347 忽略 */
#define TFTP_ERRMSG_MAX           256       /* ERROR 报文中错误消息的最大长度 */
#define TFTP_PATH_MAX             512       /* 服务端净化后拼上 root 的完整路径最大长度 */
#define TFTP_PKT_MAX              (4 + TFTP_MAX_BLKSIZE)  /* 最大报文长度 = 4 字节头 + 最大数据块 */

enum tftp_opcode {
    TFTP_OP_RRQ   = 1,   // 读请求（下载）
    TFTP_OP_WRQ   = 2,   // 写请求（上传）
    TFTP_OP_DATA  = 3,   // 数据块
    TFTP_OP_ACK   = 4,   // 确认块
    TFTP_OP_ERROR = 5,   // 错误
    TFTP_OP_OACK  = 6    // 选项确认（RFC 2347）
};

/* 错误码（RFC 1350） */
enum tftp_errcode {
    TFTP_ERR_UNDEFINED  = 0,   // 未定义，需附加说明
    TFTP_ERR_NOT_FOUND  = 1,   // 文件不存在
    TFTP_ERR_ACCESS     = 2,   // 访问违规（权限/只读/目录）
    TFTP_ERR_DISK_FULL  = 3,   // 磁盘满/分配失败
    TFTP_ERR_ILLEGAL    = 4,   // 非法 TFTP 操作
    TFTP_ERR_UNKNOWN_TID= 5,   // 未知传输 ID
    TFTP_ERR_EXISTS     = 6,   // 文件已存在
    TFTP_ERR_NO_USER    = 7    // 无此用户
};

/* 选项键值对 */
typedef struct tftp_opt {
    char name[TFTP_OPT_NAME_MAX];    // 选项名，如 "blksize"
    char value[TFTP_OPT_VAL_MAX];    // 选项值，如 "1468"
} tftp_opt_t;

/* 跨平台字符串比较 */
#ifdef _WIN32
#  include <string.h>
#  define tftp_stricmp _stricmp
#else
#  include <strings.h>
#  define tftp_stricmp strcasecmp
#endif

#endif /* TFTP_H */
