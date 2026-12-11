/* SPDX-License-Identifier: GPL-3.0-or-later
 * Executes the exact generated PS4 BC submit trampoline on x86-64 hosts.
 */
#include "prefbar/bc_trampoline.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <sys/mman.h>
#include <utility>

namespace bc = prefbar::bc_trampoline;

using SubmitFn = void (*)(uint64_t, const uint64_t*, const uint32_t*,
                          uint64_t, uint64_t, uint64_t);
using WorkloadSubmitFn = void (*)(uint64_t, uint64_t, const uint64_t*,
                                  const uint32_t*, uint64_t, uint64_t);

namespace {
int failures = 0;

void check(bool condition, const char* message) {
    if (!condition) {
        std::printf("FAIL: %s\n", message);
        ++failures;
    }
}

struct Executable {
    uint8_t* memory = nullptr;
    size_t size = 0;
    Executable() = default;
    Executable(const Executable&) = delete;
    Executable& operator=(const Executable&) = delete;
    Executable(Executable&& other) noexcept
        : memory(std::exchange(other.memory, nullptr)),
          size(std::exchange(other.size, 0)) {}
    Executable& operator=(Executable&& other) noexcept {
        if (this != &other) {
            if (memory)
                munmap(memory, size);
            memory = std::exchange(other.memory, nullptr);
            size = std::exchange(other.size, 0);
        }
        return *this;
    }
    ~Executable() {
        if (memory)
            munmap(memory, size);
    }
};

Executable make_executable(uint64_t slot, uint32_t kind) {
    Executable result{};
    result.size = 0x1000;
    void* memory = mmap(nullptr, result.size,
                        PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED)
        return result;

    result.memory = static_cast<uint8_t*>(memory);
    uint8_t* original = result.memory + 0x400;
    std::memset(original, 0x90, 14);
    original[14] = 0xC3; // return after the copied 14-byte prologue

    const auto code = bc::build(original, 14, slot,
                                reinterpret_cast<uint64_t>(original + 14),
                                kind);
    std::memcpy(result.memory, code.data(), code.size());
    __builtin___clear_cache(reinterpret_cast<char*>(result.memory),
                            reinterpret_cast<char*>(result.memory) + code.size());
    return result;
}

void test_entry_patch_encoding() {
    constexpr uint64_t trampoline = 0x0123456789ABCDEFULL;
    const auto patch = bc::make_entry_patch(trampoline);
    check(patch.size() == 13, "entry patch is exactly thirteen bytes");
    check(patch[0] == 0x49 && patch[1] == 0xBB,
          "entry patch starts with movabs r11");
    uint64_t encoded = 0;
    std::memcpy(&encoded, patch.data() + 2, sizeof(encoded));
    check(encoded == trampoline, "entry patch embeds the full trampoline address");
    check(patch[10] == 0x41 && patch[11] == 0xFF && patch[12] == 0xE3,
          "entry patch ends with jmp r11, not a memory-indirect jump");
}

void test_entry_patch_execution() {
    constexpr size_t mapping_size = 0x1000;
    void* memory = mmap(nullptr, mapping_size,
                        PROT_READ | PROT_WRITE | PROT_EXEC,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (memory == MAP_FAILED) {
        check(false, "entry patch executable mapping succeeds");
        return;
    }

    auto* target = static_cast<uint8_t*>(memory) + 0x100;
    auto* trampoline = static_cast<uint8_t*>(memory) + 0x200;
    const uint8_t return_42[] = {0xB8, 0x2A, 0x00, 0x00, 0x00, 0xC3};
    std::memcpy(trampoline, return_42, sizeof(return_42));

    const auto patch =
        bc::make_entry_patch(reinterpret_cast<uint64_t>(trampoline));
    std::memcpy(target, patch.data(), patch.size());
    __builtin___clear_cache(reinterpret_cast<char*>(memory),
                            reinterpret_cast<char*>(memory) + mapping_size);

    using EntryFn = int (*)();
    const int result = reinterpret_cast<EntryFn>(target)();
    check(result == 42, "register-indirect entry patch reaches the trampoline");

    munmap(memory, mapping_size);
}

void test_variants() {
    const uint64_t addresses[] = {0x12345000, 0x22345000, 0x32345000};
    const uint32_t sizes[] = {256, 512, 1024};

    for (uint32_t kind = 0; kind < 4; ++kind) {
        bc::CaptureSlot slot{};
        auto executable = make_executable(reinterpret_cast<uint64_t>(&slot), kind);
        check(executable.memory != nullptr, "executable allocation succeeds");
        if (!executable.memory)
            continue;

        if (kind < 2)
            reinterpret_cast<SubmitFn>(executable.memory)(
                3, addresses, sizes, 7, 8, 9);
        else
            reinterpret_cast<WorkloadSubmitFn>(executable.memory)(
                7, 3, addresses, sizes, 8, 9);

        check(slot.lock == 0, "writer releases the slot lock");
        check(slot.generation == 1, "writer advances the generation");
        check(slot.kind == kind, "ABI kind is preserved");
        check(slot.count == 3, "all requested entries are captured");
        for (size_t i = 0; i < 3; ++i) {
            check(slot.dcb_addrs[i] == addresses[i],
                  "DCB address is snapshotted at submit entry");
            check(slot.dcb_sizes[i] == sizes[i],
                  "DCB size is snapshotted at submit entry");
        }
    }
}

void test_bounds_and_nulls() {
    uint64_t addresses[12]{};
    uint32_t sizes[12]{};
    for (size_t i = 0; i < 12; ++i) {
        addresses[i] = 0x100000 + i * 0x1000;
        sizes[i] = static_cast<uint32_t>(64 + i);
    }

    bc::CaptureSlot slot{};
    auto executable = make_executable(reinterpret_cast<uint64_t>(&slot), 0);
    if (!executable.memory) {
        check(false, "executable allocation succeeds for bounds test");
        return;
    }
    reinterpret_cast<SubmitFn>(executable.memory)(
        12, addresses, sizes, 0, 0, 0);
    check(slot.count == bc::kMaxDcbs, "DCB count is clamped to eight");
    for (size_t i = 0; i < bc::kMaxDcbs; ++i) {
        check(slot.dcb_addrs[i] == addresses[i],
              "clamped address prefix is copied");
        check(slot.dcb_sizes[i] == sizes[i],
              "clamped size prefix is copied");
    }

    slot = {};
    auto null_exec = make_executable(reinterpret_cast<uint64_t>(&slot), 0);
    if (!null_exec.memory) {
        check(false, "executable allocation succeeds for null test");
        return;
    }
    reinterpret_cast<SubmitFn>(null_exec.memory)(
        3, addresses, nullptr, 0, 0, 0);
    check(slot.lock == 0, "null argument path releases the lock");
    check(slot.generation == 1, "null argument path publishes a generation");
    check(slot.count == 0, "null argument arrays are not dereferenced");

    slot = {};
    auto zero_count_exec = make_executable(reinterpret_cast<uint64_t>(&slot), 0);
    if (!zero_count_exec.memory) {
        check(false, "executable allocation succeeds for zero-count test");
        return;
    }
    reinterpret_cast<SubmitFn>(zero_count_exec.memory)(
        0, addresses, sizes, 0, 0, 0);
    check(slot.lock == 0 && slot.generation == 1 && slot.count == 0,
          "zero-count path publishes an empty snapshot and releases the lock");

    slot = {};
    auto null_addresses_exec =
        make_executable(reinterpret_cast<uint64_t>(&slot), 0);
    if (!null_addresses_exec.memory) {
        check(false, "executable allocation succeeds for null-address test");
        return;
    }
    reinterpret_cast<SubmitFn>(null_addresses_exec.memory)(
        3, nullptr, sizes, 0, 0, 0);
    check(slot.lock == 0 && slot.generation == 1 && slot.count == 0,
          "null-address path publishes an empty snapshot and releases the lock");
}

void test_busy_slot_is_not_overwritten() {
    bc::CaptureSlot slot{};
    slot.lock = 1;
    slot.generation = 7;
    slot.count = 2;
    slot.dcb_addrs[0] = 0xABC000;
    slot.dcb_sizes[0] = 4096;

    const uint64_t addresses[] = {0x111000};
    const uint32_t sizes[] = {128};
    auto executable = make_executable(reinterpret_cast<uint64_t>(&slot), 0);
    if (!executable.memory) {
        check(false, "executable allocation succeeds for busy-slot test");
        return;
    }
    reinterpret_cast<SubmitFn>(executable.memory)(
        1, addresses, sizes, 0, 0, 0);

    check(slot.lock == 1, "competing writer does not release another writer's lock");
    check(slot.generation == 7, "competing writer leaves published generation unchanged");
    check(slot.count == 2 && slot.dcb_addrs[0] == 0xABC000 &&
          slot.dcb_sizes[0] == 4096,
          "competing writer leaves the previous snapshot untouched");
}
} // namespace

int main() {
#if !defined(__x86_64__)
    std::puts("BC trampoline host test skipped: requires x86-64");
    return 0;
#else
    test_entry_patch_encoding();
    test_entry_patch_execution();
    test_variants();
    test_bounds_and_nulls();
    test_busy_slot_is_not_overwritten();
    if (failures != 0) {
        std::printf("BC trampoline host tests: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("BC trampoline host tests: all passed");
    return 0;
#endif
}
