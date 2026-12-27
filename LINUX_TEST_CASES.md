# TFTP Linux 全量测试指令集（服务端 172.20.10.14）

> 环境：CentOS 7 虚机（gcc 4.8.5 / glibc 2.17 / SELinux Enforcing / **firewalld 已 `inactive` + `disabled`**，2026-12-15 复核），工程目录 `/root/tftpl`，服务端地址 **172.20.10.14**。
> 可执行文件一律写绝对路径，**不需要 `cd`**，避免 `cd X && ... &` 把整条链后台化的坑。
> 每条命令都是单行，可直接复制粘贴。

## 验证状态说明（诚实标注）

| 范围 | 状态 |
|---|---|
| 全量 18 项（A1~A10 / B1~B2 / C1~C4） | **2026-12-15 03:34~03:37 已按本文件命令逐条实测通过**，目的地址全程用 172.20.10.14 |
| 组 E 服务端模式与参数校验（E1~E7） | **2026-12-15 07:20 已按本文件命令逐条实测通过**，同样用 172.20.10.14；这一组补的是 A~C 没覆盖的 `--help`/参数校验/`--ro` 与 `--overwrite` 优先级/独立 `--root`/`--no-log`/`--quiet`/`--max-transfers 1` |
| 历史轮次 | 2026-12-14 同套用例已在该虚机跑通（当时目的地址写 127.0.0.1） |
| 目的地址改用 **172.20.10.14** | 2026-12-15 实测：`rc=0`、两端 SHA-256 一致，全部用例均按 `.14` 复验 |
| 网卡路由 | **同机自测**用 172.20.10.14 可通（`ip route get 172.20.10.14` 走 `dev lo`，源地址一致，不触发对端 IP 过滤）。**跨机必须改用 172.20.10.3**：2026-12-15 03:50 复核该虚机 `ens33=172.20.10.3/28`、`ens35=172.20.10.14/28` 两张网卡同网段，`ip route get 172.20.10.2` 回 `dev ens33 src 172.20.10.3` ⇒ 外部客户端拨 `.14` 会因回包源 IP 不符被丢弃（重传 10 次超时）。跨机指令见 [CROSS_MACHINE_TEST.md](./CROSS_MACHINE_TEST.md) |
| C2 curl 上传 | 2026-12-15 实测 `curl rc=0`（12-14 那轮是 73）⇒ 73 **非必现**，判定只看摘要，见 C2 |
| C4 被拒形态（2026-12-15 07:20 由 E7 修正） | 早先写的"服务端静默不回 ACK、客户端重传 10 次后超时"**是推断，不成立**。E7 用 `--max-transfers 1` 打 3 路并发，落败方**同一秒**就打印 `ERROR 服务端返回错误 0: server busy` ⇒ 拒绝是**即时 ERROR 0 回包**；"服务端日志 0 行记录"这点仍然成立（见第十节第 1 条） |
| 组 D 跨机用例 | **2026-12-15 复核 firewalld 已 `inactive` + `disabled`**，UDP 根本不需要放行（原先永久加的 `6971/udp` 规则还在已停用的 zone 配置里，不影响）；D1 本身仍未跑过，跑通前别当结论讲 |

---

## 一、环境准备（清残留，全部通配）

### 1.1 编译与协议层单测

```bash
cd /root/tftpl && make clean && make; echo "rc=$?"
```

```bash
cd /root/tftpl && make test; echo "rc=$?"
```

### 1.2 清除残留日志与临时产物（通配）

想把上一轮日志留档，就用这条（`mv` 到独立目录，新日志从零开始）：

```bash
mkdir -p /tmp/oldsrv && mv /tmp/srv69.log /tmp/srv69.console /tmp/srv6970.log /tmp/srv6970.console /tmp/srv6971.log /tmp/srv6971.console /tmp/oldsrv/ 2>/dev/null; ls /tmp/oldsrv
```

嫌留档多余，直接通配删干净（推荐，截图最干净）：

```bash
rm -f /tmp/srv*.log /tmp/srv*.console /tmp/srv*.pid /tmp/out.txt /tmp/empty.out /tmp/exact.out /tmp/pw /tmp/x /tmp/c1 /tmp/c2 /tmp/c3 /tmp/c4 /tmp/c5 /tmp/curl.bin /tmp/34m.out /tmp/t8 /tmp/ro_get.txt /tmp/e69*.log /tmp/e69*.console /tmp/e_get* /tmp/e_par*; ls /tmp/srv* /tmp/e69* /tmp/out.txt 2>&1
```

### 1.3 清除服务端根目录里的上一轮数据（通配）+ 造本轮输入

```bash
rm -f /root/tftpl/data/root/*.bin /root/tftpl/data/root/*.out /root/tftpl/data/root/curl_up.bin /root/tftpl/data/root/cli_upload.txt; printf 'hello linux tftp\n' > /root/tftpl/data/root/demo.txt; ls -l /root/tftpl/data/root/
```

```bash
dd if=/dev/urandom of=/tmp/5m.bin bs=1M count=5 status=none; dd if=/dev/urandom of=/tmp/exact.bin bs=1428 count=4 status=none; : > /tmp/empty.bin; ls -l /tmp/5m.bin /tmp/exact.bin /tmp/empty.bin
```

**判定依据**：`make` 无 `warning`/`error` 且 `build/` 下产出 `tftp_server`、`tftp_cli`、`test_protocol` 三个 ELF；`make test` 末行 `ALL PASS`、`rc=0`；`data/root` 清理后只剩 `demo.txt`（17 B）。

---

## 二、起服务端（三实例并存，整组测完再关）

三个端口对应三种互斥语义，一次起好，后面所有用例（A~C）都在这三个实例上跑，**中途不重启、不关闭**。六、的组 E 用的是另外六个实例（6972~6977，专测选项本身），与这里的三实例互不影响，可以只跑其中一组。

### 2.1 实例 A：69 特权端口，默认配置（可读写、禁止覆盖）

```bash
setsid nohup /root/tftpl/build/tftp_server --port 69 --root /root/tftpl/data/root --log /tmp/srv69.log </dev/null >/tmp/srv69.console 2>&1 &
```

### 2.2 实例 B：6970 只读模式

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6970 --root /root/tftpl/data/root --ro --log /tmp/srv6970.log </dev/null >/tmp/srv6970.console 2>&1 &
```

### 2.3 实例 C：6971 允许覆盖 + 满并发

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6971 --root /root/tftpl/data/root --overwrite --max-transfers 16 --log /tmp/srv6971.log </dev/null >/tmp/srv6971.console 2>&1 &
```

### 2.4 确认三个实例都在听

```bash
sleep 1; ss -lunp | grep -E ':(69|6970|6971) '; tail -3 /tmp/srv69.console
```

**判定依据**：`ss -lunp` 出现三行 `UNCONN ... *:69 / *:6970 / *:6971` 且各自带 `users:(("tftp_server",pid=...))`；`srv69.console` 里有 `TFTP 服务端已启动: 端口 69, 根目录 /root/tftpl/data/root, 最大并发 16`。69 能 bind 成功本身就证明以 root 占用了 TFTP 标准特权端口。

---

## 三、测试情况组 A —— 69 默认实例（覆盖 A1~A10，全程不用重启服务端）

### A1 RRQ 下载 + blksize/timeout 协商

```bash
/root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/out.txt --port 69 --blksize 1468 --timeout 5; echo "rc=$?"; sha256sum /root/tftpl/data/root/demo.txt /tmp/out.txt
```

**判定依据**：客户端打印 `SHA-256 校验通过` 与 `下载完成: 17 B, 1 块, 重传 0`，`rc=0`；两条 `sha256sum` 摘要**完全相同**——源文件与经 RRQ/DATA/ACK 传输落地的副本逐字节一致，且 17 B < 1468 说明"末块小于 blksize 即 EOF"判定正确；`重传 0` 说明没有靠超时重试蒙对。

### A2 WRQ 上传 5 MB（blksize 1428）

```bash
time /root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/5m.bin 5m.bin --port 69 --blksize 1428; echo "rc=$?"; sha256sum /tmp/5m.bin /root/tftpl/data/root/5m.bin
```

**判定依据**：`rc=0`；`/root/tftpl/data/root/5m.bin` 与源 `/tmp/5m.bin` 摘要一致 ⇒ 3672 个数据块的序号推进、ACK 停等、落盘追加全部正确；块数 = ceil(5242880/1428) = 3672，可与客户端打印的块数核对；`blksize=1428` 能生效本身即 OACK 协商成功。

### A3 0 字节文件（put + get 闭环）

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/empty.bin empty.bin --port 69; echo "put rc=$?"; /root/tftpl/build/tftp_cli get 172.20.10.14 empty.bin /tmp/empty.out --port 69; echo "get rc=$?"; ls -l /tmp/empty.out; sha256sum </dev/null; sha256sum /tmp/empty.out
```

**判定依据**：`put rc=0` 且 `get rc=0`，`ls -l` 显示 **0 字节**，且 `/tmp/empty.out` 的摘要与 `sha256sum </dev/null` 的输出逐字符相同，即空内容的标准值 `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855`。这证明 0 字节文件是用**一个长度为 0 的 DATA 块**表达结束，而不是"一个数据块都没发"——0 长度边界是 RFC 1350 最容易写错的地方，稍有不慎就会被写成"文件不存在"或让对端挂等。

### A4 大小恰为 blksize 整数倍

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/exact.bin exact.bin --port 69 --blksize 1428; echo "rc=$?"; sha256sum /tmp/exact.bin /root/tftpl/data/root/exact.bin
```

**判定依据**：5712 = 1428×4，`rc=0` 且摘要一致。协议上必须**额外补发一个空 DATA 块**（块号 5）对端才知道结束，否则接收方会把 4 个满块当成"还没传完"而一直等。摘要一致 = 补空块逻辑正确、且空块没被误当成 0 长度文件写进目标。

### A5 RRQ 不存在的文件 → ERROR 1

```bash
/root/tftpl/build/tftp_cli get 172.20.10.14 nosuch.txt /tmp/x --port 69; echo "rc=$? (预期非0)"; ls -l /tmp/x 2>&1
```

**判定依据**：客户端回显 `ERROR 1 file not found`、退出码非 0（ERROR 码 1 正是 RFC 1350 规定的 "File not found"）；`ls -l /tmp/x` 报 `No such file or directory` ⇒ **失败下载不会留下 0 字节残留文件**（`client.c` 里 `do_get` 返回非 0 时 `remove(local)` 的修复在此验证）。

### A6 路径穿越 → ERROR 2

```bash
/root/tftpl/build/tftp_cli get 172.20.10.14 ../../etc/passwd /tmp/pw --port 69; echo "rc=$? (预期非0)"; ls -l /tmp/pw 2>&1; grep -c '拒绝非法文件名' /tmp/srv69.log
```

**判定依据**：回显 `ERROR 2 path traversal denied`、非 0 退出码；`/tmp/pw` 不存在（没被写出去）；`/tmp/srv69.log` 里有一行 `WARN 拒绝非法文件名`。三条同时成立才叫防护生效——只看到 ERROR 但本地留了空文件，算半对。

### A7 覆盖保护 → ERROR 6

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/out.txt demo.txt --port 69; echo "rc=$? (预期非0)"; sha256sum /root/tftpl/data/root/demo.txt
```

**判定依据**：`demo.txt` 已存在且实例 A 未开 `--overwrite`，服务端回 `ERROR 6 file already exists`、非 0 退出码；`sha256sum` 仍是原 17 B 内容的摘要（未被 `/tmp/out.txt` 改写）⇒ 冲突检测发生在**落盘之前**，不是先覆盖再报错。对照 A1 的摘要可确认原文件完好。

### A8 并发 4 路 5 MB + 1 路小文件（会话表与 TID 隔离）

```bash
for i in 1 2 3 4; do /root/tftpl/build/tftp_cli get 172.20.10.14 5m.bin /tmp/c$i --port 69 >/tmp/c$i.out 2>&1 & done; /root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/c5 --port 69; sleep 5; sha256sum /root/tftpl/data/root/5m.bin /tmp/c1 /tmp/c2 /tmp/c3 /tmp/c4; sha256sum /root/tftpl/data/root/demo.txt /tmp/c5
```

**判定依据（含 2026-12-15 实测校正）**：`/tmp/c1..c4` 四份摘要**全部等于**服务端 `5m.bin` 的摘要，`/tmp/c5` 等于 `demo.txt` 的摘要 ⇒ 每个会话有独立 TID、独立块号与定时器，并发下没有串包/串状态。再查日志：

```bash
grep -o '传输 #[0-9]*' /tmp/srv69.log | sort -u -t'#' -k2 -n | wc -l; grep '下载 5m.bin: 成功' /tmp/srv69.log | tail -4; grep -c '重传 [1-9]' /tmp/c1.out /tmp/c2.out /tmp/c3.out /tmp/c4.out
```

实测 `grep -c '传输 #'` 回 **13**，但会话只有 **10** 个（编号 #1~#10）——因为 **WRQ 会话会额外多写一行 `传输 #N SHA-256 校验通过`**，`grep -c` 把它重复计了。所以要数会话必须用上面那条 `grep -o ... | sort -u`，别用 `grep -c`；答辩讲并发时别说"13 次传输"。
本轮实测 #6/#7/#8/#10 四条 5 MB 各 6.7~7.6 MB/s、#9 是 17 B，四条 `.out` 里 `重传 [1-9]` 计数全为 **0**，即为通过。
**注意**：这里必须用 `sleep 5`，不能用裸 `wait`——后台服务端永不退出，`wait` 会永久阻塞，现象极像"客户端卡死"。

### A9 与第三方实现互操作（curl/libcurl 下载方向）

```bash
curl -S "tftp://172.20.10.14:69/5m.bin" --output /tmp/curl.bin; echo "rc=$?"; sha256sum /tmp/curl.bin /root/tftpl/data/root/5m.bin
```

**判定依据**：`rc=0` 且两份摘要一致。这是**用 libcurl 独立实现的 TFTP 客户端**（它按 RFC 1350/2348/2349 自己发包）成功从我的服务端取走文件 ⇒ 证明协议实现合规、不是"自家客户端配自家服务端"的闭环自证。这条是整个测试集里最有说服力的一条。

### A10 OACK 协商逐会话生效的证据

```bash
/root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/t8 --port 69 --timeout 8; grep -o 'timeout=[0-9]*' /tmp/srv69.log | sort | uniq -c; grep -o 'blksize=[0-9]*' /tmp/srv69.log | sort | uniq -c
```

**判定依据**：日志里 `timeout=` 同时出现多个不同取值（`3`=客户端默认、`5`=A1 指定、`8`=本条指定、`6`=curl 协商），`blksize=` 出现 `512/1428/1468`。同一服务端对不同客户端记不同值，只能是**每个会话各自完成了 OACK 选项协商**，而不是全局写死常量——答辩被问"选项协商到底生效没有"就贴这条。

---

## 四、测试情况组 B —— 6970 只读实例

（服务端已在 2.2 起好，本组不重复起停）

### B1 `--ro` 拒绝上传 → ERROR 2

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/out.txt ro_test.txt --port 6970; echo "rc=$? (预期非0)"; ls -l /root/tftpl/data/root/ro_test.txt 2>&1
```

**判定依据**：回显 `ERROR 2 server is read-only`、非 0 退出码，且 `data/root/ro_test.txt` 不存在 ⇒ 只读检查在 WRQ 建立会话阶段就拦下，未打开文件、未产生半截数据。

### B2 只读实例仍可下载（正向对照）

```bash
/root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/ro_get.txt --port 6970; echo "rc=$?"; sha256sum /root/tftpl/data/root/demo.txt /tmp/ro_get.txt
```

**判定依据**：`rc=0` 且摘要一致。B1 + B2 合起来才证明 `--ro` 精确地**只禁写、不禁读**，而不是把整个服务关掉——这是"选项语义粒度"的证据。

---

## 五、测试情况组 C —— 6971 允许覆盖实例

（服务端已在 2.3 起好，本组不重复起停）

### C1 `--overwrite` 让同名上传成功（与 A7 形成对照）

> 2026-12-15 那轮用 `/tmp/out.txt`（它本身就是 `demo.txt` 的副本）覆盖，摘要前后都是 `20447139…`，**证明力偏弱**——别人可以说"覆盖没生效也一样"。改用内容明显不同的文件，让摘要和字节数都变。

```bash
printf 'overwrite-allowed-by-6971\n' > /tmp/ovr.txt; sha256sum /root/tftpl/data/root/demo.txt; /root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/ovr.txt demo.txt --port 6971; echo "rc=$?"; sha256sum /root/tftpl/data/root/demo.txt /tmp/ovr.txt; wc -c /root/tftpl/data/root/demo.txt
```

跑完把测试数据还原，免得影响后续用例：

```bash
printf 'hello linux tftp\n' > /root/tftpl/data/root/demo.txt; sha256sum /root/tftpl/data/root/demo.txt
```

**判定依据**：`rc=0`，且 `demo.txt` 的摘要**由 `20447139…`（17 B）变成与 `/tmp/ovr.txt` 相同的值、`wc -c` 从 17 变 28** ⇒ 覆盖确实重写了字节，不只是"允许连接"。同一个 WRQ 在 69 上被 A7 用 `ERROR 6` 拒掉、在 6971 上成功，两条互为反向对照，说明行为完全由 `--overwrite` 开关决定。

### C2 curl/libcurl 上传方向互操作

```bash
rm -f /root/tftpl/data/root/curl_up.bin; curl -S -T /tmp/5m.bin "tftp://172.20.10.14:6971/curl_up.bin"; echo "curl rc=$? (0 或 73 都算通过)"; sha256sum /tmp/5m.bin /root/tftpl/data/root/curl_up.bin
```

**判定依据**：判定只看数据——`curl_up.bin` 已落盘且与源 `/tmp/5m.bin` 摘要一致 ⇒ WRQ 方向的第三方互操作成功。
退出码两轮实测不同，报告按实测写：**2026-12-14 那轮 curl 报 `curl: (73) getpeername() failed with errno 107`，2026-12-15 这轮 `rc=0` 干净通过**，摘要两轮都一致。所以 73 **不是必现**，它源于 CentOS 7 自带 libcurl 7.29 在 `tftp_close()` 里对未 `connect()` 的 UDP socket 调 `getpeername()`（时序相关的收尾缺陷），**不是服务端 bug**。答辩口径：curl 上传成功、摘要一致；现场若抽到 73 就按这句解释，别去改自己的代码。

### C3 34 MB 大文件 + blksize 512：块号 16 位回绕

```bash
dd if=/dev/urandom of=/tmp/34m.bin bs=1M count=34 status=none; /root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/34m.bin 34m.bin --port 6971 --blksize 512; echo "put rc=$?"; /root/tftpl/build/tftp_cli get 172.20.10.14 34m.bin /tmp/34m.out --port 6971 --blksize 512; echo "get rc=$?"; sha256sum /tmp/34m.bin /root/tftpl/data/root/34m.bin /tmp/34m.out
```

**判定依据**：`put rc=0`、`get rc=0`；34 MB @512 B = 69633 块 > 65535，块号必然发生 **16 位回绕**（RFC 1350 规定块号模 65536 递增）。三份摘要（源 / 服务端副本 / 传回本地）**全部相同** ⇒ 收发两侧的块号回绕处理正确、没有把回绕后的 `block==0` 误判成第一块或结束。`重传 0` 则说明没靠重试侥幸成功。跑完记得 `rm -f /root/tftpl/data/root/34m.bin /tmp/34m.bin`，这文件 34 MB 占地方。

### C4 会话表容量边界（2026-12-15 03:36 实测通过）

```bash
mkdir -p /tmp/c4 && for i in $(seq 1 18); do /root/tftpl/build/tftp_cli get 172.20.10.14 5m.bin /tmp/c4/full$i --port 6971 >/tmp/c4/full$i.out 2>&1 & done; sleep 30; ls -l /tmp/c4/full[0-9]* | grep -v '\.out' | wc -l; sha256sum /tmp/c4/full[0-9]* 2>/dev/null | grep -v '\.out' | awk '{print $1}' | sort | uniq -c; grep -c '失败\|ERROR' /tmp/srv6971.log
```

清理（**范围收死在 `/tmp/c4/`，不要用 `/tmp/full*` 这种宽通配**）：
```bash
grep -l '超时\|ERROR' /tmp/c4/*.out; rm -rf /tmp/c4
```

**判定依据（实测）**：18 路并发发起，日志里 6971 实例的会话编号从 #5 一路到 **#20，正好 16 个**（= `--max-transfers 16`），16 份 `/tmp/c4/full*` 摘要**全等于**服务端 `5m.bin` 的 `10bf7c59…`，另有 **2 个客户端进程 `Exit 1`** ⇒ 会话表满时新请求进不来，且**已建立的 16 路一个都没被挤掉或算错**，16 路各 2.0 MB/s 也说明是带宽均分而非串行化。
被拒的 2 路在服务端**没有留下任何 ERROR/会话行**（只有 16 条成功记录）——**日志无痕这点成立**。但本文件早先版本把它描述成"服务端静默不回 ACK、客户端重传 10 次后超时退出"，那是**没抓 `.out` 原文时的推断，实测不成立**：E7 用 `--max-transfers 1` 打 3 路并发，落败方在**同一秒**就打印 `ERROR 服务端返回错误 0: server busy`（`session.c:642` 的并发上限分支 `send_error_to(ctx, peer, TFTP_ERR_UNDEFINED, "server busy")`）。⇒ 正确口径：**表满时即时回 ERROR 0（RFC 1350 "Not defined"）拒绝，只是这条拒绝不写日志**；要引用就照 E7 的实测原文说，别说"重传 10 次超时"。

---

## 六、测试情况组 E —— 服务端模式与参数校验

A~C 只跑了 `--ro`、`--overwrite`、`--max-transfers 16` 三种"用起来的样子"，**没覆盖选项本身的行为**：非法参数会不会拒启、`--ro` 和 `--overwrite` 同时给谁赢、`--root` 换根后沙箱还在不在、`--no-log`/`--quiet` 到底关了什么、`--max-transfers` 是不是真由参数决定。这一组补齐，2026-12-15 07:20 实测。

本组**独立于二、里的三实例**，另起 6972~6977 六个实例；因为最后同样用 `pkill -x tftp_server` 收尾，**跑完 E 组会把 A/B/C 的实例一起停掉**，要继续演示就回二、2.1~2.3 重起。

### E0 本组前置数据

```bash
mkdir -p /root/tftpl/data/root2; printf 'only-in-root2\n' > /root/tftpl/data/root2/iso.txt; printf 'ro-vs-ovr payload\n' > /tmp/e_src.txt; dd if=/dev/urandom of=/root/tftpl/data/root/e4m.bin bs=1M count=4 status=none; ls -l /root/tftpl/data/root2/iso.txt /tmp/e_src.txt /root/tftpl/data/root/e4m.bin
```

`/tmp/e_src.txt` 故意是 **18 B**，与 `demo.txt` 的 17 B 不同，这样 E4 一旦真发生覆盖，摘要和字节数都会变，判定不会被"没生效也一样"蒙过去。

### E1 `--help`：选项面自证

```bash
/root/tftpl/build/tftp_server --help; echo "rc=$?"
```

**判定依据**：`rc=0`，输出 **10 行**、其中 **9 行**以 `--` 开头（`--port / --root / --overwrite / --ro / --max-transfers / --log / --no-log / --quiet / --help`），与 `server.c` 解析分支一一对应 ⇒ 帮助文本没漏选项、也没有"文档写了但代码不认"的假选项。答辩要列服务端能力时直接贴这条的回显。

### E2 非法参数必须拒启

```bash
/root/tftpl/build/tftp_server --port 0; echo "rc=$?"; /root/tftpl/build/tftp_server --port 70000; echo "rc=$?"; /root/tftpl/build/tftp_server --max-transfers 0; echo "rc=$?"; /root/tftpl/build/tftp_server --max-transfers 17; echo "rc=$?"; /root/tftpl/build/tftp_server --bogus; echo "rc=$?"
```

**判定依据（实测）**：五条**全部 `rc=1`**。① ②回 `端口非法: 0` / `端口非法: 70000`（`server.c:75` 判 `v <= 0 || v > 65535`，所以 0 和越界都被拦）；③ ④回 `并发上限应在 1..16 之间`——**上界不是随手写的数，就是编译期的 `TFTP_MAX_TRANSFERS`**，传 17 一样拒；⑤回 `未知参数: --bogus` 并紧跟 usage，证明**未知选项不会被静默忽略**（`else` 分支兜底）。这一条是"参数校验"最硬的证据：写错参数不可能悄悄跑起来。

### E3 `--root` 不存在：干净失败，不留半启动状态

```bash
/root/tftpl/build/tftp_server --port 6980 --root /root/no_such_dir_xyz; echo "rc=$?"; ss -lunp | grep -c ':6980 '
```

**判定依据（实测）**：`rc=1`，回显 `[时间] ERROR 根目录不存在或不是目录: /root/no_such_dir_xyz`，且 `ss` 计数为 **0** ⇒ 根目录校验发生在 `udp_open()` 之前，配置写错不会留下"端口在听但根目录无效"的半启动实例，重试时也不会撞上自己占的端口。
**副作用要知道**：默认日志名是相对 cwd 的 `tftp_server.log`，所以**在 `/root` 下跑这条会生成 `/root/tftp_server.log`**（连启动失败的校验结果都写进去了）——E6a 里看到它就是这条留下的，别误判成 `--no-log` 失效。

### E4 `--ro` + `--overwrite` 同时给：只读赢，且与文件是否存在无关

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6972 --root /root/tftpl/data/root --ro --overwrite --log /tmp/e6972.log </dev/null >/tmp/e6972.console 2>&1 &
```

```bash
sleep 1; /root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/e_src.txt demo.txt --port 6972; echo "rc=$?"; sha256sum /root/tftpl/data/root/demo.txt; wc -c < /root/tftpl/data/root/demo.txt
```

**判定依据（实测）**：客户端回 `ERROR 服务端返回错误 2: server is read-only`、`rc=1`；`demo.txt` 摘要仍是 **`20447139b6e584…`**、`wc -c` 仍是 **17**（源文件是 18 B）⇒ 覆盖没有发生。关键在于**两个互斥开关同时给时的优先级不是"后写的赢"**：`session.c:665` 的 `ctx->read_only` 分支排在 `r == 0 && !ctx->allow_overwrite` 之前，所以只读永远先拦。

换成一个**根本不存在的文件名**，排除"是不是因为已存在才报错"的干扰：

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/e_src.txt brand_new.txt --port 6972; echo "rc=$?"; ls /root/tftpl/data/root/brand_new.txt 2>&1
```

**判定依据**：同样 `ERROR 2 server is read-only`、`rc=1`，且 `brand_new.txt` 报 `No such file or directory` ⇒ 只读拦的是 **WRQ 这个动作本身**，与目标存在与否、与 `--overwrite` 都无关。

### E5 独立 `--root`：换根即换数据域，防护跟着走

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6973 --root /root/tftpl/data/root2 --overwrite --log /tmp/e6973.log </dev/null >/tmp/e6973.console 2>&1 &
```

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6974 --root /root/tftpl/data/root --overwrite --log /tmp/e6974.log </dev/null >/tmp/e6974.console 2>&1 &
```

```bash
sleep 1; /root/tftpl/build/tftp_cli get 172.20.10.14 iso.txt /tmp/e_get_iso --port 6973; echo "rc6973=$?"; /root/tftpl/build/tftp_cli get 172.20.10.14 iso.txt /tmp/e_get_iso2 --port 6974; echo "rc6974=$?"; /root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/e_get_demo --port 6973; echo "rc_demo=$?"
```

**判定依据（实测）**：`rc6973=0`（`iso.txt` 只存在于 root2）、`rc6974=1` 且回 `ERROR 1 file not found`（**同名文件在另一个根目录下就是看不见**）、`rc_demo=1` 同样 `ERROR 1`（`demo.txt` 只在 root）⇒ `--root` 是真的换根，不是"在原根上加白名单"，两个实例的数据域完全隔离。

再验上传落点与路径穿越在换根后是否仍然成立：

```bash
/root/tftpl/build/tftp_cli put 172.20.10.14 /tmp/e_src.txt up_in_root2.txt --port 6973; echo "rc=$?"; ls -l /root/tftpl/data/root2/up_in_root2.txt /root/tftpl/data/root/up_in_root2.txt 2>&1; /root/tftpl/build/tftp_cli get 172.20.10.14 ../../etc/passwd /tmp/e_get_pw --port 6973; echo "trav rc=$?"; grep -c '拒绝非法文件名' /tmp/e6973.log
```

**判定依据（实测）**：上传 `rc=0`，`/root/tftpl/data/root2/up_in_root2.txt` 落地（18 B），而 `/root/tftpl/data/root/up_in_root2.txt` 报 `No such file or directory` ⇒ 写入严格关在该实例的根内；穿越请求 `trav rc=1` 回 `ERROR 2 path traversal denied`，且 `e6973.log` 里 `拒绝非法文件名` 计数为 **1** ⇒ **安全边界跟着 `--root` 走，换了目录不会把沙箱一起换没**。这条和 A6 合起来才是"路径校验对所有实例一致生效"。

### E6 `--no-log` / `--quiet`：关的是文件与级别，不是静音一切

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6975 --root /root/tftpl/data/root --overwrite --no-log </dev/null >/tmp/e6975.console 2>&1 &
```

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6976 --root /root/tftpl/data/root --overwrite --quiet --log /tmp/e6976.log </dev/null >/tmp/e6976.console 2>&1 &
```

```bash
sleep 1; /root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/e_get_nl --port 6975; echo "rc=$?"; /root/tftpl/build/tftp_cli get 172.20.10.14 demo.txt /tmp/e_get_q --port 6976; /root/tftpl/build/tftp_cli get 172.20.10.14 ../../etc/passwd /tmp/e_get_q2 --port 6976; ls -l /tmp/e6975.log 2>&1; tail -1 /tmp/e6975.console; wc -l < /tmp/e6976.log; grep -c '传输 #' /tmp/e6976.log; grep -c 'WARN' /tmp/e6976.log
```

**判定依据（实测）**：
- `--no-log` 侧：**不存在** `/tmp/e6975.log`（`logfile=NULL` 生效），但 `tail -1 /tmp/e6975.console` 仍是 `[时间] INFO 传输 #1 下载 demo.txt: 成功, 17 B, …, 重传 0` ⇒ **`--no-log` 只关"写文件"，不关标准输出**；真要一个字都不出，得自己配 `>/dev/null 2>&1`。这句要说清楚，否则别人以为 `--no-log` 等于静默模式。
- `--quiet` 侧：`e6976.log` 总共 **1 行**、`传输 #` 计数 **0**、`WARN` 计数 **1** ⇒ `log_set_level(ctx.quiet ? LOG_WARN : LOG_INFO)` 把 INFO 全压掉，**但那次路径穿越留下的 `WARN 拒绝非法文件名` 还在**——即"排障要的关键行不会被 `--quiet` 吃掉"，这是 quiet 与 devnull 的本质区别，也是它作为可观测性开关的正确设计。

### E7 `--max-transfers 1`：证明上限真由参数决定

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6977 --root /root/tftpl/data/root --overwrite --max-transfers 1 --log /tmp/e6977.log </dev/null >/tmp/e6977.console 2>&1 &
```

```bash
sleep 1; for i in 1 2 3; do /root/tftpl/build/tftp_cli get 172.20.10.14 e4m.bin /tmp/e_par$i --port 6977 > /tmp/e_par$i.out 2>&1 & done; sleep 25; tail -1 /tmp/e_par1.out /tmp/e_par2.out /tmp/e_par3.out; ls -l /tmp/e_par1 /tmp/e_par2 /tmp/e_par3 2>&1; grep -o '传输 #[0-9]*' /tmp/e6977.log | sort -u | wc -l
```

**判定依据（实测）**：3 路并发里**恰好 1 路成功**——`/tmp/e_par2` 完整落地 **4194304 B**；另两路 `.out` 末行都是 `ERROR 服务端返回错误 0: server busy`，且 `/tmp/e_par1`、`/tmp/e_par3` **根本没生成文件**（`ls` 报不存在）；`e6977.log` 里唯一会话编号计数 = **1**，日志中 `busy`/`ERROR` 行数为 **0**（拒绝不写日志）。
**这条的价值**：C4 用 `--max-transfers 16` 得到"16 路成功"，别人可以质疑是巧合或默认值；把参数改成 **1** 立刻复现同一形态且成功路数跟着变成 1，才构成**开关→行为**的因果证据。答辩讲并发上限时，E7 比 C4 更该先贴。
**顺带修正 C4**：拒绝不是"静默不回、客户端重传 10 次后超时"，而是**即时 ERROR 0**（见 C4 判定依据的修正说明）。

### E8 本组收尾（通配范围收死在 `e` 前缀）

```bash
pkill -x tftp_server; sleep 1; pgrep -x tftp_server | wc -l; rm -f /tmp/e69*.log /tmp/e69*.console /tmp/e_get* /tmp/e_par*.out /tmp/e_par1 /tmp/e_par2 /tmp/e_par3 /tmp/e_src.txt /root/tftpl/data/root/e4m.bin /root/tftpl/data/root2/iso.txt /root/tftpl/data/root2/up_in_root2.txt /root/tftp_server.log; rmdir /root/tftpl/data/root2 2>/dev/null; ls /root/tftpl/data/root2 2>&1
```

**判定依据**：`pgrep | wc -l` 回 **0**；`/root/tftpl/data/root2` 报 `No such file or directory`（空目录被 `rmdir` 掉，非空则会失败并保留——那就是还有残留，回头查）；`data/root` 里只剩 A~C 需要的 `demo.txt`。所有 `rm` 的通配都带 `e` 前缀或写全名，不会碰到 `/tmp` 下无关文件（第十节第 6 条那次误删的教训）。
**注意**：`pkill -x tftp_server` 是**按进程名精确杀全部实例**，A/B/C 的三个也在内。

---

## 七、测试情况组 D —— 跨机（Windows ↔ Linux）

### D0 防火墙现状：**firewalld 已停用，UDP 无需放行**

2026-12-15 复核，这台虚机：

```bash
systemctl is-active firewalld; systemctl is-enabled firewalld; getenforce
```

**实测回显**：`unknown` + `disabled` + `Enforcing` ⇒ **firewalld 既没运行也不会随系统启动**，之前为 6971/udp 加的永久规则还躺在已停用的 zone 配置里（`firewall-cmd` 在服务停了也查不出东西），**跨机测试不再需要任何放行步骤**。SELinux 仍是 `Enforcing`，但它不管网络过滤，只管文件上下文——本文件所有用例都没被 SELinux 挡过。

**这条要如实讲**：`--ro`/`--overwrite` 那套语义是在**没有防火墙参与**的环境下验的，所以"数据通道被 firewalld 丢弃"这个 12-14 遇到的拦路虎，现在的机器状态复现不了。答辩被问"防火墙会不会挡 TFTP"就按机制答：TFTP 的数据走**服务端临时端口（TID）**，对防火墙是一条**新四元组**，`public` 区默认丢弃，所以生产上必须放行 69/udp 或启用 conntrack 的 tftp helper（`firewall-cmd --add-service=tftp --permanent`）——但**别声称在本机实测过**，本机防火墙是关的。

如果哪天把 firewalld 打开（`systemctl enable --now firewalld`）再跑跨机，才需要这两条：

```bash
firewall-cmd --add-port=6971/udp --permanent; firewall-cmd --reload; firewall-cmd --list-ports
```

```bash
firewall-cmd --remove-port=6971/udp --permanent; firewall-cmd --reload; firewall-cmd --list-ports
```

### D1 Windows 侧 curl → Linux 服务端（跨机 + 跨实现，**尚未实测**）

Windows 命令提示符（cmd，**不是 PowerShell**，且 cmd 里不能用 `;` 串命令，只能用 `&&`）。**跨机一律拨 172.20.10.3**（`ens33`，对外可达的那张卡），拨 `.14` 会因回包源 IP 不符被丢弃：

```bat
C:\Windows\System32\curl.exe -S "tftp://172.20.10.3:6971/5m.bin" --output %TEMP%\curl_linux.bin && certutil -hashfile %TEMP%\curl_linux.bin SHA256
```

虚机侧对照：

```bash
sha256sum /root/tftpl/data/root/5m.bin
```

**判定依据**：`certutil` 打出的 SHA-256 与虚机 `10bf7c59f729f54a…` 相同 ⇒ 跨物理机、跨网卡、跨实现（Windows libcurl ↔ 我方 C 服务端）的互操作成立，比同机回环强一档。
**跑之前自查两件事**：`ping 172.20.10.3` 通不通（本机与虚机是否还在同网段，网卡地址会漂，见开头"网卡路由"行）；curl 若一直卡住不返回，先怀疑 Windows 侧到虚机 6971 的路径（含 Windows 自带防火墙入站规则），而不是我们的代码——**Linux 侧 firewalld 已停用，不背这个锅**。

### D2 Linux 侧 curl → Windows 自建服务端（**尚未实测，且要改本机防火墙**）

```bat
E:\school\computer_network_programming\finalwork\tftp\build\tftp_server.exe --port 6971 --root E:\school\computer_network_programming\finalwork\tftp\data\root --overwrite --log E:\school\computer_network_programming\finalwork\tftp\data\srv_win.log
```

虚机侧：

```bash
curl -S "tftp://172.20.10.2:6971/5m.bin" --output /tmp/win.bin; echo "rc=$?"; sha256sum /tmp/win.bin /root/tftpl/data/root/5m.bin
```

**判定依据**：`rc=0` 且摘要一致，即"我方 Windows 服务端能被 Linux 侧第三方客户端正确访问"，两个方向都齐了。
**前置**：本机（172.20.10.2）Windows 防火墙要放行入站 UDP 6971——这是改你自己电脑的状态，命令得你自己在管理员 PowerShell 里下：`New-NetFirewallRule -DisplayName tftp6971 -Direction Inbound -Protocol UDP -LocalPort 6971 -Action Allow`。

---

## 八、关闭指令（全部组测完再执行）

```bash
pkill -x tftp_server; sleep 1; ps -ef | grep "[b]uild/tftp_server"; ss -lunp | grep -E ':(69|6970|6971|6972|6973|6974|6975|6976|6977) '; echo "==all stopped=="
```

**判定依据**：`ps` 与 `ss` 都无输出 ⇒ 三个实例都退出（走 SIGTERM handler 的优雅关闭，日志已 flush）。`pkill -x` 按**进程名精确**匹配，不会误杀其他东西；不要用 `pkill -f tftp_server` 写在 `bash -c` 里，会连自己的 shell 一起杀掉。
**绝对不要用 Ctrl+C 停后台服务端**：`server.c` 显式注册了 SIGINT handler，会覆盖后台作业继承的 `SIG_IGN`，即使起在后台也照样被终端的 Ctrl+C 连带杀掉，然后下一轮客户端就会表现为"重传 10 次后超时"。

---

## 九、结果判定总表（截图时对照）

| # | 用例 | 通过标志 | 依据标准 |
|---|---|---|---|
| A1 | RRQ 下载 | 摘要一致 + 重传 0 | RFC 1350 RRQ/DATA/ACK |
| A2 | WRQ 上传 5 MB | 摘要一致 + 3672 块 | RFC 1350 WRQ |
| A3 | 0 字节 | 摘要 = `sha256sum </dev/null` | RFC 1350 空数据块判尾 |
| A4 | blksize 整倍 | 摘要一致 + 补发空块 | RFC 1350 |
| A5 | 文件不存在 | `ERROR 1` + 无残留文件 | RFC 1350 ERROR code 1 |
| A6 | 路径穿越 | `ERROR 2` + `WARN 拒绝非法文件名` | 安全设计（超出题目基线） |
| A7 | 覆盖保护 | `ERROR 6` + 原摘要未变 | 自研选项语义 |
| A8 | 并发 4+1 | 四份摘要全等 + 会话 #6~#10 成功、重传 0 | 会话表/TID 隔离 |
| A9 | curl 下载 | libcurl `rc=0` + 摘要一致（26.1 MB/s） | 第三方互操作 |
| A10 | 协商证据 | 日志 `timeout=`/`blksize=` 多值并存 | RFC 2348/2349 OACK |
| B1/B2 | 只读 | `ERROR 2 read-only` + 下载仍通 | `--ro` 语义精确 |
| C1 | 允许覆盖 | 摘要改变 + 17 B→28 B，且 A7 同请求被拒 | `--overwrite` 语义 |
| C2 | curl 上传 | 落盘摘要一致（curl 回 0 或 73，非必现） | 第三方互操作 |
| C3 | 块号回绕 | 三份摘要全等 + 69633 块（双向） | RFC 1350 块号模 65536 |
| C4 | 会话表满 | 6971 会话编号到 #20 = 16 路全成功，2 路 `Exit 1` | `--max-transfers 16` |
| E1 | `--help` | `rc=0` + 10 行 / 9 个选项行 | 选项面与解析分支一致 |
| E2 | 参数校验 | 5 条全 `rc=1`：`端口非法` ×2、`并发上限应在 1..16 之间` ×2、`未知参数`+usage | 非法输入不可能悄悄跑 |
| E3 | `--root` 无效 | `rc=1` + `ERROR 根目录不存在或不是目录` + `ss` 计数 0 | 失败干净、不留半启动 |
| E4 | `--ro` 与 `--overwrite` 同给 | 都是 `ERROR 2 server is read-only`，`demo.txt` 仍 17 B / 摘要未变，新文件名同样被拒 | 只读优先于覆盖，且拦的是 WRQ 本身 |
| E5 | `--root` 隔离 | 同名文件跨根 `ERROR 1`；上传只落 root2；换根后穿越仍 `ERROR 2` + 日志 1 行 | 真换根 + 防护跟根走 |
| E6 | `--no-log` / `--quiet` | 无 `e6975.log` 但 console 仍有 INFO；`e6976.log` 1 行、`传输 #` 0、`WARN` 1 | 关文件≠静音；quiet 保留 WARN/ERROR |
| E7 | `--max-transfers 1` | 3 路并发恰好 1 路成功（4194304 B 完整），2 路即时 `ERROR 0 server busy`，会话编号 1 个 | 上限由参数决定的因果证据 |
| D1 | 跨机 | **仍未实测**（firewalld 已 `inactive`+`disabled`，无需放行；拨 **172.20.10.3**） | 跨机跨实现 |

## 十、别把这些误判成 bug

1. **`grep -c '传输 #'` 不等于会话数**（2026-12-15 实测）：WRQ 会话会多写一行 `传输 #N SHA-256 校验通过`，本轮 `grep -c` 回 13 而会话编号最大只到 #10。数会话用 `grep -o '传输 #[0-9]*' | sort -u -t'#' -k2 -n | wc -l`。
   另外 ERROR 1 / ERROR 6 / 路径穿越确实**不占会话编号**（本轮 #5 之后直接跳到并发），它们发生在建立会话之前；其中只有路径穿越在服务端留下 `WARN 拒绝非法文件名`，ERROR 1/6 **服务端日志无痕**，只在客户端回显——这算一个可观测性小缺口，被问到就承认"拒绝只体现在响应报文里，日志未记"。**E7 补一个同类**：会话表满时的 `ERROR 0 server busy` 也**即时回包但完全不写日志**（`grep -c 'busy\|ERROR' /tmp/e6977.log` 实测为 0），所以"日志里没东西"**不等于**"服务端没响应"，判拒绝形态要看客户端 `.out` 原文。
2. `setsid nohup ... &` 起完，shell 立刻回显 `[1]+ Done` —— 这是 `setsid` 包装进程退出，**不是服务端死了**，服务端以 `ss -lunp` 里看到的 PID 继续活着。别看到 Done 就以为启动失败。
3. curl 上传回 73、下载回 68，先怀疑 curl 7.29 收尾缺陷与"文件名不存在"，再看落盘摘要。
4. 客户端连续 `等待超时，重传 1/10…` 十次后失败 ⇒ 九成是服务端进程被 Ctrl+C 杀了，`ps -ef | grep "[b]uild/tftp_server"` 先确认。**现在 firewalld 已 `inactive`+`disabled`，同机用例不存在"被防火墙拦"这种可能**，重传十次只剩两种原因：那个端口上根本没监听，或者**跨机拨错了 IP**（必须拨 172.20.10.3，见开头"网卡路由"）。反过来：会话表满的拒绝是**即时 `ERROR 0`**（E7），不会长成重传超时——看到重传就别往"上限满了"上想。
5. `sha256sum: /tmp/xxx: No such file` 在错误用例里正是"未留残留文件"的证据，不要当成测试失败。
6. **清理命令的通配范围一定要收死**。本文件早先版本 C4 用 `rm -f /tmp/full*` 收尾，把 `/tmp` 下两个与测试无关的 `full.png`、`full2.png` 一起删了（现在只剩 `_t.png`）。凡是要 `rm` 的通配，先跑一次 `ls` 看清命中了什么，或像我改后的 C4 那样把产物集中放进 `/tmp/c4/` 再 `rm -rf`。
7. 虚机时区是 PST，日志时间戳与北京墙钟差 16 小时（**不是时钟坏了**）。要么先 `timedatectl set-timezone Asia/Shanghai` 再测（改机器状态，自己决定），要么在截图图注里写明"虚机本地时间 PST"，别出现"报告日期比日志新一天"。
8. **同一组用例重跑前必须回到 1.3 清一次 `data/root`**：上一轮上传的 `5m.bin`/`empty.bin`/`exact.bin`/`curl_up.bin` 还留在根目录，重跑 A2/A3/A4/C2 时会回 `ERROR 6 file already exists`。这是数据没清，不是程序错——我最早那版 `run_demo.sh` 就栽在这儿，白查一轮。**E0 造的 `/root/tftpl/data/root/e4m.bin` 也算这一类**，不删的话 E4/E5 的 `data/root` 列表里会多出一行干扰截图。
9. **E 组的六个实例和 A/B/C 共用同一个进程名**，`pkill -x tftp_server` 一次停全部（故意这么写，省事且不会漏杀）。所以跑完 E 组若还要演示 A~C，得回二、2.1~2.3 重起；`ss -lunp | grep -E ':(69|6970|6971) '` 回空就是真没起，别看到客户端报错就怀疑代码。
10. **`--no-log` ≠ 静音，`--quiet` ≠ 什么都不记**（E6 实测）：前者只关"写文件"，stdout 照旧打 INFO；后者压掉 INFO 但保留 WARN/ERROR。另外在 `/root` 下跑 E2/E3 这类"启动即失败"的命令，会在**当前目录**留下 `tftp_server.log`（默认日志名是相对 cwd 的）——看到它别判断成 `--no-log` 失效，那是校验类命令的产物，E8 的清理里已经带上它。
