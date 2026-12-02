// std::atomic_ref for NDK r28's libc++ 19, which doesn't implement it yet
// (__cpp_lib_atomic_ref is commented out in its <version>). FEX needs it.
// Force-included into the FEX build with -include; inactive on toolchains that
// already provide atomic_ref. Built on the compiler's __atomic builtins.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstring>
#include <memory>
#include <thread>
#include <type_traits>

#if defined(__ANDROID__) && defined(_LIBCPP_VERSION) && !defined(__cpp_lib_atomic_ref)
namespace std {

template<class T>
class atomic_ref {
  static_assert(is_trivially_copyable_v<T>, "atomic_ref needs a trivially copyable type");
  T* ptr_;

  static constexpr int order(memory_order o) noexcept {
    switch (o) {
    case memory_order::relaxed: return __ATOMIC_RELAXED;
    case memory_order::consume: return __ATOMIC_CONSUME;
    case memory_order::acquire: return __ATOMIC_ACQUIRE;
    case memory_order::release: return __ATOMIC_RELEASE;
    case memory_order::acq_rel: return __ATOMIC_ACQ_REL;
    default: return __ATOMIC_SEQ_CST;
    }
  }
  // Failure order for the single-order compare_exchange overloads ([atomics.ref.ops]).
  static constexpr memory_order failure_of(memory_order o) noexcept {
    return o == memory_order::acq_rel ? memory_order::acquire : o == memory_order::release ? memory_order::relaxed : o;
  }
  static constexpr bool arithmetic = is_integral_v<T> && !is_same_v<T, bool>;

public:
  using value_type = T;
  static constexpr size_t required_alignment = alignof(T) < sizeof(T) && (sizeof(T) & (sizeof(T) - 1)) == 0 ? sizeof(T) : alignof(T);
  static constexpr bool is_always_lock_free = __atomic_always_lock_free(sizeof(T), 0);

  explicit atomic_ref(T& obj) noexcept : ptr_(addressof(obj)) {}
  atomic_ref(const atomic_ref&) noexcept = default;
  atomic_ref& operator=(const atomic_ref&) = delete;

  T operator=(T desired) const noexcept { store(desired); return desired; }
  operator T() const noexcept { return load(); }
  bool is_lock_free() const noexcept { return __atomic_is_lock_free(sizeof(T), ptr_); }

  void store(T v, memory_order o = memory_order::seq_cst) const noexcept { __atomic_store(ptr_, addressof(v), order(o)); }
  T load(memory_order o = memory_order::seq_cst) const noexcept {
    alignas(T) unsigned char buf[sizeof(T)];
    T* r = reinterpret_cast<T*>(buf);
    __atomic_load(ptr_, r, order(o));
    return *r;
  }
  T exchange(T v, memory_order o = memory_order::seq_cst) const noexcept {
    alignas(T) unsigned char buf[sizeof(T)];
    T* r = reinterpret_cast<T*>(buf);
    __atomic_exchange(ptr_, addressof(v), r, order(o));
    return *r;
  }
  bool compare_exchange_weak(T& expected, T desired, memory_order s, memory_order f) const noexcept {
    return __atomic_compare_exchange(ptr_, addressof(expected), addressof(desired), true, order(s), order(f));
  }
  bool compare_exchange_strong(T& expected, T desired, memory_order s, memory_order f) const noexcept {
    return __atomic_compare_exchange(ptr_, addressof(expected), addressof(desired), false, order(s), order(f));
  }
  bool compare_exchange_weak(T& expected, T desired, memory_order o = memory_order::seq_cst) const noexcept {
    return compare_exchange_weak(expected, desired, o, failure_of(o));
  }
  bool compare_exchange_strong(T& expected, T desired, memory_order o = memory_order::seq_cst) const noexcept {
    return compare_exchange_strong(expected, desired, o, failure_of(o));
  }

  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T fetch_add(T v, memory_order o = memory_order::seq_cst) const noexcept { return __atomic_fetch_add(ptr_, v, order(o)); }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T fetch_sub(T v, memory_order o = memory_order::seq_cst) const noexcept { return __atomic_fetch_sub(ptr_, v, order(o)); }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T fetch_and(T v, memory_order o = memory_order::seq_cst) const noexcept { return __atomic_fetch_and(ptr_, v, order(o)); }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T fetch_or(T v, memory_order o = memory_order::seq_cst) const noexcept { return __atomic_fetch_or(ptr_, v, order(o)); }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T fetch_xor(T v, memory_order o = memory_order::seq_cst) const noexcept { return __atomic_fetch_xor(ptr_, v, order(o)); }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator++() const noexcept { return fetch_add(1) + 1; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator--() const noexcept { return fetch_sub(1) - 1; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator+=(T v) const noexcept { return fetch_add(v) + v; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator-=(T v) const noexcept { return fetch_sub(v) - v; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator&=(T v) const noexcept { return fetch_and(v) & v; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator|=(T v) const noexcept { return fetch_or(v) | v; }
  template<class U = T, enable_if_t<atomic_ref<U>::arithmetic, int> = 0>
  T operator^=(T v) const noexcept { return fetch_xor(v) ^ v; }

  // No futex here: wait spins with a yield, notify is a no-op. Correct, not fast.
  void wait(T old, memory_order o = memory_order::seq_cst) const noexcept {
    for (;;) {
      T now = load(o);
      if (memcmp(addressof(now), addressof(old), sizeof(T)) != 0) {
        return;
      }
      this_thread::yield();
    }
  }
  void notify_one() const noexcept {}
  void notify_all() const noexcept {}
};

} // namespace std
#endif
