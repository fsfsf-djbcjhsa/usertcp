#pragma once

#include "tcp_config.hh"

//! 文件描述符适配器基础功能
//! 详见 TCPOverIPv4OverTunFdAdapter
class FdAdapterBase
{
private:
  FdAdapterConfig _cfg {}; //!< 配置
  bool _listen=false;    //!< 是否处于监听状态

protected:
  FdAdapterConfig& config_mutable() {return _cfg;}

public:
  //! 设置监听标志
  //! l 为新值
  void set_listening(const bool l) {_listen=l;}

  //! 获取监听标志
  //! 是否正在监听新连接
  bool listening() const {return _listen;}

  //! 获取当前配置
  //! 返回 const 引用
  const FdAdapterConfig& config() const {return _cfg;}

  //! 获取当前配置（可修改）
  //! 返回可变引用
  FdAdapterConfig& config_mut() {return _cfg;}

  //! 时间流逝时定期调用
  void tick(const size_t unused [[maybe_unused]]) {}
};
