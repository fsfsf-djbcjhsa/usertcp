# UserTCP — 用户态 TCP/IP 协议栈

UserTCP 是一个使用 C++20 实现的 Linux 用户态 TCP/IP 协议栈，支持 UDP 隧道与 TUN 设备两条数据路径。项目覆盖 IPv4 转发与 ARP、TCP 可靠传输、BBR 风格拥塞控制、SACK/RACK 丢包恢复，以及和 Linux 内核 CUBIC / BBR 的对比测试。

## 功能

### IP 层
- IPv4 数据报解析、封装与转发
- 路由表最长前缀匹配、下一跳选择、TTL 递减与首部校验和重算
- ARP 请求/应答、缓存老化、待发队列与 ARP 请求节流
- 以太网帧收发与网络接口抽象

### TCP 传输层
- 连接建立与关闭、序号回绕处理、窗口缩放、延迟 ACK
- 字节流缓冲、乱序重组与发送端状态机
- TCP 选项解析与序列化：MSS、Window Scale、SACK-permitted、SACK block
- 零拷贝外部发送缓冲、64KB 批量收发

### 拥塞控制与丢包恢复
- BBR 风格拥塞控制：Startup / Drain / ProbeBW 状态机、带宽窗口采样、RTprop 估计、pacing 令牌桶、按 `bw × RTprop × gain` 派生的 cwnd
- SACK 区间合并裁剪与洞重传队列
- RACK-lite 丢包检测、TLP 尾包探测、自适应 RTO 退避
- Startup 首次排队丢包的临时排水策略

## 目录结构

```
.
├── src/                  # 协议栈核心：TCP 收发端、重组器、字节流、IP/路由/网络接口
├── util/                 # 事件循环、套接字封装、TCP/UDP/IP/ARP 工具与适配器
├── apps/                 # 端到端示例、TUN/UDP 隧道与内核 TCP 对照程序
├── tests/                # 自写核心测试：字节流、序号回绕、重组、TCP 回环
├── bench/                # netns + veth + netem 对比基准与真实 TUN 丢包验证
├── PERFORMANCE.md        # 完整性能数据、公平性口径与已知弱项
└── CMakeLists.txt
```

## 构建与测试

环境：Linux、C++20 编译器、CMake ≥ 3.24.2。

```bash
cmake -S . -B build
cmake --build build -j4
ctest --test-dir build --output-on-failure
```

测试覆盖 ByteStream、Wrap32 回绕、Reassembler 乱序重组与超长 skip 边界、校验和分段/超长输入，以及两个 TCPPeer 的内存回环传输、丢包重传、零窗口 persist 与 persist 探针不退避。

## 性能测试

基准拓扑为 `ns1` 与 `ns2` 两个网络命名空间，通过一对 veth 连接，并在两端 veth 上用 netem 施加对称的带宽、延迟和丢包。文件由固定种子生成，全量 MD5 校验通过；每档跑 3 趟取中位数，单位秒，越低越好。

| 场景 | UserTCP | CUBIC | BBR |
|---|---:|---:|---:|
| 64KB @4Mbps | **0.467** | 0.575 | 0.573 |
| 1MB @100Mbps | **0.805** | 0.926 | 0.965 |
| 10MB @100Mbps | **1.632** | 1.735 | 1.770 |
| 1MB 每方向 1% 丢包 | 2.689 | 3.720 | **2.653** |
| 1MB 每方向 5% 丢包 | 2.846 | 13.041 | **2.825** |
| 1MB RTT 200ms q48 | 3.314 | **3.203** | 3.243 |
| 2MB RTT 200ms q48 | 5.732 | **5.395** | 5.433 |

真实 TUN 路径（1MB、20Mbit、5ms、双向 5% 丢包，2026-12-18 复测 3 趟）完整传送并校验通过：`TIME 11.125 / 11.285 / 17.316`（中位 `11.285s`）、`MATCH YES`，抓包统计到 88~106 行 SACK，两端 qdisc dropped 395~617 / 54~80，原始输出见 `bench/results-tun-2026-12-18.log`。

完整十档数据、非理想链路（乱序/抖动/突发丢包）、双流公平性与设计细节见 [PERFORMANCE.md](PERFORMANCE.md)，脚本用法见 [bench/README.md](bench/README.md)。

## 已知限制

- IPv4 不包含分片与重组，路由只支持静态转发表
- 抖动和突发丢包场景与内核 BBR 仍有差距
- benchmark 与 TUN 测试需要 root 或相应网络权限，不能在普通无特权 CI 中直接运行

## 许可

本项目采用 [MIT License](LICENSE)。
