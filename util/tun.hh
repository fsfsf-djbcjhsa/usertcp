#pragma once

#include "file_descriptor.hh"

#include <string>

//! 指向 Linux TUN/TAP 设备的 FileDescriptor
class TunTapFD : public FileDescriptor
{
public:
  //! 打开已有的持久 TUN/TAP 设备
  explicit TunTapFD(const std::string& devname, bool is_tun);
};

//! 指向 Linux TUN 设备的 FileDescriptor
class TunFD : public TunTapFD
{
public:
  //! 打开已有的持久 TUN 设备
  explicit TunFD(const std::string& devname) : TunTapFD(devname, true) {}
};

//! 指向 Linux TAP 设备的 FileDescriptor
class TapFD : public TunTapFD
{
public:
  //! 打开已有的持久 TAP 设备
  explicit TapFD(const std::string& devname) : TunTapFD(devname, false) {}
};
