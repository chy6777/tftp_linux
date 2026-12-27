/*
 * store.c - 服务端根目录与路径净化
 *
 * 目标：客户端提供的文件名只能落在 root 目录内，防止目录穿越。
 */
#include "store.h"

#include <stdio.h>
#include <string.h>

#include "tftp.h"

//err 为 NULL 或容量为 0 就跳过，否则用 snprintf 写入（保证不越界）。
static void set_err(char *err, size_t cap, const char *msg)
{
    if (!err || cap == 0) return;
    snprintf(err, cap, "%s", msg);
}


//服务端的文件名安全净化函数
int store_sanitize(const char *root, const char *requested,
                   char *out, size_t cap, char *err, size_t errcap)
{
    char clean[TFTP_NAME_MAX];
    size_t co = 0;
    size_t root_len;
    const char *p;
    int n;

    //参数与长度
    if (!root || !requested || !out || cap == 0) {// 指针/容量有效，过
        set_err(err, errcap, "invalid argument");
        return -1;
    }
    if (requested[0] == '\0') {// 不是空串，过
        set_err(err, errcap, "empty file name");
        return -1;
    }
    if (strlen(requested) >= TFTP_NAME_MAX) {//如果文件名长度 ≥ 512，>= 512 为真，return -1 拒绝
        set_err(err, errcap, "file name too long");
        return -1;
    }

    /* 绝对路径、Windows 盘符一律拒绝 */
    //Unix 绝对路径：/etc/passwd
    //Windows 绝对路径：\windows\system32
    if (requested[0] == '/' || requested[0] == '\\') {
        set_err(err, errcap, "absolute path denied");
        return -1;
    }
    //逐字符扫控制字符和冒号
    for (p = requested; *p; p++) {
        unsigned char ch = (unsigned char)*p;
        //// 没有控制字符
        if (ch < 0x20 || ch == 0x7F) {
            set_err(err, errcap, "control character in file name");
            return -1;
        }
        //// 没有冒号
        if (ch == ':') {
            set_err(err, errcap, "drive letter denied");
            return -1;
        }
    }

    /* 逐段处理：跳过 "." 和空段，拒绝 ".."，其余保留为相对子路径 */
    p = requested;
    while (*p) {
        const char *seg;
        size_t seg_len;

        while (*p == '/' || *p == '\\') p++;//跳过连续分隔符
        if (!*p) break;//到尾了，退出
        seg = p;//记住本段起点
        while (*p && *p != '/' && *p != '\\') p++;//找到本段结尾
        seg_len = (size_t)(p - seg);//本段长度
        if (seg_len == 0) continue;//空段跳过
        if (seg_len == 1 && seg[0] == '.') continue;//"." 跳过
        if (seg_len == 2 && seg[0] == '.' && seg[1] == '.') {//".." 拒绝
            set_err(err, errcap, "path traversal denied");
            return -1;
        }
        if (co + seg_len + 2 >= sizeof clean) {//拼进去会不会超
            set_err(err, errcap, "path too long");
            return -1;
        }
        if (co > 0) clean[co++] = '/';//段间补 '/'
        memcpy(clean + co, seg, seg_len);//把这一段拷进 clean
        co += seg_len;
    }

    //空路径检查    
    clean[co] = '\0';
    if (co == 0) {
        set_err(err, errcap, "empty file name");
        return -1;
    }

    //拼接 root 并检查最终长度
    root_len = strlen(root);
    while (root_len > 1 &&
           (root[root_len - 1] == '/' || root[root_len - 1] == '\\')) {
        root_len--;
    }
    n = snprintf(out, cap, "%.*s/%s", (int)root_len, root, clean);
    if (n < 0 || (size_t)n >= cap) {
        set_err(err, errcap, "resulting path too long");
        return -1;
    }
    return 0;
}
