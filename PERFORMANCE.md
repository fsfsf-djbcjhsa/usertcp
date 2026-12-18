# UserTCP 用户态 TCP/IP 协议栈：拥塞控制实测

用户态 TCP/IP 协议栈（UDP 隧道），在 netns + veth + netem 链路上与 Linux 内核 CUBIC / BBR 对跑。数据测得于 2026-12-16，对应清理死代码、稳态窗口余量、启动期/探测期过冲收敛与 Startup 首丢排队排水后的标准模式；原始三趟日志见 `bench/results-2026-12-16.log`。

## 现在的控制架构（标准模式）

```
实测带宽 bw_max (B/ms) × gain_cc (千分比)
        ↓
发送速率 rate (B/ms) ──→ 令牌池（每 tick 按 rate 回填，cap = min(max(3×MSS, rate), cwnd)）
        ↓
push()：新数据与重传都过令牌闸门 + credit（按 ACK 放行字节）
        ↓
cwnd = rate × RTprop × cwnd_gain（派生量，只作在途上限；稳态 cwnd_gain=1.3，Startup/Drain=1.0）
```

- 带宽发现用 BBR 式阶梯：Startup 2.885× → Drain 0.75× 排空 → ProbeBW `[1.25×, 0.75×, 1.0× ×6]`；带宽平台期连续 2 轮不涨即退出 Startup（BBRv1 为 3 轮），少灌一轮 2.885× 过冲。
- 带宽采样：每张 ACK 对累计确认段与 SACK 整段收下的原始段都采一次（微秒分母，重传段按 Karn 排除）；SACK 采样必须在删段之前做——此前 5% 丢包时乱序段先被 SACK 清掉，累计确认处只剩重传段可采，`bw_max` 卡在早期低值，`cwnd` 从 80KB 掉到 20KB 并触发 5~11 次 RTO。
- 标准模式默认：初始窗口 10 MSS（1460B）；发送额度 `send_quota_` 随每次新 ACK 增加 `deliv_new`，上限 `min(cwnd, 对端窗口)`；`first_loss_` 仅用于 Startup 首丢排水判定。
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
| 64KB @4Mbps | **0.467** | 0.575 | 0.573 |
| 1MB @4Mbps | 2.711 | **2.624** | **2.624** |
| 1MB @1Mbps | 9.388 | **9.078** | **9.078** |
| 1MB @100Mbps | **0.805** | 0.926 | 0.965 |
| 10MB @100Mbps | **1.632** | 1.735 | 1.770 |
| 1MB 每方向 1% 丢包 | 2.689 | 3.720 | **2.653** |
| 1MB 每方向 5% 丢包 | 2.846 | 13.041 | **2.825** |
| 1MB RTT200 q48 | 3.314 | **3.203** | 3.243 |
| 2MB RTT200 q48 | 5.732 | **5.395** | 5.433 |
| 10MB @4Mbps | 22.844 | **22.331** | 22.898 |

本轮实测结论：

1. **领先的档位**：64KB@4M（0.467s，快约 19%）、100Mbps 两档（1MB 0.805s 快 13%~17%；10MB 1.632s 快 5.9%~7.8%）。
2. **丢包档**：1% 丢包 2.689s（CUBIC 3.720s、BBR 2.653s，仅落后 1.4%）；5% 丢包 2.846s（CUBIC 13.041s、BBR 2.825s，落后 0.7%）；SACK 删段前带宽采样保持有效。
3. **长 RTT 无损档**：Startup 首丢排队排水后，RTT200 1MB 由 3.566→3.314s（-7.1%，三趟 3.281~3.337s；CUBIC 3.203s，+3.5%；BBR 3.243s，+2.2%）；RTT200 2MB 5.732s（三趟 5.669~5.791s；CUBIC 5.395s，+6.2%；BBR 5.433s，+5.5%），与上一轮 5.734s 持平；追加 5 趟后合并 8 趟中位 5.671s（vs CUBIC +5.1%）。
4. **长 RTT + 高丢包组合**：RTT200 + 双向 5% 下，1MB 7 趟中位 3.671s（BBR 3.521s，+4.3%；三趟常规档 2.846s 与 BBR 2.825s 接近；组合档 7 趟 3.467~6.001s，中位 3.671s，偶发 6s 离群）；2MB 3 趟中位 6.338s（BBR 5.945s，+6.6%）。该组合档未保留仓库内原始日志，复现命令见 `bench/README.md`。
5. **其余档位**：1MB@4M 2.711s（落后 3.3%），1MB@1M 9.388s（落后 3.4%），10MB@4M 22.844s（比 BBR 快 0.2%，落后 CUBIC 2.3%）。

## 真实 tun 路径验证（非 UDP 隧道）

`bench/tun_loss.sh`：1MB、20Mbit、5ms、limit32、双向 5% 丢包、超时 90s。

| 项目 | 结果（2026-12-18 复测 3 趟） |
|---|---|
| 时间 / 返回码 | `TIME 11.125 / 11.285 / 17.316`（中位 `11.285`）/ `RCS 0`（原始输出 `bench/results-tun-2026-12-18.log`） |
| 大小 / 校验 | `SIZE 1048576` / `MATCH YES`（seed MD5 `9834fccd0b6639ff0d4734c4a0ac238c`） |
| 握手选项 | `mss 1400,wscale 7,sackOK,eol` |
| SACK 证据 | tcpdump 抓到 `SACK_LINES 88~106` |
| 队列丢包 | `ut_v0` dropped 395~617 pkts（数据方向），`ut_v1` dropped 54~80 pkts（ACK 方向） |

复测前发现并修复两处发送端缺陷：① 标准模式改造时把非标准（TUN 直通）路径的发送额度也改成 `send_quota_` 信用累积，窗口重开后额度重复累加、允许超窗发送，随后在窗口边界停等（90s 只传约 180KB）——已改为按「对端通告窗口 − 在途」直接推导；② 窗口更新阈值 `field>last_wu_field_+1024` 用的是缩放后的窗口字段，wscale=7 时字段上限只有 500、条件永远不成立——已改为 `field/4` 的相对阈值。

该测试此前还定位并修复：SACK 只有 4 块时，累计 ACK 前进后 `hole_retx_edge_` 未清零，导致后续洞被同一闸门挡住、只能等 RTO；已在 SACK 分支累计确认前进时清零。

2026-12-16 旧版发送端曾测得 `TIME 12.777`、`SACK_LINES 88`、dropped 208 / 65（`bench/results-extra-2026-12-16.log:371`）；更早一轮 `TIME 12.427` 没有原始 stdout 入库。


## 补充测试（2026-12-16：非理想链路 / 并发 / 长流）

原始日志见 `bench/results-extra-2026-12-16.log`，所有场景数据完整性校验均为 `MATCH YES`。

### 非理想链路（1MB @4Mbps，q32，RTT100，3 趟中位，秒）

| 场景 | usertcp | CUBIC | BBR |
|---|---:|---:|---:|
| 乱序 10%（`reorder 10% 50%`） | 2.828 | 2.627 | 2.628 |
| 抖动 15ms normal（`delay 50ms 15ms distribution normal`） | 3.270 | 2.696 | 2.719 |
| 突发丢包（Gilbert-Elliot，约 5%/方向） | 3.341 | 26.560 | 2.884 |
| 混合（抖动 10ms + 1% 丢包 + 5% 乱序） | 3.070 | 2.774 | 2.683 |

- 突发丢包使用 `loss gemodel 5% 20% 10% 10%`（ping 实测双向丢失约 9.2%，近似原 5%/方向 iid 档）；usertcp 三趟 7.988 / 3.341 / 2.923，中位 3.341，出现一次 8.0s 离群；BBR 2.884s 基本不受突发影响，CUBIC 退化到 26.560s。
- 抖动档 usertcp 落后约 21%，是补充测试里相对差距最大的场景；乱序与混合档分别落后约 7.7% / 14.4%。

### 双流公平性（1MB×2，4Mbps，q32，RTT100，3 趟中位）

| 组合 | usertcp 流完成（秒） | 内核流完成（秒） | 双流总时间中位（秒） |
|---|---:|---:|---:|
| usertcp ×2 | 4.865（范围 4.24~5.14） | — | 5.154 |
| CUBIC ×2 | — | 4.738（3.70~5.20） | 4.790 |
| BBR ×2 | — | 4.659（4.40~4.87） | 4.873 |
| usertcp + BBR（混合） | 5.808（7.406 / 5.730 / 5.808） | 3.159（2.983 / 3.159 / 3.165） | 5.861 |
| usertcp + CUBIC（混合） | 4.361（4.051 / 4.361 / 4.364） | 5.121（5.150 / 4.894 / 5.121） | 5.127 |

- 同栈双流 usertcp 比 CUBIC 慢约 7.6%；更明显的是**与 BBR 混跑**：BBR 完成时间约为 usertcp 的 54%，usertcp 被压制近 2 倍。
- 与 CUBIC 混跑时 usertcp 略占优（4.36 vs 5.12s），没有饥饿问题。
- **内核 TCP 混合对照**（`bash bench/fairness_kernel.sh {cubic_bbr|bbr_cubic}`，3 趟中位，原始日志 `bench/results-kernel-mix-2026-12-16.log`）：内核 CUBIC + 内核 BBR 时，CUBIC 5.917s（5.896 / 6.432 / 5.917）vs BBR 3.307s（3.291 / 3.379 / 3.307）；反过来 CUBIC 6.356s（5.890 / 6.431 / 6.356）vs BBR 3.255s（3.287 / 3.191 / 3.255）。即 **Linux 自己的 CUBIC 与 BBR 混跑也被压制 1.8~2.0 倍**；usertcp 的 5.808 vs 3.159s（1.84 倍）与内核 CUBIC 同量级且中位略好。该现象是 BBRv1 在浅队列下不退让、挤占丢包型流的固有竞争偏斜，不是 usertcp 独有缺陷。

### 长流与稳定性

- 64MB @100Mbps q50000 RTT100（3 趟）：usertcp 6.497s（6.489~6.504）、CUBIC 6.465s、BBR 6.500s，均校验通过，长流吞吐与内核基本一致。
- RTT200 2MB 追加 5 趟：5.673 / 5.881 / 5.665 / 5.661 / 5.666s，中位 5.666s；合并主表 3 趟共 8 趟中位 5.671s（vs CUBIC 5.395s，+5.1%），主表 5.732s 是偏上样本。
- `bench/tun_loss.sh` 回归与上面「真实 tun 路径验证」是同一轮：3 趟 `TIME 11.125 / 11.285 / 17.316`（中位 11.285）、`RCS 0`、`MATCH YES`、`SACK_LINES 88~106`、两端 qdisc dropped 395~617 / 54~80，原始输出见 `bench/results-tun-2026-12-18.log`。

### 补测暴露的剩余短板

- 理想 iid 丢包/无损档已接近内核；**抖动（+20%~21%）与突发丢包（+16% 且偶发长尾）**仍是真实差距。与 BBR 混跑的 1.84 倍压制已由内核 CUBIC 对照确认是 BBRv1 固有偏斜，不列为 usertcp 短板。

## 构建与验证

- 构建：`cmake -S . -B build && cmake --build build -j4`；静态优化二进制目标 `endtoend_optimized`。
- 测试：`ctest --test-dir build --output-on-failure`，覆盖 ByteStream、Wrap32、Reassembler（含超长 skip）、InternetChecksum（分段/1MB 输入）、TCPPeer 内存回环（含丢包重传）、零窗口 persist 与 persist 探针不退避。
- 验证：端到端文件传输均做全量 MD5 校验；benchmark 脚本与结果见 `bench/`。

## 主要开关

| 变量 | 默认 | 说明 |
|---|---|---|
| TCPSTACK_LOSS_GATE | 2000 | 丢包判据带宽门限（B/ms = 16Mbps）；低于它视为拥塞丢包 |
| TCPSTACK_CWND_GAIN | 130 | 稳态在途窗口相对 rate×RTprop 的百分比（Startup/Drain 固定 100） |
| TCPSTACK_RTO_MAX | 1000 | RTO 上限（ms） |
| TCPSTACK_NET_STATS | 关 | 打印 `STATS` 统计 |
| TCPSTACK_OPT | 关 | 实验性增强模式；主表为标准模式 |
| TCPSTACK_NET / NET_BATCH / DGRAM_MAX | — / 32 / 1520 | UDP 隧道开关、每批段数、单个数据报上限 |
| TCPSTACK_MAXPAY | 1460（opt 16K） | 单段最大载荷；零拷贝模式自动放大 |
| TCPSTACK_WIN / WSHIFT / RCAP | — | 接收缓冲容量、窗口缩放、接收容量上限 |
| TCPSTACK_DROP_PCT / DROP_SALT | 0 | 发送端本地模拟丢包（百分比 / 哈希盐） |
| TCPSTACK_DIRECT_OUT / CLIENT_SKIP | 关 | 零拷贝直写 stdout / 客户端丢弃入站载荷 |
| TCPSTACK_PACE / PACE_CAP / CWND_FLOOR / RETX_CAP / NO_BDP / BIGIW / EWMA | 关 | 调优与实验开关（pacing、窗口下限、重传上限、初始窗口、RTT 估计） |
| TCPSTACK_TIMING / BUSY / SPIN_US | 关 / — / 50 | 各阶段耗时打点、忙轮询、空闲自旋微秒 |

## 复现

```bash
cmake -S . -B build-static -DCMAKE_BUILD_TYPE=Release   # 可选：主基准使用的构建目录
cmake --build build-static --target endtoend_optimized -j
bash bench/gen_seeds.sh                 # 生成固定种子测试文件到 bench/seeds/
bash bench/tiers.sh a 1                 # 单趟 a 组；组别 a..e
bash bench/run_all.sh 3                 # 十档 × 三方 × 三趟，约 10~15 分钟
bash bench/drop_std.sh                  # 单档 usertcp（可用 LOSS/RATE/QLIMIT/DELAY/FILE 覆盖）
EXTRA="TCPSTACK_OPT=1 TCPSTACK_RTO_MAX=1000" bash bench/drop_std.sh   # 实验 opt 口径（示例，见脚本）
bash bench/tun_loss.sh                  # 真实 tun 路径 5% 双向丢包 + SACK 验证
```

脚本需要 root，以及 `ip` / `tc` / `netem` / `tcpdump`；内核对照需要先构建 `tcp_native`，usertcp 主基准优先用 `build-static/apps/endtoend_optimized`（缺失时自动退回 `build/apps/endtoend_optimized`）。脚本说明见 `bench/README.md`。

## 已知取舍与未解

- 双流公平性：同栈 1MB×2 同瓶颈总完成时间 5.154s vs BBR 4.873s / CUBIC 4.790s（3 趟中位，慢约 5.8% / 7.6%；脚本见 `bench/fairness.sh`）；与 BBR 混跑的压制现象已由内核混跑对照确认是 BBRv1 固有偏斜。
- 5% 对称高丢包经 SACK 采样修复后中位贴近 BBR，但单趟方差仍大（三趟 3.048/2.846/2.759s，见 `bench/results-2026-12-16.log`）；1% 档也受噪声影响；2MB RTT200 仍落后内核约 6%。
- 16Mbps 门限是经验值；`TCPSTACK_OPT` 为实验模式，默认标准模式是主基准口径。
