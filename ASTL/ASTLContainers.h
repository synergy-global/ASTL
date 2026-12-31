#pragma once
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>
#include "ASTLAllocators.h"

namespace astl {

// Failure reasons only. Success is the value side of std::expected<T, Error>.
enum class Error {
  Overflow,        // container/string/map at capacity, or size/address arithmetic would overflow
  Empty,           // pop/back on empty container or queue
  OutOfRange,      // index or position outside [0, len] (or [0, len) for element access)
  NotFound,        // key absent in flat_map
  Truncated,       // fixed_string operation dropped characters (reported, content kept truncated)
  PoolExhausted,   // MmapPool has no free block
  ArenaExhausted,  // MmapArena cannot satisfy size + alignment
  NotInitialized,  // arena_vector / arena_buffer used before init, or init failed
  InvalidArgument, // e.g. alignment not a power of two, size 0 where forbidden
  EmptyCallable,   // call on an unbound fixed_function
  MappingFailed    // OS reservation/commit failed
};

// Static strings, so this never allocates and is safe on the audio thread.
[[nodiscard]] constexpr const char* error_message(Error e) noexcept {
  switch (e) {
    case Error::Overflow:        return "Capacity or arithmetic overflow";
    case Error::Empty:           return "Container or queue is empty";
    case Error::OutOfRange:      return "Index or position out of range";
    case Error::NotFound:        return "Key not found";
    case Error::Truncated:       return "String operation truncated";
    case Error::PoolExhausted:   return "Memory pool exhausted";
    case Error::ArenaExhausted:  return "Memory arena exhausted";
    case Error::NotInitialized:  return "Container or buffer not initialized";
    case Error::InvalidArgument: return "Invalid argument";
    case Error::EmptyCallable:   return "Call on unbound callable";
    case Error::MappingFailed:   return "OS memory mapping failed";
  }
  return "Unknown error";
}

  template <typename T, std::size_t N>
  class fixedVector {
    static_assert(N > 0, "fixedVector capacity must be > 0");
    static_assert(std::is_nothrow_destructible_v<T>,
                  "RT types must be nothrow destructible");
    static_assert(std::is_nothrow_move_constructible_v<T> ||
                      std::is_trivially_copyable_v<T>,
                  "RT types must not throw on move/copy");
  
  public:
    fixedVector() noexcept = default;
  
    ~fixedVector() noexcept { clear(); }
  
    fixedVector(const fixedVector& other) noexcept {
      static_assert(std::is_nothrow_copy_constructible_v<T> ||
                        std::is_trivially_copyable_v<T>,
                    "RT types must not throw on copy");
      if constexpr (std::is_trivially_copyable_v<T>) {
        if (other.length > 0) {
          std::memcpy(storage, other.storage, other.length * sizeof(T));
        }
        length = other.length;
      } else {
        for (std::size_t i = 0; i < other.length; ++i) {
          appendUnChecked(other[i]);
        }
      }
    }
  
    fixedVector& operator=(const fixedVector& other) noexcept {
      static_assert(std::is_nothrow_copy_constructible_v<T> ||
                        std::is_trivially_copyable_v<T>,
                    "RT types must not throw on copy");
      if (this != &other) {
        clear();
        if constexpr (std::is_trivially_copyable_v<T>) {
          if (other.length > 0) {
            std::memcpy(storage, other.storage, other.length * sizeof(T));
          }
          length = other.length;
        } else {
          for (std::size_t i = 0; i < other.length; ++i) {
            appendUnChecked(other[i]);
          }
        }
      }
      return *this;
    }
  
    fixedVector(fixedVector&& other) noexcept {
      if constexpr (std::is_trivially_copyable_v<T>) {
        if (other.length > 0) {
          std::memcpy(storage, other.storage, other.length * sizeof(T));
        }
        length = other.length;
        other.length = 0;
      } else {
        for (std::size_t i = 0; i < other.length; ++i) {
          appendUnChecked(std::move(other[i]));
        }
        other.clear();
      }
    }
  
    fixedVector& operator=(fixedVector&& other) noexcept {
      if (this != &other) {
        clear();
        if constexpr (std::is_trivially_copyable_v<T>) {
          if (other.length > 0) {
            std::memcpy(storage, other.storage, other.length * sizeof(T));
          }
          length = other.length;
          other.length = 0;
        } else {
          for (std::size_t i = 0; i < other.length; ++i) {
            appendUnChecked(std::move(other[i]));
          }
          other.clear();
        }
      }
      return *this;
    }
  
    // Returns the index of the new element, or Overflow when full.
    template <typename... Args>
    [[nodiscard]] std::expected<std::size_t, Error>
    emplace(Args&&... args) noexcept {
      if (length == N) [[unlikely]] return std::unexpected(Error::Overflow);
      appendUnChecked(std::forward<Args>(args)...);
      return length - 1;
    }
  
    [[nodiscard]] std::expected<std::size_t, Error> push(const T& val) noexcept {
      return emplace(val);
    }
    [[nodiscard]] std::expected<std::size_t, Error> push(T&& val) noexcept {
      return emplace(std::move(val));
    }
  
    // Returns the removed element, or Empty.
    std::expected<T, Error> pop() noexcept {
      if (length == 0) [[unlikely]] return std::unexpected(Error::Empty);
      T* last = slot(length - 1);
      std::expected<T, Error> out(std::move(*last));
      std::destroy_at(last);
      --length;
      return out;
    }

    // index in [0, size()]; index == size() appends. Elements at and after
    // index shift right. OutOfRange is checked before Overflow.
    [[nodiscard]] std::expected<void, Error>
    insert(std::size_t index, T value) noexcept {
      if (index > length) return std::unexpected(Error::OutOfRange);
      if (length == N) [[unlikely]] return std::unexpected(Error::Overflow);
      shiftInsert(index, std::move(value));
      return {};
    }

    // Removes the element at index. Later elements shift left.
    [[nodiscard]] std::expected<void, Error> erase(std::size_t index) noexcept {
      if (index >= length) return std::unexpected(Error::OutOfRange);
      shiftErase(index);
      return {};
    }

    // O(1). The last element moves into the gap; order is not preserved.
    [[nodiscard]] std::expected<void, Error>
    eraseUnordered(std::size_t index) noexcept {
      if (index >= length) return std::unexpected(Error::OutOfRange);
      swapErase(index);
      return {};
    }
  
    void clear() noexcept {
      if constexpr (!std::is_trivially_destructible_v<T>) {
        for (std::size_t i = length; i-- > 0;) {
          std::destroy_at(slot(i));
        }
      }
      length = 0;
    }
  
    T& operator[](std::size_t index) noexcept {
      assert(index < length);
      return *slot(index);
    }
  
    const T& operator[](std::size_t index) const noexcept {
      assert(index < length);
      return *slot(index);
    }
  
    std::size_t size() const noexcept { return length; }
    constexpr std::size_t capacity() const noexcept { return N; }
    bool empty() const noexcept { return length == 0; }
    bool full() const noexcept { return length == N; }
  
    T* data() noexcept { return length ? slot(0) : rawSlot(0); }
    const T* data() const noexcept { return length ? slot(0) : rawSlot(0); }
  
    T* begin() noexcept { return data(); }
    T* end() noexcept { return data() + length; }
    const T* begin() const noexcept { return data(); }
    const T* end() const noexcept { return data() + length; }
  
  private:
    // Pre: length < N.
    template <typename... Args>
    void appendUnChecked(Args&&... args) noexcept {
      static_assert(std::is_nothrow_constructible_v<T, Args...>,
                    "RT element constructor must be noexcept");
      std::construct_at(rawSlot(length), std::forward<Args>(args)...);
      ++length;
    }

    // Pre: index <= length < N.
    void shiftInsert(std::size_t index, T value) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      if (index < length) {
        std::construct_at(rawSlot(length), std::move(*slot(length - 1)));
        for (std::size_t k = length - 1; k > index; --k) {
          *slot(k) = std::move(*slot(k - 1));
        }
        std::destroy_at(slot(index));
      }
      std::construct_at(rawSlot(index), std::move(value));
      ++length;
    }

    // Pre: index < length.
    void shiftErase(std::size_t index) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      for (std::size_t k = index; k + 1 < length; ++k) {
        *slot(k) = std::move(*slot(k + 1));
      }
      --length;
      std::destroy_at(slot(length));
    }

    // Pre: index < length.
    void swapErase(std::size_t index) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      if (index + 1 != length) {
        *slot(index) = std::move(*slot(length - 1));
      }
      --length;
      std::destroy_at(slot(length));
    }
  
    T* rawSlot(std::size_t index) noexcept {
      return reinterpret_cast<T*>(storage + index * sizeof(T));
    }
  
    const T* rawSlot(std::size_t index) const noexcept {
      return reinterpret_cast<const T*>(storage + index * sizeof(T));
    }
  
    T* slot(std::size_t index) noexcept {
      return std::launder(rawSlot(index));
    }
  
    const T* slot(std::size_t index) const noexcept {
      return std::launder(rawSlot(index));
    }
  
    alignas(T) std::byte storage[N * sizeof(T)];
    std::size_t length = 0;
  };

  // Fixed-capacity vector whose storage is carved once from an MmapArena.
  //
  // The vector owns its elements but not the memory: destroying it runs element
  // destructors and leaves the bytes to the arena. Destroy or clear() it before
  // the arena is reset, rewound past it, or released.
  template <typename T>
  class arenaVector {
    static_assert(std::is_nothrow_destructible_v<T>,
                  "RT types must be nothrow destructible");
    static_assert(std::is_nothrow_move_constructible_v<T>,
                  "RT types must not throw on move");
  
  public:
    arenaVector() noexcept = default;
  
    ~arenaVector() noexcept { clear(); }
  
    // A copy needs destination storage, so it is explicit: see copy_into().
    arenaVector(const arenaVector&) = delete;
    arenaVector& operator=(const arenaVector&) = delete;
  
    arenaVector(arenaVector&& other) noexcept
        : elements(std::exchange(other.elements, nullptr)),
          length(std::exchange(other.length, 0)),
          cap(std::exchange(other.cap, 0)) {}
  
    arenaVector& operator=(arenaVector&& other) noexcept {
      if (this != &other) {
        clear();
        elements = std::exchange(other.elements, nullptr);
        length = std::exchange(other.length, 0);
        cap = std::exchange(other.cap, 0);
      }
      return *this;
    }
  
    // Setup/worker thread only. On failure the vector is left unchanged.
    // Initializing twice is InvalidArgument.
    [[nodiscard]] std::expected<void, Error>
    init(MmapArena& arena, std::size_t max_elements) noexcept {
      if (elements != nullptr || max_elements == 0) {
        return std::unexpected(Error::InvalidArgument);
      }
      if (max_elements > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
        return std::unexpected(Error::Overflow);
      }
      // allocate_raw, not allocate_array: elements are constructed on push, so
      // T does not have to be trivial.
      void* memory = arena.allocate_raw(max_elements * sizeof(T), alignof(T));
      if (memory == nullptr) return std::unexpected(Error::ArenaExhausted);
  
      elements = static_cast<T*>(memory);
      cap = max_elements;
      return {};
    }
  
    // Replaces dst's elements with copies of this vector's.
    [[nodiscard]] std::expected<void, Error>
    copyInto(arenaVector& dst) const noexcept {
      if (this == &dst) return {};
      if (dst.elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (dst.cap < length) return std::unexpected(Error::Overflow);
      dst.clear();
      for (std::size_t i = 0; i < length; ++i) {
        dst.appendUnChecked((*this)[i]);
      }
      return {};
    }
  
    // Returns the index of the new element.
    template <typename... Args>
    [[nodiscard]] std::expected<std::size_t, Error>
    emplace(Args&&... args) noexcept {
      if (elements == nullptr) [[unlikely]] {
        return std::unexpected(Error::NotInitialized);
      }
      if (length == cap) [[unlikely]] return std::unexpected(Error::Overflow);
      appendUnChecked(std::forward<Args>(args)...);
      return length - 1;
    }
  
    [[nodiscard]] std::expected<std::size_t, Error> push(const T& val) noexcept {
      return emplace(val);
    }
    [[nodiscard]] std::expected<std::size_t, Error> push(T&& val) noexcept {
      return emplace(std::move(val));
    }
  
    // Returns the removed element.
    std::expected<T, Error> pop() noexcept {
      if (elements == nullptr) [[unlikely]] {
        return std::unexpected(Error::NotInitialized);
      }
      if (length == 0) [[unlikely]] return std::unexpected(Error::Empty);
      T* last = slot(length - 1);
      std::expected<T, Error> out(std::move(*last));
      std::destroy_at(last);
      --length;
      return out;
    }

    // index in [0, size()]; index == size() appends. Elements at and after
    // index shift right. NotInitialized, then OutOfRange, then Overflow.
    [[nodiscard]] std::expected<void, Error>
    insert(std::size_t index, T value) noexcept {
      if (elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (index > length) return std::unexpected(Error::OutOfRange);
      if (length == cap) [[unlikely]] return std::unexpected(Error::Overflow);
      shiftInsert(index, std::move(value));
      return {};
    }

    // Removes the element at index. Later elements shift left.
    [[nodiscard]] std::expected<void, Error> erase(std::size_t index) noexcept {
      if (elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (index >= length) return std::unexpected(Error::OutOfRange);
      shiftErase(index);
      return {};
    }

    // O(1). The last element moves into the gap; order is not preserved.
    [[nodiscard]] std::expected<void, Error>
    eraseUnordered(std::size_t index) noexcept {
      if (elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (index >= length) return std::unexpected(Error::OutOfRange);
      swapErase(index);
      return {};
    }
  
    // Destroys the elements in reverse order and keeps the storage.
    void clear() noexcept {
      if constexpr (!std::is_trivially_destructible_v<T>) {
        for (std::size_t i = length; i-- > 0;) {
          std::destroy_at(slot(i));
        }
      }
      length = 0;
    }
  
    // Checked access.
    [[nodiscard]] std::expected<T*, Error> at(std::size_t index) noexcept {
      if (elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (index >= length) return std::unexpected(Error::OutOfRange);
      return slot(index);
    }
    [[nodiscard]] std::expected<const T*, Error>
    at(std::size_t index) const noexcept {
      if (elements == nullptr) return std::unexpected(Error::NotInitialized);
      if (index >= length) return std::unexpected(Error::OutOfRange);
      return slot(index);
    }
  
    // Unchecked in release builds.
    T& operator[](std::size_t index) noexcept {
      assert(index < length);
      return *slot(index);
    }
    const T& operator[](std::size_t index) const noexcept {
      assert(index < length);
      return *slot(index);
    }
  
    bool initialized() const noexcept { return elements != nullptr; }
    std::size_t size() const noexcept { return length; }
    std::size_t capacity() const noexcept { return cap; }
    bool empty() const noexcept { return length == 0; }
    bool full() const noexcept { return length == cap; }
  
    T* data() noexcept { return length ? slot(0) : elements; }
    const T* data() const noexcept { return length ? slot(0) : elements; }
  
    T* begin() noexcept { return data(); }
    T* end() noexcept { return data() + length; }
    const T* begin() const noexcept { return data(); }
    const T* end() const noexcept { return data() + length; }
  
  private:
    // Pre: initialized and length < cap.
    template <typename... Args>
    void appendUnChecked(Args&&... args) noexcept {
      static_assert(std::is_nothrow_constructible_v<T, Args...>,
                    "RT element constructor must be noexcept");
      std::construct_at(elements + length, std::forward<Args>(args)...);
      ++length;
    }

    T* rawSlot(std::size_t index) noexcept { return elements + index; }

    // Pre: initialized, index <= length < cap.
    void shiftInsert(std::size_t index, T value) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      if (index < length) {
        std::construct_at(rawSlot(length), std::move(*slot(length - 1)));
        for (std::size_t k = length - 1; k > index; --k) {
          *slot(k) = std::move(*slot(k - 1));
        }
        std::destroy_at(slot(index));
      }
      std::construct_at(rawSlot(index), std::move(value));
      ++length;
    }

    // Pre: initialized and index < length.
    void shiftErase(std::size_t index) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      for (std::size_t k = index; k + 1 < length; ++k) {
        *slot(k) = std::move(*slot(k + 1));
      }
      --length;
      std::destroy_at(slot(length));
    }

    // Pre: initialized and index < length.
    void swapErase(std::size_t index) noexcept {
      static_assert(std::is_nothrow_move_assignable_v<T>,
                    "RT element move assignment must be noexcept");
      if (index + 1 != length) {
        *slot(index) = std::move(*slot(length - 1));
      }
      --length;
      std::destroy_at(slot(length));
    }
  
    T* slot(std::size_t index) noexcept {
      return std::launder(elements + index);
    }
    const T* slot(std::size_t index) const noexcept {
      return std::launder(elements + index);
    }
  
    T* elements = nullptr;
    std::size_t length = 0;
    std::size_t cap = 0;
  };
  
} // namespace astl
