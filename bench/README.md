# 基准与验证脚本

所有脚本均可在仓库根目录直接运行（需要 root / netns / tc / tcpdump）。测试种子由
`gen_seeds.sh` 用固定随机种子生成到 `bench/seeds/`（已 gitignore，不入库）。

二进制：默认用 `build-static/apps/endtoend_optimized`，目录不存在时 `common.sh` 自动退回
`build/apps/endtoend_optimized`；也可用 `TCPSTACK_BIN` 指定。生成 build-static：

```bash
cmake -S . -B build-static -DCMAKE_BUILD_TYPE=Release
cmake --build build-static --target endtoend_optimized -j
```

## 目录

| 脚本 | 作用 |
|---|---|
| `common.sh` | 仓库路径、种子目录、`ns1`/`ns2` 建链与 netem、两端 qdisc 丢包统计 |
| `gen_seeds.sh` | 生成 64KB / 100KB / 1MB / 2MB / 10MB 固定种子文件 |
| `drop_std.sh` | usertcp 单档（默认标准模式：`std_mode` + ACK credit + 带宽 pacing；`EXTRA` 可传开关，如 `EXTRA="TCPSTACK_OPT=1 TCPSTACK_RTO_MAX=1000"` 切到增强模式） |
| `kern_drop.sh` | 内核 TCP CUBIC 同链路单档 |
| `kern_bbr.sh` | 内核 TCP BBR 同链路单档 |
| `tiers.sh` | 五组（共十档）矩阵；`bash bench/tiers.sh a 1` 等 |
| `run_all.sh` | 十档 × 三方跑 N 趟，`bash bench/run_all.sh 3` |
| `tun_loss.sh` | 真实 tun（`TCPOverIPv4UserSocket`）路径丢包压力验证 + SACK 抓包统计 |
| `fairness.sh` | 双流并发测试：同栈 `usertcp/cubic/bbr`，混合栈 `usertcp_bbr/usertcp_cubic` |
| `fairness_kernel.sh` | 内核 TCP 混合拥塞对照：`cubic_bbr/bbr_cubic/bbr_bbr/cubic_cubic`（每 socket 用 `tcp_cc_copy.py` 指定 CC） |
| `impair.sh` | 非理想链路：`IMPAIR=reorder|jitter|burst5|burst1|mix`，对照 `usertcp/cubic/bbr` |
| `results-2026-12-16.log` | 本轮十档 × 三方 × 三趟原始输出（中位值见 `PERFORMANCE.md`） |
| `results-extra-2026-12-16.log` | 补充测试原始输出（双流公平、非理想链路、64MB 长流、tun 回归、RTT200 2MB 稳定性） |
| `results-kernel-mix-2026-12-16.log` | 内核 CUBIC/BBR 混合拥塞对照原始输出（3 趟中位见 `PERFORMANCE.md`） |

## 公平性口径

- 数据链路为 `ns1`/`ns2` 的一对 veth（`veth1`/`veth2`，MTU 1548），usertcp 与内核 TCP 都从
  `ns1` 发往 `ns2`，即**数据方向一致**。
- netem（`delay`/`rate`/`limit`/`loss`）在 **`veth1` 与 `veth2` 两端同时**施加，数据包和 ACK
  走同一条对称链路；丢包档的丢包也同时作用于两个方向。
- `drop_std.sh` / `kern_*.sh` 结束时打印 `QDISC_NS1_VETH1` 与 `QDISC_NS2_VETH2` 的
  `Sent ... dropped ...`，用于核对两个方向真实丢包计数。
- `fairness_kernel.sh` 是两个内核 TCP 流（各用独立 socket 指定 `TCP_CONGESTION`）的混合对照，
  用来区分「usertcp 自身缺陷」与「BBRv1 对丢包型流的固有竞争偏斜」。
- 默认不设置 `TCPSTACK_OPT`：usertcp 跑标准模式基线；增强模式需要显式设置
  `EXTRA="TCPSTACK_OPT=1 TCPSTACK_RTO_MAX=1000"`，不与标准基线混跑。
- 标准模式默认 `TCPSTACK_CWND_GAIN=130`（仅稳态生效；Startup/Drain 固定 100）。A/B 可传
  `EXTRA="TCPSTACK_CWND_GAIN=100"` 回退上一轮窗口基线。

## 常用命令

```bash
# 生成种子（脚本也会自动调用）
bash bench/gen_seeds.sh

# 单档
LOSS=5 RATE=4mbit QLIMIT=32 FILE=bench/seeds/1m.bin TIMEOUT=120 bash bench/drop_std.sh
LOSS=5 RATE=4mbit QLIMIT=32 FILE=bench/seeds/1m.bin TIMEOUT=120 bash bench/kern_drop.sh
LOSS=5 RATE=4mbit QLIMIT=32 FILE=bench/seeds/1m.bin TIMEOUT=120 bash bench/kern_bbr.sh

# 十档 × 三方 × 三趟（输出每趟每档 usertcp/cubic/bbr 耗时，秒）
bash bench/run_all.sh 3

# 内核 TCP 混合拥塞对照（验证 BBR vs CUBIC 的固有偏斜）
bash bench/fairness_kernel.sh cubic_bbr
bash bench/fairness_kernel.sh bbr_cubic

# 真实 tun 5% 丢包（1MB，20Mbit，5ms，32 包队列）
bash bench/tun_loss.sh
```

第 1 行 `TIME` 为客户端从发起到完成的墙钟时间（秒）；`MATCH YES` 为全量内容 MD5 一致。

## 本轮实跑结果（2026-12-16）

- 补充测试（`fairness.sh` / `impair.sh` / 64MB 长流 / tun / RTT200 2MB 稳定性）：原始输出在 `results-extra-2026-12-16.log`，结论与表格见 `PERFORMANCE.md`「补充测试」一节。

- `bash bench/run_all.sh 3`：30 行结果完整（稳态 `cwnd_gain=130` + Startup 平台期 2 轮 + ProbeBW 窗口封顶 1.3×BDP + SACK 删段前带宽采样 + Startup 首丢排队排水），中位值表见仓库根目录 `PERFORMANCE.md`；原始输出在 `results-2026-12-16.log`。
- RTT200 + 双向 5% 组合：`LOSS=5 RATE=4mbit QLIMIT=48 DELAY=100ms FILE=bench/seeds/1m.bin TIMEOUT=80 bash bench/drop_std.sh`（1MB 7 趟中位 3.671s，BBR 3.521s；2MB 3 趟 6.338s vs 5.945s；该组数字未附仓库内原始日志）。
- `bash bench/tun_loss.sh`（1MB / 20Mbit / 5ms / limit32 / 双向 5% 丢包，2026-12-18 复测 3 趟，见 `results-tun-2026-12-18.log`）：
  `TIME 11.125 / 11.285 / 17.316`（中位 `11.285`）、`RCS 0`、`SIZE 1048576`、`MATCH YES`、`SACK_LINES 88~106`、
  `SYN_OPTIONS mss 1400,wscale 7,sackOK,eol`；两端 qdisc dropped 395~617 / 54~80。
