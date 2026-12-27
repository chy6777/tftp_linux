/*
 * util.h - 日志、时间、SHA-256、netascii 转换等基础工具
 */
#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* 日志级别：数值越大输出越少 */
enum log_level {
    LOG_DEBUG = 0,//调试
    LOG_INFO  = 1,//正常信息
    LOG_WARN  = 2,//警告
    LOG_ERROR = 3//错误
};

/* SHA-256 流式上下文（自实现，不依赖第三方库） *///文件可能很大（几 GB），不能整个读进内存再算
typedef struct sha256_ctx {
    uint32_t h[8];      /* 8 个 32 位中间哈希状态 */
    uint64_t bitlen;    /* 已处理的累计比特数 */
    uint8_t  buf[64];   /* 未凑满一个 512 位块的残留字节 */
    size_t   buflen;    /* buf 中当前有效字节数（0..63） */
} sha256_ctx;

/* netascii 解码状态（网络字节 -> 本地文本） *///CR = Carriage Return（回车），LF = Line Feed（换行）

/*

pending_cr：收到一个 CR 时不能立刻输出（不知道后面跟 LF 还是 NUL），置 1 存着。下一字节到来时：
是 LF → 输出 \n（CR LF 还原成换行）
是 NUL → 输出 \r（CR NUL 还原成回车）
其他 → 先补输出 \r，再处理这个字节

after_lf：记住“刚输出的字节是不是 LF”。
netascii 规定文件以换行结尾时发送方补一个 NUL，接收方看到“前一个是 LF、当前是 NUL”就丢弃这个 NUL，不写进文件。*/
typedef struct na_decoder {
    int pending_cr;   /* 上一个收到的是 CR，等下一字节决定怎么处理 */
    int after_lf;     /* 上一个输出的是 LF（用于识别并丢弃文件末尾补的 NUL） */
} na_decoder_t;



/* netascii 编码状态（本地文本 -> 网络字节） */
//netascii 发送侧的流式编码器状态。把本地文本的 LF 编成 CR LF、孤立 CR 编成 CR NUL。同样因为块边界可能把 CR LF 切成两半，需要“暂存”状态。
typedef struct na_encoder {
    int hold;      /* -1 表示无暂存字节，否则为待发送的字节 */
    int last_lf;   /* 上一个输入字节是否为 LF（用于文件末尾补 NUL） */
} na_encoder_t;

/* 控制台与时间 */
void     console_init(void);
uint64_t now_ms(void);
void     ms_sleep(int ms);

/* 日志：path 为 NULL 时只输出到控制台 */
int  log_open(const char *path);
void log_close(void);
void log_set_level(int level);
void log_msg(int level, const char *fmt, ...);

/* SHA-256 */
void sha256_init(sha256_ctx *c);
void sha256_update(sha256_ctx *c, const void *data, size_t n);
void sha256_final(sha256_ctx *c, uint8_t out[32]);
void sha256_buf(const void *data, size_t n, uint8_t out[32]);
int  sha256_file(const char *path, uint8_t out[32], uint64_t *size);

/* 十六进制辅助 */
void hex_encode(const uint8_t *in, size_t n, char *out, size_t cap);
int  hex_decode32(const char *hex, size_t len, uint8_t out[32]);

/* 文件辅助 */
int  util_file_size(const char *path, uint64_t *size);   /* 0 成功，-1 不存在，-2 非普通文件 */
int  util_is_dir(const char *path);
const char *base_name(const char *path);

/* netascii 转换（流式，可跨块） */
void   na_decoder_init(na_decoder_t *st);
size_t na_decode(na_decoder_t *st, const uint8_t *in, size_t len,
                 uint8_t *out, size_t cap);

void   na_encoder_init(na_encoder_t *st);
size_t na_encode_file(na_encoder_t *st, FILE *fp, uint8_t *out, size_t cap);

/* 格式化文件大小，返回传入的 buf */
const char *fmt_size(uint64_t n, char *buf, size_t cap);

#endif /* UTIL_H */
