# UserTCP 用户态 TCP/IP 协议栈：拥塞控制实测

用户态 TCP/IP 协议栈（UDP 隧道），在 netns + veth + netem 链路上与 Linux 内核 CUBIC / BBR 对跑。主表数据测得于 2026-12-19，对应时钟虚拟化（发送端统一 `now_us_`，UDP 隧道循环改 `tick_us`；真实 TUN 路径仍按毫秒 `tick` 驱动）、UDP 发送 EAGAIN 积压队列与 persist 空 payload 防护后的标准模式，并修复了标准模式 `send_quota_` 只减不补导致的 5% 丢包双峰长尾。主表原始三趟日志见 `bench/results-2026-12-19.log`，5% 丢包追加 30 趟见 `bench/results-loss5-2026-12-19.log`。非理想链路/公平性/长流复测了 usertcp 侧，内核 CUBIC/BBR 对照沿用 2026-12-16 轮（本轮未重跑内核）。

## 现在的控制架构（标准模式）

```
实测带宽 bw_max (B/s) × gain_cc (千分比)
        ↓
发送速率 rate (B/s) ──→ 令牌池（每 tick 按 rate×dt 回填，cap = min(max(3×MSS, rate/1000), cwnd)）
        ↓
push()：新数据与重传都过令牌闸门 + 按窗口实时重算的发送额度
        ↓
cwnd = rate × RTprop × cwnd_gain（派生量，只作在途上限；稳态 cwnd_gain=1.3，Startup/Drain=1.0）
```

- 带宽发现用 BBR 式阶梯：Startup 2.885× → Drain 0.75× 排空 → ProbeBW `[1.25×, 0.75×, 1.0× ×6]`；带宽平台期连续 2 轮不涨即退出 Startup（BBRv1 为 3 轮），少灌一轮 2.885× 过冲。
- 带宽采样：每张 ACK 对累计确认段与 SACK 整段收下的原始段都采一次（微秒分母，重传段按 Karn 排除）；SACK 采样必须在删段之前做——此前 5% 丢包时乱序段先被 SACK 清掉，累计确认处只剩重传段可采，`bw_max` 卡在早期低值，`cwnd` 从 80KB 掉到 20KB 并触发 5~11 次 RTO。
- 标准模式默认：初始窗口 10 MSS（1460B）；`push()` 按「`min(cwnd, 对端窗口) −（未确认字节 − 已 SACK 字节 − 待重传队列字节）`」实时重算发送额度，待重传段视为已丢失、不计入在途。此前额度随 ACK 增量记账，cwnd 收缩或重传会把额度扣到 0 且只靠交付字节回补，ProbeBW 1.25× 探测期发不出增量，带宽估计逐步跌到 19.7~28.7KB/s，形成 16s 级自锁；Drain 期若待重传字节超过收缩后的 cwnd 也会卡死重传，因此额度同时扣除待重传字节。`first_loss_` 仅用于 Startup 首丢排水判定。
- Startup 排队丢包排水：仅当连接**首次丢包**发生在 Startup 且 RTT 已膨胀（`srtt > rtt_min + max(10ms, rtt_min/10)`）时，把 `gain_cc` 收到 1×bw 并保持 `2×rtt_min`；窗口内不叠乘退让，到点恢复 2.885×。首丢是随机误码的链路不触发，避免 RTT200+5% 组合档被误按住；无损长 RTT 的 Startup 过冲队列丢包则更快排空。
- 稳态窗口余量：`TCPSTACK_CWND_GAIN` 默认 130（只用于 ProbeBW/巡航）；Startup/Drain 仍用 100，避免与 2.885× / 0.75× pacing 叠加过冲。RTprop 是最小 RTT、不含排队，1.0×BDP 窗口一点排队就卡在途量；留 30% 余量把窄链路填满，同时不放大启动期丢包。稳态窗口按 `bw_max×RTprop×1.3` 封顶，不跟着探测期 1.25× rate 放大到 1.625×BDP，只让 pacing 探路。
- 丢包入口统一走 `cc_loss_punish_()`（SACK 洞 / dupack / RTO）：只有首次丢包发生在 Startup 且 RTT 已膨胀时，才把 `gain_cc` 收到 1×bw 并保持 `2×rtt_min` 排水；窄链路（≤16Mbps）直接按拥塞丢包处理，宽链路看丢包时在途是否顶满窗口。当前版本不做稳态 ×0.85 退让。
- 旧 CUBIC / PRR / ssthresh 代码已删除，不再存在「receive 改 cwnd、tick 又覆盖」的死分支。
- 非标准增强模式（`TCPSTACK_OPT=1`）单独保留作实验，不在下面主表内；复现旧 opt 口径需带 `TCPSTACK_RTO_MAX=1000`。

## 公平性口径

- 同一拓扑、同一方向：ns1（服务端）→ ns2（客户端）；netem 同时挂在两端 veth（`ns1 veth1` 数据方向、`ns2 veth2` ACK 方向），延迟、限速、丢包双向对称。
- `LOSS=1` / `LOSS=5` 表示**每个方向各 1% / 5%**，一个数据包一程被丢的概率约 2% / 9.75%，所以本轮丢包数字不能与旧版「仅数据方向 netem」的旧表直接对比。
- 文件由固定随机种子生成（`bench/gen_seeds.sh`）；usertcp 用清理后 `build-static/apps/endtoend_optimized`（`cmake -S . -B build-static -DCMAKE_BUILD_TYPE=Release && cmake --build build-static --target endtoend_optimized -j`；没有该目录时 `bench/common.sh` 自动退回 `build/apps/endtoend_optimized`），内核用 `build/apps/tcp_native`（CUBIC / BBR）；同轮串行跑三趟取中位数。RTT100 用 `DELAY=50ms`；RTT200 用 `DELAY=100ms` 且 `QLIMIT=48`。

## 终局对照（十档 × 三方 × 三趟，中位值，秒）

| 档位 | usertcp | CUBIC | BBR |
|---|---:|---:|---:|
| 64KB @4Mbps | **0.489** | 0.573 | 0.571 |
| 1MB @4Mbps | 2.742 | **2.624** | 2.623 |
| 1MB @1Mbps | 9.462 | **9.077** | 9.079 |
| 1MB @100Mbps | **0.798** | 0.926 | 0.965 |
| 10MB @100Mbps | **1.614** | 1.735 | 1.769 |
| 1MB 每方向 1% 丢包 | 2.855 | 3.189 | **2.623** |
| 1MB 每方向 5% 丢包 | 3.029* | 14.505 | **2.797** |
| 1MB RTT200 q48 | 3.682 | **3.207** | 3.242 |
| 2MB RTT200 q48 | 5.975 | **5.396** | 5.436 |
| 10MB @4Mbps | 22.973 | **22.332** | 22.899 |

\* 5% 丢包档主日志三趟为 2.942 / 3.029 / 3.927s（中位 3.029s）；追加 30 趟原始耗时 2.730~7.897s（中位 2.915s，均值 3.198s，p25 2.870s，p75 3.006s），30/30 `MATCH YES`、`RCS 0`，其中 2 趟约 6.1s / 7.9s，无 9s 以上样本，RTOFIRES 最大 3；合并主日志 3 趟共 33 趟中位 2.930s、最大 7.897s，0/33 超过 9s。修复前 10 趟中 2 趟约 16s（旧版二进制对照 10.5s / 25s），16s 级双峰已消除，仍保留偶发 6~8s 单点长尾，原始输出见 `bench/results-loss5-2026-12-19.log`。CUBIC 三趟 12.248 / 15.927 / 14.505s（中位 14.505s），BBR 三趟 2.797 / 3.686 / 2.680s（中位 2.797s）。

本轮实测结论：

1. **领先的档位**：64KB@4M（0.489s，快约 14%~15%）、100Mbps 两档（1MB 0.798s 快 14%~17%；10MB 1.614s 快 7%~9%）。
2. **丢包档**：1% 丢包 2.855s（BBR 2.623s，落后 8.8%；CUBIC 3.189s）；5% 丢包主表中位 3.029s（BBR 2.797s，落后 8.3%；CUBIC 14.505s），追加 30 趟与主日志合并 33 趟中位 2.930s，16s 级双峰长尾已消除，仍有 2/30 约 6.1s / 7.9s 的偶发单点长尾。
3. **长 RTT 无损档**：1MB RTT200 3.682s（三趟 3.682 / 3.737 / 3.544s；CUBIC 3.207s，+14.8%；BBR 3.242s，+13.6%）；2MB RTT200 5.975s（三趟 5.835 / 5.975 / 6.306s；CUBIC 5.396s，+10.7%；BBR 5.436s，+9.9%）。较 2026-12-18 的 3.465s / 5.684s 分别慢 6.3% / 5.1%，是额度按满窗实时重算后的取舍，详见「已知取舍与未解」。
4. **长 RTT + 高丢包组合（2026-12-19 复测 usertcp，内核对照沿用 2026-12-16）**：RTT200 + 双向 5% 下，1MB 7 趟为 5.783 / 3.550 / 3.729 / 3.717 / 4.070 / 3.679 / 3.690s（中位 3.717s，BBR 3.521s，+5.6%；2026-12-16 usertcp 中位 3.671s）；2MB 3 趟 5.972 / 6.122 / 6.004s（中位 6.004s，BBR 5.945s，+1.0%；2026-12-16 usertcp 中位 6.338s）。原始输出见 `bench/results-rtt200-loss5-2026-12-19.log`；其中 2026-12-16 的 usertcp（3.671s / 6.338s）与 BBR（3.521s / 5.945s）基线原始日志未入库，仅见于本文与 `bench/README.md`。
5. **其余档位**：1MB@4M 2.742s（落后 CUBIC 4.5%），1MB@1M 9.462s（落后 4.2%），10MB@4M 22.973s（落后 CUBIC 2.9%、BBR 0.3%）。

## 真实 tun 路径验证（非 UDP 隧道）

`bench/tun_loss.sh`：1MB、20Mbit、5ms、limit32、双向 5% 丢包、超时 90s。

| 项目 | 结果（2026-12-19 最终代码复测 3 趟） |
|---|---|
| 时间 / 返回码 | `TIME 13.100 / 15.943 / 18.292`（中位 `15.943`）/ `RCS 0`（原始输出 `bench/results-tun-2026-12-19.log`） |
| 大小 / 校验 | `SIZE 1048576` / `MATCH YES`（seed MD5 `b33a3a3f6ff69a280940fdbfcde5fe96`） |
| 握手选项 | `mss 1400,wscale 7,sackOK,eol` |
| SACK 证据 | tcpdump 抓到 `SACK_LINES 99~107` |
| 队列丢包 | `ut_v0` dropped 346~451 pkts（数据方向），`ut_v1` dropped 62~66 pkts（ACK 方向） |

TUN 路径由 `TCPOverIPv4UserSocket` 驱动（时钟仍按毫秒 `tick` 驱动），不调用 `set_std_mode`，`cwnd_init_` 为 false，走非标准 else 分支，不受本轮标准模式额度修复影响，5% 丢包下仍约 16s。此前修复的两处发送端缺陷仍然保留在案：① 非标准（TUN 直通）路径发送额度改为按「对端通告窗口 − 在途」直接推导，避免窗口重开时额度重复累积导致超窗发送与窗口边界停等；② 窗口更新阈值改为 `field/4` 的相对阈值，修复 wscale=7 时 `field>last_wu_field_+1024` 永远不成立的问题。此前还修复：SACK 只有 4 块时，累计 ACK 前进后 `hole_retx_edge_` 未清零，导致后续洞被同一闸门挡住、只能等 RTO；已在 SACK 分支累计确认前进时清零。

2026-12-16 旧版发送端曾测得 `TIME 12.777`、`SACK_LINES 88`、dropped 208 / 65（`bench/results-extra-2026-12-16.log:371`）；更早一轮 `TIME 12.427` 没有原始 stdout 入库。

## 补充测试（2026-12-19 usertcp 复测 + 2026-12-16 内核对照）

usertcp 侧原始输出见 `bench/results-impair-usertcp-2026-12-19.log`、`bench/results-fair-usertcp-2026-12-19.log`、`bench/results-long-2026-12-19.log`；CUBIC/BBR 内核栏位沿用 `bench/results-extra-2026-12-16.log`（本轮未重跑内核），所有场景数据完整性校验均为 `MATCH YES`。

### 非理想链路（1MB @4Mbps，q32，RTT100，3 趟中位，秒）

| 场景 | usertcp | CUBIC | BBR |
|---|---:|---:|---:|
| 乱序 10%（`reorder 10% 50%`） | 2.754 | 2.627 | 2.628 |
| 抖动 15ms normal（`delay 50ms 15ms distribution normal`） | 3.283 | 2.696 | 2.719 |
| 突发丢包（Gilbert-Elliot，约 5%/方向） | 3.003 | 26.560 | 2.884 |
| 混合（抖动 10ms + 1% 丢包 + 5% 乱序） | 2.977 | 2.774 | 2.683 |

- 突发丢包使用 `loss gemodel 5% 20% 10% 10%`（ping 实测双向丢失约 9.2%，近似原 5%/方向 iid 档）；usertcp 三趟 4.046 / 3.003 / 2.974s，中位 3.003s，较 2026-12-16 的 3.341s 改善，此前 7.988s 离群未在本轮 3 趟复现，但样本仅 3 趟且仍有 4.0s 样本，不据此宣称长尾完全消失。
- 抖动档 usertcp 落后约 21%~22%，仍是补充测试里相对差距最大的场景；乱序与混合档分别落后 CUBIC 约 4.8% / 7.3%。

### 双流公平性（1MB×2，4Mbps，q32，RTT100，3 趟中位）

| 组合 | usertcp 流完成（秒） | 内核流完成（秒） | 双流总时间中位（秒） |
|---|---:|---:|---:|
| usertcp ×2 | 4.694（范围 4.023~5.331） | — | 5.311 |
| CUBIC ×2 | — | 4.738（3.70~5.20） | 4.790 |
| BBR ×2 | — | 4.659（4.40~4.87） | 4.873 |
| usertcp + BBR（混合） | 6.772（6.772 / 6.494 / 8.647） | 3.319（3.319 / 3.445 / 3.185） | 6.822 |
| usertcp + CUBIC（混合） | 3.218（3.205 / 3.481 / 3.218） | 6.317（6.841 / 5.799 / 6.317） | 6.321 |

- 同栈双流 usertcp 总时间中位 5.311s，比 CUBIC 慢约 10.9%、比 BBR 慢约 9.0%；与 BBR 混跑时 BBR 流完成时间约为 usertcp 的 49%（usertcp 被压制约 2.04 倍），与 2026-12-16 的 1.84 倍同量级，仍是 BBRv1 浅队列不退让下的主要弱势组合。
- 与 CUBIC 混跑时 usertcp 仍占优（3.218 vs 6.317s），没有饥饿问题。
- **内核 TCP 混合对照**（`bash bench/fairness_kernel.sh {cubic_bbr|bbr_cubic}`，2026-12-16 轮，原始日志 `bench/results-kernel-mix-2026-12-16.log`）：内核 CUBIC + 内核 BBR 时，CUBIC 5.917s（5.896 / 6.432 / 5.917）vs BBR 3.307s（3.291 / 3.379 / 3.307）；反过来 CUBIC 6.356s（5.890 / 6.431 / 6.356）vs BBR 3.255s（3.287 / 3.191 / 3.255）。即 **Linux 自己的 CUBIC 与 BBR 混跑也被压制 1.8~2.0 倍**；usertcp 的 6.772 vs 3.319s（2.04 倍）与内核 CUBIC 同量级，该现象是 BBRv1 在浅队列下不退让、挤占丢包型流的固有竞争偏斜，不是 usertcp 独有缺陷。

### 长流与稳定性

- 64MB @100Mbps q50000 RTT100（2026-12-19 usertcp 三趟 6.445 / 6.448 / 6.450s，中位 6.448s；CUBIC 6.465s、BBR 6.500s 为 2026-12-16 内核基线），均校验通过，长流吞吐与内核基本一致。
- RTT200 2MB 主表三趟 5.835 / 5.975 / 6.306s（中位 5.975s）；2026-12-16 追加 5 趟中位 5.666s 为旧版数据，本轮未重复追加；2026-12-18 主表中位为 5.684s。
- `bench/tun_loss.sh` 与上面「真实 tun 路径验证」是同一轮：3 趟 `TIME 13.100 / 15.943 / 18.292`（中位 15.943）、`RCS 0`、`MATCH YES`、`SACK_LINES 99~107`、两端 qdisc dropped 346~451 / 62~66，原始输出见 `bench/results-tun-2026-12-19.log`。

### 补测暴露的剩余短板

- 无损/1% 档已接近内核；标准模式 5% iid 丢包消除了 16s 级双峰，但 30 趟追加中仍有 2 趟约 6.1s / 7.9s；真实 TUN 5% 路径仍约 16s（非标准模式，未走本次额度修复）；抖动档落后 BBR 约 21%，与 BBR 混跑仍被压制约 2.04 倍；长 RTT 无损档落后内核约 10%~15%。与 BBR 混跑的 1.84~2.04 倍压制已由内核 CUBIC 对照确认是 BBRv1 固有偏斜，不列为 usertcp 独有短板。

## 构建与验证

- 构建：`cmake -S . -B build && cmake --build build -j4`；静态优化二进制目标 `endtoend_optimized`。
- 测试：`ctest --test-dir build --output-on-failure`，覆盖 ByteStream、Wrap32、Reassembler（含超长 skip）、InternetChecksum（分段/1MB/多次大块输入）、TCPPeer 内存回环（含丢包重传）、零窗口 persist 与 persist 探针不退避、虚拟时钟 RTT 采样（`tcp_virtual_clock`，验证真实 sleep 不进入发送端时钟）。
- 2026-12-19 验证：Debug 构建与 ASan+UBSan 构建均构建成功且 warning 0，两套 CTest 各 9/9 通过（仓库共注册 9 个测试）。
- 验证：端到端文件传输均做全量 MD5 校验；benchmark 脚本与结果见 `bench/`。

## 主要开关

| 变量 | 默认 | 说明 |
|---|---|---|
| TCPSTACK_LOSS_GATE | 2000 | 丢包判据带宽门限（×1000 B/s = 16Mbps） |
| TCPSTACK_CWND_GAIN | 130 | 稳态在途窗口相对 rate×RTprop 的百分比（Startup/Drain 固定 100） |
| TCPSTACK_RTO_MAX | 1000 | RTO 上限（ms） |
| TCPSTACK_NET_STATS | 关 | 打印 `STATS` 统计 |
| TCPSTACK_OPT | 关 | 实验性增强模式；主表为标准模式 |
| TCPSTACK_NET / NET_BATCH / DGRAM_MAX | — / 32 / 1520 | UDP 隧道开关、每批段数、单个数据报上限 |
| TCPSTACK_MAXPAY | 1460（opt：shm 路径 16K，零拷贝时 1MB；UDP 隧道 opt 仍 1460） | 单段最大载荷 |
| TCPSTACK_WIN / WSHIFT / RCAP | — | 接收缓冲容量、窗口缩放、接收容量上限 |
| TCPSTACK_DROP_PCT / DROP_SALT | 0 | 发送端本地模拟丢包（百分比 / 哈希盐） |
| TCPSTACK_DIRECT_OUT / CLIENT_SKIP | 关 | 零拷贝直写 stdout / 客户端丢弃入站载荷 |
| TCPSTACK_PACE / PACE_CAP / RETX_CAP / BIGIW / EWMA | 关 | 调优与实验开关（pacing、令牌上限、重传上限、初始窗口、RTT 估计） |
| TCPSTACK_TIMING / BUSY / SPIN_US | 关 / — / 50 | 各阶段耗时打点、忙轮询、空闲自旋微秒 |

## 复现

```bash
cmake -S . -B build-static -DCMAKE_BUILD_TYPE=Release   # 可选：主基准使用的构建目录
cmake --build build-static --target endtoend_optimized -j
bash bench/gen_seeds.sh                 # 生成固定种子测试文件到 bench/seeds/
bash bench/tiers.sh a 1                 # 单趟 a 组；组别 a..e
bash bench/run_all.sh 3                 # 十档 × 三方 × 三趟，约 10~15 分钟
LOSS=5 RATE=4mbit QLIMIT=32 DELAY=50ms FILE=bench/seeds/1m.bin TIMEOUT=30 bash bench/drop_std.sh   # 单档 5% 丢包
EXTRA="TCPSTACK_OPT=1 TCPSTACK_RTO_MAX=1000" bash bench/drop_std.sh   # 实验 opt 口径（示例，见脚本）
bash bench/tun_loss.sh                  # 真实 tun 路径 5% 双向丢包 + SACK 验证
bash bench/fairness.sh usertcp          # 双流公平性（usertcp/cubic/bbr/usertcp_bbr/usertcp_cubic）
IMPAIR=burst5 bash bench/impair.sh usertcp   # 非理想链路（reorder/jitter/burst5/burst1/mix）
```

脚本需要 root，以及 `ip` / `tc` / `netem` / `tcpdump`；内核对照需要先构建 `tcp_native`，usertcp 主基准优先用 `build-static/apps/endtoend_optimized`（缺失时自动退回 `build/apps/endtoend_optimized`）。脚本说明见 `bench/README.md`。

## 已知取舍与未解

- 标准模式额度改为按满窗实时重算后，消除 5% 丢包 16s 双峰自锁的同时，长 RTT 无损档比 2026-12-18 略慢：1MB RTT200 3.465s → 3.682s（+6.3%），2MB RTT200 5.684s → 5.975s（+5.1%）；对照组 `TCPSTACK_CWND_GAIN=100` 未能消除差异，属于本次修复的实测取舍。
- 5% 丢包标准模式追加 30 趟仍有 2 趟约 6.1s / 7.9s（无 9s 以上样本），真实 TUN 路径仍约 16s（`bench/results-tun-2026-12-19.log`，走非标准分支，本轮未改）；1% 档也受噪声影响；2MB RTT200 仍落后内核约 10%。
- 双流公平性：同栈 1MB×2 同瓶颈总完成时间 5.311s vs BBR 4.873s / CUBIC 4.790s（3 趟中位，慢约 9.0% / 10.9%；脚本见 `bench/fairness.sh`）；与 BBR 混跑被压制约 2.04 倍（2026-12-16 为 1.84 倍），内核 CUBIC 同场景也被压制 1.8~2.0 倍，属 BBRv1 固有偏斜。
- 16Mbps 门限是经验值；`TCPSTACK_OPT` 为实验模式，默认标准模式是主基准口径。