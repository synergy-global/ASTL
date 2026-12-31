
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#if defined(_WIN32)

#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#else

#include <sys/mman.h>
#include <unistd.h>

#ifndef MAP_ANONYMOUS
#ifdef MAP_ANON
#define MAP_ANONYMOUS MAP_ANON
#endif
#endif

#endif

namespace astl {

// ============================================================================
// 0. Utility functions
// ============================================================================

// Query OS hardware page size.
// Never assume 4096: Apple Silicon commonly uses 16 KB pages.
[[nodiscard]] inline std::size_t system_page_size() noexcept {
  static const std::size_t page_size = []() noexcept -> std::size_t {
#if defined(_WIN32)
    SYSTEM_INFO info{};
    GetSystemInfo(&info);

    return static_cast<std::size_t>(info.dwPageSize);

#else
    const long sz = sysconf(_SC_PAGESIZE);

    return sz > 0 ? static_cast<std::size_t>(sz) : 4096;

#endif
  }();

  return page_size;
}

// Checked power-of-two alignment.
// Returns false instead of allowing integer overflow.
[[nodiscard]] constexpr bool checked_align_up(std::size_t value,
                                              std::size_t alignment,
                                              std::size_t &result) noexcept {

  if (alignment == 0 || (alignment & (alignment - 1)) != 0) {
    return false;
  }

  const std::size_t mask = alignment - 1;

  if (value > std::numeric_limits<std::size_t>::max() - mask) {
    return false;
  }

  result = (value + mask) & ~mask;

  return true;
}

[[nodiscard]] constexpr bool is_power_of_two(std::size_t value) noexcept {

  return value != 0 && (value & (value - 1)) == 0;
}

// ============================================================================
// 1. OS Virtual Memory Slab
//
// Master virtual address reservation with page-aligned partitions.
//
// Reserve:
//   Reserves virtual address space only.
//
// Carve:
//   Commits memory and optionally prefaults/locks it.
//
// Guard pages:
//   Remain inaccessible between partitions.
//
// Thread safety:
//   Initialization/shutdown thread only.
// ============================================================================

struct PartitionOptions {
  bool prefault = true;
  bool lock_in_ram = false;
  bool add_guard_page = true;
};

// Keep partitions few per plugin instance. Each carve (and optional
// guard page) can split VMAs via mprotect; many instances × many
// partitions can hit Linux vm.max_map_count.

class VirtualMemorySlab {
public:
  VirtualMemorySlab() noexcept = default;

  ~VirtualMemorySlab() noexcept { release(); }

  VirtualMemorySlab(const VirtualMemorySlab &) = delete;
  VirtualMemorySlab &operator=(const VirtualMemorySlab &) = delete;

  VirtualMemorySlab(VirtualMemorySlab &&other) noexcept
      : base_(other.base_), reserved_bytes_(other.reserved_bytes_),
        cursor_(other.cursor_) {

    other.base_ = nullptr;
    other.reserved_bytes_ = 0;
    other.cursor_ = 0;
  }

  VirtualMemorySlab &operator=(VirtualMemorySlab &&other) noexcept {
    if (this != &other) {
      release();

      base_ = other.base_;
      reserved_bytes_ = other.reserved_bytes_;
      cursor_ = other.cursor_;

      other.base_ = nullptr;
      other.reserved_bytes_ = 0;
      other.cursor_ = 0;
    }

    return *this;
  }

  // ------------------------------------------------------------------------
  // Reserve virtual address space only.
  //
  // No physical backing is intentionally committed here.
  // ------------------------------------------------------------------------

  [[nodiscard]] bool reserve(std::size_t total_bytes) noexcept {

    release();

    if (total_bytes == 0) {
      return false;
    }

    const std::size_t page_sz = system_page_size();

    std::size_t aligned_total = 0;

    if (!checked_align_up(total_bytes, page_sz, aligned_total)) {
      return false;
    }

#if defined(_WIN32)

    void *ptr =
        VirtualAlloc(nullptr, aligned_total, MEM_RESERVE, PAGE_NOACCESS);

    if (!ptr) {
      return false;
    }

#else

    void *ptr = mmap(nullptr, aligned_total, PROT_NONE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (ptr == MAP_FAILED) {
      return false;
    }

#endif

    base_ = static_cast<std::byte *>(ptr);
    reserved_bytes_ = aligned_total;
    cursor_ = 0;

    return true;
  }

  // ------------------------------------------------------------------------
  // Carve a partition from the master reservation.
  //
  // The operation is transactional:
  // cursor advances only after every requested operation succeeds.
  //
  // Keep partitions few per plugin instance. Each carve (and optional
  // guard page) can split VMAs via mprotect; many instances × many
  // partitions can hit Linux vm.max_map_count.
  // ------------------------------------------------------------------------

  [[nodiscard]] std::byte *
  carve_partition(std::size_t bytes, PartitionOptions options = {}) noexcept {

    if (!base_ || bytes == 0) {
      return nullptr;
    }

    const std::size_t page_sz = system_page_size();

    std::size_t commit_bytes = 0;

    if (!checked_align_up(bytes, page_sz, commit_bytes)) {
      return nullptr;
    }

    const std::size_t guard_bytes = options.add_guard_page ? page_sz : 0;

    // Overflow-safe bounds checking.

    if (cursor_ > reserved_bytes_) {
      return nullptr;
    }

    const std::size_t remaining = reserved_bytes_ - cursor_;

    if (commit_bytes > remaining || guard_bytes > remaining - commit_bytes) {
      return nullptr;
    }

    std::byte *region = base_ + cursor_;

#if defined(_WIN32)

    if (!VirtualAlloc(region, commit_bytes, MEM_COMMIT, PAGE_READWRITE)) {
      return nullptr;
    }

#else

    if (mprotect(region, commit_bytes, PROT_READ | PROT_WRITE) != 0) {
      return nullptr;
    }

#endif

    // Prefault every page during initialization.
    //
    // This is deliberately independent of memory locking.

    if (options.prefault) {

      volatile unsigned char *touch =
          reinterpret_cast<volatile unsigned char *>(region);

      for (std::size_t offset = 0; offset < commit_bytes; offset += page_sz) {

        touch[offset] = 0;
      }
    }

    // Optionally lock pages in RAM.

    if (options.lock_in_ram) {

#if defined(_WIN32)

      VirtualLock(region, commit_bytes);

#else

      mlock(region, commit_bytes);

#endif
    }

    // Advance only after complete success.
    // The guard page remains inaccessible.

    cursor_ += commit_bytes + guard_bytes;

    return region;
  }

  // Convenience overload preserving the original interface.

  [[nodiscard]] std::byte *
  carve_partition(std::size_t bytes, bool lock_in_ram,
                  bool add_guard_page = true) noexcept {

    return carve_partition(bytes,
                           PartitionOptions{.prefault = true,
                                            .lock_in_ram = lock_in_ram,
                                            .add_guard_page = add_guard_page});
  }

  // ------------------------------------------------------------------------
  // Release entire reservation.
  // ------------------------------------------------------------------------

  void release() noexcept {

    if (!base_) {
      return;
    }

#if defined(_WIN32)

    VirtualFree(base_, 0, MEM_RELEASE);

#else

    munmap(base_, reserved_bytes_);

#endif

    base_ = nullptr;
    reserved_bytes_ = 0;
    cursor_ = 0;
  }

  [[nodiscard]] bool is_reserved() const noexcept { return base_ != nullptr; }

  [[nodiscard]] std::size_t reserved_bytes() const noexcept {
    return reserved_bytes_;
  }

  [[nodiscard]] std::size_t used_bytes() const noexcept { return cursor_; }

  [[nodiscard]] std::size_t remaining_bytes() const noexcept {
    return reserved_bytes_ - cursor_;
  }

private:
  std::byte *base_ = nullptr;

  std::size_t reserved_bytes_ = 0;
  std::size_t cursor_ = 0;
};

// ============================================================================
// 2. Linear Bump Arena
//
// Fast allocation from an externally supplied memory region.
//
// No OS calls.
// No heap allocation.
// No synchronization.
//
// Intended for single-thread ownership.
// ============================================================================

class MmapArena {
public:
  MmapArena() noexcept = default;

  MmapArena(std::byte *memory, std::size_t capacity_bytes) noexcept

      : base_(memory), capacity_(capacity_bytes), offset_(0) {}

  MmapArena(const MmapArena &) = delete;
  MmapArena &operator=(const MmapArena &) = delete;

  MmapArena(MmapArena &&other) noexcept
      : base_(other.base_), capacity_(other.capacity_), offset_(other.offset_) {

    other.base_ = nullptr;
    other.capacity_ = 0;
    other.offset_ = 0;
  }

  MmapArena &operator=(MmapArena &&other) noexcept {

    if (this != &other) {

      base_ = other.base_;
      capacity_ = other.capacity_;
      offset_ = other.offset_;

      other.base_ = nullptr;
      other.capacity_ = 0;
      other.offset_ = 0;
    }

    return *this;
  }

  // ------------------------------------------------------------------------
  // Allocate raw storage.
  //
  // Alignment must be a power of two.
  // Returns nullptr on invalid arguments or exhaustion.
  // ------------------------------------------------------------------------

  [[nodiscard]] void *allocate_raw(std::size_t bytes,
                                   std::size_t alignment) noexcept {

    if (!base_ || bytes == 0) {
      return nullptr;
    }

    if (!is_power_of_two(alignment)) {
      return nullptr;
    }

    if (offset_ > capacity_) {
      return nullptr;
    }

    const auto current_addr = reinterpret_cast<std::uintptr_t>(base_) + offset_;

    const auto mask = static_cast<std::uintptr_t>(alignment - 1);

    if (current_addr > std::numeric_limits<std::uintptr_t>::max() - mask) {
      return nullptr;
    }

    const auto aligned_addr = (current_addr + mask) & ~mask;

    const std::size_t padding =
        static_cast<std::size_t>(aligned_addr - current_addr);

    const std::size_t remaining = capacity_ - offset_;

    if (padding > remaining || bytes > remaining - padding) {
      return nullptr;
    }

    offset_ += padding + bytes;

    return reinterpret_cast<void *>(aligned_addr);
  }

  // ------------------------------------------------------------------------
  // Allocate storage for an array.
  //
  // IMPORTANT:
  // This allocates storage, not fully constructed objects.
  // Storage is uninitialized and is only safe for trivially
  // default-constructible T (no default-member-initializer trap).
  //
  // Use std::construct_at when explicit construction is required.
  // Alignment must be at least alignof(T).
  // ------------------------------------------------------------------------

  template <typename T>
  [[nodiscard]] T *allocate_array(std::size_t count,
                                  std::size_t alignment = alignof(T)) noexcept {

    static_assert(std::is_trivially_destructible_v<T>,
                  "Arena types must be trivially destructible");

    static_assert(std::is_trivially_default_constructible_v<T>,
                  "Arena types must be trivially default constructible");

    if (count == 0 ||
        count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      return nullptr;
    }

    if (alignment < alignof(T)) {
      return nullptr;
    }

    void *raw = allocate_raw(sizeof(T) * count, alignment);

    if (!raw) {
      return nullptr;
    }

    return static_cast<T *>(raw);
  }

  // Allocate an array and zero-fill the storage.
  // DSP paths that need silence after reset() / ScratchScope should use this.

  template <typename T>
  [[nodiscard]] T *allocate_zeroed_array(
      std::size_t count, std::size_t alignment = alignof(T)) noexcept {

    T *ptr = allocate_array<T>(count, alignment);

    if (!ptr) {
      return nullptr;
    }

    std::memset(ptr, 0, sizeof(T) * count);
    return ptr;
  }
  // ------------------------------------------------------------------------
  // Checkpoint management.
  // ------------------------------------------------------------------------

  [[nodiscard]] std::size_t save() const noexcept { return offset_; }

  void restore(std::size_t saved_offset) noexcept {

    assert(saved_offset <= offset_);

    if (saved_offset <= offset_) {
      offset_ = saved_offset;
    }
  }

  void reset() noexcept { offset_ = 0; }

  [[nodiscard]] std::size_t used() const noexcept { return offset_; }

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] std::size_t remaining() const noexcept {
    return offset_ <= capacity_ ? capacity_ - offset_ : 0;
  }

  // deallocate no free 
  // //FIXME: this is a hack to avoid calling free
  // void deallocate(void *ptr) noexcept {
  //   base_ = static_cast<std::byte *>(ptr);
  //   offset_ = 0;
  //   capacity_ = 0;
  // }

private:
  std::byte *base_ = nullptr;

  std::size_t capacity_ = 0;
  std::size_t offset_ = 0;
};

// ============================================================================
// 2.1 Scratch Scope
//
// Automatically restores an arena checkpoint on scope exit.
//
// Strict LIFO lifetime ordering is required.
// ============================================================================

class ScratchScope {
public:
  explicit ScratchScope(MmapArena &arena) noexcept
      : arena_(arena), saved_offset_(arena.save()) {}

  ~ScratchScope() noexcept { arena_.restore(saved_offset_); }

  ScratchScope(const ScratchScope &) = delete;
  ScratchScope &operator=(const ScratchScope &) = delete;

  ScratchScope(ScratchScope &&) = delete;
  ScratchScope &operator=(ScratchScope &&) = delete;

private:
  MmapArena &arena_;
  std::size_t saved_offset_;
};

// ============================================================================
// 3. Fixed-Block Pool Allocator
//
// O(1) allocation and deallocation.
//
// Uses intrusive free-list nodes.
//
// The pool does not own its backing memory.
// All live objects must be destroyed before backing memory is released.
//
// Thread safety:
// Single-thread ownership only.
// ============================================================================

template <typename T, std::size_t Alignment = 32> class MmapPool {

  struct FreeNode {
    FreeNode *next;
  };

  static_assert(std::is_object_v<T> && !std::is_array_v<T>,
                "T must be an object type");

  static_assert(sizeof(T) >= sizeof(FreeNode),
                "Pooled type must be large enough to hold a free-list node");

  static_assert(Alignment >= alignof(T), "Alignment must satisfy T");

  static_assert(Alignment >= alignof(FreeNode),
                "Alignment must satisfy FreeNode");

  static_assert(is_power_of_two(Alignment), "Alignment must be a power of two");

  static_assert(std::is_nothrow_destructible_v<T>,
                "Pooled objects must have noexcept destructors");

  static_assert(sizeof(T) <=
                    std::numeric_limits<std::size_t>::max() - (Alignment - 1),
                "Pooled type is too large");

  static constexpr std::size_t stride() noexcept {

    const std::size_t object_size =
        sizeof(T) > sizeof(FreeNode) ? sizeof(T) : sizeof(FreeNode);

    return (object_size + Alignment - 1) & ~(Alignment - 1);
  }

public:
  MmapPool() noexcept = default;

  ~MmapPool() { assert(live_count_ == 0); }

  MmapPool(const MmapPool &) = delete;
  MmapPool &operator=(const MmapPool &) = delete;

  // ------------------------------------------------------------------------
  // Initialize from an externally owned memory region.
  //
  // Reinitialization is allowed only when no objects are alive.
  // ------------------------------------------------------------------------

  [[nodiscard]] bool init(void *memory, std::size_t bytes) noexcept {

    if (live_count_ != 0) {
      return false;
    }

    if (!memory || bytes < stride()) {
      return false;
    }

    const auto base_addr = reinterpret_cast<std::uintptr_t>(memory);

    if (bytes > std::numeric_limits<std::uintptr_t>::max() - base_addr) {
      return false;
    }

    const auto mask = static_cast<std::uintptr_t>(Alignment - 1);

    if (base_addr > std::numeric_limits<std::uintptr_t>::max() - mask) {
      return false;
    }

    const auto aligned_addr = (base_addr + mask) & ~mask;

    const std::size_t lost = static_cast<std::size_t>(aligned_addr - base_addr);

    if (lost >= bytes) {
      return false;
    }

    const std::size_t usable_bytes = bytes - lost;

    const std::size_t count = usable_bytes / stride();

    if (count == 0) {
      return false;
    }

    // Build the new free list.

    FreeNode *new_free_list = nullptr;

    auto *cursor = reinterpret_cast<std::byte *>(aligned_addr);

    // Push highest addresses first so the head (first construct()) is
    // the lowest slot; later allocations then walk forward in memory.
    for (std::size_t i = count; i-- > 0;) {

      auto *node = reinterpret_cast<FreeNode *>(cursor + i * stride());

      std::construct_at(node, FreeNode{new_free_list});

      new_free_list = node;
    }

    base_ = cursor;
    free_list_ = new_free_list;

    capacity_ = count;
    live_count_ = 0;

    initialized_ = true;

    return true;
  }

  // ------------------------------------------------------------------------
  // Construct an object in a free slot.
  //
  // O(1) allocation.
  //
  // If construction throws, the slot is returned to the free list.
  // ------------------------------
  template <typename... Args>
[[nodiscard]] T *construct(Args &&...args) noexcept {
  static_assert(std::is_nothrow_constructible_v<T, Args...>,
                "MmapPool: T must be nothrow constructible from these args");

  if (!free_list_) {
    return nullptr;
  }

  FreeNode *node = free_list_;
  free_list_ = node->next;

  T *object = std::construct_at(reinterpret_cast<T *>(node),
                                std::forward<Args>(args)...);
  ++live_count_;
  return object;
}

  // ------------------------------------------------------------------------
  // Destroy an object and return its slot to the free list.
  //
  // Requires:
  //   - ptr belongs to this pool.
  //   - ptr refers to a live object.
  //   - ptr has not already been destroyed.
  //
  // Debug builds validate ownership and detect double frees.
  // ------------------------------------------------------------------------

  void destroy(T *ptr) noexcept {

    if (!ptr) {
      return;
    }

    if (!initialized_ || !base_) {
      assert(false && "Destroy called on uninitialized pool");
      return;
    }

    const auto ptr_addr = reinterpret_cast<std::uintptr_t>(ptr);

    const auto base_addr = reinterpret_cast<std::uintptr_t>(base_);

    if (ptr_addr < base_addr) {
      assert(false && "Pointer does not belong to pool");
      return;
    }

    const std::uintptr_t delta = ptr_addr - base_addr;

    if (delta % stride() != 0 || delta / stride() >= capacity_) {

      assert(false && "Invalid pool pointer");
      return;
    }

#ifndef NDEBUG

    // Debug-only double-free detection.
    // Release builds retain O(1) deallocation.

    FreeNode *current = free_list_;

    for (std::size_t i = 0; current && i < capacity_; ++i) {

      if (reinterpret_cast<std::uintptr_t>(current) == ptr_addr) {
        assert(false && "Double free detected");
        return;
      }

      current = current->next;
    }

#endif

    if (live_count_ == 0) {
      assert(false && "Pool live count underflow");
      return;
    }

    // End T lifetime.

    std::destroy_at(ptr);

    // Start FreeNode lifetime in the same storage.

    auto *node = std::construct_at(reinterpret_cast<FreeNode *>(ptr),
                                   FreeNode{free_list_});

    free_list_ = node;

    --live_count_;
  }

  // ------------------------------------------------------------------------
  // Pool statistics.
  // ------------------------------------------------------------------------

  [[nodiscard]] std::size_t capacity() const noexcept { return capacity_; }

  [[nodiscard]] std::size_t live_count() const noexcept { return live_count_; }

  [[nodiscard]] std::size_t available() const noexcept {
    return capacity_ - live_count_;
  }

  [[nodiscard]] bool initialized() const noexcept { return initialized_; }

  [[nodiscard]] static constexpr std::size_t block_stride() noexcept {
    return stride();
  }

private:
  std::byte *base_ = nullptr;

  FreeNode *free_list_ = nullptr;

  std::size_t capacity_ = 0;
  std::size_t live_count_ = 0;

  bool initialized_ = false;
};

} // namespace ASTL
