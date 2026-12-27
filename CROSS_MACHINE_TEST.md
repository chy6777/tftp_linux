# 跨机测试指令（服务端 172.20.10.3 ↔ 客户端另一台虚机）

每条命令都标了执行机器。**【服务端】= 跑 tftp_server 的那台**（目录 `/root/tftpl`，`ens33=172.20.10.3`、`ens35=172.20.10.14`）；**【客户端】= 只有 `tftp_cli` 的那台**（目录 **`/root/Desktop/test_tftp_client`**，注意在 Desktop 下面，命令一律 `./tftp_cli ...`）。

**客户端那台上没有 `/root/tftpl`，别在那儿敲【服务端】的命令**——`setsid nohup /root/tftpl/build/tftp_server …` 只会留下 `nohup: failed to run command …: No such file or directory`（2026-12-16 08:28 在那台机上实测就是这样，且 `/root/tftpl` 不存在）。还要知道一点：`setsid … &` 后面紧跟的 **`[1]+ Done` 是正常现象**，CentOS 7 的 `setsid` 在自身已是进程组组长时先 `fork`、父进程立刻 `_exit(0)`，所以作业总是秒退；判断服务端活着只能看 `ps -ef | grep "[b]uild/tftp_server"` 与 `ss -lunp`，**不能看 Done/Exit**。

客户端连的服务端地址**固定写 `172.20.10.3`**，不要写 `.14`：服务端到客户端的路由选 `dev ens33 src 172.20.10.3`，拨 `.14` 时回包源地址变成 `.3`，会被客户端的对端 IP 过滤丢弃，表现就是「重传 10 次后超时」。

**本文件的实测状态**：T1~T9 是跨机主链路，**由另一台虚机发起、走真实网卡，仍待实跑**。T10~T18 补的是**服务端模式与两端参数面**（`--ro`/禁覆盖/会话上限/`--quiet`/`--netascii`/`sha256` 协商/`blksize` 边界/服务端拒启），其中的服务端侧行为、错误码、日志字段与字节数**已于 2026-12-15 07:35 在服务端本机拨 `172.20.10.3` 逐条取证**（下文的 `11 B`、`ERROR 2 server is read-only`、`server busy` 等都是真机回显，不是纸面推导）；换成跨机发起只改发包的机器，不改这些结论——跨机跑的时候只要 `rc` 和摘要对得上，就可以直接引用。

---

## 一、环境准备

### 1.1【服务端】清残留（通配）

```bash
rm -f /tmp/srv*.log /tmp/srv*.console /tmp/srv*.pid; rm -f /root/tftpl/data/root/*.bin /root/tftpl/data/root/*.txt; pkill -x tftp_server; sleep 1; ss -lunp | grep -E ':(69|6970|6971|6981|6982|6983|6984) '; echo "==服务端已清干净=="
```

### 1.2【服务端】造测试数据 + 起五个实例（一个数据域，五种模式，整组测完再关）

```bash
mkdir -p /root/tftpl/data/root; printf 'hello linux tftp\n' > /root/tftpl/data/root/demo.txt; printf 'a\r\nb\nc\n' > /root/tftpl/data/root/na.txt; dd if=/dev/urandom of=/root/tftpl/data/root/5m.bin bs=1M count=5 status=none; ls -l /root/tftpl/data/root/
```

`na.txt` 故意做成 **7 B、含 1 个裸 CR 和 3 个 LF**（`61 0d 0a 62 0a 63 0a`），T10 要靠它算 netascii 的线上字节膨胀量。

```bash
setsid nohup /root/tftpl/build/tftp_server --port 6971 --root /root/tftpl/data/root --overwrite --max-transfers 16 --log /tmp/srv6971.log </dev/null >/tmp/srv6971.console 2>&1 &
setsid nohup /root/tftpl/build/tftp_server --port 6981 --root /root/tftpl/data/root --ro --overwrite --log /tmp/srv6981.log </dev/null >/tmp/srv6981.console 2>&1 &
setsid nohup /root/tftpl/build/tftp_server --port 6982 --root /root/tftpl/data/root --log /tmp/srv6982.log </dev/null >/tmp/srv6982.console 2>&1 &
setsid nohup /root/tftpl/build/tftp_server --port 6983 --root /root/tftpl/data/root --overwrite --max-transfers 2 --log /tmp/srv6983.log </dev/null >/tmp/srv6983.console 2>&1 &
setsid nohup /root/tftpl/build/tftp_server --port 6984 --root /root/tftpl/data/root --overwrite --quiet --log /tmp/srv6984.log </dev/null >/tmp/srv6984.console 2>&1 &
```

```bash
sleep 1; ss -lunp | grep -cE ':(6971|6981|6982|6983|6984) '; ps -ef | grep -c '[b]uild/tftp_server'; echo "==两个数都必须是 5=="; head -1 /tmp/srv6971.console
```

**这两个计数是必做的**：`udp.c:84` 的 `SO_REUSEADDR` 会让**重复 bind 同一端口也不报错**，多起一次就多一个"活着但收不到包"的影子实例（只有最后绑定的那个收包，两个进程还混写同一份日志）。数量不对就 `pkill -x tftp_server` 全停重来，见 4.8。

| 端口 | 启动模式 | 这条端口专门验什么 |
| --- | --- | --- |
| 6971 | `--overwrite --max-transfers 16` | T1~T9 主链路、T10~T13 的 netascii 与选项协商 |
| 6981 | `--ro --overwrite` | T14 只读压过覆盖（两个互斥开关同时给） |
| 6982 | 默认（**禁覆盖**） | T15 `ERROR 6` 与"拒绝不留 .part、不占会话编号" |
| 6983 | `--overwrite --max-transfers 2` | T16 会话表上限由参数决定、满表即时 `ERROR 0` |
| 6984 | `--overwrite --quiet` | T17 日志级别（INFO 被压掉，WARN 还在） |

起五个而不是一个，是为了让 `ERROR 6`（禁覆盖）、`ERROR 2 read-only`（只读）、`ERROR 0 busy`（满表）三种**互斥语义在同一份数据域里各自复现**，不用来回重启服务端。

### 1.3【服务端】确认对外地址正确（必须回 `src 172.20.10.3`）

```bash
ip route get 172.20.10.2; systemctl is-active firewalld; systemctl is-enabled firewalld
```

**期望**：`ip route get` 回 `dev ens33 src 172.20.10.3`；`firewalld` 回 **`unknown` + `disabled`** ⇒ 这台虚机的防火墙**已彻底停用**，UDP 不需要任何放行动作（12-14 那轮"firewalld 挡数据通道"的现象在这台机上已不复现，别再去 `firewall-cmd` 上找原因；哪天重新 `systemctl start firewalld` 了，才回到四、4.2 的处理）。

### 1.4【客户端】确认二进制能跑（同架构/同 glibc 才可直接拷）

```bash
cd /root/Desktop/test_tftp_client; ls -l ./tftp_cli; file ./tftp_cli; ldd ./tftp_cli; ./tftp_cli --help
```

### 1.5【客户端】造本地测试文件

```bash
printf 'from client machine\n' > ./up.txt; printf 'p\r\nq\r\n' > ./crlf.txt; printf 'sha payload\n' > ./sha.txt; dd if=/dev/urandom of=./5m.bin bs=1M count=5 status=none; dd if=/dev/urandom of=./exact.bin bs=1428 count=4 status=none; : > ./empty.bin; ls -l ./up.txt ./crlf.txt ./sha.txt ./5m.bin ./exact.bin ./empty.bin
```

`crlf.txt` 是 **6 B 的两个 CRLF 行**（`70 0d 0a 71 0d 0a`），T11 的 netascii 上传要用它；`sha.txt` 给 T12 做摘要协商对照。

### 1.6【客户端】确认到服务端可达

```bash
ping -c 3 172.20.10.3
```

---

## 二、测试用例（T1~T17 由客户端发起、服务端取证；T18 纯服务端）

### T1 RRQ 下载（走真实网卡，跨机）

【客户端】
```bash
./tftp_cli get 172.20.10.3 demo.txt ./dl_demo.txt --port 6971 --blksize 1468 --timeout 5; echo "rc=$?"; sha256sum ./dl_demo.txt
```
【服务端】
```bash
sha256sum /root/tftpl/data/root/demo.txt; tail -5 /tmp/srv6971.log
```
**判定依据**：客户端 `rc=0` + `SHA-256 校验通过`，且客户端摘要与服务端 `demo.txt` 摘要相同；服务端日志出现 `传输 #1 下载 demo.txt: 成功` 且 `blksize=1468, timeout=5`。跨机成立比同机回环强一档。

### T2 WRQ 上传 5 MB

【客户端】
```bash
time ./tftp_cli put 172.20.10.3 ./5m.bin 5m.bin --port 6971 --blksize 1428; echo "rc=$?"; sha256sum ./5m.bin
```
【服务端】
```bash
sha256sum /root/tftpl/data/root/5m.bin; ls -l /root/tftpl/data/root/5m.bin
```
**判定依据**：`rc=0`、3672 块，服务端落盘摘要与客户端源摘要相同 ⇒ 跨机的 WRQ/DATA/ACK 停等、分块序号、写盘追加都正确。

### T3 0 字节文件

【客户端】
```bash
./tftp_cli put 172.20.10.3 ./empty.bin empty.bin --port 6971; echo "put rc=$?"; ./tftp_cli get 172.20.10.3 empty.bin ./empty.out --port 6971; echo "get rc=$?"; ls -l ./empty.out; sha256sum </dev/null; sha256sum ./empty.out
```
**判定依据**：`put rc=0`、`get rc=0`、`empty.out` 为 0 字节，且摘要等于空内容标准值 `e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855` ⇒ 跨机也能正确用「长度为 0 的 DATA 块」表达结束。

### T4 大小恰为 blksize 整数倍

【客户端】
```bash
./tftp_cli put 172.20.10.3 ./exact.bin exact.bin --port 6971 --blksize 1428; echo "rc=$?"; sha256sum ./exact.bin
```
【服务端】
```bash
sha256sum /root/tftpl/data/root/exact.bin
```
**判定依据**：5712 = 1428×4，客户端必须报 **5 块**（第 5 块是补发的空块），摘要与服务端一致 ⇒ 空块判尾在跨机下同样正确。

### T5 RRQ 不存在的文件 → ERROR 1

【客户端】
```bash
./tftp_cli get 172.20.10.3 nosuch.txt ./x --port 6971; echo "rc=$? (预期非0)"; ls -l ./x 2>&1
```
**判定依据**：回显 `服务端返回错误 1: file not found`、`rc=1`，且 `./x` 不存在 ⇒ 错误码语义正确 + 失败不留残留文件。

### T6 路径穿越 → ERROR 2

【客户端】
```bash
./tftp_cli get 172.20.10.3 ../../etc/passwd ./pw --port 6971; echo "rc=$? (预期非0)"; ls -l ./pw 2>&1
```
【服务端】
```bash
grep -c '拒绝非法文件名' /tmp/srv6971.log
```
**判定依据**：`ERROR 2 path traversal denied`、`rc=1`、`./pw` 不存在，服务端日志出现 `WARN 拒绝非法文件名` ⇒ 跨机请求同样被虚拟根净化拦下，未越权读系统文件。

### T7 并发（会话表/TID 隔离，跨机）

【客户端】
```bash
for i in 1 2 3 4; do ./tftp_cli get 172.20.10.3 5m.bin ./c$i --port 6971 >/tmp/c$i.out 2>&1 & done; ./tftp_cli get 172.20.10.3 demo.txt ./c5 --port 6971; sleep 8; sha256sum ./5m.bin ./c1 ./c2 ./c3 ./c4; sha256sum ./dl_demo.txt ./c5
```
【服务端】
```bash
grep -o '传输 #[0-9]*' /tmp/srv6971.log | sort -u -t'#' -k2 -n | tail -6; grep -c '重传 [1-9]' /tmp/c*.out 2>/dev/null
```
**判定依据**：`c1..c4` 四份摘要全等于客户端 `5m.bin`，`c5` 等于 `demo.txt`；服务端日志五条会话各自 `成功`。并发用 `sleep 8`，**不要用裸 `wait`**。

### T8 大文件块号 16 位回绕（跨机）

【客户端】
```bash
dd if=/dev/urandom of=./34m.bin bs=1M count=34 status=none; ./tftp_cli put 172.20.10.3 ./34m.bin 34m.bin --port 6971 --blksize 512; echo "put rc=$?"; ./tftp_cli get 172.20.10.3 34m.bin ./34m.out --port 6971 --blksize 512; echo "get rc=$?"; sha256sum ./34m.bin ./34m.out
```
【服务端】
```bash
sha256sum /root/tftpl/data/root/34m.bin
```
**判定依据**：34 MB @512 = **69633 块 > 65535**，块号必然回绕；客户端源、服务端副本、传回本地**三份摘要全等** ⇒ 双向回绕处理正确。跑完【客户端】`rm -f ./34m.bin ./34m.out`、【服务端】`rm -f /root/tftpl/data/root/34m.bin`。

### T9 curl 跨机互操作（第三方客户端 → 我方服务端，可选）

【客户端】
```bash
curl -S "tftp://172.20.10.3:6971/5m.bin" --output ./curl.bin; echo "rc=$?"; sha256sum ./curl.bin
```
**判定依据**：`rc=0` 且摘要等于服务端 `5m.bin` ⇒ 另一台机器上的 libcurl 独立实现也能互操作，这是协议合规性的最强外部证据（跨机 + 跨实现）。

### T10 netascii 文本模式下载（跨机，服务端侧已实测）

【客户端】
```bash
./tftp_cli get 172.20.10.3 na.txt ./na_oct.txt --port 6971; echo "oct rc=$?"; ./tftp_cli get 172.20.10.3 na.txt ./na_ascii.txt --port 6971 --netascii; echo "ascii rc=$?"; od -An -tx1 ./na_oct.txt ./na_ascii.txt; wc -c < ./na_oct.txt; wc -c < ./na_ascii.txt
```
【服务端】
```bash
od -An -tx1 /root/tftpl/data/root/na.txt; wc -c < /root/tftpl/data/root/na.txt; grep '下载 na.txt' /tmp/srv6971.log
```
**判定依据**：源 `na.txt` 是 **7 B**（`61 0d 0a 62 0a 63 0a`，一个裸 CR + 三个 LF）。两次下载的**落盘字节都必须是 7 B、`od` 与源逐字节相同**——netascii 是双向逆运算，不该改内容。区别在线上看得到：`octet` 会话日志 `下载 na.txt: 成功, 7 B`，`netascii` 会话日志 `下载 na.txt: 成功, 11 B`（发送端把 3 个 LF 各扩成 CR LF、文件尾再补一个 NUL：7+3+1=11）。2026-12-15 07:35 同机复测就是这个 7/11/7 的三元组。**另外**：netascii 会话**不会**出现 `SHA-256 校验通过`（`session.c` 的 `negotiate()` 里 sha256 分支有 `if (netascii) continue`），这是设计而非漏检，见 T12。

### T11 netascii 文本模式上传（跨机，服务端侧已实测）

【客户端】
```bash
./tftp_cli put 172.20.10.3 ./crlf.txt up_na.txt --port 6971 --netascii; echo "rc=$?"; od -An -tx1 ./crlf.txt; wc -c < ./crlf.txt
```
【服务端】
```bash
od -An -tx1 /root/tftpl/data/root/up_na.txt; wc -c < /root/tftpl/data/root/up_na.txt; grep '上传 up_na.txt' /tmp/srv6971.log
```
**判定依据**：源 `crlf.txt` **6 B**（`70 0d 0a 71 0d 0a`），服务端日志应报 **9 B**（线上：两个 LF 各扩成 CR LF + 末尾补 NUL），而 `/root/tftpl/data/root/up_na.txt` **落盘 6 B 且 `od` 与源完全一致**——即"上线时膨胀、落盘时还原"。复测值：6 → 9 → 6。

### T12 SHA-256 完整性协商：开与关（跨机，服务端侧已实测）

【客户端】
```bash
./tftp_cli put 172.20.10.3 ./sha.txt sha_on.txt --port 6971; echo "put-on rc=$?"; ./tftp_cli put 172.20.10.3 ./sha.txt sha_off.txt --port 6971 --no-sha; echo "put-off rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./dl_on.txt --port 6971; echo "get-on rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./dl_off.txt --port 6971 --no-sha; echo "get-off rc=$?"
```
【服务端】
```bash
grep -c 'SHA-256 校验通过' /tmp/srv6971.log; grep 'sha_on.txt\|sha_off.txt' /tmp/srv6971.log
```
**判定依据**：四条 `rc` 全 0，但**只有开摘要的两条留下校验痕迹**——上传方向服务端多一行 `传输 #N SHA-256 校验通过: <hex>`（服务端边收边算，与 WRQ 里客户端声明的摘要比对），下载方向客户端回显 `SHA-256 校验通过`（服务端在 OACK 里回显文件摘要，客户端边收边算再比）；`--no-sha` 的两条**只有成功行、没有校验行**。跨机这一档还多一层含义：摘要是在真实网卡上算/比对的，链路中段被改包不可能过得了。**数会话别用 `grep -c '传输 #'`**——WRQ 会多写一行 `SHA-256 校验通过` 导致重复计数，用 `grep -o '传输 #[0-9]*' | sort -u -t'#' -k2 -n`。

### T13 客户端选项面与参数边界（跨机前先跑，服务端侧已实测）

【客户端】
```bash
./tftp_cli --help; echo "help rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./b1 --port 6971 --blksize 4; echo "rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./b2 --port 6971 --blksize 70000; echo "rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./b3 --port 6971 --timeout 0; echo "rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./b4 --port 6971 --timeout 256; echo "rc=$?"; ./tftp_cli get 172.20.10.3 demo.txt ./b5 --port 6971 --bogus; echo "rc=$?"
```
【客户端】再跑一条合法的上界
```bash
./tftp_cli get 172.20.10.3 demo.txt ./b6 --port 6971 --blksize 65464; echo "rc=$?"
```
【服务端】
```bash
grep -o 'blksize=[0-9]*' /tmp/srv6971.log | sort | uniq -c
```
**判定依据**：`--help` `rc=0`、共 **11 行、其中 7 行以 `--` 开头**（`--port/--blksize/--timeout/--no-sha/--netascii/--quiet/--help`），与 `client.c` 解析分支一一对应。五条非法参数**全部 `rc=1`**：`--blksize 4` 与 `70000` 都回 `blksize 应在 8..65464 之间`、`--timeout 0` 与 `256` 都回 `timeout 应在 1..255 之间`、`--bogus` 回未知参数并紧跟 usage ⇒ 越界值**在构造 RRQ 之前就被拦下**，报文根本没上网。用 `--blksize 65464`（RFC 2348 上界）时 `rc=0` 且服务端日志出现 `blksize=65464` ⇒ OACK 协商到了上限；跨机跑这条时一个包会被 IP 层切成多片，是"我方分片/重组 + 真实链路 MTU"的现成演示。

### T14 `--ro` 与 `--overwrite` 同时给：只读赢（6981，服务端侧已实测）

【客户端】
```bash
./tftp_cli get 172.20.10.3 demo.txt ./ro_get.txt --port 6981; echo "get rc=$?"; sha256sum ./ro_get.txt; ./tftp_cli put 172.20.10.3 ./sha.txt brand_new.txt --port 6981; echo "put-new rc=$?"; ./tftp_cli put 172.20.10.3 ./sha.txt demo.txt --port 6981; echo "put-exist rc=$?"
```
【服务端】
```bash
ls /root/tftpl/data/root/brand_new.txt 2>&1; sha256sum /root/tftpl/data/root/demo.txt; grep -c '传输 #' /tmp/srv6981.log
```
**判定依据**：`get rc=0` 且摘要等于服务端 `demo.txt`（`20447139b6e584…`）⇒ 只读不影响下载；两条 put 都 `rc=1` 且回显 `服务端返回错误 2: server is read-only`，`brand_new.txt` **不存在**、`demo.txt` 摘要不变。关键在**第二条**：目标文件已存在、且实例明明带了 `--overwrite`，回的仍是 **ERROR 2 而不是 ERROR 6** ⇒ `session.c` 里 `if (ctx->read_only)` 判在 `if (r == 0 && !ctx->allow_overwrite)` **上面**，只读是绝对优先。`grep -c '传输 #'` 应为 **1**（只有那次下载占编号）⇒ 被 WRQ 拒绝的请求根本没建会话。

### T15 禁覆盖实例：`ERROR 6` 且零副作用（6982，服务端侧已实测）

【客户端】
```bash
./tftp_cli put 172.20.10.3 ./sha.txt demo.txt --port 6982; echo "rc=$? (预期非0)"; sha256sum ./sha.txt
```
【服务端】
```bash
ls -l /root/tftpl/data/root/demo.txt.part 2>&1; sha256sum /root/tftpl/data/root/demo.txt; grep -c '传输 #' /tmp/srv6982.log; grep -c '收到来自' /tmp/srv6982.log
```
**判定依据**：客户端 `rc=1` + `服务端返回错误 6: file already exists`；服务端 `demo.txt` 摘要仍是 1.2 建文件时的 **`20447139b6e584387f9abb8829aa2dbb0f7a4f857a3133770ce6753e4da8de54`**（**没被截断**）、**没有 `demo.txt.part` 残留**、日志里 `传输 #` 与 `收到来自` 计数**都是 0**（覆盖检查在 `session_alloc` 之前，见 4.4）。这一条证明"覆盖保护发生在打开 `.part` 之前"——不是写了一半再回错误。**注意** `6971` 那个实例带了 `--overwrite`，在它上面重复上传必然成功，别拿它验 `ERROR 6`。

### T16 会话表上限由参数决定 + 满表即时拒绝（6983 `--max-transfers 2`，服务端侧已实测）

【客户端】
```bash
mkdir -p ./x_par; for i in 1 2 3; do ./tftp_cli get 172.20.10.3 5m.bin ./x_par/q$i --port 6983 > ./x_par/q$i.out 2>&1 & done; sleep 10; grep -c 'server busy' ./x_par/q*.out; ls -l ./x_par/q1 ./x_par/q2 ./x_par/q3 2>&1; sha256sum ./5m.bin ./x_par/q1 ./x_par/q3
```
【服务端】
```bash
grep -o '传输 #[0-9]*' /tmp/srv6983.log | sort -u | wc -l; grep -c 'busy\|ERROR' /tmp/srv6983.log
```
**判定依据**：`busy 命中` 三行里恰好 **一个是 1、两个是 0**；成功的两份是完整 **5242880 B** 且摘要等于源，**被拒的那一路连文件都没落地**（`ls` 报 No such file）；服务端唯一会话编号 **2 个**、日志里 **0 行** busy/ERROR。⇒ 上限真由 `--max-transfers` 决定（不是编译期常量 16），且满表时 `session.c` 立刻回 **`ERROR 0: server busy`**——客户端是**即时失败**，不会重传 10 次；同时满表发生在建会话之前，所以服务端日志对它是沉默的（别把这当成丢日志）。

### T17 `--quiet` 关的是级别，不是全部输出（6984，服务端侧已实测）

【客户端】
```bash
./tftp_cli get 172.20.10.3 demo.txt ./q_get.txt --port 6984; echo "rc=$?"; ./tftp_cli get 172.20.10.3 ../../etc/passwd ./q_pw --port 6984; echo "trav rc=$? (预期非0)"
```
【服务端】
```bash
wc -l < /tmp/srv6984.log; grep -c '传输 #' /tmp/srv6984.log; grep -c 'WARN' /tmp/srv6984.log; cat /tmp/srv6984.log
```
**判定依据**：`--quiet` 走的是 `log_set_level(LOG_WARN)`，所以整个日志只有 **1 行**、`传输 #` 计数 **0**、`WARN` 计数 **1**，内容就是 `WARN 拒绝非法文件名 '../../etc/passwd': path traversal denied`——连 `TFTP 服务端已启动` 那条 INFO 也被压掉了（未加 quiet 的 6982 日志开头就有两行启动 INFO，可作对照）。也就是说：**成功传输不再记录，但安全相关的拒绝仍然留痕**——这正是"quiet 不等于静音"。要演示日志全貌时用 6971，别用 6984。

### T18 服务端配置写错必须拒启（纯【服务端】，不需要客户端，已实测）

【服务端】
```bash
/root/tftpl/build/tftp_server --help; echo "rc=$?"; /root/tftpl/build/tftp_server --port 0; echo "rc=$?"; /root/tftpl/build/tftp_server --port 70000; echo "rc=$?"; /root/tftpl/build/tftp_server --max-transfers 0; echo "rc=$?"; /root/tftpl/build/tftp_server --max-transfers 17; echo "rc=$?"; /root/tftpl/build/tftp_server --bogus; echo "rc=$?"
```
【服务端】根目录不存在时不留半启动实例
```bash
/root/tftpl/build/tftp_server --port 6980 --root /root/no_such_dir_xyz; echo "rc=$?"; ss -lunp | grep -c ':6980 '
```
**判定依据**：`--help` `rc=0` 且输出 **10 行、9 行以 `--` 开头**，与 `server.c` 的解析分支一一对应（帮助里没有假选项、代码里也没有没写进帮助的选项）。五条非法参数**全部 `rc=1`**：`端口非法: 0` / `端口非法: 70000`、`并发上限应在 1..16 之间`（**上界就是编译期 `TFTP_MAX_TRANSFERS`**，传 17 一样拒）、`未知参数: --bogus` 并紧跟 usage（未知选项不会被静默吞掉）。根目录不存在时 `rc=1` + `ERROR 根目录不存在或不是目录`，且 `ss` 计数 **0** ⇒ 校验发生在 `udp_open()` 之前，不会留下"端口在听但根无效"的实例。**副作用要知情**：默认日志名是相对 cwd 的 `tftp_server.log`，在 `/root` 下跑这些会生成 `/root/tftp_server.log`，收尾时一起删掉。

---

## 三、关闭指令（整组测完再执行）

【服务端】
```bash
pkill -x tftp_server; sleep 1; ss -lunp | grep -E ':(69|6970|6971|6980|6981|6982|6983|6984) '; echo "==五个实例已停=="
```

【服务端】清理本轮产物（`pkill` 会把 T1~T18 的五个实例一起带走，这是有意的）
```bash
rm -f /root/tftpl/data/root/up_na.txt /root/tftpl/data/root/sha_on.txt /root/tftpl/data/root/sha_off.txt /root/tftpl/data/root/brand_new.txt /root/tftpl/data/root/*.part /root/tftp_server.log; ls /root/tftpl/data/root/
```

【服务端】可选：如果哪天把 firewalld 重新 `start` 了，再收回跨机敞口
```bash
firewall-cmd --list-ports; firewall-cmd --remove-port=6971/udp --permanent; firewall-cmd --reload
```

【客户端】
```bash
rm -f ./dl_demo.txt ./empty.out ./c1 ./c2 ./c3 ./c4 ./c5 ./curl.bin ./na_oct.txt ./na_ascii.txt ./ro_get.txt ./q_get.txt ./q_pw ./dl_on.txt ./dl_off.txt ./b1 ./b2 ./b3 ./b4 ./b5 ./b6 ./5m.back; rm -rf ./x_par; ls /root/Desktop/test_tftp_client
```

---

## 四、跨机不通或结果不对时按这几条查

### 4.1 拨错地址（最常见）

症状：客户端连续 `等待超时，重传 1/10…` 直到失败，服务端日志却能看到 `收到来自 172.20.10.x`。
原因：服务端两张网卡同在 172.20.10.0/28，回包源地址由路由决定为 **`.3`**。客户端拨 `.14` 时，收到的包源 IP 是 `.3` ≠ 请求的目的 IP，被我方符合 RFC 的对端 IP 过滤丢弃。
【客户端】改拨 `.3` 即好；【服务端】可用这条复核：
```bash
ip route get <客户端IP>
```

### 4.2 别再怀疑 firewalld：这台服务端已把它停掉（2026-12-15 07:34 复核）

`systemctl is-active firewalld` 回 **`unknown`**、`is-enabled` 回 **`disabled`** ⇒ 防火墙进程根本不在跑，**UDP 不需要任何放行**，12-14 那种"RRQ 握手有响应、数据一到临时端口就重传"的现象在这台机上已无法复现（当时 `--add-service=tftp` 顺带启用的 conntrack helper 也随 firewalld 停用一起失效了）。所以跨机超时只剩两种解释：**拨错 IP**（4.1）或**那个端口上没起实例**（`ss -lunp | grep -E ':(6971|6981|6982|6983|6984) '` 数一下是不是 5）。
**只有一种情况要回到本节**：你或别人把 firewalld 重新 `start` 了。那时数据走的是临时端口 TID、属于新四元组，`public` 区默认丢弃，两端各补一条：
【服务端】
```bash
firewall-cmd --add-service=tftp --permanent; firewall-cmd --reload; firewall-cmd --list-services
```
【客户端】（这台若是 CentOS 7/RHEL 系同样处理）
```bash
firewall-cmd --list-services; firewall-cmd --add-service=tftp --permanent; firewall-cmd --reload
```
临时验证到底是不是防火墙，可在两端各自 `systemctl stop firewalld` 跑一次，通了再 `systemctl start firewalld` 恢复——**别把 stop 当最终方案留着**。SELinux 这边一直是 `Enforcing`，但本文件所有用例从未被它挡过。

### 4.3 取证用的一行（两端各跑，看谁没收到包）

【服务端】
```bash
tail -20 /tmp/srv6971.log
```
【客户端】
```bash
./tftp_cli get 172.20.10.3 demo.txt ./probe.txt --port 6971 --timeout 2; echo "rc=$?"
```
服务端有 `收到来自` 而客户端超时 ⇒ 出向被拦（客户端防火墙）；服务端连 `收到来自` 都没有 ⇒ 入向被拦（服务端防火墙）。

### 4.4 三种拒绝别混成一件事（错误码 + 日志有无，已实测）

| 客户端看到的回显 | 错误码 | 只在哪个实例出现 | 服务端日志 |
| --- | --- | --- | --- |
| `server is read-only` | **2** | 6981（`--ro`），**压过 `--overwrite`** | 不占 `传输 #` 编号 |
| `file already exists` | **6** | 6982（默认禁覆盖） | 不占 `传输 #` 编号 |
| `path traversal denied` | **2** | 任意实例 | **留一行 `WARN 拒绝非法文件名`** |
| `server busy` | **0** | 6983（并发数 > `--max-transfers`） | 不占编号、也不写 ERROR |

前三种都发生在**会话建立之前**，因此服务端日志对它们**完全无痕**——`session.c:752` 那条 `收到来自 …` 是建好会话之后才打的，所以 `收到来自` 的条数**等于真正建成的会话数**，比客户端发起的请求数少是正常的，不是丢日志，更不是会话槽泄漏（满表之后新起的会话编号照旧连续）。**唯一的例外是路径穿越**，它在净化阶段专门留一行 WARN，答辩被问"安全事件怎么追溯"就指这行。反过来 `grep -c '传输 #'` 可能比会话数**多**（每个 WRQ 会额外写一行 `SHA-256 校验通过`），数会话一律用 `grep -o '传输 #[0-9]*' | sort -u -t'#' -k2 -n`。**还有一条反向推论**：`重传 1/10…` 十次才失败**绝不可能是会话满**（满表是即时 `ERROR 0`），那是 4.1 或 4.2。

### 4.5 netascii 的"字节数对不上"是口径问题，不是传输错

客户端回显的 `下载完成: 11 B` / 服务端日志的 `成功, 11 B` 记的是**线上字节**（netascii 展开后的量），落盘是 7 B（T10 实测 7→11→7，T11 是 6→9→6）。截图进报告时把 `od -An -tx1` 和 `wc -c` 一起贴，否则容易被误读成"多传了 4 个字节"。要判断有没有真错，只看**落盘摘要是否等于源文件摘要**。

### 4.6 `--blksize` 越大不一定越快（跨机才看得出来）

同机回环上 512 与 1468 的差别被 loopback 吃掉了；跨机走真实网卡时，`--blksize 1468`（1500 MTU − 20 IP − 8 UDP − 4 TFTP 头）才体现意义，而 `--blksize 65464` 必然触发 IP 分片——只要链路上任一环丢一个分片，整个 DATA 块就得重传。跨机跑 T13 那条上界命令时，把服务端的 `重传 N` 字段截出来对比 `--blksize 1468`，这是"协商生效但有代价"的最好一页证据。

### 4.7 三条只能读代码讲、现成 CLI 构造不出来的路径（别假装测过）

| 代码位置 | 行为 | 为什么命令行打不出来 |
| --- | --- | --- |
| `session.c:608` | 模式填 `mail` → `ERROR 7: mail mode not supported` | `tftp_cli` 只会发 `octet`/`netascii`，没有 `--mode` 开关；curl 也一样 |
| `session.c:293` | WRQ 收尾时服务端自算摘要与客户端声明不符 → `ERROR 0: sha256 mismatch` + `remove()` 掉 `.part` | 摘要由客户端自己算，正常路径下必然一致；要触发得手改报文或中途换文件 |
| `session.c:635` | 同 peer + 同方向 + 同路径的重复 RRQ/WRQ 不建新会话，重发上次确认包（OACK/ACK(0)/DATA#1） | 需要"第一个请求到达但响应丢失、同一源端口再发一次"，客户端每次都是新随机端口，没法稳定复现 |

被问到这三条，标准答案是：**前两条走的是与其他错误相同的 `send_error_to()`/`session_error()` 分支，错误码语义在 `tftp.h` 里有定义、且 ERROR 1/2/6/0 四条已用真实报文验过（T5/T6/T14/T15/T16）**；第三条要抓包工具配合（`tc netem drop` 或改一版客户端复用源端口）才测得动，本次交付未做。这样答比含糊地说"都测过了"安全。

### 4.8 同一端口起了两个服务端：不报错、但只有一个收包（2026-12-16 08:29 实遇）

症状：`ps -ef | grep "[b]uild/tftp_server"` 出现**两个**进程，`ss -lunp | grep -w ':6971'` 打出**两行** `users:(("tftp_server",pid=…))`，而启动第二个时**没有任何报错**，两个进程还往同一个 `--log` 文件里写。
原因：`udp.c:84` 无条件 `setsockopt(SO_REUSEADDR)`——它的本意是"重启服务端时避免 TIME_WAIT 占端口"，但在 Linux 上副作用是**同一 addr:port 的重复 bind 也会成功**，于是 `server.c` 里那句 `绑定 UDP 端口 %u 失败（端口被占用或权限不足）` 在这台机上根本走不到。收包时内核只把单播报文投给**最后绑定**的那个套接字，先起的那个变成"活着但永远收不到请求"的僵尸实例，日志却可能被两边交错追加。
【服务端】修：全停再起，然后**数数量**，两个数都必须是 1
```bash
pkill -x tftp_server; sleep 1; ss -lunp | grep -w ':6971'; echo "==应为空=="
```
```bash
setsid nohup /root/tftpl/build/tftp_server --port 6971 --root /root/tftpl/data/root --overwrite --max-transfers 16 --log /tmp/srv6971.log </dev/null >/tmp/srv6971.console 2>&1 &
```
```bash
sleep 1; ss -lunp | grep -c ':6971 '; ps -ef | grep -c '[b]uild/tftp_server'; echo "==两个都应为 1=="
```
顺带说明为什么 1.2 那五条 `setsid … &` 后面每次都跟着一行 `[1]+ Done`：CentOS 7 的 `setsid` 发现自己已是进程组组长时会先 `fork` 再让父进程 `_exit(0)`（util-linux 2.23 没有 `--wait`），**`Done` 与服务端有没有起来无关**，真正的服务端会以 `ppid=1` 的形态活下来（本轮就是 job 3303 → 进程 3307）。判活只看 `ps`/`ss` 这两个数。
**答辩若被问"怎么防止自己抢自己的端口"**：现状是靠 `SO_REUSEADDR` 让重启更顺、靠运维习惯（1.1 的 `pkill -x` 收尾）保证唯一实例；更严格的做法是监听套接字**不开** `SO_REUSEADDR`，或改用 `SO_REUSEPORT` 之外的显式探测——这是本实现已知的一个取舍，不是遗漏。
