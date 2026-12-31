#include "test_harness.h"
#include "test_runners.h"

#include <ASTL/ASTLAllocators.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <vector>

using astl::MmapArena;
using astl::MmapPool;
using astl::PartitionOptions;
using astl::ScratchScope;
using astl::VirtualMemorySlab;
using astl::checked_align_up;
using astl::is_power_of_two;
using astl::system_page_size;

namespace {

void test_system_page_size() {
    const std::size_t page = system_page_size();
    ASTL_CHECK_TRUE(page >= 4096);
    ASTL_CHECK_TRUE(is_power_of_two(page));
}

void test_checked_align_up() {
    std::size_t result = 0;

    ASTL_CHECK_TRUE(checked_align_up(0, 16, result));
    ASTL_CHECK_EQ(result, 0u);

    ASTL_CHECK_TRUE(checked_align_up(1, 16, result));
    ASTL_CHECK_EQ(result, 16u);

    ASTL_CHECK_TRUE(checked_align_up(16, 16, result));
    ASTL_CHECK_EQ(result, 16u);

    ASTL_CHECK_TRUE(checked_align_up(17, 16, result));
    ASTL_CHECK_EQ(result, 32u);

    ASTL_CHECK_FALSE(checked_align_up(8, 0, result));
    ASTL_CHECK_FALSE(checked_align_up(8, 3, result));
    ASTL_CHECK_FALSE(checked_align_up(
        std::numeric_limits<std::size_t>::max() - 2,
        8,
        result));
}

void test_is_power_of_two() {
    ASTL_CHECK_FALSE(is_power_of_two(0));
    ASTL_CHECK_TRUE(is_power_of_two(1));
    ASTL_CHECK_TRUE(is_power_of_two(2));
    ASTL_CHECK_FALSE(is_power_of_two(3));
    ASTL_CHECK_TRUE(is_power_of_two(4096));
    ASTL_CHECK_FALSE(is_power_of_two(4097));
}

void test_virtual_memory_slab_reserve_and_carve() {
    const std::size_t page = system_page_size();
    VirtualMemorySlab slab;

    ASTL_CHECK_FALSE(slab.reserve(0));
    ASTL_CHECK_FALSE(slab.is_reserved());

    // Reserve enough for two committed partitions + one guard page.
    ASTL_CHECK_TRUE(slab.reserve(page * 4));
    ASTL_CHECK_TRUE(slab.is_reserved());
    ASTL_CHECK_TRUE(slab.reserved_bytes() >= page * 4);
    ASTL_CHECK_EQ(slab.used_bytes(), 0u);

    PartitionOptions options{
        .prefault = true,
        .lock_in_ram = false,
        .add_guard_page = true,
    };

    std::byte* part_a = slab.carve_partition(page, options);
    ASTL_CHECK_NE(part_a, nullptr);
    ASTL_CHECK_TRUE(slab.used_bytes() >= page * 2); // commit + guard

    part_a[0] = std::byte{0xAB};
    part_a[page - 1] = std::byte{0xCD};
    ASTL_CHECK_EQ(part_a[0], std::byte{0xAB});
    ASTL_CHECK_EQ(part_a[page - 1], std::byte{0xCD});

    std::byte* part_b = slab.carve_partition(
        page,
        PartitionOptions{
            .prefault = false,
            .lock_in_ram = false,
            .add_guard_page = false,
        });
    ASTL_CHECK_NE(part_b, nullptr);
    ASTL_CHECK_NE(part_a, part_b);

    part_b[0] = std::byte{0x11};
    ASTL_CHECK_EQ(part_b[0], std::byte{0x11});

    // Exhaust remaining capacity.
    ASTL_CHECK_EQ(
        slab.carve_partition(page * 8, options),
        nullptr);

    slab.release();
    ASTL_CHECK_FALSE(slab.is_reserved());
    ASTL_CHECK_EQ(slab.reserved_bytes(), 0u);
}

void test_mmap_arena_allocate_and_checkpoint() {
    alignas(64) std::byte storage[4096]{};
    MmapArena arena(storage, sizeof(storage));

    ASTL_CHECK_EQ(arena.capacity(), sizeof(storage));
    ASTL_CHECK_EQ(arena.used(), 0u);
    ASTL_CHECK_EQ(arena.remaining(), sizeof(storage));

    ASTL_CHECK_EQ(arena.allocate_raw(0, 16), nullptr);
    ASTL_CHECK_EQ(arena.allocate_raw(16, 3), nullptr);

    void* a = arena.allocate_raw(32, 32);
    ASTL_CHECK_NE(a, nullptr);
    ASTL_CHECK_EQ(
        reinterpret_cast<std::uintptr_t>(a) % 32u,
        0u);

    const std::size_t checkpoint = arena.save();
    ASTL_CHECK_TRUE(checkpoint > 0);

    float* floats = arena.allocate_array<float>(16, 32);
    ASTL_CHECK_NE(floats, nullptr);
    ASTL_CHECK_EQ(
        reinterpret_cast<std::uintptr_t>(floats) % 32u,
        0u);

    for (std::size_t i = 0; i < 16; ++i) {
        floats[i] = static_cast<float>(i);
    }
    ASTL_CHECK_EQ(floats[15], 15.0f);

    ASTL_CHECK_TRUE(arena.used() > checkpoint);
    arena.restore(checkpoint);
    ASTL_CHECK_EQ(arena.used(), checkpoint);

    void* reused = arena.allocate_raw(64, 32);
    ASTL_CHECK_NE(reused, nullptr);
    ASTL_CHECK_EQ(reused, static_cast<void*>(floats));

    arena.reset();
    ASTL_CHECK_EQ(arena.used(), 0u);
    ASTL_CHECK_EQ(arena.remaining(), arena.capacity());
}

void test_mmap_arena_under_align_and_zeroed() {
    alignas(64) std::byte storage[1024];
    std::memset(storage, 0xFF, sizeof(storage));
    MmapArena arena(storage, sizeof(storage));

    static_assert(alignof(double) > 1);
    ASTL_CHECK_EQ(
        arena.allocate_array<double>(4, alignof(double) / 2),
        nullptr);
    ASTL_CHECK_EQ(arena.used(), 0u);

    double* zeros = arena.allocate_zeroed_array<double>(4);
    ASTL_CHECK_NE(zeros, nullptr);
    ASTL_CHECK_EQ(
        reinterpret_cast<std::uintptr_t>(zeros) % alignof(double),
        0u);

    const auto* bytes = reinterpret_cast<const unsigned char*>(zeros);
    for (std::size_t i = 0; i < sizeof(double) * 4; ++i) {
        ASTL_CHECK_EQ(bytes[i], 0u);
    }

    ASTL_CHECK_EQ(arena.allocate_zeroed_array<double>(0), nullptr);
}

void test_scratch_scope() {
    alignas(64) std::byte storage[1024]{};
    MmapArena arena(storage, sizeof(storage));

    void* outer = arena.allocate_raw(64, 16);
    ASTL_CHECK_NE(outer, nullptr);
    const std::size_t outer_used = arena.used();

    {
        ScratchScope scope(arena);
        void* inner = arena.allocate_raw(128, 16);
        ASTL_CHECK_NE(inner, nullptr);
        ASTL_CHECK_TRUE(arena.used() > outer_used);
    }

    ASTL_CHECK_EQ(arena.used(), outer_used);
}

struct PoolItem {
    std::uint64_t a = 0;
    std::uint64_t b = 0;

    explicit PoolItem(std::uint64_t value) noexcept
        : a(value),
          b(value * 2) {}
};

void test_mmap_pool_construct_destroy() {
    static_assert(sizeof(PoolItem) >= sizeof(void*));

    constexpr std::size_t alignment = 32;
    using Pool = MmapPool<PoolItem, alignment>;

    constexpr std::size_t stride = Pool::block_stride();
    constexpr std::size_t capacity = 8;

    // Start one byte past an aligned address, so init() must skip to the next
    // boundary and exactly `capacity` slots fit wherever the buffer lands.
    alignas(alignment) std::byte backing[stride * capacity + alignment];
    std::byte* const memory = backing + 1;
    const std::size_t memory_bytes = sizeof(backing) - 1;

    Pool pool;
    ASTL_CHECK_FALSE(pool.initialized());
    ASTL_CHECK_TRUE(pool.init(memory, memory_bytes));
    ASTL_CHECK_TRUE(pool.initialized());
    ASTL_CHECK_EQ(pool.capacity(), capacity);
    ASTL_CHECK_EQ(pool.live_count(), 0u);
    ASTL_CHECK_EQ(pool.available(), capacity);

    PoolItem* first = pool.construct(7u);
    ASTL_CHECK_NE(first, nullptr);
    ASTL_CHECK_EQ(first->a, 7u);
    ASTL_CHECK_EQ(first->b, 14u);
    ASTL_CHECK_EQ(
        reinterpret_cast<std::uintptr_t>(first) % alignment,
        0u);
    ASTL_CHECK_EQ(pool.live_count(), 1u);

    std::vector<PoolItem*> live;
    live.push_back(first);

    while (PoolItem* item = pool.construct(live.size())) {
        live.push_back(item);
    }

    ASTL_CHECK_EQ(live.size(), capacity);
    ASTL_CHECK_EQ(pool.available(), 0u);
    ASTL_CHECK_EQ(pool.construct(999u), nullptr);

    for (PoolItem* item : live) {
        pool.destroy(item);
    }

    ASTL_CHECK_EQ(pool.live_count(), 0u);
    ASTL_CHECK_EQ(pool.available(), capacity);

    PoolItem* again = pool.construct(42u);
    ASTL_CHECK_NE(again, nullptr);
    ASTL_CHECK_EQ(again->a, 42u);
    pool.destroy(again);
    ASTL_CHECK_EQ(pool.live_count(), 0u);
}

void test_mmap_pool_forward_allocation_order() {
    constexpr std::size_t alignment = 32;
    using Pool = MmapPool<PoolItem, alignment>;

    constexpr std::size_t stride = Pool::block_stride();
    constexpr std::size_t capacity = 8;

    // Start one byte past an aligned address, so init() must skip to the next
    // boundary and exactly `capacity` slots fit wherever the buffer lands.
    alignas(alignment) std::byte backing[stride * capacity + alignment];
    std::byte* const memory = backing + 1;
    const std::size_t memory_bytes = sizeof(backing) - 1;

    Pool pool;
    ASTL_CHECK_TRUE(pool.init(memory, memory_bytes));

    const auto* lowest_slot =
        reinterpret_cast<const PoolItem*>(backing + alignment);

    std::vector<PoolItem*> live;
    PoolItem* first = pool.construct(1u);
    ASTL_CHECK_NE(first, nullptr);
    ASTL_CHECK_EQ(first, lowest_slot);
    live.push_back(first);

    PoolItem* previous = first;
    for (std::size_t i = 1; i < capacity; ++i) {
        PoolItem* next = pool.construct(static_cast<std::uint64_t>(i + 1));
        ASTL_CHECK_NE(next, nullptr);
        ASTL_CHECK_EQ(
            reinterpret_cast<std::byte*>(next),
            reinterpret_cast<std::byte*>(previous) + stride);
        live.push_back(next);
        previous = next;
    }

    ASTL_CHECK_EQ(pool.construct(999u), nullptr);

    for (PoolItem* item : live) {
        pool.destroy(item);
    }
    ASTL_CHECK_EQ(pool.live_count(), 0u);
}

void test_slab_backed_arena_and_pool() {
    const std::size_t page = system_page_size();
    VirtualMemorySlab slab;
    ASTL_CHECK_TRUE(slab.reserve(page * 3));

    std::byte* region = slab.carve_partition(
        page,
        PartitionOptions{
            .prefault = true,
            .lock_in_ram = false,
            .add_guard_page = false,
        });
    ASTL_CHECK_NE(region, nullptr);

    MmapArena arena(region, page);
    float* samples = arena.allocate_array<float>(64, 32);
    ASTL_CHECK_NE(samples, nullptr);

    for (std::size_t i = 0; i < 64; ++i) {
        samples[i] = static_cast<float>(i) * 0.5f;
    }
    ASTL_CHECK_EQ(samples[2], 1.0f);

    using Pool = MmapPool<PoolItem, 32>;
    Pool pool;
    ASTL_CHECK_TRUE(pool.init(
        arena.allocate_raw(Pool::block_stride() * 4, 32),
        Pool::block_stride() * 4));

    PoolItem* item = pool.construct(9u);
    ASTL_CHECK_NE(item, nullptr);
    ASTL_CHECK_EQ(item->a, 9u);
    pool.destroy(item);
}

} // namespace

void run_allocator_tests() {
    test_system_page_size();
    test_checked_align_up();
    test_is_power_of_two();
    test_virtual_memory_slab_reserve_and_carve();
    test_mmap_arena_allocate_and_checkpoint();
    test_mmap_arena_under_align_and_zeroed();
    test_scratch_scope();
    test_mmap_pool_construct_destroy();
    test_mmap_pool_forward_allocation_order();
    test_slab_backed_arena_and_pool();
}
