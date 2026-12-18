#pragma once

#include "file_descriptor.hh"
#include "random.hh"
#include "tcp_config.hh"
#include "tcp_segment.hh"

#include <optional>
#include <random>
#include <utility>

//! 给 FD 适配器增加随机丢包
template<typename AdapterT>
class LossyFdAdapter
{
private:
  //! _should_drop() 用的快速随机数
  std::default_random_engine _rand {get_random_engine()};

  //! 底层 FD 适配器
  AdapterT _adapter;

  //! 判断这次读/写是否丢包
  //! uplink=true 用上行丢包率，否则用下行
  //! 应该丢包返回 true
  bool _should_drop(bool uplink)
  {
    const auto& cfg=_adapter.config();
    const uint16_t loss=uplink ? cfg.loss_rate_up : cfg.loss_rate_dn;
    return loss!=0&&static_cast<uint16_t>(_rand())<loss;
  }

public:
  //! 返回底层 AdapterT 的 fd
  FileDescriptor& fd() {return _adapter.fd();}

  //! 用适配 AdapterT 的 fd 构造
  explicit LossyFdAdapter(AdapterT&& adapter) : _adapter(std::move(adapter)) {}

  //! 从底层 AdapterT 读，可能丢弃数据报
  //! 被丢弃或底层返回空时返回空 optional

  std::optional<TCPMessage> read()
  {
    auto ret=_adapter.read();
    if (_should_drop(false)) {
      return {};
    }
    return ret;
  }

  //! 写到底层 AdapterT，可能丢弃数据报
  //! seg 是要写或丢弃的段
  void write(const TCPMessage& seg)
  {
    if (_should_drop(true)) {
      return;
    }
    return _adapter.write(seg);
  }

  //! 分组
  //! 透传到下层 AdapterT

  void set_listening(const bool l) {_adapter.set_listening(l);} //!< 透传 FdAdapterBase::set_listening
  const FdAdapterConfig& config() const {return _adapter.config();} //!< 透传 FdAdapterBase::config
  FdAdapterConfig& config_mut() {return _adapter.config_mut();}     //!< 透传 FdAdapterBase::config_mut
  void tick(const size_t ms_since_last_tick) {_adapter.tick(ms_since_last_tick);}
};
