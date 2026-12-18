#pragma once

#include "ref.hh"
#include <cstddef>
#include <memory>
#include <vector>

// 引用计数的文件描述符句柄
class FileDescriptor
{
  // FDWrapper：内核文件描述符句柄
  // FileDescriptor 里存一个指向 FDWrapper 的 shared_ptr
  class FDWrapper
  {
  public:
    int fd_;                    // 内核返回的文件描述符编号
    bool eof_=false;          // 是否到达 EOF
    bool closed_=false;       // 是否已关闭
    bool non_blocking_=false; // 是否非阻塞
    unsigned read_count_=0;   // 读取次数
    unsigned write_count_=0;  // 写入次数

    // 用内核返回的文件描述符编号构造
    explicit FDWrapper(int fd);
    // 析构时关闭文件描述符
    ~FDWrapper();
    // 对 FDWrapper::fd_ 调用 [close(2)]
    void close();

    template<typename T>
    T CheckSystemCall(std::string_view s_attempt, T return_value) const;

    // FDWrapper 不能拷贝或移动
    FDWrapper(const FDWrapper& other)=delete;
    FDWrapper& operator=(const FDWrapper& other)=delete;
    FDWrapper(FDWrapper&& other)=delete;
    FDWrapper& operator=(FDWrapper&& other)=delete;
  };

  // 共享 FDWrapper 的引用计数句柄
  std::shared_ptr<FDWrapper> internal_fd_;

  // 私有构造：复制 FileDescriptor（增加引用计数）
  explicit FileDescriptor(std::shared_ptr<FDWrapper> other_shared_ptr);

protected:
  // read() 分配的缓冲区大小
  static constexpr size_t kReadBufferSize=65536;

  void set_eof() {internal_fd_->eof_=true;}// 置 EOF
  void register_read() {++internal_fd_->read_count_;}   // 读计数加一
  void register_write() {++internal_fd_->write_count_;} // 写计数加一

  template<typename T>
  T CheckSystemCall(std::string_view s_attempt, T return_value) const;

public:
  // 用内核返回的文件描述符编号构造
  explicit FileDescriptor(int fd);

  // 释放 shared_ptr；引用归零时 FDWrapper 析构会调用 close()
  ~FileDescriptor()=default;

  // 读到 `buffer`
  void read(std::string& buffer);

  // 读最多 max_len 字节进 buffer，容量只增不减（避免每轮 resize 的零初始化）
  // 返回实际读到的字节数，有效数据在 buffer.data() 起始处；buffer.size() 仅保证 >= 该值
  size_t read_into(std::string& buffer, size_t max_len);
  void read(std::vector<std::string>& buffers);

  // 尝试写一个缓冲区
  // 返回写入字节数
  size_t write(std::string_view buffer);
  size_t write(const std::vector<std::string_view>& buffers);
  size_t write(const std::vector<Ref<std::string>>& buffers);

  // 关闭底层文件描述符
  void close() {internal_fd_->close();}

  // 显式复制 FileDescriptor，增加 FDWrapper 引用计数
  FileDescriptor duplicate() const;

  // 设置阻塞(true) / 非阻塞(false)
  void set_blocking(bool blocking);

  // 文件大小
  off_t size() const;

  // FDWrapper 访问器
  int fd_num() const {return internal_fd_->fd_;}                        // 底层描述符编号
  bool eof() const {return internal_fd_->eof_;}                         // EOF 标志
  bool closed() const {return internal_fd_->closed_;}                   // 关闭标志
  unsigned int read_count() const {return internal_fd_->read_count_;}   // 读取次数
  unsigned int write_count() const {return internal_fd_->write_count_;} // 写入次数

  // 拷贝/移动构造与赋值
  // FileDescriptor 可移动，但不能隐式拷贝（见 duplicate()）
  FileDescriptor(const FileDescriptor& other)=delete;            // 禁止拷贝构造
  FileDescriptor& operator=(const FileDescriptor& other)=delete; // 禁止拷贝赋值
  FileDescriptor(FileDescriptor&& other)=default;                // 允许移动构造
  FileDescriptor& operator=(FileDescriptor&& other)=default;     // 允许移动赋值
};
