#include "test_harness.h"
#include "test_runners.h"

#include <ASTL/ASTLContainers.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>

using astl::Error;
using astl::MmapArena;
using astl::arenaVector;

namespace {

struct Tracked {
    static int live;

    int value = 0;

    Tracked() noexcept { ++live; }

    explicit Tracked(int v) noexcept : value(v) { ++live; }

    Tracked(const Tracked& other) noexcept : value(other.value) { ++live; }

    Tracked(Tracked&& other) noexcept : value(other.value) {
        other.value = -1;
        ++live;
    }

    Tracked& operator=(const Tracked& other) noexcept {
        value = other.value;
        return *this;
    }

    Tracked& operator=(Tracked&& other) noexcept {
        value = other.value;
        other.value = -1;
        return *this;
    }

    ~Tracked() noexcept { --live; }
};

int Tracked::live = 0;

void test_fixed_vector_basics() {
    astl::fixedVector<int, 4> vec;

    ASTL_CHECK_TRUE(vec.empty());
    ASTL_CHECK_FALSE(vec.full());
    ASTL_CHECK_EQ(vec.size(), 0u);
    ASTL_CHECK_EQ(vec.capacity(), 4u);
    ASTL_CHECK_EQ(vec.begin(), vec.end());

    ASTL_CHECK_TRUE(vec.push(10));
    ASTL_CHECK_TRUE(vec.emplace(20));
    ASTL_CHECK_EQ(vec.size(), 2u);
    ASTL_CHECK_FALSE(vec.empty());
    ASTL_CHECK_EQ(vec[0], 10);
    ASTL_CHECK_EQ(vec[1], 20);
    ASTL_CHECK_EQ(vec.data()[0], 10);

    vec[1] = 21;
    ASTL_CHECK_EQ(vec[1], 21);

    ASTL_CHECK_TRUE(vec.push(30));
    ASTL_CHECK_TRUE(vec.push(40));
    ASTL_CHECK_TRUE(vec.full());
    ASTL_CHECK_FALSE(vec.push(50));
    ASTL_CHECK_EQ(vec.size(), 4u);

    int sum = 0;
    for (int value : vec) {
        sum += value;
    }
    ASTL_CHECK_EQ(sum, 10 + 21 + 30 + 40);

    ASTL_CHECK_TRUE(vec.pop());
    ASTL_CHECK_EQ(vec.size(), 3u);
    ASTL_CHECK_EQ(vec[2], 30);

    vec.clear();
    ASTL_CHECK_TRUE(vec.empty());
    ASTL_CHECK_EQ(vec.size(), 0u);
    ASTL_CHECK_FALSE(vec.pop());
}

void test_fixed_vector_copy_and_move() {
    astl::fixedVector<int, 4> original;
    ASTL_CHECK_TRUE(original.push(1));
    ASTL_CHECK_TRUE(original.push(2));
    ASTL_CHECK_TRUE(original.push(3));

    astl::fixedVector<int, 4> copied(original);
    ASTL_CHECK_EQ(copied.size(), 3u);
    ASTL_CHECK_EQ(copied[0], 1);
    ASTL_CHECK_EQ(copied[2], 3);
    ASTL_CHECK_EQ(original.size(), 3u);

    copied[1] = 9;
    ASTL_CHECK_EQ(original[1], 2);

    astl::fixedVector<int, 4> assigned;
    assigned = original;
    ASTL_CHECK_EQ(assigned.size(), 3u);
    ASTL_CHECK_EQ(assigned[2], 3);

    astl::fixedVector<int, 4> moved(std::move(original));
    ASTL_CHECK_EQ(moved.size(), 3u);
    ASTL_CHECK_EQ(moved[0], 1);
    ASTL_CHECK_EQ(original.size(), 0u);

    astl::fixedVector<int, 4> move_assigned;
    ASTL_CHECK_TRUE(move_assigned.push(99));
    move_assigned = std::move(moved);
    ASTL_CHECK_EQ(move_assigned.size(), 3u);
    ASTL_CHECK_EQ(move_assigned[1], 2);
    ASTL_CHECK_EQ(moved.size(), 0u);
}

void test_fixed_vector_nontrivial_lifetimes() {
    Tracked::live = 0;

    {
        astl::fixedVector<Tracked, 3> vec;
        ASTL_CHECK_TRUE(vec.emplace(7));
        ASTL_CHECK_TRUE(vec.push(Tracked{8}));
        ASTL_CHECK_EQ(Tracked::live, 2);
        ASTL_CHECK_EQ(vec[0].value, 7);
        ASTL_CHECK_EQ(vec[1].value, 8);

        astl::fixedVector<Tracked, 3> copied(vec);
        ASTL_CHECK_EQ(Tracked::live, 4);
        ASTL_CHECK_EQ(copied[0].value, 7);

        ASTL_CHECK_TRUE(vec.pop());
        ASTL_CHECK_EQ(Tracked::live, 3);
        ASTL_CHECK_EQ(vec.size(), 1u);

        vec.clear();
        ASTL_CHECK_EQ(Tracked::live, 2);
        ASTL_CHECK_TRUE(vec.empty());
    }

    ASTL_CHECK_EQ(Tracked::live, 0);
}

void test_fixed_vector_errors() {
    astl::fixedVector<int, 1> vec;

    const auto empty_pop = vec.pop();
    ASTL_CHECK_TRUE(!empty_pop && empty_pop.error() == Error::Empty);

    const auto index = vec.push(5);
    ASTL_CHECK_TRUE(index && *index == 0u);

    const auto overflow = vec.push(6);
    ASTL_CHECK_TRUE(!overflow && overflow.error() == Error::Overflow);

    const auto popped = vec.pop();
    ASTL_CHECK_TRUE(popped && *popped == 5);
}

void test_arena_vector_init() {
    alignas(64) std::byte storage[256];
    MmapArena arena(storage, sizeof(storage));
    arenaVector<float> vec;

    // Every operation is safe before init.
    ASTL_CHECK_FALSE(vec.initialized());
    ASTL_CHECK_EQ(vec.begin(), vec.end());
    vec.clear();
    const auto early_push = vec.push(1.0f);
    ASTL_CHECK_TRUE(!early_push && early_push.error() == Error::NotInitialized);
    const auto early_pop = vec.pop();
    ASTL_CHECK_TRUE(!early_pop && early_pop.error() == Error::NotInitialized);
    const auto early_at = vec.at(0);
    ASTL_CHECK_TRUE(!early_at && early_at.error() == Error::NotInitialized);

    // Failed inits leave both the vector and the arena untouched.
    const auto zero = vec.init(arena, 0);
    ASTL_CHECK_TRUE(!zero && zero.error() == Error::InvalidArgument);
    const auto huge = vec.init(arena, std::numeric_limits<std::size_t>::max());
    ASTL_CHECK_TRUE(!huge && huge.error() == Error::Overflow);
    const auto too_big = vec.init(arena, 65);
    ASTL_CHECK_TRUE(!too_big && too_big.error() == Error::ArenaExhausted);
    ASTL_CHECK_FALSE(vec.initialized());
    ASTL_CHECK_EQ(arena.used(), 0u);

    // Exactly capacity * sizeof(T) bytes are taken from the arena.
    ASTL_CHECK_TRUE(vec.init(arena, 64));
    ASTL_CHECK_EQ(vec.capacity(), 64u);
    ASTL_CHECK_EQ(vec.size(), 0u);
    ASTL_CHECK_EQ(arena.used(), 64 * sizeof(float));

    const auto twice = vec.init(arena, 1);
    ASTL_CHECK_TRUE(!twice && twice.error() == Error::InvalidArgument);
    ASTL_CHECK_EQ(vec.capacity(), 64u);
}

void test_arena_vector_elements() {
    alignas(64) std::byte storage[256];
    MmapArena arena(storage, sizeof(storage));
    arenaVector<int> vec;
    ASTL_CHECK_TRUE(vec.init(arena, 3));

    ASTL_CHECK_TRUE(vec.push(10));
    ASTL_CHECK_TRUE(vec.emplace(20));
    const auto third = vec.push(30);
    ASTL_CHECK_TRUE(third && *third == 2u);
    ASTL_CHECK_TRUE(vec.full());

    const auto overflow = vec.push(40);
    ASTL_CHECK_TRUE(!overflow && overflow.error() == Error::Overflow);
    ASTL_CHECK_EQ(vec.size(), 3u);

    int sum = 0;
    for (int value : vec) {
        sum += value;
    }
    ASTL_CHECK_EQ(sum, 60);

    vec[1] = 21;
    const auto second = vec.at(1);
    ASTL_CHECK_TRUE(second && **second == 21);
    const auto past_end = vec.at(3);
    ASTL_CHECK_TRUE(!past_end && past_end.error() == Error::OutOfRange);

    const auto popped = vec.pop();
    ASTL_CHECK_TRUE(popped && *popped == 30);

    vec.clear();
    ASTL_CHECK_TRUE(vec.empty());
    ASTL_CHECK_EQ(vec.capacity(), 3u);
    const auto empty_pop = vec.pop();
    ASTL_CHECK_TRUE(!empty_pop && empty_pop.error() == Error::Empty);
    ASTL_CHECK_TRUE(vec.push(1));
}

void test_arena_vector_alignment() {
    struct alignas(64) Block {
        float samples[16];
    };
    alignas(64) std::byte storage[512];
    MmapArena arena(storage, sizeof(storage));
    ASTL_CHECK_NE(arena.allocate_raw(1, 1), nullptr);

    arenaVector<Block> vec;
    ASTL_CHECK_TRUE(vec.init(arena, 2));
    ASTL_CHECK_TRUE(vec.emplace());
    ASTL_CHECK_EQ(
        reinterpret_cast<std::uintptr_t>(vec.data()) % alignof(Block),
        0u);
}

void test_arena_vector_lifetimes() {
    Tracked::live = 0;
    alignas(64) std::byte storage[256];
    MmapArena arena(storage, sizeof(storage));

    {
        arenaVector<Tracked> vec;
        ASTL_CHECK_TRUE(vec.init(arena, 4));
        ASTL_CHECK_EQ(Tracked::live, 0); // storage only, nothing constructed

        ASTL_CHECK_TRUE(vec.emplace(1));
        ASTL_CHECK_TRUE(vec.push(Tracked{2}));
        ASTL_CHECK_TRUE(vec.emplace(3));
        ASTL_CHECK_EQ(Tracked::live, 3);

        ASTL_CHECK_TRUE(vec.pop());
        ASTL_CHECK_EQ(Tracked::live, 2);

        arenaVector<Tracked> copy;
        const auto no_storage = vec.copyInto(copy);
        ASTL_CHECK_TRUE(!no_storage &&
                        no_storage.error() == Error::NotInitialized);
        ASTL_CHECK_TRUE(copy.init(arena, 2));
        ASTL_CHECK_TRUE(copy.emplace(99));
        ASTL_CHECK_TRUE(vec.copyInto(copy));
        ASTL_CHECK_EQ(Tracked::live, 4);
        ASTL_CHECK_EQ(copy[1].value, 2);
        ASTL_CHECK_TRUE(vec.copyInto(vec));
        ASTL_CHECK_EQ(vec.size(), 2u);

        arenaVector<Tracked> small;
        ASTL_CHECK_TRUE(small.init(arena, 1));
        ASTL_CHECK_TRUE(small.emplace(7));
        const auto too_small = vec.copyInto(small);
        ASTL_CHECK_TRUE(!too_small && too_small.error() == Error::Overflow);
        ASTL_CHECK_EQ(small[0].value, 7); // unchanged on failure
        ASTL_CHECK_EQ(Tracked::live, 5);

        // Moves steal the storage without touching the elements.
        const Tracked* first = vec.data();
        arenaVector<Tracked> moved(std::move(vec));
        ASTL_CHECK_EQ(moved.data(), first);
        ASTL_CHECK_FALSE(vec.initialized());
        ASTL_CHECK_EQ(Tracked::live, 5);

        copy = std::move(moved); // destroys copy's two old elements
        ASTL_CHECK_EQ(Tracked::live, 3);
        ASTL_CHECK_EQ(copy.data(), first);
        ASTL_CHECK_EQ(copy[0].value, 1);
    }

    ASTL_CHECK_EQ(Tracked::live, 0);
    ASTL_CHECK_TRUE(arena.used() > 0); // memory stays with the arena
}

void test_fixed_vector_insert_erase() {
    astl::fixedVector<int, 4> vec;
    ASTL_CHECK_TRUE(vec.push(1));
    ASTL_CHECK_TRUE(vec.push(3));

    ASTL_CHECK_TRUE(vec.insert(1, 2));
    ASTL_CHECK_EQ(vec.size(), 3u);
    ASTL_CHECK_EQ(vec[0], 1);
    ASTL_CHECK_EQ(vec[1], 2);
    ASTL_CHECK_EQ(vec[2], 3);

    ASTL_CHECK_TRUE(vec.insert(0, 0));
    ASTL_CHECK_EQ(vec[0], 0);
    ASTL_CHECK_EQ(vec[3], 3);
    ASTL_CHECK_TRUE(vec.full());

    const auto overflow = vec.insert(0, 9);
    ASTL_CHECK_TRUE(!overflow && overflow.error() == Error::Overflow);
    ASTL_CHECK_EQ(vec[0], 0);

    const auto past = vec.insert(5, 9);
    ASTL_CHECK_TRUE(!past && past.error() == Error::OutOfRange);

    ASTL_CHECK_TRUE(vec.erase(1));
    ASTL_CHECK_EQ(vec.size(), 3u);
    ASTL_CHECK_EQ(vec[0], 0);
    ASTL_CHECK_EQ(vec[1], 2);
    ASTL_CHECK_EQ(vec[2], 3);

    const auto missing = vec.erase(3);
    ASTL_CHECK_TRUE(!missing && missing.error() == Error::OutOfRange);

    ASTL_CHECK_TRUE(vec.eraseUnordered(0));
    ASTL_CHECK_EQ(vec.size(), 2u);
    ASTL_CHECK_EQ(vec[0], 3);
    ASTL_CHECK_EQ(vec[1], 2);

    ASTL_CHECK_TRUE(vec.insert(vec.size(), 4));
    ASTL_CHECK_EQ(vec[2], 4);
}

void test_fixed_vector_insert_lifetimes() {
    Tracked::live = 0;
    {
        astl::fixedVector<Tracked, 4> vec;
        ASTL_CHECK_TRUE(vec.emplace(1));
        ASTL_CHECK_TRUE(vec.emplace(3));
        ASTL_CHECK_TRUE(vec.insert(1, Tracked{2}));
        ASTL_CHECK_EQ(Tracked::live, 3);
        ASTL_CHECK_EQ(vec[0].value, 1);
        ASTL_CHECK_EQ(vec[1].value, 2);
        ASTL_CHECK_EQ(vec[2].value, 3);

        ASTL_CHECK_TRUE(vec.erase(0));
        ASTL_CHECK_EQ(Tracked::live, 2);
        ASTL_CHECK_EQ(vec[0].value, 2);
        ASTL_CHECK_EQ(vec[1].value, 3);

        ASTL_CHECK_TRUE(vec.eraseUnordered(0));
        ASTL_CHECK_EQ(Tracked::live, 1);
        ASTL_CHECK_EQ(vec[0].value, 3);
    }
    ASTL_CHECK_EQ(Tracked::live, 0);
}

void test_arena_vector_insert_erase() {
    alignas(64) std::byte storage[256];
    MmapArena arena(storage, sizeof(storage));
    arenaVector<int> vec;

    const auto early = vec.insert(0, 1);
    ASTL_CHECK_TRUE(!early && early.error() == Error::NotInitialized);
    const auto early_erase = vec.erase(0);
    ASTL_CHECK_TRUE(!early_erase && early_erase.error() == Error::NotInitialized);

    ASTL_CHECK_TRUE(vec.init(arena, 3));
    ASTL_CHECK_TRUE(vec.push(1));
    ASTL_CHECK_TRUE(vec.push(3));
    ASTL_CHECK_TRUE(vec.insert(1, 2));
    ASTL_CHECK_EQ(vec[0], 1);
    ASTL_CHECK_EQ(vec[1], 2);
    ASTL_CHECK_EQ(vec[2], 3);

    const auto overflow = vec.insert(0, 0);
    ASTL_CHECK_TRUE(!overflow && overflow.error() == Error::Overflow);
    ASTL_CHECK_EQ(vec.size(), 3u);

    const auto past = vec.insert(4, 0);
    ASTL_CHECK_TRUE(!past && past.error() == Error::OutOfRange);

    ASTL_CHECK_TRUE(vec.erase(0));
    ASTL_CHECK_EQ(vec.size(), 2u);
    ASTL_CHECK_EQ(vec[0], 2);
    ASTL_CHECK_EQ(vec[1], 3);

    ASTL_CHECK_TRUE(vec.push(4));
    ASTL_CHECK_TRUE(vec.eraseUnordered(0));
    ASTL_CHECK_EQ(vec.size(), 2u);
    ASTL_CHECK_EQ(vec[0], 4);
    ASTL_CHECK_EQ(vec[1], 3);

    const auto missing = vec.eraseUnordered(2);
    ASTL_CHECK_TRUE(!missing && missing.error() == Error::OutOfRange);
}

void test_arena_vector_insert_lifetimes() {
    Tracked::live = 0;
    alignas(64) std::byte storage[256];
    MmapArena arena(storage, sizeof(storage));
    {
        arenaVector<Tracked> vec;
        ASTL_CHECK_TRUE(vec.init(arena, 4));
        ASTL_CHECK_TRUE(vec.emplace(1));
        ASTL_CHECK_TRUE(vec.emplace(3));
        ASTL_CHECK_TRUE(vec.insert(1, Tracked{2}));
        ASTL_CHECK_EQ(Tracked::live, 3);
        ASTL_CHECK_EQ(vec[1].value, 2);

        ASTL_CHECK_TRUE(vec.erase(2));
        ASTL_CHECK_EQ(Tracked::live, 2);
        ASTL_CHECK_EQ(vec[0].value, 1);
        ASTL_CHECK_EQ(vec[1].value, 2);
    }
    ASTL_CHECK_EQ(Tracked::live, 0);
}

} // namespace

// Compile every member, not only the ones the tests call.
template class astl::fixedVector<float, 4>;
template class astl::fixedVector<Tracked, 4>;
template class astl::arenaVector<float>;
template class astl::arenaVector<Tracked>;

void run_container_tests() {
    test_fixed_vector_basics();
    test_fixed_vector_copy_and_move();
    test_fixed_vector_nontrivial_lifetimes();
    test_fixed_vector_errors();
    test_arena_vector_init();
    test_arena_vector_elements();
    test_arena_vector_alignment();
    test_arena_vector_lifetimes();
    test_fixed_vector_insert_erase();
    test_fixed_vector_insert_lifetimes();
    test_arena_vector_insert_erase();
    test_arena_vector_insert_lifetimes();
}
