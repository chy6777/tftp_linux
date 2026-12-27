# TFTP 服务端 / 客户端 —— Linux 使用说明

本工程刻意写成 Win/POSIX 双平台，在 Linux 上可直接 `make` 构建。
文中所有命令与结果均来自 2026-12-14 在 CentOS 7 实机（gcc 4.8.5 / glibc 2.17 / GNU Make 3.82 / SELinux Enforcing）的验证，另一台 Debian 13（gcc 14 / glibc 2.41）也复现了同样的构建结论。

> 本说明同样适用于 Windows 工作副本 `../tftp` 与交付副本：三者的 `Makefile` 已统一为 `-std=gnu99`，客户端已统一带上「下载失败删除残留文件」这一处修复。

---

## 一、环境要求

| 项 | 要求 |
|---|---|
| 编译器 | gcc 4.8 及以上（或 clang），需支持 C99/gnu99 |
| 依赖库 | 无第三方库，只用 libc + POSIX socket |
| 构建工具 | GNU Make（`Makefile` 内用 `ifeq ($(OS),Windows_NT)` 区分平台，Linux 侧自动走 `mkdir -p build`、不链 `-lws2_32`、可执行文件无后缀） |
| 端口 | 默认 69 是特权端口，需 root；普通用户请用 `--port 6969` |

## 二、编译与自测

```bash
make                # 产出 build/tftp_server 与 build/tftp_cli
make test           # 编译并运行协议层单元测试 build/test_protocol
make clean          # 清空 build 目录
```

编译选项为 `-std=gnu99 -O2 -Wall -Wextra -Werror`，实测零警告零错误。

**为什么是 `gnu99` 而不是 `c99`**：glibc 在 `__STRICT_ANSI__`（`-std=c99` 会定义它）下不暴露 `usleep`、`useconds_t`、`localtime_r`、`fd_set`、`select` 等符号，叠加 `-Werror` 直接失败。改 `-D_GNU_SOURCE` 也可，但 `-D_POSIX_C_SOURCE=200809L` 不够——glibc 2.17 下 `usleep` 与 `fd_set` 仍不可见。

## 三、启动服务端

```bash
mkdir -p data/root && printf 'hello linux tftp\n' > data/root/demo.txt
setsid nohup ./build/tftp_server --root /绝对路径/data/root --log /tmp/srv69.log </dev/null >/tmp/srv69.console 2>&1 &
echo $! > /tmp/srv69.pid
ss -lunp | grep -w ':69'
```

成功输出：

```text
[2026-12-13 22:50:55] INFO  TFTP 服务端已启动: 端口 69, 根目录 /root/tftpl/data/root, 最大并发 16
[2026-12-13 22:50:55] INFO  按 Ctrl+C 退出
```

停止服务用 `kill $(cat /tmp/srv69.pid)`（走优雅关闭并 flush 日志）。**不要用 Ctrl+C**：`server.c` 注册了 SIGINT 处理函数，显式 handler 会覆盖后台作业继承的 `SIG_IGN`，即使用 `&` 起在后台也照样被终端的 Ctrl+C 杀掉。

## 四、客户端用法

完整用法模板（尖括号为必填占位，方括号为可省）：

```bash
./build/tftp_cli get <host> <remote-file> [local-file] --port <N> --blksize <N> --timeout <N> --netascii --no-sha --quiet
./build/tftp_cli put <host> <local-file> [remote-file] --port <N> --blksize <N> --timeout <N> --netascii --no-sha --quiet
```

服务端完整用法模板（`--ro` 与 `--overwrite`、`--log` 与 `--no-log` 语义互斥，实际只能二选一）：

```bash
./build/tftp_server --port <N> --root <DIR> --overwrite --ro --max-transfers <N> --log <FILE> --no-log --quiet
```

实例化后的样子：

```bash
./build/tftp_cli get 127.0.0.1 demo.txt /tmp/out.txt --port 69 --blksize 1468 --timeout 5 --netascii --no-sha --quiet
./build/tftp_cli put 127.0.0.1 /tmp/big.bin big.bin --port 69 --blksize 1468 --timeout 5 --netascii --no-sha --quiet
./build/tftp_server --port 69 --root /root/tftpl/data/root --overwrite --max-transfers 16 --log /tmp/srv69.log
```

选项可以放在位置参数之后，也可以穿插其间。帮助信息：客户端支持 `--help` 与 `-h`（`-h` 须作为第一个参数），服务端只认 `--help`。

下载（推荐写法，保留 SHA-256 校验与统计输出）：

```bash
./build/tftp_cli get 127.0.0.1 demo.txt /tmp/out.txt --port 69 --blksize 1468 --timeout 5
```

上传（服务端需带 `--overwrite` 才能覆盖同名文件）：

```bash
./build/tftp_cli put 127.0.0.1 /tmp/big.bin big.bin --port 69 --blksize 1468 --timeout 5
```

校验传输结果：

```bash
sha256sum data/root/big.bin /tmp/big.bin
tail -20 /tmp/srv69.log
```

## 五、选项速查

### 服务端 `tftp_server`

| 选项 | 含义 | 默认值 / 范围 |
|---|---|---|
| `--port N` | 监听 UDP 端口 | `69`，合法 `1~65535`；`<1024` 需 root |
| `--root DIR` | 虚拟根目录，远端路径相对它解析并净化 | 当前目录；目录必须已存在，否则启动即退出 |
| `--overwrite` | 允许 WRQ 覆盖已存在文件 | 默认禁止，冲突回 `ERROR 6 file already exists` |
| `--ro` | 只读模式，拒绝一切上传 | 默认可读写；与 `--overwrite` 互斥语义 |
| `--max-transfers N` | 会话表容量（并发传输数） | `16`，合法 `1~16` |
| `--log FILE` | 日志文件路径 | `tftp_server.log`，日志同时进控制台 |
| `--no-log` | 不写日志文件 | 与 `--log` 互斥 |
| `--quiet` | 只输出 WARN/ERROR | 默认输出全部 INFO |
| `--help` | 显示帮助 | — |

### 客户端 `tftp_cli`

| 选项 | 含义 | 默认值 / 范围 |
|---|---|---|
| `--port N` | 服务端端口，须与服务端一致 | `69` |
| `--blksize N` | 在 RRQ/WRQ 中携带 `blksize` 选项（RFC 2348） | 不主动请求（按 512），合法 `8~65464` |
| `--timeout N` | 等待对端报文的超时秒数（RFC 2349），超时重发最后一个报文，最多重传 10 次 | `3`，合法 `1~255` |
| `--netascii` | 改用 netascii 模式，做 LF↔CRLF 转换 | 默认 `octet`；传二进制切勿使用 |
| `--no-sha` | 不携带自研的 SHA-256 完整性校验选项 | 默认携带 |
| `--quiet` | 只输出警告与错误 | 默认打印进度与统计 |
| `--help` / `-h` | 显示帮助 | — |

`--blksize 1468` 的依据：以太网 MTU 1500 − IP 头 20 − UDP 头 8 − TFTP 头 4 = 1468，单包不分片。

## 六、实测结果（CentOS 7，2026-12-14）

| # | 用例 | 实测结果 |
|---|---|---|
| 1 | `make`（gcc 4.8.5，`-Wall -Wextra -Werror`） | 零警告产出 2 个 ELF |
| 2 | `./build/test_protocol` | 全部通过 |
| 3 | 特权端口 69 启动 | 监听成功 |
| 4 | RRQ 下载 17 B | SHA-256 一致，1 块，重传 0 |
| 5 | WRQ 上传 5 MB，`--blksize 1428` | 3672 块，51.02 MB/s，摘要一致 |
| 6 | 0 字节文件 put + get | 单空数据块表达 EOF，摘要 `e3b0c442…` 一致 |
| 7 | 大小恰为 blksize 整数倍（5712 B @1428） | 5 块，末块为空块，符合 RFC 1350 |
| 8 | 请求不存在的文件 | `ERROR 1 file not found` |
| 9 | 路径穿越 `../../etc/passwd` | `ERROR 2 path traversal denied`，本地不残留空/半截文件 |
| 10 | 默认启动下覆盖同名文件 | `ERROR 6 file already exists` |
| 11 | `--ro` 实例拒绝上传 | `ERROR 2 server is read-only` |
| 12 | 并发 4×5 MB + 1×17 B | 服务端 `传输 #6~#10` 全成功、重传 0，各 6.0~8.3 MB/s，五份副本摘要全等 |
| 13 | `curl tftp://…/5m.bin` 下载 | 服务端 `传输 #11` 成功，26.6 MB/s，摘要一致 |
| 14 | `curl -T` 上传 | 服务端 `传输 #12` 成功落盘且摘要一致；curl 返回 73 |
| 15 | 协商值是否逐会话生效 | 客户端 `--timeout 8` → 日志 `timeout=8`；不带 → `timeout=3`。说明日志该字段记录的是协商结果，curl 请求行的 `blksize=512, timeout=6` 即与第三方客户端协商成功的证据 |
| 16 | 34 MB WRQ + RRQ，`--blksize 512` | 69633 块，越过 65535 发生块号回绕仍正确收尾；上传 27.7 MB/s、下载 24.5 MB/s，重传 0，源/服务端副本/下载回三份 SHA-256 全等（`57a78248…`） |
| 17 | 失败下载的本地残留 | 修复后 GET 失败不再留下 0 字节文件；Linux 与 MinGW 13.2.0 双侧复验 |
| 18 | MinGW 侧同源码复验 | `-std=gnu99 -Wall -Wextra -Werror` 零告警，`test_protocol` 全通过，回环下载内容一致 |

第 13、14 项的细节：CentOS 7 自带 libcurl **7.29** 在拆连接阶段会对未 `connect()` 的 UDP socket 调 `getpeername()`，于是出现 `curl: (73)`（上传）或 `curl: (68)`（出错路径）——数据本身已完整交付并通过服务端 SHA-256 校验，属该版本 curl 的收尾缺陷，不是服务端协议问题；`--tftp-no-options`（7.48 才引入）在此不可用。Windows 侧 curl 8.21.0 双向均干净返回 0。

## 七、常见坑

| 现象 | 原因 | 处理 |
|---|---|---|
| `ERROR 根目录不存在或不是目录` + Exit 1 | `--root` 指向的目录没建，或后台进程 cwd 不是你以为的目录 | 先 `mkdir -p`；后台运行一律写绝对路径 |
| 客户端连续 `等待超时，重传 1/10…` 后失败 | 服务端进程已不在（多为 Ctrl+C 连带杀掉） | `ps -ef \| grep '[t]ftp_server'` 确认；用 `setsid nohup … </dev/null` 起 |
| `tftp_cli: command not found` | bash 不在当前目录找可执行文件 | 写 `./build/tftp_cli` |
| 路径带 `\`、命令带 `.exe` | 那是 Windows 侧写法 | Linux 一律 `/`，无后缀 |
| 非 root 起 69 端口 bind 失败 | 特权端口 | `--port 6969`，客户端同步改 |
| 上传同名文件报 `ERROR 6` | 服务端默认禁止覆盖 | 服务端加 `--overwrite` 重启 |
| 跨机演示收不到包 | 对端防火墙未放行 UDP | 需 `firewall-cmd --add-port=6969/udp`（改对方机器状态，先征得同意） |

## 八、一键回归脚本

把下面内容存为 `run_demo.sh` 并 `bash run_demo.sh`，可一次跑完第 1–13 项。注意两点：脚本自己会 `pkill -x tftp_server` 后重启服务，所以是脱离终端启动的；用例之间要清一次 `data/root`，否则上一轮的产物会触发 `ERROR 6` 让后续上传用例「看起来失败」。

```bash
#!/bin/bash
cd "$(dirname "$0")"
R="$(pwd)/data/root"
mkdir -p "$R"
rm -f "$R"/*.bin "$R"/cli_upload.txt
printf 'hello linux tftp\n' > "$R/demo.txt"
pkill -x tftp_server 2>/dev/null; sleep 1

start() {  # $1=port 其余为附加选项
  setsid nohup ./build/tftp_server --port "$1" --root "$R" --log "/tmp/srv$1.log" "${@:2}" \
    </dev/null >/tmp/srv$1.console 2>&1 &
  echo $! > "/tmp/srv$1.pid"; sleep 1
  ss -lunp | grep -qw ":$1" && echo "[OK] 端口 $1 已监听 pid=$(cat /tmp/srv$1.pid)" || echo "[FAIL] 端口 $1 未监听"
}
start 69
start 6970 --ro

echo; echo "== 1) 下载 =="
./build/tftp_cli get 127.0.0.1 demo.txt /tmp/out.txt --port 69
sha256sum "$R/demo.txt" /tmp/out.txt

echo; echo "== 2) 上传 5MB + blksize 1428 =="
dd if=/dev/urandom of=/tmp/5m.bin bs=1M count=5 status=none
time ./build/tftp_cli put 127.0.0.1 /tmp/5m.bin 5m.bin --port 69 --blksize 1428
sha256sum /tmp/5m.bin "$R/5m.bin"

echo; echo "== 3) 0 字节 =="
: > /tmp/empty.bin
./build/tftp_cli put 127.0.0.1 /tmp/empty.bin empty.bin --port 69
./build/tftp_cli get 127.0.0.1 empty.bin /tmp/empty.out --port 69 && ls -l /tmp/empty.out

echo; echo "== 4) 恰为 blksize 整数倍 =="
dd if=/dev/urandom of=/tmp/exact.bin bs=1428 count=4 status=none
./build/tftp_cli put 127.0.0.1 /tmp/exact.bin exact.bin --port 69 --blksize 1428
sha256sum /tmp/exact.bin "$R/exact.bin"

echo; echo "== 5) 文件不存在 =="
./build/tftp_cli get 127.0.0.1 nosuch.txt /tmp/x --port 69
echo; echo "== 6) 路径穿越（不应留下 /tmp/pw）=="
./build/tftp_cli get 127.0.0.1 ../../etc/passwd /tmp/pw --port 69
ls -l /tmp/pw 2>&1
echo; echo "== 7) 默认禁止覆盖 =="
./build/tftp_cli put 127.0.0.1 /tmp/out.txt demo.txt --port 69
echo; echo "== 8) 只读服务端拒绝上传 =="
./build/tftp_cli put 127.0.0.1 /tmp/out.txt ro_test.txt --port 6970

echo; echo "== 9) 并发 4+1 =="
for i in 1 2 3 4; do ./build/tftp_cli get 127.0.0.1 5m.bin /tmp/c$i --port 69 >/tmp/c$i.out 2>&1 & done
./build/tftp_cli get 127.0.0.1 demo.txt /tmp/c5 --port 69
sleep 5   # 不能用裸 wait：脚本自己起的后台服务端永不退出，会让 wait 永久阻塞
sha256sum "$R/5m.bin" /tmp/c1 /tmp/c2 /tmp/c3 /tmp/c4
sha256sum "$R/demo.txt" /tmp/c5

echo; echo "== 10) curl/libcurl 互操作 =="
curl -S "tftp://127.0.0.1:69/5m.bin" --output /tmp/curl.bin; echo "rc=$?"
sha256sum /tmp/curl.bin "$R/5m.bin"

echo; echo "== 服务端日志 =="
tail -25 /tmp/srv69.log
```

## 九、相关文件

- [README.md](./README.md)：面向 Windows 的完整使用说明（命令带 `.exe` 与 `\`，选项含义与本文一致）
- [Makefile](./Makefile)：跨平台构建分支与 `-Werror` 门禁
- [src/server.c](./src/server.c)、[src/client.c](./src/client.c)：命令行解析在各自的 `usage()` 与参数循环中
