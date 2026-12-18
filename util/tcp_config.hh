#pragma once

#include "address.hh"
#include "wrapping_integers.hh"

#include <cstddef>
#include <cstdint>

//! TCP 发送端与接收端的配置
class TCPConfig
{
public:
  static constexpr size_t DEFAULT_CAPACITY=64000; //!< 默认容量
  static constexpr size_t MAX_PAYLOAD_SIZE = 1000;  //!< 真实互联网下的保守最大负载
  static constexpr uint16_t TIMEOUT_DFLT=1000;    //!< 默认重传超时为 1 秒
  static constexpr unsigned MAX_RETX_ATTEMPTS=8;  //!< 放弃前的最大重传次数

  uint16_t rt_timeout=TIMEOUT_DFLT;      //!< 重传超时的初始值（毫秒）
  uint8_t window_shift=7;                //!< 窗口缩放位移（握手带 WS 选项协商；对端不支持时自动退回 0）
  size_t recv_capacity=DEFAULT_CAPACITY; //!< 接收容量（字节）
  size_t send_capacity=DEFAULT_CAPACITY; //!< 发送容量（字节）
  Wrap32 isn {137};                      //!< 默认初始序号（ISN）
};

//! FdAdapter 派生类的配置
class FdAdapterConfig
{
public:
  Address source {"0", 0};      //!< 源地址与端口
  Address destination {"0", 0}; //!< 目的地址与端口

  uint16_t loss_rate_dn=0; //!< 下行丢包率（供 LossyFdAdapter 使用）
  uint16_t loss_rate_up=0; //!< 上行丢包率（供 LossyFdAdapter 使用）
};
