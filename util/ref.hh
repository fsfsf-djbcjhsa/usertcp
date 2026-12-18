#pragma once

#include <optional>
#include <stdexcept>

/*
 * Ref<T> 表示对 T 的“借用”或“拥有”引用
 * 两种模式都能 const 访问内部对象；只有“拥有”模式能改
 */
template<typename T>
class Ref
{
  static_assert(std::is_nothrow_move_constructible_v<T>);
  static_assert(std::is_nothrow_move_assignable_v<T>);

public:
  // 默认构造：拥有的引用（默认构造对象）
  Ref()
    requires std::default_initializable<T>
    : obj_(std::in_place)
  {}

  // 右值构造：拥有的引用（从原对象移入）
  Ref(T&& obj) : obj_(std::move(obj)) {} // NOLINT(*-explicit-*)

  // 移动构造：从原对象移动
  Ref(Ref&& other) noexcept=default;

  // 移动赋值：从原对象移动
  Ref& operator=(Ref&& other) noexcept=default;

  // 从 const 引用借用（指向原对象）
  static Ref borrow(const T& obj)
  {
    Ref ret {uninitialized};
    ret.borrowed_obj_=&obj;
    return ret;
  }

  // 复制一个指向同一对象的借用 Ref
  Ref borrow() const
  {
    Ref ret {uninitialized};
    ret.borrowed_obj_=obj_.has_value() ? &obj_.value() : borrowed_obj_;
    return ret;
  }

#ifndef DISALLOW_REF_IMPLICIT_COPY
  // 拷贝构造：拥有的引用（从原对象复制）
  Ref(const Ref& other) : obj_(other.get()) {}

  // 拷贝赋值：拥有的引用（从原对象复制）
  Ref& operator=(const Ref& other)
  {
    if (this!=&other) {
      obj_=other.get();
      borrowed_obj_=nullptr;
    }
  }
#else
  // 禁止隐式拷贝
  Ref(const Ref& other)=delete;
  Ref& operator=(const Ref& other)=delete;
#endif

  ~Ref()=default;

  bool is_owned() const {return obj_.has_value();}
  bool is_borrowed() const {return not is_owned();}

  // 访问器

  // 对象 const 引用（拥有或借用）
  const T& get() const {return obj_.has_value() ? *obj_ : *borrowed_obj_;}

  // 对象可变引用（仅拥有）
  T& get_mut()
  {
    if (not obj_.has_value()) {
      throw std::runtime_error("attempt to mutate borrowed Ref");
    }
    return *obj_;
  }

  operator const T&() const {return get();} // NOLINT(*-explicit-*)
  operator T&() {return get_mut();}         // NOLINT(*-explicit-*)
  const T* operator->() const {return &get();}
  T* operator->() {return &get_mut();}

  explicit operator std::string_view() const
    requires std::is_convertible_v<T, std::string_view>
  {
    return get();
  }

  T release()
  {
    if (obj_.has_value()) {
      return std::move(*obj_);
    }

#ifndef DISALLOW_REF_IMPLICIT_COPY
    return get();
#else
    throw std::runtime_error("Ref::release() called on borrowed reference");
#endif
  }

private:
  const T* borrowed_obj_ {};
  std::optional<T> obj_ {};

  struct uninitialized_t
  {};
  static constexpr uninitialized_t uninitialized {};

  explicit Ref(uninitialized_t /*未使用*/) {}
};

template<typename T>
static Ref<T> borrow(const T& obj)
{
  return Ref<T>::borrow(obj);
}
