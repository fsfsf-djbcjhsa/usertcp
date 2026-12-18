#include "file_descriptor.hh"

#include "exception.hh"

#include <fcntl.h>
#include <iostream>
#include <stdexcept>
#include <sys/types.h>
#include <sys/uio.h>
#include <unistd.h>

using namespace std;

template<typename T>
T FileDescriptor::FDWrapper::CheckSystemCall(string_view s_attempt, T return_value) const
{
  if (return_value>=0) {
    return return_value;
  }

  if (non_blocking_ and (errno==EAGAIN or errno==EINPROGRESS)) {
    return 0;
  }

  throw unix_error {s_attempt};
}

template<typename T>
T FileDescriptor::CheckSystemCall(string_view s_attempt, T return_value) const
{
  if (not internal_fd_) {
    throw runtime_error("internal error: missing internal_fd_");
  }
  return internal_fd_->CheckSystemCall(s_attempt, return_value);
}

// fd 是 [open(2)] 等返回的文件描述符编号
FileDescriptor::FDWrapper::FDWrapper(int fd) : fd_(fd)
{
  if (fd<0) {
    throw runtime_error("invalid fd number:"+to_string(fd));
  }

  const int flags=CheckSystemCall("fcntl", fcntl(fd, F_GETFL)); // NOLINT(*-vararg)
  non_blocking_=flags&O_NONBLOCK;                                 // NOLINT(*-bitwise)
}

void FileDescriptor::FDWrapper::close()
{
  CheckSystemCall("close", ::close(fd_));
  eof_=closed_=true;
}

FileDescriptor::FDWrapper::~FDWrapper()
{
  try {
    if (closed_) {
      return;
    }
    close();
  } catch (const exception& e) {
    // 析构时不要抛异常
    cerr<<"Exception destructing FDWrapper: "<<e.what()<<"\n";
  }
}

// fd 是 [open(2)] 等返回的文件描述符编号
FileDescriptor::FileDescriptor(int fd) : internal_fd_(make_shared<FDWrapper>(fd)) {}

// duplicate() 用的私有构造函数
FileDescriptor::FileDescriptor(shared_ptr<FDWrapper> other_shared_ptr) : internal_fd_(move(other_shared_ptr))
{}

// 返回这个 FileDescriptor 的副本
FileDescriptor FileDescriptor::duplicate() const
{
  return FileDescriptor {internal_fd_};
}

// buffer 是要读入的字符串
void FileDescriptor::read(string& buffer)
{
  if (buffer.empty()) {
    buffer.resize(kReadBufferSize);
  }

  const ssize_t bytes_read=::read(fd_num(), buffer.data(), buffer.size());
  if (bytes_read<0) {
    if (internal_fd_->non_blocking_ and (errno==EAGAIN or errno==EINPROGRESS)) {
      buffer.clear();
      return;
    }
    throw unix_error {"read"};
  }

  register_read();

  if (bytes_read==0) {
    internal_fd_->eof_=true;
  }

  if (bytes_read>static_cast<ssize_t>(buffer.size())) {
    throw runtime_error("read() read more than requested");
  }

  buffer.resize(bytes_read);
}

size_t FileDescriptor::read_into(string& buffer, size_t max_len)
{
  // 容量只增不减：首次扩到 max_len 时清零一次，此后 size 不变，resize 成为 no-op
  if (buffer.size()<max_len) {
    buffer.resize(max_len);
  }
  const ssize_t bytes_read=::read(fd_num(), buffer.data(), std::min(max_len, buffer.size()));
  if (bytes_read<0) {
    if (internal_fd_->non_blocking_ and (errno==EAGAIN or errno==EINPROGRESS)) {
      return 0;
    }
    throw unix_error {"read"};
  }
  register_read();
  if (bytes_read==0) {
    internal_fd_->eof_=true;
  }
  return static_cast<size_t>(bytes_read);
}

void FileDescriptor::read(vector<string>& buffers)
{
  if (buffers.empty()) {
    return;
  }

  buffers.back().clear();
  buffers.back().resize(kReadBufferSize);

  vector<iovec> iovecs;
  iovecs.reserve(buffers.size());
  size_t total_size=0;
  for (const auto& x : buffers) {
    iovecs.push_back({const_cast<char*>(x.data()), x.size()}); // NOLINT(*-const-cast)
    total_size+=x.size();
  }

  const ssize_t bytes_read=::readv(fd_num(), iovecs.data(), static_cast<int>(iovecs.size()));
  if (bytes_read<0) {
    if (internal_fd_->non_blocking_ and (errno==EAGAIN or errno==EINPROGRESS)) {
      buffers.clear();
      return;
    }
    throw unix_error {"read"};
  }

  register_read();

  if (bytes_read>static_cast<ssize_t>(total_size)) {
    throw runtime_error("read() read more than requested");
  }

  size_t remaining_size=bytes_read;
  for (auto& buf : buffers) {
    if (remaining_size>=buf.size()) {
      remaining_size-=buf.size();
    } else {
      buf.resize(remaining_size);
      remaining_size=0;
    }
  }
}

size_t FileDescriptor::write(string_view buffer)
{
  return write(vector<string_view> {buffer});
}

size_t FileDescriptor::write(const vector<Ref<string>>& buffers)
{
  vector<string_view> views;
  views.reserve(buffers.size());
  for (const auto& x : buffers) {
    views.emplace_back(x.get());
  }
  return write(views);
}

size_t FileDescriptor::write(const vector<string_view>& buffers)
{
  vector<iovec> iovecs;
  iovecs.reserve(buffers.size());
  size_t total_size=0;
  for (const auto x : buffers) {
    iovecs.push_back({const_cast<char*>(x.data()), x.size()}); // NOLINT(*-const-cast)
    total_size+=x.size();
  }

  const ssize_t bytes_written
   =CheckSystemCall("writev", ::writev(fd_num(), iovecs.data(), static_cast<int>(iovecs.size())));
  register_write();

  if (bytes_written==0 and total_size!=0) {
    throw runtime_error("write returned 0 given non-empty input buffer");
  }

  if (bytes_written>static_cast<ssize_t>(total_size)) {
    throw runtime_error("write wrote more than length of input buffer");
  }

  return bytes_written;
}

void FileDescriptor::set_blocking(bool blocking)
{
  int flags=CheckSystemCall("fcntl", fcntl(fd_num(), F_GETFL)); // NOLINT(*-vararg)
  if (blocking) {
    flags^=(flags&O_NONBLOCK); // NOLINT(*-bitwise)
  } else {
    flags|=O_NONBLOCK; // NOLINT(*-bitwise)
  }

  CheckSystemCall("fcntl", fcntl(fd_num(), F_SETFL, flags)); // NOLINT(*-vararg)

  internal_fd_->non_blocking_=not blocking;
}

// 显式实例化：避免依赖隐式实例化，在 -O2 与 sanitize 组合下出现未定义符号
template int FileDescriptor::CheckSystemCall<int>(string_view, int) const;
template long FileDescriptor::CheckSystemCall<long>(string_view, long) const;
