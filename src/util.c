/*
 * util.c - 日志、时间、SHA-256、netascii 与文件辅助
 */
#include "util.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#  include <windows.h>
#  include <sys/stat.h>
typedef struct _stat tftp_stat_t;
#  define tftp_stat _stat
#  define TFTP_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#  define TFTP_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#else
#  include <sys/stat.h>
#  include <sys/time.h>
#  include <unistd.h>
typedef struct stat tftp_stat_t;
#  define tftp_stat stat
#  define TFTP_ISDIR(m) S_ISDIR(m)
#  define TFTP_ISREG(m) S_ISREG(m)
#endif

/* ---------------- 控制台 ---------------- */
//初始化控制台。Windows 下把输出代码页设为 UTF-8（SetConsoleOutputCP(CP_UTF8)），避免中文日志乱码；POSIX 下空操作。
void console_init(void)
{
#ifdef _WIN32
    /* 源码与日志均为 UTF-8，把控制台代码页切到 UTF-8 避免中文乱码 */
    SetConsoleOutputCP(CP_UTF8);
#endif
}

/* ---------------- 时间 ---------------- */
//返回当前时间的毫秒数（uint64_t）。
uint64_t now_ms(void)
{
#ifdef _WIN32
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000ULL)
           - 11644473600000ULL;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
#endif
}

//休眠指定毫秒。
void ms_sleep(int ms)
{
    if (ms <= 0) return;
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    usleep((useconds_t)ms * 1000);
#endif
}

/* ---------------- 日志 ---------------- */
static int   g_log_level = LOG_INFO;
static FILE *g_log_file  = NULL;

//设置全局日志阈值
void log_set_level(int level)
{
    g_log_level = level;
}

//以追加模式打开日志文件。
int log_open(const char *path)
{
    if (!path || !*path) return 0;
    g_log_file = fopen(path, "a");//"a"：模式字符串，append（追加）。
    return g_log_file ? 0 : -1;
}

//关闭日志文件并置空句柄。
void log_close(void)
{
    if (g_log_file) {
        fclose(g_log_file);
        g_log_file = NULL;
    }
}

//把日志级别整数转成字符串标签 "DEBUG"/"INFO"/"WARN"/"ERROR"，越界时钳到 0..3。
static const char *level_tag(int lv)
{
    static const char *TAG[] = { "DEBUG", "INFO", "WARN", "ERROR" };
    if (lv < 0) lv = 0;
    if (lv > 3) lv = 3;
    return TAG[lv];
}

//核心日志函数。
void log_msg(int level, const char *fmt, ...)
{
    //把可变参数格式化成字符串
    char msg[1024];
    va_list ap;
    time_t t;
    struct tm tmv;

    if (level < g_log_level) return;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    //取当前时间
    t = time(NULL);
#ifdef _WIN32
    localtime_s(&tmv, &t);
#else
    localtime_r(&t, &tmv);
#endif

    //输出到控制台（stderr）
    fprintf(stderr, "[%04d-%02d-%02d %02d:%02d:%02d] %-5s %s\n",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
            tmv.tm_hour, tmv.tm_min, tmv.tm_sec, level_tag(level), msg);
    fflush(stderr);

    //如果日志文件已打开，再写一份
    if (g_log_file) {
        fprintf(g_log_file, "[%04d-%02d-%02d %02d:%02d:%02d] %-5s %s\n",
                tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
                tmv.tm_hour, tmv.tm_min, tmv.tm_sec, level_tag(level), msg);
        fflush(g_log_file);
    }
}

/* ---------------- SHA-256 ---------------- */
static const uint32_t SHA_K[64] = {
    0x428a2f98,0x71374491,0xb5c0fbcf,0xe9b5dba5,0x3956c25b,0x59f111f1,0x923f82a4,0xab1c5ed5,
    0xd807aa98,0x12835b01,0x243185be,0x550c7dc3,0x72be5d74,0x80deb1fe,0x9bdc06a7,0xc19bf174,
    0xe49b69c1,0xefbe4786,0x0fc19dc6,0x240ca1cc,0x2de92c6f,0x4a7484aa,0x5cb0a9dc,0x76f988da,
    0x983e5152,0xa831c66d,0xb00327c8,0xbf597fc7,0xc6e00bf3,0xd5a79147,0x06ca6351,0x14292967,
    0x27b70a85,0x2e1b2138,0x4d2c6dfc,0x53380d13,0x650a7354,0x766a0abb,0x81c2c92e,0x92722c85,
    0xa2bfe8a1,0xa81a664b,0xc24b8b70,0xc76c51a3,0xd192e819,0xd6990624,0xf40e3585,0x106aa070,
    0x19a4c116,0x1e376c08,0x2748774c,0x34b0bcb5,0x391c0cb3,0x4ed8aa4a,0x5b9cca4f,0x682e6ff3,
    0x748f82ee,0x78a5636f,0x84c87814,0x8cc70208,0x90befffa,0xa4506ceb,0xbef9a3f7,0xc67178f2
};

//32 位循环右移，SHA-256 压缩函数的基础操作。
static uint32_t rotr32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

//处理一个 512 位（64 字节）块：生成消息调度表 w[64]，执行 64 轮压缩，更新 c->h[8]。
static void sha256_block(sha256_ctx *c, const uint8_t *p)
{
    //准备：变量和消息调度表 w[64]
    uint32_t w[64], a, b, cc, d, e, f, g, hh, t1, t2;
    int i;

    //w[0..15]：把 64 字节按大端拼成 16 个字
    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[4*i] << 24) | ((uint32_t)p[4*i+1] << 16) |
               ((uint32_t)p[4*i+2] << 8) | (uint32_t)p[4*i+3];
    }

    /* 扩展 w[16..63]：由前 16 个字推导后 48 个 */
    for (i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    //64 轮压缩：核心循环
    a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3];
    e = c->h[4]; f = c->h[5]; g = c->h[6]; hh = c->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t mj = (a & b) ^ (a & cc) ^ (b & cc);
        t1 = hh + S1 + ch + SHA_K[i] + w[i];
        t2 = S0 + mj;
        hh = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    //把结果加回哈希状态
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += hh;
}

//初始化哈希上下文：h[8] 设为 SHA-256 初始常量，bitlen=0，buflen=0。
void sha256_init(sha256_ctx *c)
{
    c->h[0] = 0x6a09e667; c->h[1] = 0xbb67ae85;
    c->h[2] = 0x3c6ef372; c->h[3] = 0xa54ff53a;
    c->h[4] = 0x510e527f; c->h[5] = 0x9b05688c;
    c->h[6] = 0x1f83d9ab; c->h[7] = 0x5be0cd19;
    c->bitlen = 0;
    c->buflen = 0;
}

//把任意长度、任意次数的数据一段段“喂”进哈希上下文，攒满 64 字节就压缩一块。
void sha256_update(sha256_ctx *c, const void *data, size_t n)
{
    const uint8_t *d = (const uint8_t *)data;
    size_t i;

    for (i = 0; i < n; i++) {
        c->buf[c->buflen++] = d[i];
        if (c->buflen == 64) {
            sha256_block(c, c->buf);
            c->bitlen += 512;
            c->buflen = 0;
        }
    }
}

//收尾：按 SHA-256 规则填充（追加 0x80、补 0、末尾 8 字节写总比特数），压缩最后一个块，把 h[8] 按大端输出为 32 字节摘要。
void sha256_final(sha256_ctx *c, uint8_t out[32])
{
    uint64_t bits = c->bitlen + (uint64_t)c->buflen * 8;
    size_t i;

    c->buf[c->buflen++] = 0x80;
    if (c->buflen > 56) {
        while (c->buflen < 64) c->buf[c->buflen++] = 0;
        sha256_block(c, c->buf);
        c->buflen = 0;
    }
    while (c->buflen < 56) c->buf[c->buflen++] = 0;
    for (i = 0; i < 8; i++) {
        c->buf[56 + i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha256_block(c, c->buf);
    for (i = 0; i < 8; i++) {
        out[4*i]   = (uint8_t)(c->h[i] >> 24);
        out[4*i+1] = (uint8_t)(c->h[i] >> 16);
        out[4*i+2] = (uint8_t)(c->h[i] >> 8);
        out[4*i+3] = (uint8_t)(c->h[i]);
    }
}

//一次性计算一段内存的 SHA-256（内部 init/update/final）。
void sha256_buf(const void *data, size_t n, uint8_t out[32])
{
    sha256_ctx c;
    sha256_init(&c);
    sha256_update(&c, data, n);
    sha256_final(&c, out);
}

//打开文件，用 64 KB 缓冲循环 sha256_update 计算整个文件的摘要；可选通过 size 返回文件字节数。失败返回 -1。
int sha256_file(const char *path, uint8_t out[32], uint64_t *size)
{
    FILE *fp;
    sha256_ctx c;
    uint8_t buf[65536];
    size_t n;
    uint64_t total = 0;

    if (!path || !out) return -1;
    fp = fopen(path, "rb");
    if (!fp) return -1;
    sha256_init(&c);
    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) {
        sha256_update(&c, buf, n);
        total += (uint64_t)n;
    }
    fclose(fp);
    sha256_final(&c, out);
    if (size) *size = total;
    return 0;
}

/* ---------------- 十六进制 ---------------- */

//把 n 字节二进制编码成小写十六进制字符串，写入 out（受 cap 限制，保证 NUL 结尾）。
void hex_encode(const uint8_t *in, size_t n, char *out, size_t cap)
{
    static const char HEX[] = "0123456789abcdef";
    size_t i;

    if (!out || cap == 0) return;
    for (i = 0; i < n && (i * 2 + 2) <= cap; i++) {
        out[i * 2]     = HEX[(in[i] >> 4) & 0x0F];
        out[i * 2 + 1] = HEX[in[i] & 0x0F];
    }
    out[i * 2] = '\0';
}

//单个十六进制字符转数值（0-9/a-f/A-F），非法返回 -1。
static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

//把 64 字符的十六进制串解码成 32 字节；长度必须为 64，含非法字符返回 -1。用于解析 SHA-256 摘要。
int hex_decode32(const char *hex, size_t len, uint8_t out[32])
{
    size_t i;

    if (!hex || !out || len != 64) return -1;
    for (i = 0; i < 32; i++) {
        int hi = hex_val(hex[i * 2]);
        int lo = hex_val(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0) return -1;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    return 0;
}

/* ---------------- 文件 ---------------- */

//取文件大小。返回 0 成功；-1 不存在/stat 失败；-2 存在但不是普通文件（如目录）。可选通过 size 返回字节数。
int util_file_size(const char *path, uint64_t *size)
{
    tftp_stat_t st;

    if (!path) return -1;
    if (tftp_stat(path, &st) != 0) return -1;
    if (!TFTP_ISREG(st.st_mode)) return -2;
    if (size) *size = (uint64_t)st.st_size;
    return 0;
}

//判断路径是否为目录，是返回 1，否则 0。
int util_is_dir(const char *path)
{
    tftp_stat_t st;

    if (!path) return 0;
    if (tftp_stat(path, &st) != 0) return 0;
    return TFTP_ISDIR(st.st_mode) ? 1 : 0;
}

//返回路径中最后一个 / 或 \ 之后的部分（文件名）；无分隔符时返回原串。用于客户端省略本地/远程文件名时取默认名。
const char *base_name(const char *path)
{
    const char *p, *last = NULL;

    if (!path) return "";
    for (p = path; *p; p++) {
        if (*p == '/' || *p == '\\') last = p;
    }
    return last ? last + 1 : path;
}

/* ---------------- netascii ---------------- */
//初始化解码状态：pending_cr=0，after_lf=0。
void na_decoder_init(na_decoder_t *st)
{
    st->pending_cr = 0;
    st->after_lf = 0;
}

/*流式解码 netascii：
CR LF → LF、CR NUL → CR，丢弃文件末尾补的 NUL（靠 after_lf）；
跨块挂起的 CR 存 pending_cr。返回写入 out 的字节数。*/

/*
关键难点：只看到一个 CR 时，无法决定输出什么——

如果后面跟 LF → 这是换行，CR LF 应还原成一个 \n；
如果后面跟 NUL → 这是回车，CR NUL 应还原成一个 \r；
如果后面跟别的 → 这个 CR 是孤立的独立回车，先输出 \r
*/
size_t na_decode(na_decoder_t *st, const uint8_t *in, size_t len,
                 uint8_t *out, size_t cap)
{
    size_t i, n = 0;

    for (i = 0; i < len; i++) {
        uint8_t b = in[i];
        //上一轮挂起了一个 CR
        if (st->pending_cr) {
            st->pending_cr = 0;
            if (b == '\n') {
                if (n < cap) out[n++] = '\n';
                st->after_lf = 1;
                continue;// CR LF → LF
            }
            if (b == 0) {
                if (n < cap) out[n++] = '\r';
                st->after_lf = 0;
                continue;//// CR NUL → C
            }
            if (n < cap) out[n++] = '\r';
        }
        //情况 B：当前字节是 CR
        if (b == '\r') {
            st->pending_cr = 1;
            continue;
        }
        //情况 C：丢弃文件末尾补的 NUL
        if (b == 0 && st->after_lf) {
            /* 发送方在“以换行结尾”的文件末尾补的 NUL，接收方丢弃 */
            st->after_lf = 0;
            continue;
        }
        //情况 D：普通字节
        if (n < cap) out[n++] = b;
        st->after_lf = (b == '\n') ? 1 : 0;
    }
    return n;
}

//初始化编码状态：hold=-1，last_lf=0。
void na_encoder_init(na_encoder_t *st)
{
    st->hold = -1;
    st->last_lf = 0;
}

/*从文件流式编码 netascii：
LF → CR LF、孤立 CR → CR NUL；块尾放不下 LF 时暂存到 hold 下块再发；
EOF 时若文件以 LF 结尾则补一个 NUL。返回本次输出字节数（cap 为上限）。*/

/*
如果 st->hold >= 0（上一块暂存了一个字节）
→ 这是「上一块已决定要发、但块尾空间不够没发出的字节」
，应先把 hold 写进 out、清空 hold，然后回到循环开头继续读新字节。


如果 fgetc(fp) 读到 EOF

如果 st->last_lf 为真（上一个读到的是 LF）
→ 这是「文件以换行结尾」
，应按 RFC 1350 在末尾补一个 NUL(0x00)，再结束本块；
否则
→ 这是「普通文件尾」
，什么都不补，直接结束本块。


如果 读到的是 '\n'

如果 剩余空间 cap - n >= 2
→ 这是「本地换行」，应编码成 CR LF 两个字节原样写出；
如果 剩余空间只剩 1（cap - n == 1）
→ 这是「换行但块尾放不下第二个字节」
，应先写出 CR，把 \n 存进 st->hold，留到下一块开头补发（即上面的 hold 分支）。
（两种情况都要把 st->last_lf 置 1，因为刚处理的是 LF。）


如果 读到的是其他普通字节
→ 这是「普通字符」
，应原样写进 out，并把 st->last_lf 清 0（下个字节即便紧跟 NUL 也不会被误当末尾填充）。
*/
size_t na_encode_file(na_encoder_t *st, FILE *fp, uint8_t *out, size_t cap)
{
    size_t n = 0;

    while (n < cap) {
        int c;
        if (st->hold >= 0) {// 有暂存字节，优先发它
            out[n++] = (uint8_t)st->hold;
            st->hold = -1;
            continue;
        }
        c = fgetc(fp);
        if (c == EOF) {
            /* 本地文件以换行结束时，按 RFC 1350 在末尾补一个 NUL */
            if (st->last_lf) {
                out[n++] = 0;
                st->last_lf = 0;
            }
            break;
        }
        if (c == '\n') {// LF → CR LF
            st->last_lf = 1;
            if (cap - n >= 2) {
                out[n++] = '\r';
                out[n++] = '\n';
            } else {
                out[n++] = '\r';
                st->hold = '\n';
            }
        } else {// 普通字节原样输出
            st->last_lf = 0;
            out[n++] = (uint8_t)c;
        }
    }
    return n;
}

/* ---------------- 格式化 ---------------- */

//把字节数格式化成人类可读字符串（B/KB/MB/GB，保留两位小数），返回 buf。用于日志里的传输大小。
const char *fmt_size(uint64_t n, char *buf, size_t cap)
{
    if (!buf || cap == 0) return "";
    if (n < 1024ULL) {
        snprintf(buf, cap, "%llu B", (unsigned long long)n);
    } else if (n < 1024ULL * 1024ULL) {
        snprintf(buf, cap, "%.2f KB", (double)n / 1024.0);
    } else if (n < 1024ULL * 1024ULL * 1024ULL) {
        snprintf(buf, cap, "%.2f MB", (double)n / (1024.0 * 1024.0));
    } else {
        snprintf(buf, cap, "%.2f GB", (double)n / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}
