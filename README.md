# ASTL

ASTL is a header-only C++23 library for real-time audio code. It replaces the parts of the C++ standard library that can allocate on the heap, block, or throw on an audio thread. Everything lives in namespace `astl`.

The design is in `ASTL_Specification_v0.4.pdf`. This README describes what the headers implement today, which is a subset of that draft.

## What is implemented

| Header | Types |
| --- | --- |
| `ASTL/ASTLAllocators.h` | `VirtualMemorySlab`, `MmapArena`, `ScratchScope`, `MmapPool` |
| `ASTL/ASTLContainers.h` | `Error`, `fixedVector`, `arenaVector` |

Not implemented yet: `fixedString`, `flatMap`, `fixedFunction`, `poolPtr`, the lock-free queues, `tripleBuffer`, `alignedSpan`, `vecExpr`, and `arenaBuffer`.

### Allocators

- `VirtualMemorySlab` reserves address space and carves committed partitions. `lock_in_ram` is best-effort: a failed lock does not fail the carve. Keep the number of partitions small; each carve can split a virtual memory area.
- `MmapArena` is a bump allocator over caller-owned memory. `allocate_array` requires a trivially destructible, trivially default-constructible type. `allocate_zeroed_array` does the same and fills the storage with zeros. `reset` and `ScratchScope` reclaim memory in last-in, first-out order and do not clear it.
- `MmapPool` is a fixed-block pool. The first `construct()` returns the lowest slot. The destructor asserts that no objects are still alive.

Allocator calls currently return `bool` or a pointer. The v0.4 spec asks them to return `std::expected`.

### Containers

`fixedVector<T, N>` stores up to `N` elements inline. `arenaVector<T>` stores its elements in memory carved once from an `MmapArena`. The vector destroys its elements; the arena keeps the bytes. Destroy the vector before you reset, rewind, or release its arena. v0.4 adds `releaseStorage()` for that handoff; it is not in the header yet.

Both vectors provide `push`, `emplace`, `pop`, `insert`, `erase`, `eraseUnordered`, and `clear`. Failures are returned as `std::expected<T, astl::Error>`:

- `push` and `emplace` return the index of the new element, or `Overflow` when full.
- `pop` returns the removed element, or `Empty`.
- `insert(index, value)` accepts `index` in `[0, size()]`. `index == size()` appends.
- `erase` preserves order. `eraseUnordered` moves the last element into the gap.
- `arenaVector` reports `NotInitialized` until `init` succeeds. A failed `init` leaves the vector and the arena unchanged.

`fixedVector` is copyable. `arenaVector` is move-only; copy explicitly with `copyInto`.

Element types must be nothrow destructible and nothrow move constructible. `insert`, `erase`, and `eraseUnordered` also require nothrow move assignment. `operator[]` is unchecked in release builds. `arenaVector::at` checks the index.

`error_message(Error)` returns a static string and does not allocate.

## Requirements

- CMake 3.20 or newer
- A C++23 compiler. The spec's floor is Apple clang / libc++ 16, MSVC 17.3, or GCC 12. The tests have been run with Apple clang 21.

Include the repository root, or the installed include directory:

```cpp
#include <ASTL/ASTLContainers.h>
```

## Build and test

```bash
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The test binary is built with exceptions and RTTI off, and with warnings treated as errors. Assertions stay enabled in that binary even for a Release configuration.

Sanitizer build:

```bash
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug -DASTL_SANITIZE=ON
cmake --build build-asan
ctest --test-dir build-asan --output-on-failure
```

`ASTL_SANITIZE` is for Clang and GCC. Tests are built by default only when ASTL is the top-level project. Turn them off with `-DASTL_BUILD_TESTS=OFF`.

## Example

```cpp
#include <ASTL/ASTLContainers.h>

#include <cstddef>

int main() {
    astl::fixedVector<float, 4> gains;
    if (!gains.push(0.5f)) {
        return 1;
    }

    alignas(64) std::byte storage[256];
    astl::MmapArena arena(storage, sizeof(storage));

    astl::arenaVector<float> block;
    if (!block.init(arena, 64)) {
        return 1;
    }
    if (!block.push(1.0f)) {
        return 1;
    }
    if (!block.insert(0, 0.25f)) {
        return 1;
    }
}
``` 
## Layout

```text
ASTL/ASTLAllocators.h
ASTL/ASTLContainers.h
tests/
ASTL_Specification_v0.4.pdf
```
