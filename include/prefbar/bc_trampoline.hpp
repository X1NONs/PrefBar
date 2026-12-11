/* Copyright (C) 2026 PrefBar contributors.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * x86-64 SysV GNM submit-argument snapshot trampoline. Kept header-only so
 * host tests execute the exact byte generator used by the PS5 backend.
 */
#pragma once

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace prefbar::bc_trampoline {

inline constexpr uint32_t kMaxDcbs = 8;

/* The GNM entry page is execute-only. Do not use FF 25 [RIP+0] here:
 * that instruction fetches its pointer as data from the execute-only page.
 * MOVABS loads the target from instruction bytes, then JMP uses a register.
 * R11 is caller-saved in the GNM SysV ABI and is not an argument register. */
inline constexpr size_t kEntryPatchBytes = 13;
using EntryPatch = std::array<uint8_t, kEntryPatchBytes>;

inline EntryPatch make_entry_patch(uint64_t trampoline) {
    EntryPatch patch{0x49, 0xBB, 0, 0, 0, 0, 0, 0, 0, 0,
                     0x41, 0xFF, 0xE3};
    for (unsigned i = 0; i < sizeof(trampoline); ++i)
        patch[2 + i] =
            static_cast<uint8_t>(trampoline >> (8u * i));
    return patch;
}

struct CaptureSlot {
    uint32_t lock;
    uint32_t generation;
    uint32_t kind;
    uint32_t count;
    uint64_t dcb_addrs[kMaxDcbs];
    uint32_t dcb_sizes[kMaxDcbs];
};
static_assert(sizeof(CaptureSlot) == 112,
              "capture slot layout must remain stable");

inline void put8(std::vector<uint8_t>& out, uint8_t value) {
    out.push_back(value);
}
inline void put32(std::vector<uint8_t>& out, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<uint8_t>(value >> (8u * i)));
}
inline void put64(std::vector<uint8_t>& out, uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        out.push_back(static_cast<uint8_t>(value >> (8u * i)));
}

inline size_t emit_rel8(std::vector<uint8_t>& out, uint8_t opcode) {
    put8(out, opcode);
    const size_t displacement = out.size();
    put8(out, 0);
    return displacement;
}

inline void patch_rel8(std::vector<uint8_t>& out, size_t displacement,
                       size_t target) {
    const auto relative = static_cast<std::int64_t>(target) -
                          static_cast<std::int64_t>(displacement + 1);
    assert(relative >= -128 && relative <= 127);
    out[displacement] = static_cast<uint8_t>(
        static_cast<std::int8_t>(relative));
}

/* kind 0/1: (rdi=count,rsi=addrs,rdx=sizes)
 * kind 2/3: (rsi=count,rdx=addrs,rcx=sizes)
 *
 * The generated code takes a non-blocking per-slot lock and copies up to
 * eight address/size pairs before the original function can return and reuse
 * its argument arrays. A competing submit skips capture instead of racing
 * the active writer. All scratch registers and flags are restored. */
inline std::vector<uint8_t> build(const uint8_t* prologue, uint32_t hook_len,
                                 uint64_t slot, uint64_t back, uint32_t kind) {
    std::vector<uint8_t> code;
    code.reserve(192u + hook_len);

    const uint8_t prefix[] = {
        0x9C,                   // pushfq
        0x50,                   // push rax
        0x41,0x52,              // push r10
        0x41,0x53,              // push r11
        0x41,0x54,              // push r12
        0x41,0x55,              // push r13
        0x41,0x56,              // push r14
        0x41,0x57,              // push r15
        0x49,0xBB               // movabs r11, slot
    };
    for (uint8_t byte : prefix)
        put8(code, byte);
    put64(code, slot);

    const uint8_t lock_prefix[] = {
        0xB8,0x01,0x00,0x00,0x00, // mov eax,1
        0x41,0x87,0x03,           // xchg dword ptr [r11],eax
        0x85,0xC0                 // test eax,eax
    };
    for (uint8_t byte : lock_prefix)
        put8(code, byte);
    const size_t busy_branch = emit_rel8(code, 0x75); // jnz cleanup

    put8(code, 0x41);
    put8(code, 0xC7);
    put8(code, 0x43);
    put8(code, 0x08);             // mov [r11+8],kind
    put32(code, kind);

    const uint8_t clear_count[] = {
        0x41,0xC7,0x43,0x0C,0,0,0,0 // count = 0 until arguments validate
    };
    for (uint8_t byte : clear_count)
        put8(code, byte);

    if (kind < 2) {
        const uint8_t regs[] = {
            0x49,0x89,0xFA, // mov r10,rdi
            0x49,0x89,0xF4, // mov r12,rsi
            0x49,0x89,0xD5  // mov r13,rdx
        };
        for (uint8_t byte : regs)
            put8(code, byte);
    } else {
        const uint8_t regs[] = {
            0x49,0x89,0xF2, // mov r10,rsi
            0x49,0x89,0xD4, // mov r12,rdx
            0x49,0x89,0xCD  // mov r13,rcx
        };
        for (uint8_t byte : regs)
            put8(code, byte);
    }

    const uint8_t test_count[] = {0x4D,0x85,0xD2}; // test r10,r10
    for (uint8_t byte : test_count)
        put8(code, byte);
    const size_t null_count_branch = emit_rel8(code, 0x74); // jz done

    const uint8_t test_addresses[] = {0x4D,0x85,0xE4}; // test r12,r12
    for (uint8_t byte : test_addresses)
        put8(code, byte);
    const size_t null_addresses_branch = emit_rel8(code, 0x74); // jz done

    const uint8_t test_sizes[] = {0x4D,0x85,0xED}; // test r13,r13
    for (uint8_t byte : test_sizes)
        put8(code, byte);
    const size_t null_sizes_branch = emit_rel8(code, 0x74); // jz done

    const uint8_t compare_count[] = {0x49,0x83,0xFA,0x08}; // cmp r10,8
    for (uint8_t byte : compare_count)
        put8(code, byte);
    const size_t clamp_branch = emit_rel8(code, 0x76); // jbe clamped
    const uint8_t clamp_count[] = {
        0x41,0xBA,0x08,0x00,0x00,0x00 // mov r10d,8
    };
    for (uint8_t byte : clamp_count)
        put8(code, byte);
    patch_rel8(code, clamp_branch, code.size());

    const uint8_t setup_copy[] = {
        0x45,0x89,0x53,0x0C, // [r11+12]=r10d
        0x4D,0x8D,0x73,0x10, // lea r14,[r11+16]
        0x45,0x31,0xFF       // xor r15d,r15d
    };
    for (uint8_t byte : setup_copy)
        put8(code, byte);

    const size_t loop_label = code.size();
    const uint8_t compare_index[] = {0x4D,0x39,0xD7}; // cmp r15,r10
    for (uint8_t byte : compare_index)
        put8(code, byte);
    const size_t loop_done_branch = emit_rel8(code, 0x73); // jae done

    const uint8_t copy_pair[] = {
        0x4B,0x8B,0x04,0xFC,       // mov rax,[r12+r15*8]
        0x4B,0x89,0x04,0xFE,       // mov [r14+r15*8],rax
        0x43,0x8B,0x44,0xBD,0x00, // mov eax,[r13+r15*4]
        0x43,0x89,0x44,0xBB,0x50  // mov [r11+r15*4+80],eax
    };
    for (uint8_t byte : copy_pair)
        put8(code, byte);

    const uint8_t increment_index[] = {0x41,0xFF,0xC7}; // inc r15d
    for (uint8_t byte : increment_index)
        put8(code, byte);
    const size_t loop_back_branch = emit_rel8(code, 0xEB); // jmp loop
    patch_rel8(code, loop_back_branch, loop_label);

    const size_t done_label = code.size();
    const uint8_t publish[] = {
        0x41,0xFF,0x43,0x04,       // inc dword ptr [r11+4]
        0x41,0xC7,0x03,0,0,0,0   // mov dword ptr [r11],0
    };
    for (uint8_t byte : publish)
        put8(code, byte);

    const size_t cleanup_label = code.size();
    const uint8_t cleanup[] = {
        0x41,0x5F, 0x41,0x5E, 0x41,0x5D, 0x41,0x5C,
        0x41,0x5B, 0x41,0x5A, 0x58, 0x9D
    };
    for (uint8_t byte : cleanup)
        put8(code, byte);

    patch_rel8(code, busy_branch, cleanup_label);
    patch_rel8(code, null_count_branch, done_label);
    patch_rel8(code, null_addresses_branch, done_label);
    patch_rel8(code, null_sizes_branch, done_label);
    patch_rel8(code, loop_done_branch, done_label);

    for (uint32_t i = 0; i < hook_len; ++i)
        put8(code, prologue[i]);

    put8(code, 0xFF);
    put8(code, 0x25); // jmp qword ptr [rip+0]
    put32(code, 0);
    put64(code, back);
    return code;
}

} // namespace prefbar::bc_trampoline
