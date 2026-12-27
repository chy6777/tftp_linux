# TFTP 使用说明

本文档说明服务端与客户端程序在 Linux 下的使用方法。程序位于 `tftp_linux/build/` 目录，命令均在工程根目录下执行。首次使用运行 `make` 编译生成 `build/tftp_server` 和 `build/tftp_cli`（`make test` 编译并运行协议单元测试，`make clean` 清空 `build`）。

> bash 不会在当前目录查找可执行文件，所以下面所有命令都写成 `./build/xxx`。
> Linux 侧的实测结论、后台启动方式与常见坑见 [LINUX.md](./LINUX.md)。

## 一、服务端用法

### 1. 指令格式

```text
./build/tftp_server [选项]
```

服务端是常驻进程，启动后监听 UDP 端口、等待客户端请求，按 `Ctrl+C` 退出。服务端日志同时输出到控制台和日志文件。

### 2. 选项

| 选项 | 说明 | 默认值 |
|---|---|---|
| `--port N` | 监听端口，`1~65535` | `69` |
| `--root DIR` | 服务端根目录（仅可访问目录内的文件） | 当前目录 |
| `--overwrite` | 允许覆盖已存在的文件 | 禁止覆盖 |
| `--ro` | 只读模式，拒绝一切上传 | 可读写 |
| `--max-transfers N` | 最大并发传输数，`1~16` | `16` |
| `--log FILE` | 日志文件路径 | `tftp_server.log` |
| `--no-log` | 不写日志文件 | — |
| `--quiet` | 只输出警告和错误 | 输出全部日志 |
| `--help` | 显示帮助 | — |

### 3. 示例

```bash
# 标准启动：监听 69 端口，根目录为 data/root
sudo ./build/tftp_server --root data/root

# 使用非特权端口（推荐，Linux 上小于 1024 的端口需要 root）
./build/tftp_server --port 6969 --root data/root

# 只读模式，禁止上传
./build/tftp_server --port 6969 --root data/root --ro

# 允许覆盖同名文件，指定日志文件
./build/tftp_server --port 6969 --root data/root --overwrite --log server.log

# 静默模式，适合脚本后台运行
./build/tftp_server --port 6969 --root data/root --quiet
```

启动成功后显示：

```text
[2026-12-14 11:35:02] INFO  TFTP 服务端已启动: 端口 6969, 根目录 data/root, 最大并发 16
[2026-12-14 11:35:02] INFO  按 Ctrl+C 退出
```

每处理一次传输，日志会记录请求来源、文件名、结果、大小、耗时、吞吐率和重传次数：

```text
[2026-12-14 11:36:20] INFO  收到来自 127.0.0.1:53044 的读请求: demo.txt (模式: octet, blksize=512, timeout=3)
[2026-12-14 11:36:20] INFO  传输 #22 下载 demo.txt: 成功, 401 B, 用时 0.000 s, 0.00 MB/s, 重传 0, 原因: success
```

`--root` 指向的目录必须已存在，否则服务端启动即退出，可先 `mkdir -p data/root`。若要把服务端放到后台运行，请用 `setsid nohup ./build/tftp_server ... </dev/null >/tmp/srv.log 2>&1 &`，不要只加 `&` 后在别的终端按 `Ctrl+C`——程序注册了 SIGINT 处理函数，会连带杀掉后台的服务进程。

## 二、客户端用法

客户端程序：`./build/tftp_cli`（服务端需已启动）。

### 1. 指令格式

```text
./build/tftp_cli get <host> <remote-file> [local-file] [选项]
./build/tftp_cli put <host> <local-file> [remote-file] [选项]
./build/tftp_cli --help
```

- `get`：从服务端下载文件。
- `put`：向服务端上传文件。
- `<host>`：服务端 IP 或主机名，例如 `127.0.0.1`。
- `get` 的 `local-file` 省略时，保存为 `remote-file` 的文件名。
- `put` 的 `remote-file` 省略时，使用本地文件名作为服务端文件名。
- 选项可以放在位置参数之后，也可以穿插在位置参数之间。
- 路径一律用 `/`，可执行文件无 `.exe` 后缀。

### 2. 选项

| 选项 | 说明 | 默认值 |
|---|---|---|
| `--port N` | 服务端 UDP 端口，`1~65535` | `69` |
| `--blksize N` | 请求的块大小，`8~65464` | 不主动请求，使用 512 |
| `--timeout N` | 超时秒数，`1~255` | `3` |
| `--netascii` | 使用 netascii 文本模式 | octet 二进制模式 |
| `--no-sha` | 不请求 SHA-256 完整性校验 | octet 模式下请求校验 |
| `--quiet` | 只输出警告和错误 | 输出进度与统计 |
| `--help`, `-h` | 显示帮助 | — |

## 三、完整演示流程

以服务端监听 6969 端口为例，需要开两个终端窗口：

**终端 1（服务端）**：

```bash
cd ~/tftp_linux    # 换成实际工程目录
./build/tftp_server --port 6969 --root data/root
```

**终端 2（客户端）**：

```bash
cd ~/tftp_linux
./build/tftp_cli get 127.0.0.1 demo.txt --port 6969
```

客户端输出：

```text
请求下载 demo.txt -> demo.txt
  下载 100%
[2026-12-14 11:36:20] INFO  SHA-256 校验通过: 7d793037a0760186574b0282f2f435e7c3b3e5e3f9b0...
[2026-12-14 11:36:20] INFO  下载完成: 401 B, 1 块, 重传 0, 用时 0.000 s, 0.00 MB/s
```

同时终端 1 的服务端日志：

```text
[2026-12-14 11:36:20] INFO  收到来自 127.0.0.1:53044 的读请求: demo.txt (模式: octet, blksize=512, timeout=3)
[2026-12-14 11:36:20] INFO  传输 #22 下载 demo.txt: 成功, 401 B, 用时 0.000 s, 0.00 MB/s, 重传 0, 原因: success
```

## 四、客户端示例详解

### 1. 下载文件（get）

```bash
./build/tftp_cli get 127.0.0.1 demo.txt --port 6969
```

从服务端根目录下载 `demo.txt`，省略 `local-file`，保存为当前目录的 `demo.txt`。客户端显示进度百分比，完成后打印块数、重传次数、耗时、吞吐率和 SHA-256 校验结果。

```bash
./build/tftp_cli get 127.0.0.1 demo.txt my_copy.txt --port 6969
```

下载并保存为 `my_copy.txt`（第二个位置参数指定本地文件名）。

```bash
./build/tftp_cli get 127.0.0.1 sub/config.ini backup.ini --port 6969
```

下载服务端根目录下 `sub` 子目录中的文件，保存为 `backup.ini`。注意服务端会拒绝含 `..` 的路径。

### 2. 上传文件（put）

```bash
./build/tftp_cli put 127.0.0.1 myfile.bin --port 6969
```

把本地 `myfile.bin` 上传到服务端根目录，省略 `remote-file`，服务端文件名保持 `myfile.bin`。

```bash
./build/tftp_cli put 127.0.0.1 myfile.bin remote_name.bin --port 6969
```

上传并指定服务端文件名为 `remote_name.bin`（第二个位置参数指定远端文件名）。

```bash
./build/tftp_cli put 127.0.0.1 myfile.bin myfile.bin --port 6969
```

重新上传同名文件：服务端默认**禁止覆盖**，会返回错误 `6: file already exists`；需服务端以 `--overwrite` 启动才能覆盖。

### 3. 指定端口（--port）

```bash
./build/tftp_cli get 127.0.0.1 demo.txt --port 6969
./build/tftp_cli put 127.0.0.1 myfile.bin --port 6969
```

服务端用什么端口启动，客户端就要用同样的 `--port`。服务端以默认 69 端口（需 root）启动时可省略该选项。

### 4. 指定块大小（--blksize）

```bash
./build/tftp_cli get 127.0.0.1 bigfile.bin out.bin --port 6969 --blksize 1468
```

请求 1468 字节块（贴合以太网 MTU，避免 IP 分片），大文件传输比默认 512 字节快约 2 倍。

```bash
./build/tftp_cli get 127.0.0.1 bigfile.bin out.bin --port 6969 --blksize 4096 --timeout 5
```

更大块 + 更长超时，适合丢包较多的网络。取值范围 `8~65464`，超出范围客户端直接报错。

### 5. 指定超时（--timeout）

```bash
./build/tftp_cli get 127.0.0.1 demo.txt --port 6969 --timeout 10
```

把重传超时设为 10 秒（默认 3 秒），适合高延迟链路。超时后客户端自动重发最近报文，最多重传 10 次后放弃。

### 6. 文本模式（--netascii）

```bash
./build/tftp_cli put 127.0.0.1 local_notes.txt notes.txt --netascii --port 6969
./build/tftp_cli get 127.0.0.1 notes.txt local_notes.txt --netascii --port 6969
```

netascii 模式下换行符自动转换（LF ↔ CRLF），适合纯文本文件跨系统传输。注意该模式下不启用 SHA-256 校验（转换会改变字节内容）。二进制文件（图片、压缩包等）不要用此模式。

### 7. 关闭 SHA-256 校验（--no-sha）

```bash
./build/tftp_cli get 127.0.0.1 demo.txt --port 6969 --no-sha
```

不请求 SHA-256 完整性校验选项，传输结果中不显示校验信息。与标准 TFTP 客户端/服务端（如 `curl tftp://…`）互操作时可用。

### 8. 静默模式（--quiet）

```bash
./build/tftp_cli put 127.0.0.1 myfile.bin --quiet --port 6969
```

仅输出警告和错误，不显示进度与统计，适合脚本批量调用。

### 9. 查看帮助（--help）

```bash
./build/tftp_cli --help
```

显示完整的用法、参数说明和选项列表。

### 10. 错误提示示例

```bash
./build/tftp_cli get 127.0.0.1 no_such_file.bin --port 6969
```

```text
[2026-12-14 11:36:24] ERROR 服务端返回错误 1: file not found
```

```bash
./build/tftp_cli get 127.0.0.1 ../../etc/passwd --port 6969
```

```text
[2026-12-14 11:36:24] ERROR 服务端返回错误 2: access violation
```

常见错误码：`1` 文件不存在、`2` 路径非法/越权、`4` 非法报文、`6` 文件已存在（未开覆盖）。

## 五、跨机器访问

服务端绑定本机所有网卡，可在局域网内跨机器访问：

1. 服务端机器上启动服务：`./build/tftp_server --port 6969 --root data/root`
2. 用 `ip addr` 或 `hostname -I` 查看服务端机器的 IPv4 地址，例如 `192.168.1.100`
3. 客户端机器上把主机名换成该 IP：

```bash
./build/tftp_cli get 192.168.1.100 demo.txt --port 6969
```

注意：两台机器需在同一局域网；服务端机器需放行对应 UDP 端口，CentOS/RHEL 用 `sudo firewall-cmd --add-port=6969/udp --permanent && sudo firewall-cmd --reload`，Debian/Ubuntu 用 `sudo ufw allow 6969/udp`；客户端程序依赖本机 libc，跨机使用时建议在目标机上 `make` 编译，而不是直接拷贝可执行文件。
