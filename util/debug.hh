#pragma once

#include <format>
#include <string_view>

// `debug` 可在任何地方调用，尽量在合适位置输出调试信息


// 跑测试时调试输出会关联到各测试步骤，并在失败时打印；
// 否则输出到 stderr
void debug_str(std::string_view message);

template<typename... Args>
// NOLINTNEXTLINE(cppcoreguidelines-missing-std-forward)
void debug(std::format_string<Args...> fmt [[maybe_unused]], Args&&... args [[maybe_unused]])
{
#ifndef NDEBUG
  debug_str(format(fmt, std::forward<Args>(args)...));
#endif
}

void set_debug_handler(void (*handler)(void*, std::string_view), void* arg);
void reset_debug_handler();
