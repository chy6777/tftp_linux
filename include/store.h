/*
 * store.h - 服务端文件根目录与路径净化
 */
#ifndef STORE_H
#define STORE_H

#include <stddef.h>

/*
 * 将客户端请求中的文件名净化后拼接到 root 下。
 * 返回 0 成功；-1 非法（空名、绝对路径、盘符、路径穿越、超长等）。
 * err/errcap 用于返回失败原因（可为 NULL）。
 */
int store_sanitize(const char *root, const char *requested,
                   char *out, size_t cap, char *err, size_t errcap);

#endif /* STORE_H */
