/*
 * PrefBar PS5 component (derived-source notices in CREDITS.md)
 * Copyright (C) 2026 porhe911
 * Modifications Copyright (C) 2026 khalifa007 (SimpleFPS)
 * Modifications Copyright (C) 2026 erickdavestech
 *
 * Modifications Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

#include "prefbar_shellui.hpp"
#include "prefbar/shellui_hook_protocol.hpp"
#include "prefbar/telemetry_wire.h"
#include "prefbar/touchpad_toggle.hpp"
#include "prefbar/horizontal_layout.hpp"
#include "prefbar/reading_slots.hpp"

extern "C" {
int scePadOpen(int user_id, int type, int index, const void* param);
int scePadClose(int handle);
int scePadGetHandle(int user_id, int type, int index);
int scePadReadState(int handle, void* data);
int sceUserServiceGetForegroundUser(int* user_id);
}

#include <arpa/inet.h>
#include <array>
#include <cerrno>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <ctime>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

namespace prefbar::ps5::shellui {

namespace {

static_assert(SOL_SOCKET == 0xffff);
static_assert(SO_RCVTIMEO == 0x1006);
static_assert(sizeof(timeval) == 16);

struct MonoDomain;
struct MonoThread;
struct MonoAssembly;
struct MonoImage;
struct MonoClass;
struct MonoMethod;
struct MonoProperty;
struct MonoObject;
struct MonoString;

using mono_get_root_domain_t = MonoDomain* (*)();
using mono_domain_get_t = MonoDomain* (*)();
using mono_thread_attach_t = MonoThread* (*)(MonoDomain*);
using mono_domain_assembly_open_t = MonoAssembly* (*)(MonoDomain*, const char*);
using mono_assembly_get_image_t = MonoImage* (*)(MonoAssembly*);
using mono_class_from_name_t = MonoClass* (*)(MonoImage*, const char*, const char*);
using mono_class_get_method_from_name_t = MonoMethod* (*)(MonoClass*, const char*, int);
using mono_class_get_property_from_name_t = MonoProperty* (*)(MonoClass*, const char*);
using mono_property_get_get_method_t = MonoMethod* (*)(MonoProperty*);
using mono_property_get_set_method_t = MonoMethod* (*)(MonoProperty*);
using mono_runtime_invoke_t = MonoObject* (*)(MonoMethod*, void*, void**, MonoObject**);
using mono_string_new_t = MonoString* (*)(MonoDomain*, const char*);
using mono_object_new_t = MonoObject* (*)(MonoDomain*, MonoClass*);
using mono_runtime_object_init_t = void (*)(MonoObject*);
using mono_object_unbox_t = void* (*)(MonoObject*);
using mono_compile_method_t = void* (*)(MonoMethod*);
using mono_gchandle_new_t = std::uint32_t (*)(MonoObject*, int);
using mono_gchandle_get_target_t = MonoObject* (*)(std::uint32_t);
using mono_gchandle_free_t = void (*)(std::uint32_t);

extern "C" {
MonoDomain* mono_get_root_domain();
MonoDomain* mono_domain_get();
MonoThread* mono_thread_attach(MonoDomain*);
MonoAssembly* mono_domain_assembly_open(MonoDomain*, const char*);
MonoImage* mono_assembly_get_image(MonoAssembly*);
MonoClass* mono_class_from_name(MonoImage*, const char*, const char*);
MonoMethod* mono_class_get_method_from_name(MonoClass*, const char*, int);
MonoProperty* mono_class_get_property_from_name(MonoClass*, const char*);
MonoMethod* mono_property_get_get_method(MonoProperty*);
MonoMethod* mono_property_get_set_method(MonoProperty*);
MonoObject* mono_runtime_invoke(MonoMethod*, void*, void**, MonoObject**);
MonoString* mono_string_new(MonoDomain*, const char*);
MonoObject* mono_object_new(MonoDomain*, MonoClass*);
void mono_runtime_object_init(MonoObject*);
void* mono_object_unbox(MonoObject*);
void* mono_compile_method(MonoMethod*);
std::uint32_t mono_gchandle_new(MonoObject*, int);
MonoObject* mono_gchandle_get_target(std::uint32_t);
void mono_gchandle_free(std::uint32_t);
}

mono_get_root_domain_t mono_get_root_domain_ = mono_get_root_domain;
mono_domain_get_t mono_domain_get_ = mono_domain_get;
mono_thread_attach_t mono_thread_attach_ = mono_thread_attach;
mono_domain_assembly_open_t mono_domain_assembly_open_ =
    mono_domain_assembly_open;
mono_assembly_get_image_t mono_assembly_get_image_ = mono_assembly_get_image;
mono_class_from_name_t mono_class_from_name_ = mono_class_from_name;
mono_class_get_method_from_name_t mono_class_get_method_from_name_ =
    mono_class_get_method_from_name;
mono_class_get_property_from_name_t mono_class_get_property_from_name_ =
    mono_class_get_property_from_name;
mono_property_get_get_method_t mono_property_get_get_method_ =
    mono_property_get_get_method;
mono_property_get_set_method_t mono_property_get_set_method_ =
    mono_property_get_set_method;
mono_runtime_invoke_t mono_runtime_invoke_ = mono_runtime_invoke;
mono_string_new_t mono_string_new_ = mono_string_new;
mono_object_new_t mono_object_new_ = mono_object_new;
mono_runtime_object_init_t mono_runtime_object_init_ =
    mono_runtime_object_init;
mono_object_unbox_t mono_object_unbox_ = mono_object_unbox;
mono_compile_method_t mono_compile_method_ = mono_compile_method;
mono_gchandle_new_t mono_gchandle_new_ = mono_gchandle_new;
mono_gchandle_get_target_t mono_gchandle_get_target_ =
    mono_gchandle_get_target;
mono_gchandle_free_t mono_gchandle_free_ = mono_gchandle_free;

MonoDomain* g_domain{};
MonoImage* g_pui_image{};
std::uint32_t g_game_scene_handle{};

int g_pad_handle = -1;
int g_pad_init_state = 0;
int g_pad_user = -1;
MonoMethod* g_find_scene_method{};
bool g_background_render_mode = false;


using application_update_t = void (*)(MonoObject*);
application_update_t g_application_update_original{};
bool g_hook_install_confirmed = false;
bool g_hook_attempted = false;

std::atomic_bool g_runtime_ready{false};

int g_receiver_fd = -1;


/* ---- PrefBar overlay: rows arrive over loopback UDP from the telemetry
 * worker inside the controller. The receiver publishes packets under
 * g_telemetry_mutex; the update hook applies them to the UI. */
constexpr std::uint64_t kTelemetryStaleMs = 3000;  /* rows go stale when packets stop arriving */
constexpr bool kShowTelemetryStatus = true;        /* show a banner when telemetry is unavailable */
bool g_prefbar_overlay_enabled = true;             /* touchpad toggle; sampling stays active */
std::atomic<bool> g_config_overlay_enabled{true};
std::atomic<bool> g_touchpad_toggle_enabled{true};
prefbar::TouchpadTripleClick g_touchpad_triple_click{};
prefbar_wire_t g_telemetry_packet{};
pthread_mutex_t g_telemetry_mutex = PTHREAD_MUTEX_INITIALIZER;
std::atomic<std::uint64_t> g_telemetry_rx_count{0};
std::atomic<std::uint64_t> g_telemetry_rx_ms{0};
std::uint64_t g_telemetry_applied_count = 0;
bool g_telemetry_hidden = false;
/* One PUI label per displayed reading ("cell"). A wire row such as
 * "CPU: 45% | 62C | 3500MHz" becomes up to kMaxRowSegments cells. Compact/classic
 * cells flow at their real text width plus one space; grid and PC cells sit in
 * reserved columns so a value gaining a digit cannot push the readings after it
 * sideways. The names keep their historical "row" prefix. */
constexpr int PREFBAR_CELLS = 40;
static_assert(PREFBAR_CELLS >= PREFBAR_ROWS, "every wire row needs at least one cell");
std::uint32_t g_telemetry_row_handle[PREFBAR_CELLS]{};
std::uint32_t g_telemetry_shadow_handle[PREFBAR_CELLS]{};
int g_telemetry_prev_cells = 0;
float g_telemetry_cell_x[PREFBAR_CELLS]{};
float g_telemetry_cell_y[PREFBAR_CELLS]{};
/* Style last applied to each label's colour and font (0xFF = unknown). */
std::uint8_t g_telemetry_cell_style[PREFBAR_CELLS]{};
std::uint32_t g_telemetry_background_handle{};
std::uint64_t g_telemetry_background_retry_after_ms{};
/* What the shared background panel was last told, so PUI is only touched when
 * something changes and a hidden panel is never left half-configured. */
struct BackgroundState {
    bool known;
    bool shown;
    float x, y, width, height;
    float opacity;
    std::uint64_t applied_ms;   /* when the properties were last sent to PUI */
};
BackgroundState g_background_state{};
/* PC card accent strip: a second, narrow panel drawn along the card's left edge. */
std::uint32_t g_telemetry_accent_handle{};
BackgroundState g_accent_state{};
std::uint64_t g_telemetry_accent_retry_after_ms{};
struct TelemetryLayout {
    int font;
    int requested_font;
    int corner;
    int rows;
    float mx;
    float my;
    float screen_width;
    float screen_height;
    float r;
    float g;
    float b;
    float a;
    int background_opacity;
    bool background_enabled;
    bool shadow;
    bool horizontal;
    int layout;
    bool valid;
};
TelemetryLayout g_telemetry_layout{};
/* Width of each reading's worst case, by text shape and font size. A slot is
 * measured once and never changes (see prefbar/reading_slots.hpp). */
::prefbar::SlotTable<128> g_slot_table{};
float g_model_scale = 1.0f;   /* how the rough glyph model compares with the real font */
/* Real digit advances from the console's own font, measured once with a hidden
 * probe Label. See run_digit_probe() and HANDOFF.md section 6. */
::prefbar::DigitAdvances g_digit_advances{};
std::uint32_t g_digit_probe_handle{};
int g_probe_font_px = 0;
int g_probe_step = -1;            /* -1 idle, 0..9 awaiting that digit, 10 done */
float g_probe_imm_width = 0.0f;   /* Width read right after the first Text set */
bool g_probe_mode_known = false;
bool g_width_lags = false;        /* Width describes the previous text */
/* Text each cell showed on the previous update, so a lagging Width can be paired
 * with the value it actually measured. */
char g_prev_cell_text[PREFBAR_CELLS][PREFBAR_ROW_LEN]{};
bool g_prev_cell_valid[PREFBAR_CELLS]{};
std::atomic<bool> g_telemetry_draw_busy{false};   /* the draw routine must never run twice at once */
int g_row_rebuild_count = 0;

struct TelemetryDrawGuard {
    explicit TelemetryDrawGuard(std::atomic<bool>& f) : flag(f), owns(!f.exchange(true)) {}
    ~TelemetryDrawGuard() { if (owns) flag.store(false); }
    std::atomic<bool>& flag;
    bool owns;
};
constexpr const char* kPuiDll =
    "/system_ex/common_ex/lib/Sce.PlayStation.PUI.dll";
constexpr const char* kAppSystemDll =
    "/system_ex/common_ex/lib/Sce.Vsh.ShellUI.AppSystem.dll";
constexpr const char* kCoreDll =
    "/system_ex/common_ex/lib/Sce.PlayStation.Core.dll";

extern "C" __attribute__((naked, noinline, used, aligned(16)))
void prefbar_update_trampoline() {
    __asm__ volatile(
        ".rept 128\n"
        "nop\n"
        ".endr\n"
        "ret\n");
}

void application_update_hook(MonoObject* instance);

constexpr std::size_t kAbsoluteJumpSize = 14;
constexpr std::size_t kAtomicPatchSize = 16;
constexpr std::size_t kTrampolineCapacity = 128;

void encode_absolute_jump(
    std::uint8_t* output,
    const void* destination) noexcept {

    static constexpr std::uint8_t kPrefix[6] = {
        0xff, 0x25, 0x00, 0x00, 0x00, 0x00,
    };
    std::memcpy(output, kPrefix, sizeof(kPrefix));
    const std::uint64_t target =
        reinterpret_cast<std::uint64_t>(destination);
    std::memcpy(output + sizeof(kPrefix), &target, sizeof(target));
}

bool prepare_trampoline(
    const std::uint8_t* original,
    std::size_t original_size,
    const void* continuation) noexcept {

    if (!original || original_size == 0 ||
        original_size + (continuation ? kAbsoluteJumpSize : 0) >
            kTrampolineCapacity) {
        return false;
    }

    auto* trampoline = reinterpret_cast<std::uint8_t*>(
        &prefbar_update_trampoline);
    std::memcpy(trampoline, original, original_size);
    std::size_t written = original_size;
    if (continuation) {
        encode_absolute_jump(trampoline + written, continuation);
        written += kAbsoluteJumpSize;
    }

    __builtin___clear_cache(
        reinterpret_cast<char*>(trampoline),
        reinterpret_cast<char*>(trampoline + written));
    return true;
}

std::size_t decode_relocatable_instruction(
    const std::uint8_t* code,
    std::size_t available) noexcept {

    if (!code || available == 0)
        return 0;

    std::size_t cursor = 0;
    bool rex_w = false;
    bool operand16 = false;

    while (cursor < available) {
        const std::uint8_t byte = code[cursor];
        if (byte == 0x66) {
            operand16 = true;
            ++cursor;
            continue;
        }
        if (byte == 0x67) {

            return 0;
        }
        if (byte == 0xf0 || byte == 0xf2 || byte == 0xf3 ||
            byte == 0x2e || byte == 0x36 || byte == 0x3e ||
            byte == 0x26 || byte == 0x64 || byte == 0x65) {
            ++cursor;
            continue;
        }
        if (byte >= 0x40 && byte <= 0x4f) {
            rex_w = (byte & 0x08U) != 0;
            ++cursor;
            continue;
        }
        break;
    }

    if (cursor >= available)
        return 0;

    const std::uint8_t opcode = code[cursor++];

    if ((opcode >= 0x50 && opcode <= 0x5f) || opcode == 0x90)
        return cursor;

    if (opcode == 0x68) {
        const std::size_t immediate = operand16 ? 2U : 4U;
        return cursor + immediate <= available
            ? cursor + immediate
            : 0;
    }
    if (opcode == 0x6a)
        return cursor + 1U <= available ? cursor + 1U : 0;

    if (opcode >= 0xb8 && opcode <= 0xbf) {
        const std::size_t immediate = rex_w ? 8U : (operand16 ? 2U : 4U);
        return cursor + immediate <= available
            ? cursor + immediate
            : 0;
    }

    if (opcode == 0xe8 || opcode == 0xe9 || opcode == 0xeb ||
        (opcode >= 0x70 && opcode <= 0x7f) ||
        (opcode >= 0xe0 && opcode <= 0xe3)) {
        return 0;
    }

    std::size_t immediate = 0;
    bool has_modrm = false;

    switch (opcode) {
    case 0x01: case 0x03: case 0x09: case 0x0b:
    case 0x21: case 0x23: case 0x29: case 0x2b:
    case 0x31: case 0x33: case 0x39: case 0x3b:
    case 0x63: case 0x85: case 0x87: case 0x89:
    case 0x8b: case 0x8d:
        has_modrm = true;
        break;
    case 0x80: case 0x82: case 0x83: case 0xc6:
        has_modrm = true;
        immediate = 1;
        break;
    case 0x81: case 0xc7:
        has_modrm = true;
        immediate = operand16 ? 2U : 4U;
        break;
    case 0x0f: {
        if (cursor >= available)
            return 0;
        const std::uint8_t second = code[cursor++];
        if (second >= 0x80 && second <= 0x8f)
            return 0;
        if (second == 0x1e || second == 0x1f ||
            second == 0xb6 || second == 0xb7 ||
            second == 0xbe || second == 0xbf) {
            has_modrm = true;
            break;
        }
        return 0;
    }
    default:
        return 0;
    }

    if (!has_modrm || cursor >= available)
        return 0;

    const std::uint8_t modrm = code[cursor++];
    const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> 6);
    const std::uint8_t rm = static_cast<std::uint8_t>(modrm & 7U);

    if (mod != 3 && rm == 4) {
        if (cursor >= available)
            return 0;
        const std::uint8_t sib = code[cursor++];
        const std::uint8_t base = static_cast<std::uint8_t>(sib & 7U);
        if (mod == 0 && base == 5) {
            if (cursor + 4U > available)
                return 0;
            cursor += 4U;
        }
    } else if (mod == 0 && rm == 5) {

        return 0;
    }

    if (mod == 1) {
        if (cursor + 1U > available)
            return 0;
        cursor += 1U;
    } else if (mod == 2) {
        if (cursor + 4U > available)
            return 0;
        cursor += 4U;
    }

    if (cursor + immediate > available)
        return 0;
    return cursor + immediate;
}

std::size_t native_patch_length(
    const std::uint8_t* code) noexcept {

    std::size_t length = 0;
    while (length < kAbsoluteJumpSize) {
        const std::size_t decoded = decode_relocatable_instruction(
            code + length,
            kAtomicPatchSize - length);
        if (decoded == 0)
            return 0;
        length += decoded;
    }

    return length <= kAtomicPatchSize ? length : 0;
}

template <typename T>
bool write_exact_file(
    const char* path,
    const T& value) noexcept {

    FILE* fp = std::fopen(path, "wb");
    if (!fp)
        return false;

    const bool complete =
        std::fwrite(&value, 1, sizeof(value), fp) == sizeof(value) &&
        std::fflush(fp) == 0;
    const bool closed = std::fclose(fp) == 0;
    return complete && closed;
}

template <typename T>
bool read_exact_file(const char* path, T& value) noexcept {
    FILE* fp = std::fopen(path, "rb");
    if (!fp)
        return false;

    const std::size_t count = std::fread(&value, 1, sizeof(value), fp);
    std::fclose(fp);
    return count == sizeof(value);
}

bool publish_hook_request(
    std::uint8_t* method,
    const std::array<std::uint8_t, kAtomicPatchSize>& expected,
    const std::array<std::uint8_t, kAtomicPatchSize>& desired,
    std::size_t displaced_size,
    application_update_t original_call,
    std::uint64_t& nonce) noexcept {

    ShellUiHookRequest request{};
    request.pid = getpid();
    request.method_address =
        reinterpret_cast<std::uint64_t>(method);
    request.hook_address =
        reinterpret_cast<std::uint64_t>(&application_update_hook);
    request.original_call_address =
        reinterpret_cast<std::uint64_t>(original_call);
    request.displaced_size = static_cast<std::uint32_t>(displaced_size);
    std::memcpy(request.expected, expected.data(), expected.size());
    std::memcpy(request.desired, desired.data(), desired.size());
    request.nonce = request.method_address ^ request.hook_address ^
        request.original_call_address ^
        (static_cast<std::uint64_t>(request.pid) << 32U) ^
        0x8d4f23a76c19e502ULL;
    if (request.nonce == 0)
        request.nonce = 1;
    request.checksum = shellui_hook_request_checksum(request);
    nonce = request.nonce;

    return write_exact_file(
        kShellUiHookRequestPath,
        request);
}

bool wait_for_native_hook_ack(
    pid_t pid,
    std::uint64_t nonce,
    ShellUiHookAck& ack) noexcept;

void log_line(const char* fmt, ...);
std::uint64_t prefbar_now_ms();
MonoImage* open_image(const char* path);

bool probe_hook_bytes(
    std::uint8_t* method,
    std::array<std::uint8_t, kAtomicPatchSize>& expected) noexcept {

    const std::array<std::uint8_t, kAtomicPatchSize> empty{};
    std::uint64_t nonce = 0;
    record_stage("hook_probe_request");
    if (!publish_hook_request(
            method,
            empty,
            empty,
            0,
            nullptr,
            nonce)) {
        log_line(
            "Application.Update probe publish failed method=%p",
            static_cast<void*>(method));
        return false;
    }

    ShellUiHookAck ack{};
    record_stage("hook_probe_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line(
            "Application.Update probe timeout method=%p nonce=0x%llx",
            static_cast<void*>(method),
            static_cast<unsigned long long>(nonce));
        return false;
    }

    if (ack.phase != static_cast<std::uint8_t>(ShellUiHookAckPhase::Probe) ||
        ack.status != static_cast<std::int32_t>(ShellUiHookStatus::Success) ||
        ack.verified == 0 || ack.detached == 0 || ack.auth_restored == 0) {
        log_line(
            "Application.Update probe failed method=%p status=%d "
            "read_rc=%d verified=%u detached=%u auth_restored=%u phase=%u",
            static_cast<void*>(method),
            ack.status,
            ack.read_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored),
            static_cast<unsigned>(ack.phase));
        return false;
    }

    std::memcpy(expected.data(), ack.observed, expected.size());
    return true;
}

bool wait_for_native_hook_ack(
    pid_t pid,
    std::uint64_t nonce,
    ShellUiHookAck& ack) noexcept {

    for (int attempt = 0; attempt < 1000; ++attempt) {
        ShellUiHookAck candidate{};
        if (read_exact_file(kShellUiHookAckPath, candidate) &&
            candidate.magic == kShellUiHookAckMagic &&
            candidate.version == kShellUiHookProtocolVersion &&
            candidate.pid == pid &&
            candidate.nonce == nonce &&
            candidate.checksum == shellui_hook_ack_checksum(candidate)) {
            ack = candidate;
            return true;
        }
        usleep(20000);
    }
    return false;
}

enum class MainThreadGuardResult {
    Installed,
    Unsupported,
    Failed,
};

bool publish_main_thread_guard_request(
    std::uint8_t* method,
    const std::array<std::uint8_t, kAtomicPatchSize>& expected,
    std::uint64_t& nonce) noexcept {

    ShellUiHookRequest request{};
    request.pid = getpid();
    request.method_address = reinterpret_cast<std::uint64_t>(method);
    request.hook_address = request.method_address;
    request.original_call_address = 0;
    request.displaced_size = 1;
    std::memcpy(request.expected, expected.data(), expected.size());
    std::memcpy(request.desired, expected.data(), expected.size());
    request.desired[0] = 0xc3;
    request.nonce = request.method_address ^
        (static_cast<std::uint64_t>(request.pid) << 32U) ^
        0x6d9bc2f1a54837e0ULL;
    if (request.nonce == 0)
        request.nonce = 1;
    request.checksum = shellui_hook_request_checksum(request);
    nonce = request.nonce;
    return write_exact_file(kShellUiHookRequestPath, request);
}

MainThreadGuardResult install_main_thread_guard() {
    record_stage("legacy_guard_lookup");

    MonoImage* core = open_image(kCoreDll);
    if (!core) {
        log_line("legacy guard: core image unavailable");
        return MainThreadGuardResult::Failed;
    }

    MonoClass* diagnostics = mono_class_from_name_(
        core,
        "Sce.PlayStation.Core.Runtime",
        "Diagnostics");
    MonoMethod* check = diagnostics
        ? mono_class_get_method_from_name_(
              diagnostics,
              "CheckRunningOnMainThread",
              0)
        : nullptr;
    if (!check) {
        log_line("legacy guard: CheckRunningOnMainThread unavailable");
        return MainThreadGuardResult::Failed;
    }

    record_stage("legacy_guard_compile");
    auto* address = static_cast<std::uint8_t*>(mono_compile_method_(check));
    if (!address) {
        log_line("legacy guard: compile failed");
        return MainThreadGuardResult::Failed;
    }

    std::array<std::uint8_t, kAtomicPatchSize> expected{};
    record_stage("legacy_guard_probe");
    if (!probe_hook_bytes(address, expected)) {
        log_line("legacy guard: probe failed method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    if (expected[0] == 0xc3) {
        log_line("legacy guard already disabled method=%p",
                 static_cast<void*>(address));
        record_stage("legacy_guard_ready");
        return MainThreadGuardResult::Installed;
    }

    std::uint64_t nonce = 0;
    record_stage("legacy_guard_request");
    if (!publish_main_thread_guard_request(address, expected, nonce)) {
        log_line("legacy guard: request publish failed method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    ShellUiHookAck ack{};
    record_stage("legacy_guard_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line("legacy guard: request timeout method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Failed;
    }

    if (ack.status ==
        static_cast<std::int32_t>(ShellUiHookStatus::UnsupportedFirmware)) {
        log_line("legacy guard unsupported by controller method=%p",
                 static_cast<void*>(address));
        return MainThreadGuardResult::Unsupported;
    }

    if (ack.phase != static_cast<std::uint8_t>(
            ShellUiHookAckPhase::MainThreadGuard) ||
        ack.status != static_cast<std::int32_t>(ShellUiHookStatus::Success) ||
        ack.verified == 0 || ack.detached == 0 || ack.auth_restored == 0) {
        log_line(
            "legacy guard failed method=%p status=%d read_rc=%d write_rc=%d "
            "verified=%u restored=%u detached=%u auth_restored=%u phase=%u",
            static_cast<void*>(address),
            ack.status,
            ack.read_rc,
            ack.write_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.restored),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored),
            static_cast<unsigned>(ack.phase));
        return MainThreadGuardResult::Failed;
    }

    log_line(
        "legacy main-thread guard online method=%p stopped_patch=1 "
        "bytes_changed=1 verified=1",
        static_cast<void*>(address));
    record_stage("legacy_guard_ready");
    return MainThreadGuardResult::Installed;
}

void log_line(const char* fmt, ...) {
    FILE* fp = std::fopen(
        "/system_tmp/prefbar_shellui.log", "a");
    if (!fp)
        return;

    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(fp, fmt, ap);
    va_end(ap);
    std::fputc('\n', fp);
    std::fclose(fp);
}

MonoImage* open_image(const char* path) {
    if (!g_domain || !mono_domain_assembly_open_ || !mono_assembly_get_image_)
        return nullptr;

    MonoAssembly* assembly = mono_domain_assembly_open_(g_domain, path);
    return assembly ? mono_assembly_get_image_(assembly) : nullptr;
}

MonoObject* invoke(
    MonoMethod* method,
    MonoObject* instance,
    void** args = nullptr) {

    if (!method || !mono_runtime_invoke_)
        return nullptr;

    MonoObject* exception = nullptr;
    MonoObject* result = mono_runtime_invoke_(
        method,
        instance,
        args,
        &exception);

    return exception ? nullptr : result;
}

MonoMethod* property_getter(MonoClass* klass, const char* name) {
    if (!klass)
        return nullptr;
    MonoProperty* property =
        mono_class_get_property_from_name_(klass, name);
    return property ? mono_property_get_get_method_(property) : nullptr;
}

MonoMethod* property_setter(MonoClass* klass, const char* name) {
    if (!klass)
        return nullptr;
    MonoProperty* property =
        mono_class_get_property_from_name_(klass, name);
    return property ? mono_property_get_set_method_(property) : nullptr;
}

bool read_float_property(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    float* value) {
    if (!klass || !instance || !value || !mono_object_unbox_)
        return false;
    MonoMethod* getter = property_getter(klass, name);
    MonoObject* boxed = getter ? invoke(getter, instance) : nullptr;
    void* raw = boxed ? mono_object_unbox_(boxed) : nullptr;
    if (!raw)
        return false;
    float candidate = 0.0f;
    std::memcpy(&candidate, raw, sizeof(candidate));
    if (!(candidate >= 0.0f && candidate <= 16384.0f))
        return false;
    *value = candidate;
    return true;
}

bool read_widget_dimensions(MonoObject* root, float* width, float* height) {
    if (!g_pui_image || !mono_class_from_name_)
        return false;
    MonoClass* widget = mono_class_from_name_(
        g_pui_image, "Sce.PlayStation.PUI.UI2", "Widget");
    return read_float_property(widget, root, "Width", width) &&
           read_float_property(widget, root, "Height", height) &&
           *width >= 640.0f && *height >= 480.0f;
}

bool set_property_object(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    MonoObject* value);

bool set_label_font(MonoClass* label_class, MonoObject* label, MonoObject* font) {
    return label_class && label && font &&
           set_property_object(label_class, label, "Font", font);
}

MonoObject* managed_target(std::uint32_t handle) {
    return handle != 0 && mono_gchandle_get_target_
        ? mono_gchandle_get_target_(handle)
        : nullptr;
}

bool replace_managed_handle(
    std::uint32_t& handle,
    MonoObject* object) {

    if (!object || !mono_gchandle_new_ || !mono_gchandle_get_target_)
        return false;

    if (handle != 0 && managed_target(handle) == object)
        return true;

    if (handle != 0 && mono_gchandle_free_)
        mono_gchandle_free_(handle);

    handle = mono_gchandle_new_(object, 1);
    return handle != 0 && managed_target(handle) == object;
}

void release_managed_handle(std::uint32_t& handle) {
    if (handle != 0 && mono_gchandle_free_)
        mono_gchandle_free_(handle);
    handle = 0;
}

MonoObject* get_root_widget() {
    MonoObject* game_scene = managed_target(g_game_scene_handle);
    if (!game_scene)
        return nullptr;

    MonoClass* scene = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Scene");
    MonoMethod* getter = property_getter(scene, "RootWidget");
    return getter ? invoke(getter, game_scene) : nullptr;
}

bool remove_child(MonoObject* root, MonoObject* child) {
    if (!root || !child || !g_pui_image || !mono_runtime_invoke_)
        return false;

    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Widget");
    MonoMethod* method = klass
        ? mono_class_get_method_from_name_(klass, "RemoveChild", 1)
        : nullptr;
    if (!method)
        return false;

    void* args[1] = {child};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(method, root, args, &exception);
    return exception == nullptr;
}

void remove_and_release_handle(MonoObject* root, std::uint32_t& handle) {
    if (handle != 0) {
        MonoObject* target = managed_target(handle);
        if (target && root) {
            remove_child(root, target);
        }
        release_managed_handle(handle);
    }
}

/* Compact/classic rows flow with their real text width. The background panel
 * only grows to fit the widest extent seen since the last rebuild, so it never
 * pulses as values change. */
float g_text_panel_max_width = 0.0f;

/* The digit probe is one hidden Label (alpha 0) that measures how wide each digit
 * is drawn. It is never part of the overlay text. */
void release_digit_probe(MonoObject* root) {
    remove_and_release_handle(root, g_digit_probe_handle);
    g_digit_advances = ::prefbar::DigitAdvances{};
    g_probe_font_px = 0;
    g_probe_step = -1;
    g_probe_imm_width = 0.0f;
    g_probe_mode_known = false;
    g_width_lags = false;
}

bool set_label_text(MonoObject* label, const char* text);   /* defined below */

/* Removing a widget does not visibly erase it on every firmware: on 13.40 the old copy stayed on
 * screen with frozen text. A label with empty text draws nothing, so blank before dropping. */
void prefbar_blank_rows() {
    for (auto h : g_telemetry_row_handle) {
        MonoObject* old = managed_target(h);
        if (old) set_label_text(old, "");
    }
    for (auto h : g_telemetry_shadow_handle) {
        MonoObject* old = managed_target(h);
        if (old) set_label_text(old, "");
    }
}

constexpr float kAccentRed = 0.42f;
constexpr float kAccentGreen = 0.55f;
constexpr float kAccentBlue = 1.0f;

void retire_telemetry_background(MonoObject* root);   /* defined with the panel code */

void prefbar_remove_rows(MonoObject* root) {
    static int logged = 0;
    if (logged++ < 10)
        log_line("prefbar: rows released (scene change)");
    prefbar_blank_rows();
    for (auto& h : g_telemetry_row_handle)
        remove_and_release_handle(root, h);
    for (auto& h : g_telemetry_shadow_handle)
        remove_and_release_handle(root, h);
    release_digit_probe(root);
    retire_telemetry_background(root);
    g_telemetry_layout.valid = false;
    g_telemetry_applied_count = 0;
    g_telemetry_hidden = false;
}

void prefbar_release_rows() {
    prefbar_blank_rows();
    for (auto& h : g_telemetry_row_handle)
        release_managed_handle(h);
    for (auto& h : g_telemetry_shadow_handle)
        release_managed_handle(h);
    release_digit_probe(nullptr);
    retire_telemetry_background(nullptr);
    g_telemetry_layout.valid = false;
    g_telemetry_applied_count = 0;
    g_telemetry_hidden = false;
}

bool refresh_game_scene() {
    if (!g_domain || !g_find_scene_method || !mono_string_new_)
        return false;

    MonoDomain* active_domain = mono_domain_get_();
    MonoString* game_path = mono_string_new_(
        active_domain ? active_domain : g_domain,
        "Game");
    void* find_args[1] = {game_path};
    MonoObject* game_scene = invoke(
        g_find_scene_method, nullptr, find_args);
    if (!game_scene)
        return false;

    if (managed_target(g_game_scene_handle) != game_scene) {
        MonoObject* old_root = get_root_widget();
        if (old_root) {
            prefbar_remove_rows(old_root);
        } else {
            prefbar_release_rows();
        }
        if (!replace_managed_handle(g_game_scene_handle, game_scene))
            return false;
        log_line(
            "Game ContainerScene refreshed scene=%p handle=%u mode=%s",
            static_cast<void*>(game_scene),
            g_game_scene_handle,
            g_background_render_mode ? "legacy-background" : "update-hook");
    }
    return true;
}

template <typename T>
bool set_property_direct(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    T value) {

    MonoMethod* setter = property_setter(klass, name);
    if (!setter)
        return false;

    void* thunk = mono_compile_method_(setter);
    if (!thunk)
        return false;

    auto fn = reinterpret_cast<void (*)(MonoObject*, T)>(thunk);
    fn(instance, value);
    return true;
}

bool set_property_object(
    MonoClass* klass,
    MonoObject* instance,
    const char* name,
    MonoObject* value) {

    MonoMethod* setter = property_setter(klass, name);
    if (!setter)
        return false;

    void* args[1] = {value};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(setter, instance, args, &exception);
    return exception == nullptr;
}

template <typename T>
bool set_property_direct_fallback(
    MonoClass* primary,
    MonoClass* fallback,
    MonoObject* instance,
    const char* name,
    T value) {

    if (set_property_direct(primary, instance, name, value))
        return true;
    return fallback && fallback != primary &&
        set_property_direct(fallback, instance, name, value);
}

bool set_property_object_fallback(
    MonoClass* primary,
    MonoClass* fallback,
    MonoObject* instance,
    const char* name,
    MonoObject* value) {

    if (set_property_object(primary, instance, name, value))
        return true;
    return fallback && fallback != primary &&
        set_property_object(fallback, instance, name, value);
}

MonoObject* create_font(int size) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "UIFont");
    if (!klass)
        return nullptr;

    MonoObject* boxed = mono_object_new_(g_domain, klass);
    if (!boxed)
        return nullptr;

    void* real = mono_object_unbox_(boxed);
    MonoMethod* ctor = mono_class_get_method_from_name_(klass, ".ctor", 3);
    void* thunk = ctor ? mono_compile_method_(ctor) : nullptr;
    if (!real || !thunk)
        return nullptr;

    auto fn = reinterpret_cast<void (*)(void*, int, int, int)>(thunk);
    fn(real, size, 0, 0);
    return reinterpret_cast<MonoObject*>(real);
}

MonoObject* create_color(float r, float g, float b, float a) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI",
        "UIColor");
    if (!klass)
        return nullptr;

    MonoObject* boxed = mono_object_new_(g_domain, klass);
    if (!boxed)
        return nullptr;

    void* real = mono_object_unbox_(boxed);
    MonoMethod* ctor = mono_class_get_method_from_name_(klass, ".ctor", 4);
    void* thunk = ctor ? mono_compile_method_(ctor) : nullptr;
    if (!real || !thunk)
        return nullptr;

    auto fn = reinterpret_cast<void (*)(void*, float, float, float, float)>(thunk);
    fn(real, r, g, b, a);
    return reinterpret_cast<MonoObject*>(real);
}

void log_background_factory_failure(const char* reason) {
    static unsigned int logged = 0;
    if (logged++ < 5)
        log_line("prefbar: background Panel factory failed: %s", reason);
}

bool background_property_exists(
    MonoClass* primary, MonoClass* fallback, const char* name) {

    return property_setter(primary, name) != nullptr ||
        (fallback && fallback != primary &&
         property_setter(fallback, name) != nullptr);
}

/* Check that a property getter can be invoked and returned a value. Do not
 * copy raw bytes from an unknown boxed Mono type: bools, integers and enums
 * do not all have an eight-byte payload. */
bool read_property_status(
    MonoClass* primary,
    MonoClass* fallback,
    MonoObject* instance,
    const char* name) {

    if (!instance)
        return false;
    MonoMethod* getter = property_getter(primary, name);
    if (!getter && fallback && fallback != primary)
        getter = property_getter(fallback, name);
    return getter && invoke(getter, instance) != nullptr;
}

/* One-time report of which Panel/Widget background properties this PUI build
 * really exposes (G = getter, S = setter). */
void log_background_property_probe(MonoClass* panel_class, MonoClass* widget_class) {
    static bool logged = false;
    if (logged)
        return;
    logged = true;

    static const char* const kNames[] = {
        "Name", "X", "Y", "Width", "Height", "Visible", "Visibility", "Alpha",
        "Opacity", "BackgroundColor", "BackgroundStyle", "BackgroundOpacity",
        "BackgroundVisibility", "BackgroundImage", "Color", "Anchors", "Padding",
    };
    char line[512];
    std::size_t used = 0;
    line[0] = '\0';
    for (const char* name : kNames) {
        const bool get =
            property_getter(panel_class, name) != nullptr ||
            (widget_class && property_getter(widget_class, name) != nullptr);
        const bool set = background_property_exists(panel_class, widget_class, name);
        const int n = std::snprintf(
            line + used, sizeof(line) - used, "%s%s=%s%s",
            used ? " " : "", name, get ? "G" : "-", set ? "S" : "-");
        if (n < 0 || static_cast<std::size_t>(n) >= sizeof(line) - used)
            break;
        used += static_cast<std::size_t>(n);
    }
    log_line("prefbar: background Panel property probe: %s", line);
}

void log_background_state(
    const char* stage,
    MonoClass* panel_class,
    MonoClass* widget_class,
    MonoObject* panel) {

    static unsigned int logged = 0;
    if (logged++ >= 6)
        return;

    static const char* const kNames[] = {
        "BackgroundStyle", "BackgroundOpacity", "BackgroundVisibility",
    };
    char line[256];
    std::size_t used = 0;
    line[0] = '\0';
    for (const char* name : kNames) {
        const bool ok = read_property_status(
            panel_class, widget_class, panel, name);
        const int n = std::snprintf(
            line + used, sizeof(line) - used, "%s%s=%s",
            used ? " " : "", name, ok ? "getter-ok" : "n/a");
        if (n < 0 || static_cast<std::size_t>(n) >= sizeof(line) - used)
            break;
        used += static_cast<std::size_t>(n);
    }
    log_line("prefbar: background Panel state %s: %s", stage, line);
}

MonoObject* create_telemetry_background_panel(
    float opacity,
    const char* panel_name = "id_prefbar_background",
    float red = 0.0f,
    float green = 0.0f,
    float blue = 0.0f) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Panel");
    if (!klass) {
        log_background_factory_failure("Sce.PlayStation.PUI.UI2.Panel class unavailable");
        return nullptr;
    }

    MonoClass* widget_class = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Widget");

    MonoObject* panel = mono_object_new_(g_domain, klass);
    if (!panel) {
        log_background_factory_failure("mono_object_new returned null");
        return nullptr;
    }
    mono_runtime_object_init_(panel);
    log_background_property_probe(klass, widget_class);
    log_background_state("defaults", klass, widget_class, panel);

    /* Geometry is the only hard requirement. Appearance properties are
     * best-effort because PUI differs between firmware builds. */
    MonoString* name = mono_string_new_(g_domain, panel_name);
    const bool name_ok = name && set_property_direct_fallback(
        klass, widget_class, panel, "Name", name);
    const bool x_ok = set_property_direct_fallback(
        klass, widget_class, panel, "X", 0.0f);
    const bool y_ok = set_property_direct_fallback(
        klass, widget_class, panel, "Y", 0.0f);
    const bool width_ok = set_property_direct_fallback(
        klass, widget_class, panel, "Width", 1.0f);
    const bool height_ok = set_property_direct_fallback(
        klass, widget_class, panel, "Height", 1.0f);

    /* Prefer the explicit opacity property. If absent or rejected, use the
     * UIColor alpha instead, never applying the same opacity twice. */
    const bool has_opacity_property = background_property_exists(
        klass, widget_class, "BackgroundOpacity");
    MonoObject* black = create_color(
        red, green, blue, has_opacity_property ? 1.0f : opacity);
    bool color_ok = black && set_property_object_fallback(
        klass, widget_class, panel, "BackgroundColor", black);
    bool opacity_ok = !has_opacity_property ||
        set_property_direct_fallback(
            klass, widget_class, panel, "BackgroundOpacity", opacity);
    if (has_opacity_property && !opacity_ok) {
        MonoObject* alpha_fallback = create_color(0.0f, 0.0f, 0.0f, opacity);
        if (alpha_fallback) {
            color_ok = set_property_object_fallback(
                klass, widget_class, panel, "BackgroundColor", alpha_fallback);
        }
    }

    /* BackgroundStyle is optional on some PUI builds. */
    const bool style_ok = set_property_direct_fallback(
        klass, widget_class, panel, "BackgroundStyle", 1);
    if (!style_ok) {
        static unsigned int style_warnings = 0;
        if (style_warnings++ < 3)
            log_line("prefbar: optional BackgroundStyle setter unavailable; retaining PUI default");
    }

    log_background_state("configured", klass, widget_class, panel);

    if (!x_ok || !y_ok || !width_ok || !height_ok) {
        log_background_factory_failure(
            "required geometry setter failed (see per-property flags below)");
        static unsigned int detail_warnings = 0;
        if (detail_warnings++ < 5) {
            log_line(
                "prefbar: background Panel property flags "
                "Name=%d X=%d Y=%d Width=%d Height=%d Color=%d Style=%d Opacity=%d",
                name_ok, x_ok, y_ok, width_ok, height_ok, color_ok,
                style_ok, opacity_ok);
        }
        return nullptr;
    }

    if (!name_ok || !color_ok || !opacity_ok) {
        static unsigned int soft_warnings = 0;
        if (soft_warnings++ < 3)
            log_line(
                "prefbar: background Panel created with optional setters missing "
                "Name=%d Color=%d Style=%d Opacity=%d",
                name_ok, color_ok, style_ok, opacity_ok);
    }

    return panel;
}

/* Colours of the table layouts. The PC card owns its palette; the grid only dims
 * labels and otherwise follows the user's text colour. */
struct Rgb {
    float r, g, b;
};

Rgb table_style_color(std::uint8_t style, bool pc, float user_r, float user_g, float user_b) {
    switch (style) {
    case PREFBAR_ST_GOOD:
    case PREFBAR_ST_BIG_GOOD: return {0.42f, 0.90f, 0.52f};
    case PREFBAR_ST_WARN:
    case PREFBAR_ST_BIG_WARN: return {1.00f, 0.78f, 0.28f};
    case PREFBAR_ST_HOT:
    case PREFBAR_ST_BIG_HOT: return {1.00f, 0.36f, 0.34f};
    case PREFBAR_ST_CPU: return {0.45f, 0.70f, 1.00f};
    case PREFBAR_ST_GPU: return {0.38f, 0.90f, 0.74f};
    case PREFBAR_ST_MEM: return {0.78f, 0.60f, 1.00f};
    case PREFBAR_ST_SYS: return {1.00f, 0.66f, 0.38f};
    case PREFBAR_ST_FRAME: return {0.72f, 0.76f, 0.82f};
    case PREFBAR_ST_LABEL:
    case PREFBAR_ST_UNIT:
        return pc ? Rgb{0.62f, 0.66f, 0.73f}
                  : Rgb{user_r * 0.62f, user_g * 0.62f, user_b * 0.62f};
    default:   /* VALUE, BIG_VALUE and unstyled cells */
        return pc ? Rgb{0.96f, 0.97f, 0.99f} : Rgb{user_r, user_g, user_b};
    }
}

bool set_background_opacity(
    MonoClass* panel_class, MonoClass* widget_class, MonoObject* panel, float opacity,
    float red, float green, float blue) {

    /* Same rule as at creation: BackgroundOpacity when this build has it,
     * otherwise the colour's own alpha. The colour must be the panel's own:
     * the PC accent strip is blue, the backdrop is black. */
    if (background_property_exists(panel_class, widget_class, "BackgroundOpacity"))
        return set_property_direct_fallback(
            panel_class, widget_class, panel, "BackgroundOpacity", opacity);
    MonoObject* color = create_color(red, green, blue, opacity);
    return color && set_property_object_fallback(
        panel_class, widget_class, panel, "BackgroundColor", color);
}

/* Place and show/hide the shared background. Only values that changed are
 * sent to PUI. Hiding also collapses the panel and drops its opacity to zero,
 * so a firmware that ignores one of the three still draws nothing. */
bool update_telemetry_background(
    MonoObject* panel,
    bool show,
    float x,
    float y,
    float width,
    float height,
    float opacity,
    BackgroundState* state_override = nullptr,
    float red = 0.0f,
    float green = 0.0f,
    float blue = 0.0f) {

    MonoClass* panel_class = mono_class_from_name_(
        g_pui_image, "Sce.PlayStation.PUI.UI2", "Panel");
    MonoClass* widget_class = mono_class_from_name_(
        g_pui_image, "Sce.PlayStation.PUI.UI2", "Widget");
    if (!panel || !panel_class)
        return false;

    if (!show) {
        x = 0.0f;
        y = 0.0f;
        width = 1.0f;
        height = 1.0f;
        opacity = 0.0f;
    }

    BackgroundState& st = state_override ? *state_override : g_background_state;
    /* Re-send everything about once a second even when nothing changed, so a
     * panel that PUI reset or redrew behind our back repairs itself. */
    const std::uint64_t now_ms = prefbar_now_ms();
    const bool first = !st.known || now_ms - st.applied_ms >= 1000U;
    const bool geometry_changed = first || st.x != x || st.y != y ||
        st.width != width || st.height != height;
    const bool opacity_changed = first || st.opacity != opacity;
    const bool visibility_changed = first || st.shown != show;
    if (!geometry_changed && !opacity_changed && !visibility_changed)
        return true;

    const auto set_visibility = [&]() {
        bool ok = false;
        /* Either property may be the one this build honours; both are harmless. */
        ok |= set_property_direct_fallback(
            panel_class, widget_class, panel, "BackgroundVisibility", show);
        ok |= set_property_direct_fallback(
            panel_class, widget_class, panel, "Visible", show);
        return ok;
    };

    bool geometry_ok = true;
    bool visibility_ok = true;
    if (!show && visibility_changed)
        visibility_ok = set_visibility();
    if (opacity_changed)
        (void)set_background_opacity(panel_class, widget_class, panel, opacity, red, green, blue);
    if (geometry_changed) {
        geometry_ok &= set_property_direct_fallback(
            panel_class, widget_class, panel, "X", x);
        geometry_ok &= set_property_direct_fallback(
            panel_class, widget_class, panel, "Y", y);
        geometry_ok &= set_property_direct_fallback(
            panel_class, widget_class, panel, "Width", width);
        geometry_ok &= set_property_direct_fallback(
            panel_class, widget_class, panel, "Height", height);
    }
    if (show && visibility_changed)
        visibility_ok = set_visibility();

    st = BackgroundState{true, show, x, y, width, height, opacity, now_ms};

    static unsigned int shown_logs = 0;
    if (show && shown_logs++ < 4) {
        log_line(
            "prefbar: background Panel shown x=%.0f y=%.0f w=%.0f h=%.0f "
            "geometry=%d visibility=%d",
            static_cast<double>(x), static_cast<double>(y),
            static_cast<double>(width), static_cast<double>(height),
            geometry_ok, visibility_ok);
        log_background_state("shown", panel_class, widget_class, panel);
    }
    return geometry_ok;
}

/* Never drop the panel while it is still drawn: removal does not visibly
 * erase widgets on every firmware, so hide it first. */
void retire_telemetry_background(MonoObject* root) {
    MonoObject* panel = managed_target(g_telemetry_background_handle);
    if (panel) {
        g_background_state = BackgroundState{};   /* force every property out */
        (void)update_telemetry_background(panel, false, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f);
    }
    remove_and_release_handle(root, g_telemetry_background_handle);
    g_background_state = BackgroundState{};

    MonoObject* accent = managed_target(g_telemetry_accent_handle);
    if (accent) {
        g_accent_state = BackgroundState{};
        (void)update_telemetry_background(
            accent, false, 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, &g_accent_state,
            kAccentRed, kAccentGreen, kAccentBlue);
    }
    remove_and_release_handle(root, g_telemetry_accent_handle);
    g_accent_state = BackgroundState{};
}

MonoObject* create_label(
    const char* name,
    float x,
    float y,
    const char* text,
    MonoObject* font,
    int horizontal_alignment,
    float r,
    float g,
    float b,
    float a) {

    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Label");
    if (!klass)
        return nullptr;

    MonoObject* label = mono_object_new_(g_domain, klass);
    if (!label)
        return nullptr;

    mono_runtime_object_init_(label);

    MonoString* mono_name = mono_string_new_(g_domain, name);
    MonoString* mono_text = mono_string_new_(g_domain, text);
    MonoObject* color = create_color(r, g, b, a);

    bool ok = true;
    ok &= set_property_direct(klass, label, "Name", mono_name);
    ok &= set_property_direct(klass, label, "X", x);
    ok &= set_property_direct(klass, label, "Y", y);
    ok &= set_property_direct(klass, label, "Text", mono_text);
    ok &= set_property_object(klass, label, "Font", font);
    ok &= set_property_direct(
        klass, label, "HorizontalAlignment", horizontal_alignment);
    ok &= set_property_direct(klass, label, "VerticalAlignment", 0);
    ok &= set_property_object(klass, label, "TextColor", color);
    ok &= set_property_direct(klass, label, "FitWidthToText", true);
    ok &= set_property_direct(klass, label, "FitHeightToText", true);

    return ok ? label : nullptr;
}

bool append_child(MonoObject* root, MonoObject* child) {
    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Widget");
    MonoMethod* method = klass
        ? mono_class_get_method_from_name_(klass, "AppendChild", 1)
        : nullptr;
    if (!method || !root || !child)
        return false;

    void* args[1] = {child};
    MonoObject* exception = nullptr;
    mono_runtime_invoke_(method, root, args, &exception);
    return exception == nullptr;
}

bool set_label_text(MonoObject* label, const char* text) {
    if (!label)
        return false;

    MonoClass* klass = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI.UI2",
        "Label");
    MonoString* mono_text = mono_string_new_(g_domain, text);
    return set_property_direct(klass, label, "Text", mono_text);
}

/* Create (or keep) the hidden digit probe for this font size. Keeping it across
 * layout rebuilds lets a calibration survive config changes. */
bool ensure_digit_probe(
    MonoObject* root,
    MonoObject* font,
    int font_px,
    float x,
    float y) {

    if (g_digit_probe_handle != 0 && managed_target(g_digit_probe_handle) &&
        g_probe_font_px == font_px)
        return true;

    release_digit_probe(root);
    g_probe_font_px = font_px;
    MonoObject* probe = create_label(
        "id_prefbar_probe", x, y, "", font, 0, 0.0f, 0.0f, 0.0f, 0.0f);
    if (!probe || !append_child(root, probe) ||
        !replace_managed_handle(g_digit_probe_handle, probe)) {
        g_digit_probe_handle = 0;
        g_probe_font_px = 0;
        log_line("prefbar: digit probe create failed; using the glyph model");
        return false;
    }
    return true;
}

/* Measure the ten digit advances from the probe. Runs every frame, before the
 * "no new packet" early return, so calibration never waits for telemetry. About
 * eleven frames: set ten copies of a digit, read its Width on the next frame. */
void run_digit_probe(MonoClass* label_class) {
    if (g_probe_step >= 10 || !label_class)
        return;   /* done, or no font/class yet */
    MonoObject* probe = managed_target(g_digit_probe_handle);
    if (!probe) {
        g_digit_probe_handle = 0;
        return;
    }

    if (g_probe_step < 0) {
        char text[11];
        std::memset(text, '0', 10);
        text[10] = '\0';
        if (!set_label_text(probe, text))
            return;   /* PUI not ready; retry next frame */
        float imm = 0.0f;
        g_probe_imm_width =
            read_float_property(label_class, probe, "Width", &imm) ? imm : 0.0f;
        g_probe_step = 0;
        return;
    }

    const int digit = g_probe_step;   /* 0..9 */
    float width = 0.0f;
    const bool have = read_float_property(label_class, probe, "Width", &width) &&
        std::isfinite(width) && width > 0.0f;
    g_digit_advances.em[digit] =
        (have && g_probe_font_px > 0)
            ? width / (10.0f * static_cast<float>(g_probe_font_px))
            : 0.0f;

    if (!g_probe_mode_known) {
        /* Same Width right after the Text set and one frame later -> synchronous.
         * Otherwise Width still describes the previous text. */
        g_width_lags = !(g_probe_imm_width > 0.0f && have &&
                         std::fabs(g_probe_imm_width - width) < 0.5f);
        g_probe_mode_known = true;
    }

    if (digit < 9) {
        char text[11];
        std::memset(text, static_cast<int>('0' + digit + 1), 10);
        text[10] = '\0';
        (void)set_label_text(probe, text);
        ++g_probe_step;
        return;
    }

    g_digit_advances.finish();
    g_probe_step = 10;
    log_line(
        "prefbar: digit probe em=%.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f %.3f "
        "max=%.3f mode=%s ready=%d",
        static_cast<double>(g_digit_advances.em[0]), static_cast<double>(g_digit_advances.em[1]),
        static_cast<double>(g_digit_advances.em[2]), static_cast<double>(g_digit_advances.em[3]),
        static_cast<double>(g_digit_advances.em[4]), static_cast<double>(g_digit_advances.em[5]),
        static_cast<double>(g_digit_advances.em[6]), static_cast<double>(g_digit_advances.em[7]),
        static_cast<double>(g_digit_advances.em[8]), static_cast<double>(g_digit_advances.em[9]),
        static_cast<double>(g_digit_advances.max_em),
        g_width_lags ? "lag" : "sync",
        g_digit_advances.ready ? 1 : 0);
}

std::uint64_t prefbar_now_ms() {
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::uint64_t>(ts.tv_sec) * 1000u +
           static_cast<std::uint64_t>(ts.tv_nsec) / 1000000u;
}

/* If the first Panel creation fails, recover it without rebuilding telemetry
 * labels. The new Panel is appended first; existing labels are then re-appended
 * so the translucent background remains underneath the text widgets. */
bool reappend_telemetry_widgets_after_background(MonoObject* root) {
    if (!root)
        return false;

    MonoObject* widgets[PREFBAR_CELLS * 2]{};
    int count = 0;
    for (int i = 0; i < PREFBAR_CELLS; ++i) {
        MonoObject* shadow = managed_target(g_telemetry_shadow_handle[i]);
        MonoObject* label = managed_target(g_telemetry_row_handle[i]);
        if (shadow)
            widgets[count++] = shadow;
        if (label)
            widgets[count++] = label;
    }

    int removed = 0;
    for (; removed < count; ++removed) {
        if (!remove_child(root, widgets[removed])) {
            for (int i = 0; i < removed; ++i)
                (void)append_child(root, widgets[i]);
            return false;
        }
    }

    bool appended = true;
    for (int i = 0; i < count; ++i)
        appended &= append_child(root, widgets[i]);
    return appended;
}

/* The PC card's accent strip. It sits at the card's outer edge, clear of the
 * text, so unlike the backdrop it does not need to stay below the labels. A
 * missing strip never affects the rest of the overlay. */
void ensure_telemetry_accent(MonoObject* root) {
    if (!root || managed_target(g_telemetry_accent_handle))
        return;
    const std::uint64_t now = prefbar_now_ms();
    if (now < g_telemetry_accent_retry_after_ms)
        return;
    g_telemetry_accent_retry_after_ms = now + 3000U;

    MonoObject* strip = create_telemetry_background_panel(
        1.0f, "id_prefbar_accent", kAccentRed, kAccentGreen, kAccentBlue);
    if (!strip)
        return;
    if (!append_child(root, strip)) {
        log_line("prefbar: accent Panel AppendChild failed; the card is drawn without it");
        return;
    }
    if (!replace_managed_handle(g_telemetry_accent_handle, strip)) {
        (void)remove_child(root, strip);
        return;
    }
    g_accent_state = BackgroundState{};
    g_telemetry_accent_retry_after_ms = 0;
}

void retry_missing_telemetry_background(MonoObject* root, float opacity) {
    if (!root || managed_target(g_telemetry_background_handle))
        return;

    const std::uint64_t now = prefbar_now_ms();
    if (now < g_telemetry_background_retry_after_ms)
        return;
    g_telemetry_background_retry_after_ms = now + 1000U;

    MonoObject* panel = create_telemetry_background_panel(opacity);
    if (!panel)
        return;

    if (!append_child(root, panel)) {
        log_line("prefbar: background Panel recovery AppendChild failed");
        return;
    }
    if (!replace_managed_handle(g_telemetry_background_handle, panel)) {
        (void)remove_child(root, panel);
        log_line("prefbar: background Panel recovery handle registration failed");
        return;
    }
    g_background_state = BackgroundState{};
    if (!reappend_telemetry_widgets_after_background(root)) {
        retire_telemetry_background(root);
        g_telemetry_background_retry_after_ms = now + 3000U;
        log_line("prefbar: background Panel recovery could not restore text widget order");
        return;
    }

    g_telemetry_background_retry_after_ms = 0;
    log_line("prefbar: background Panel recovered without rebuilding telemetry rows");
}

/* receiver thread: validate, sanitise, publish */
void prefbar_ingest(const unsigned char* buf, long n) {
    static int rejected = 0;
    static int accepted = 0;
    if (n != static_cast<long>(sizeof(prefbar_wire_t))) {
        if (rejected++ < 5)
            log_line("prefbar: rx rejected size=%ld want=%lu", n,
                     static_cast<unsigned long>(sizeof(prefbar_wire_t)));
        return;
    }
    prefbar_wire_t pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (!prefbar_wire_valid(&pkt, static_cast<std::size_t>(n))) {
        if (rejected++ < 5)
            log_line("prefbar: rx rejected invalid packet");
        return;
    }
    ++accepted;
    if (accepted <= 3 || accepted % 120 == 0)
        log_line("prefbar: rx ok #%d seq=%llu rows=%d",
                 accepted, static_cast<unsigned long long>(pkt.sequence), pkt.rows);
    for (int i = 0; i < PREFBAR_ROWS; ++i) {
        char* t = pkt.text[i];
        /* Labels are single-line ASCII; table layouts also keep the cell
         * separator and style bytes. */
        prefbar_sanitize_row(t, PREFBAR_ROW_LEN, pkt.layout != PREFBAR_LAYOUT_TEXT);
    }
    pthread_mutex_lock(&g_telemetry_mutex);
    g_telemetry_packet = pkt;
    pthread_mutex_unlock(&g_telemetry_mutex);
    g_config_overlay_enabled.store((pkt.flags & PREFBAR_WIRE_FLAG_OVERLAY_ENABLED) != 0);
    g_touchpad_toggle_enabled.store((pkt.flags & PREFBAR_WIRE_FLAG_TOUCHPAD_TOGGLE) != 0);
    g_telemetry_rx_ms.store(prefbar_now_ms());
    g_telemetry_rx_count.fetch_add(1);
}

/* update hook: only touches widgets when something changed */
void prefbar_draw_text() {
    if (!g_runtime_ready.load())
        return;
    TelemetryDrawGuard guard(g_telemetry_draw_busy);
    if (!guard.owns)
        return;
    static bool announced = false;
    if (!announced) {
        announced = true;
        log_line("prefbar: draw loop active (status banner %s)",
                 kShowTelemetryStatus ? "on" : "off");
    }

    /* Calibrate the digit advances every frame, even when no packet arrived: the
     * probe must not wait for telemetry to finish. */
    if (g_pui_image && mono_class_from_name_) {
        MonoClass* probe_class = mono_class_from_name_(
            g_pui_image, "Sce.PlayStation.PUI.UI2", "Label");
        run_digit_probe(probe_class);
    }

    const std::uint64_t count = g_telemetry_rx_count.load();
    const bool have_data = count != 0;
    const bool stale = !have_data ||
        (prefbar_now_ms() - g_telemetry_rx_ms.load()) > kTelemetryStaleMs;
    if (count == g_telemetry_applied_count && stale == g_telemetry_hidden)
        return;

    prefbar_wire_t pkt;
    if (have_data) {
        pthread_mutex_lock(&g_telemetry_mutex);
        pkt = g_telemetry_packet;
        pthread_mutex_unlock(&g_telemetry_mutex);
    } else {
        std::memset(&pkt, 0, sizeof(pkt));
        /* same layout and colour as prefbar's defaults, so the first real packet only
         * changes text instead of forcing the labels to be rebuilt */
        pkt.corner = PREFBAR_CORNER_TL;
        pkt.rows = 3;
        pkt.font_size = 26;
        pkt.margin_x = 24.0f;
        pkt.margin_y = 24.0f;
        pkt.r = 0.95f; pkt.g = 0.95f; pkt.b = 0.95f; pkt.a = 1.0f;
        /* No background before real data: the user's setting has not arrived
         * yet, and a panel created now could outlive a "background off". */
        pkt.background_enabled = 0;
        pkt.background_opacity = 70;
    }

    /* with no fresh data show one status line instead of stale numbers */
    const char* banner = nullptr;
    const bool overlay_visible = g_prefbar_overlay_enabled &&
        g_config_overlay_enabled.load();
    if (overlay_visible && stale && kShowTelemetryStatus) {
        banner = have_data ? "PrefBar: telemetry data is stale"
                           : "PrefBar renderer ready - waiting for telemetry";
    }

    if (!refresh_game_scene()) {
        static int skipped = 0;
        if (skipped++ < 5)
            log_line("prefbar: draw skipped - game scene unavailable");
        return;
    }
    MonoObject* root = get_root_widget();
    if (!root) {
        static int no_root = 0;
        if (no_root++ < 5)
            log_line("prefbar: draw skipped - root widget unavailable");
        return;
    }

    /* Table layouts (grid, PC card) are vertical cards; only text layouts can
     * be laid out as a horizontal bar. */
    const unsigned layout = pkt.layout;
    const bool table_layout = layout != PREFBAR_LAYOUT_TEXT;
    const bool pc_layout = layout == PREFBAR_LAYOUT_PC;
    const unsigned spacing = pkt.spacing;
    const bool horizontal = !table_layout && (pkt.flags & PREFBAR_WIRE_FLAG_HORIZONTAL) != 0;
    const bool background_enabled = pkt.background_enabled != 0;
    const int background_opacity = static_cast<int>(pkt.background_opacity);
    const int corner = pkt.corner;
    const int rows = pkt.rows;
    const int requested_font = pkt.font_size;
    int font_px = requested_font;
    const std::uint8_t horizontal_gap_mode =
        pkt.flags & PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_MASK;
    const std::uint8_t horizontal_alignment_mode =
        pkt.flags & PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_MASK;
    const float horizontal_gap_scale =
        horizontal_gap_mode == PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_SHORT ? 0.35f :
        horizontal_gap_mode == PREFBAR_WIRE_FLAG_HORIZONTAL_GAP_LONG ? 1.15f : 0.72f;

    /* PUI root dimensions share the coordinate system used by our labels.
     * Use live values where exposed; retain a guarded legacy fallback otherwise. */
    float screen_width = 1920.0f;
    float screen_height = 1080.0f;
    static bool geometry_warning_logged = false;
    if (!read_widget_dimensions(root, &screen_width, &screen_height)) {
        screen_width = 1920.0f;
        screen_height = 1080.0f;
        if (!geometry_warning_logged) {
            log_line("prefbar: PUI root dimensions unavailable; using 1920x1080 fallback");
            geometry_warning_logged = true;
        }
    } else {
        geometry_warning_logged = false;
    }

    const float mx = pkt.margin_x < screen_width - 10.0f
        ? pkt.margin_x : screen_width - 10.0f;
    const float my = pkt.margin_y < screen_height - 10.0f
        ? pkt.margin_y : screen_height - 10.0f;

    /* Bottom anchoring reserves a row at the lower edge in either layout. */
    const bool bottom_corner =
        corner == PREFBAR_CORNER_BL || corner == PREFBAR_CORNER_BR;
    /* Horizontal bars use their separate alignment setting. Right-side
     * corner anchors apply to vertical, per-row layouts. */
    const bool right_vertical_anchor = !horizontal &&
        (corner == PREFBAR_CORNER_TR || corner == PREFBAR_CORNER_BR);
    const int layout_rows = bottom_corner
        ? (horizontal ? 1 : rows)
        : 0;
    unsigned why = 0;
    if (!g_telemetry_layout.valid) why |= 1u;
    if (g_telemetry_layout.requested_font != requested_font) why |= 2u;
    if (g_telemetry_layout.corner != corner) why |= 4u;
    if (g_telemetry_layout.rows != layout_rows) why |= 8u;
    if (g_telemetry_layout.mx != mx || g_telemetry_layout.my != my) why |= 16u;
    if (g_telemetry_layout.r != pkt.r || g_telemetry_layout.g != pkt.g ||
        g_telemetry_layout.b != pkt.b) why |= 64u;
    if (g_telemetry_layout.a != pkt.a) why |= 1024u;
    /* Background on/off and opacity are applied to the persistent panel in
     * place; they must not rebuild (and flicker) the text labels. */
    /* The PC card locks its look: shadow is always on, and colours come from its
     * own palette rather than the text colour setting. */
    const bool want_shadow = pc_layout || (pkt.flags & PREFBAR_WIRE_FLAG_TEXT_SHADOW) != 0;
    if (g_telemetry_layout.layout != static_cast<int>(layout)) why |= 2048u;
    if (g_telemetry_layout.shadow != want_shadow) why |= 128u;
    if (g_telemetry_layout.horizontal != horizontal) why |= 256u;
    if (g_telemetry_layout.screen_width != screen_width ||
        g_telemetry_layout.screen_height != screen_height) why |= 512u;

    MonoObject* labels[PREFBAR_CELLS]{};
    MonoObject* shadows[PREFBAR_CELLS]{};
    if (!why) {
        /* A failed panel factory must not force a full label rebuild every frame.
         * Layout/config changes still retry panel creation through the normal path. */
        for (int i = 0; i < PREFBAR_CELLS; ++i) {
            labels[i] = managed_target(g_telemetry_row_handle[i]);
            if (want_shadow)
                shadows[i] = managed_target(g_telemetry_shadow_handle[i]);
            if (!labels[i] || (want_shadow && !shadows[i])) {
                why |= 32u;
                break;
            }
        }
    }
    const bool rebuild = why != 0;
    const float line_h = ::prefbar::line_pitch(font_px, spacing);
    const float y0 = bottom_corner
        ? screen_height - my - line_h * static_cast<float>(layout_rows)
        : my;

    if (rebuild) {
        g_slot_table.clear();
        g_model_scale = 1.0f;
        g_text_panel_max_width = 0.0f;
        g_telemetry_prev_cells = 0;
        for (int i = 0; i < PREFBAR_CELLS; ++i) {
            g_telemetry_cell_x[i] = std::nanf("");
            g_telemetry_cell_y[i] = std::nanf("");
            g_telemetry_cell_style[i] = 0xFF;
            g_prev_cell_text[i][0] = '\0';
            g_prev_cell_valid[i] = false;
        }
        prefbar_blank_rows();
        for (auto& h : g_telemetry_row_handle)
            remove_and_release_handle(root, h);
        for (auto& h : g_telemetry_shadow_handle)
            remove_and_release_handle(root, h);
        MonoObject* font = create_font(font_px);
        if (!font) {
            log_line("prefbar: UIFont create failed");
            return;
        }
        /* One panel lives for the whole scene and is only shown or hidden. It is
         * created once, before the labels, so it stays underneath them. */
        if (background_enabled && !managed_target(g_telemetry_background_handle)) {
            MonoObject* panel = create_telemetry_background_panel(
                static_cast<float>(background_opacity) / 100.0f);
            if (!panel) {
                g_telemetry_background_retry_after_ms = prefbar_now_ms() + 1000U;
            } else if (!append_child(root, panel)) {
                g_telemetry_background_retry_after_ms = prefbar_now_ms() + 1000U;
                log_line("prefbar: background Panel AppendChild failed; text overlay remains available");
            } else if (!replace_managed_handle(g_telemetry_background_handle, panel)) {
                (void)remove_child(root, panel);
                g_telemetry_background_retry_after_ms = prefbar_now_ms() + 1000U;
                log_line("prefbar: background Panel managed-handle registration failed");
            } else {
                g_background_state = BackgroundState{};
                g_telemetry_background_retry_after_ms = 0;
                static unsigned int attached_logs = 0;
                if (attached_logs++ < 3)
                    log_line("prefbar: background Panel attached opacity=%d%%",
                             background_opacity);
            }
        }

        /* The probe lives as long as this font size does, so a layout rebuild
         * does not throw the calibration away. It sits above the backdrop panel
         * and below the reading labels, and is drawn with alpha 0. */
        (void)ensure_digit_probe(root, font, font_px, mx, y0);

        int created = 0;
        for (int i = 0; i < PREFBAR_CELLS; ++i) {
            char id[32];
            std::snprintf(id, sizeof(id), "id_prefbar_row%d", i);
            if (want_shadow) {
                char shadow_id[40];
                std::snprintf(shadow_id, sizeof(shadow_id), "id_prefbar_shadow%d", i);
                MonoObject* shadow = create_label(
                    shadow_id, mx + 1.5f, y0 + 1.5f,
                    "", font, 0, 0.0f, 0.0f, 0.0f, 0.82f);
                if (shadow && append_child(root, shadow) &&
                    replace_managed_handle(g_telemetry_shadow_handle[i], shadow)) {
                    shadows[i] = shadow;
                } else {
                    shadows[i] = nullptr;
                }
            }

            /* Cells are placed on every update, so their start position is
             * irrelevant; they are blank until text is assigned. */
            MonoObject* label = create_label(
                id, mx, y0, "", font, 0,
                pkt.r, pkt.g, pkt.b, pkt.a);
            if (label && append_child(root, label) &&
                replace_managed_handle(g_telemetry_row_handle[i], label) &&
                (!want_shadow || shadows[i])) {
                labels[i] = label;
                ++created;
            } else {
                labels[i] = nullptr;
            }
        }
        ++g_row_rebuild_count;
        log_line("prefbar: rows built #%d why=0x%x created=%d/%d font=%d corner=%d rows=%d",
                 g_row_rebuild_count, why, created, PREFBAR_CELLS, font_px, corner, rows);
        g_telemetry_layout = TelemetryLayout{
            font_px, requested_font, corner, layout_rows, mx, my,
            screen_width, screen_height, pkt.r, pkt.g, pkt.b, pkt.a,
            background_opacity, background_enabled,
            want_shadow, horizontal, static_cast<int>(layout),
            created == PREFBAR_CELLS};
    }

    MonoClass* label_class = mono_class_from_name_(
        g_pui_image, "Sce.PlayStation.PUI.UI2", "Label");

    /* Decide what every wire row says. */
    const char* row_text[PREFBAR_ROWS]{};
    int populated_rows = 0;
    for (int i = 0; i < PREFBAR_ROWS; ++i) {
        const char* text = "";
        if (overlay_visible && banner)
            text = (i == 0) ? banner : "";
        else if (overlay_visible && !stale && i < rows)
            text = pkt.text[i];
        row_text[i] = text;
        if (text[0])
            ++populated_rows;
    }

    /* Split each populated row into independently placed readings: at " | " for
     * text layouts, at the cell separator for table layouts. */
    char cell_text[PREFBAR_CELLS][PREFBAR_ROW_LEN]{};
    std::uint8_t cell_style[PREFBAR_CELLS]{};
    int cell_count = 0;
    int group_count = 0;
    int group_first[PREFBAR_ROWS]{};
    int group_cells[PREFBAR_ROWS]{};
    int group_row[PREFBAR_ROWS]{};
    const auto add_cell = [&](const char* text, std::size_t length, std::uint8_t style) {
        if (cell_count >= PREFBAR_CELLS)
            return false;
        if (length > static_cast<std::size_t>(PREFBAR_ROW_LEN - 1))
            length = static_cast<std::size_t>(PREFBAR_ROW_LEN - 1);
        std::memcpy(cell_text[cell_count], text, length);
        cell_text[cell_count][length] = '\0';
        cell_style[cell_count] = style;
        ++cell_count;
        return true;
    };
    int rows_after = populated_rows;
    for (int i = 0; i < PREFBAR_ROWS && cell_count < PREFBAR_CELLS; ++i) {
        if (!row_text[i][0])
            continue;
        --rows_after;
        group_first[group_count] = cell_count;
        group_row[group_count] = i;
        if (table_layout) {
            const char* p = row_text[i];
            std::size_t taken = 0;
            while (*p && taken < ::prefbar::kMaxTableColumns) {
                const char* end = std::strchr(p, PREFBAR_CELL_SEP);
                const std::size_t span = end ? static_cast<std::size_t>(end - p) : std::strlen(p);
                const char* body = p;
                std::size_t body_len = span;
                std::uint8_t style = PREFBAR_ST_VALUE;   /* unstyled cells are plain values */
                if (span > 0 && prefbar_is_style_byte(static_cast<unsigned char>(p[0]))) {
                    style = static_cast<std::uint8_t>(p[0]);
                    ++body;
                    --body_len;
                }
                if (!add_cell(body, body_len, style))
                    break;
                ++taken;
                if (!end)
                    break;
                p = end + 1;
            }
        } else {
            /* Leave one cell for every row still to come so none is dropped. */
            int budget = PREFBAR_CELLS - cell_count - rows_after;
            if (budget < 1)
                budget = 1;
            const ::prefbar::RowSegments segments = ::prefbar::split_row_segments(
                row_text[i], static_cast<std::size_t>(budget));
            for (std::size_t k = 0; k < segments.count; ++k)
                if (!add_cell(row_text[i] + segments.begin[k], segments.length[k], 0))
                    break;
        }
        group_cells[group_count] = cell_count - group_first[group_count];
        if (group_cells[group_count] > 0)
            ++group_count;
    }

    /* Table cells carry their own colour and size. Apply them only when a cell's
     * style actually changed, so a steady reading costs no PUI calls. */
    const auto apply_cell_style = [&](int c) {
        if (!table_layout || !label_class || !labels[c])
            return;
        const std::uint8_t style = cell_style[c];
        if (g_telemetry_cell_style[c] == style)
            return;
        const bool was_big = prefbar_style_is_big(g_telemetry_cell_style[c]);
        const bool big = prefbar_style_is_big(style);
        const Rgb rgb = table_style_color(style, pc_layout, pkt.r, pkt.g, pkt.b);
        MonoObject* color = create_color(rgb.r, rgb.g, rgb.b, pkt.a);
        if (color)
            (void)set_property_object(label_class, labels[c], "TextColor", color);
        if (big != was_big) {
            MonoObject* cell_font = create_font(
                ::prefbar::table_cell_font_px(requested_font, big));
            if (cell_font) {
                (void)set_label_font(label_class, labels[c], cell_font);
                if (want_shadow && shadows[c])
                    (void)set_label_font(label_class, shadows[c], cell_font);
            }
        }
        g_telemetry_cell_style[c] = style;
    };
    const auto cell_font_px = [&](int c, int base) {
        return ::prefbar::table_cell_font_px(
            base, table_layout && prefbar_style_is_big(cell_style[c]));
    };

    /* Assign text. Cells that were in use last time but are not now are blanked. */
    int applied = 0;
    const int cells_to_write = cell_count > g_telemetry_prev_cells
        ? cell_count : g_telemetry_prev_cells;
    for (int c = 0; c < cells_to_write && c < PREFBAR_CELLS; ++c) {
        if (!labels[c])
            continue;
        const char* text = c < cell_count ? cell_text[c] : "";
        if (c < cell_count)
            apply_cell_style(c);
        if (want_shadow && shadows[c])
            (void)set_label_text(shadows[c], text);
        if (set_label_text(labels[c], text))
            ++applied;
    }
    g_telemetry_prev_cells = cell_count;

    float slot[PREFBAR_CELLS]{};
    float current_width[PREFBAR_CELLS]{};   /* width of the text right now */
    float live[PREFBAR_CELLS]{};   /* flowed text width of a compact/classic cell */
    static bool width_warning_logged = false;

    /* Two layout models share these cells:
     * - Compact/Classic rows flow like plain text: every cell is placed at its
     *   real measured width plus one space, which keeps the Control Center
     *   preview's tight spacing.
     * - Grid/PC use the reserved slot below: the reading's worst case, padded to
     *   the digit count its unit can reach with every digit at the widest width
     *   the console's font really draws. Slots are frozen once per template, so
     *   columns and gaps never move. Compact/Classic keep the slot only for
     *   horizontal wrap and font-fit decisions, where a change would visibly jump.
     *
     * Label.Width may still describe the previous text for a moment after the text
     * changes. A measurement is therefore paired with the text it belongs to: the
     * current text when Width is synchronous, the previous text when it lags. The
     * rough glyph model stands in until the digit probe has finished. */
    const bool measured_digits = g_digit_advances.ready;
    const auto measure_cells = [&](int estimate_font, bool allow_freeze) {
        for (int c = 0; c < cell_count; ++c) {
            if (!labels[c])
                continue;
            const int px = cell_font_px(c, estimate_font);
            const bool big = table_layout && prefbar_style_is_big(cell_style[c]);
            /* Compact/Classic reserve two digits for rates and percentages; the
             * table layouts three. The large PC FPS number reserves two, so it
             * stays at the card's left edge with its label beside it. */
            const int plain_cap = big ? 2 : (table_layout ? 3 : 2);
            const int percent_cap = table_layout ? 3 : 2;
            const ::prefbar::ReadingShape shape = ::prefbar::analyze_reading(
                cell_text[c], plain_cap, percent_cap, g_digit_advances.em);
            const std::uint32_t slot_key =
                shape.template_hash * 31u + static_cast<std::uint32_t>(px);

            float measured = 0.0f;
            const bool have = read_float_property(label_class, labels[c], "Width", &measured) &&
                std::isfinite(measured) && measured > 0.0f;
            current_width[c] = have ? measured : 0.0f;
            if (!have && !width_warning_logged) {
                log_line("prefbar: PUI Label.Width unavailable; using the glyph model");
                width_warning_logged = true;
            }

            /* Flowed width of a compact/classic cell (tables position by slots). */
            float live_width = 0.0f;
            if (!table_layout && cell_text[c][0]) {
                if (allow_freeze && g_probe_mode_known && have) {
                    if (!g_width_lags) {
                        live_width = measured;
                    } else {
                        live_width = ::prefbar::retarget_measured_width(
                            measured,
                            g_prev_cell_valid[c] ? g_prev_cell_text[c] : nullptr,
                            cell_text[c], static_cast<float>(px), g_digit_advances,
                            plain_cap, percent_cap);
                    }
                } else {
                    /* Width is one frame behind while the font is being fitted, or
                     * the probe has not finished yet: use the digit-exact estimate. */
                    live_width = ::prefbar::estimate_text_width(
                        cell_text[c], static_cast<float>(px), g_digit_advances);
                }
                if (!(live_width > 0.0f))
                    live_width = ::prefbar::model_width(
                        cell_text[c], static_cast<float>(px)) * g_model_scale;
            }
            live[c] = live_width;

            /* Which text does this Width describe? */
            const char* sample = nullptr;
            if (have && allow_freeze && measured_digits) {
                if (!g_width_lags)
                    sample = cell_text[c];
                else if (g_prev_cell_valid[c])
                    sample = g_prev_cell_text[c];
            }

            float reserved = g_slot_table.get(slot_key);
            std::uint32_t sample_key = 0;
            bool have_sample_key = false;
            if (sample && sample[0]) {
                const ::prefbar::ReadingShape sample_shape = ::prefbar::analyze_reading(
                    sample, plain_cap, percent_cap, g_digit_advances.em);
                sample_key = sample_shape.template_hash * 31u + static_cast<std::uint32_t>(px);
                have_sample_key = true;
                float frozen = g_slot_table.get(sample_key);
                if (frozen <= 0.0f) {
                    /* Freeze the worst case of the template the measurement really
                     * describes, so no later value of it can change the slot. */
                    frozen = ::prefbar::worst_case_width(
                        measured, sample, static_cast<float>(px), g_digit_advances,
                        plain_cap, percent_cap);
                    g_slot_table.set(sample_key, frozen);
                    const float model = ::prefbar::model_width(
                        sample_shape.padded, static_cast<float>(px));
                    if (model > 0.0f) {
                        float ratio = frozen / model;
                        ratio = ratio < 0.6f ? 0.6f : (ratio > 1.6f ? 1.6f : ratio);
                        g_model_scale = 0.8f * g_model_scale + 0.2f * ratio;
                    }
                }
                if (sample_key == slot_key && reserved <= 0.0f)
                    reserved = frozen;
            }
            if (reserved <= 0.0f)
                reserved = ::prefbar::model_width(shape.padded, static_cast<float>(px)) * g_model_scale;

            /* A reading past its limit still gets the room it needs, but only when
             * the measured text is the one on screen now; otherwise a stale width
             * from another template must not resize this slot. */
            float slot_width = reserved;
            if (have && have_sample_key && sample_key == slot_key &&
                measured > slot_width + 1.5f)
                slot_width = measured;
            slot[c] = slot_width;

            /* First ~40 cells answer the open questions in HANDOFF.md section 7. */
            static int slot_logs = 0;
            if (slot_logs < 40) {
                ++slot_logs;
                log_line(
                    "prefbar: slot cell=%d text=\"%s\" measured=%.1f live=%.1f px=%d mode=%s reserved=%.1f",
                    c, cell_text[c], static_cast<double>(measured),
                    static_cast<double>(live_width), px,
                    !measured_digits ? "model" : (g_width_lags ? "lag" : "sync"),
                    static_cast<double>(slot_width));
            }
        }
    };
    measure_cells(g_telemetry_layout.font, true);

    int effective_font = g_telemetry_layout.font > 0
        ? g_telemetry_layout.font : requested_font;

    /* Width of one group: its cells plus the small gap between readings. The
     * reserved (worst-case) version drives wrap and font-fit decisions. */
    const auto group_width = [&](int g, int font) {
        float width = 0.0f;
        for (int k = 0; k < group_cells[g]; ++k)
            width += slot[group_first[g] + k];
        if (group_cells[g] > 1)
            width += static_cast<float>(group_cells[g] - 1) *
                ::prefbar::intra_row_gap(font);
        return width;
    };
    /* The same group when it flows: the real text width of every cell. */
    const auto group_live_width = [&](int g, int font) {
        float width = 0.0f;
        for (int k = 0; k < group_cells[g]; ++k)
            width += live[group_first[g] + k];
        if (group_cells[g] > 1)
            width += static_cast<float>(group_cells[g] - 1) *
                ::prefbar::intra_row_gap(font);
        return width;
    };

    if (horizontal && group_count > 0) {
        const float available_width = screen_width > 2.0f * mx
            ? screen_width - 2.0f * mx : 0.0f;
        /* The bar wraps onto a second line before the text is shrunk; the font
         * only gets smaller when even two lines cannot hold every group. */
        float group_widths[PREFBAR_ROWS]{};
        for (int g = 0; g < group_count; ++g)
            group_widths[g] = group_width(g, effective_font);
        const float scale = ::prefbar::fit_wrap_scale(
            group_widths, static_cast<std::size_t>(group_count),
            static_cast<float>(effective_font) * horizontal_gap_scale, available_width,
            static_cast<float>(requested_font) / static_cast<float>(effective_font),
            10.0f / static_cast<float>(effective_font), ::prefbar::kMaxHorizontalLines);
        int fitted_font = static_cast<int>(static_cast<float>(effective_font) * scale);
        if (fitted_font > requested_font)
            fitted_font = requested_font;
        if (fitted_font < 10)
            fitted_font = 10;

        if (fitted_font != effective_font) {
            MonoObject* fit_font = create_font(fitted_font);
            if (fit_font && label_class) {
                bool font_applied = true;
                for (int c = 0; c < PREFBAR_CELLS; ++c) {
                    if (labels[c] &&
                        !set_label_font(label_class, labels[c], fit_font))
                        font_applied = false;
                    if (want_shadow && shadows[c] &&
                        !set_label_font(label_class, shadows[c], fit_font))
                        font_applied = false;
                }
                if (font_applied) {
                    effective_font = fitted_font;
                    g_telemetry_layout.font = effective_font;
                    for (int c = 0; c < cell_count; ++c) {
                        if (labels[c])
                            (void)set_label_text(labels[c], cell_text[c]);
                    }
                    /* Pairing is ambiguous after re-setting the text; do not
                     * freeze from this second measurement. */
                    measure_cells(effective_font, false);
                } else {
                    log_line("prefbar: could not apply fitted font to every horizontal label");
                }
            } else {
                log_line("prefbar: fitted UIFont creation failed size=%d", fitted_font);
            }
        }
    }

    /* Resolve every cell's position: tables from their slots, compact/classic from
     * the flowed text width. text_extent_width is the widest flowed row or line. */
    float cell_x[PREFBAR_CELLS]{};
    float cell_y[PREFBAR_CELLS]{};
    bool cell_positioned[PREFBAR_CELLS]{};
    float text_extent_width = 0.0f;
    const float intra_gap = ::prefbar::intra_row_gap(effective_font);
    /* Outer extent of a table layout, kept for the background panel. */
    bool table_bounds = false;
    float table_left = 0.0f;
    float table_top = 0.0f;
    float table_right = 0.0f;
    float table_bottom = 0.0f;
    const float card_pad_x = pc_layout ? 14.0f : 10.0f;
    const float card_pad_y = pc_layout ? 10.0f : 7.0f;
    if (table_layout) {
        if (group_count > 0) {
            /* Grid: shared columns, values right-aligned, so columns line up like
             * the Control Center preview. PC: only the label column is shared; the
             * rest of each row is packed with one small gap and every cell hugs its
             * left edge, so a wide reading in one row cannot stretch the others. */
            ::prefbar::TableCellIn table_in[PREFBAR_CELLS]{};
            ::prefbar::TableCellOut table_out[PREFBAR_CELLS]{};
            std::size_t first_of[PREFBAR_ROWS]{};
            std::size_t count_of[PREFBAR_ROWS]{};
            for (int g = 0; g < group_count; ++g) {
                first_of[g] = static_cast<std::size_t>(group_first[g]);
                count_of[g] = static_cast<std::size_t>(group_cells[g]);
            }
            for (int c = 0; c < cell_count; ++c) {
                const int cell_px = cell_font_px(c, requested_font);
                table_in[c].slot = slot[c];
                float current = current_width[c];
                /* The grid is a real column grid like the Control Center preview:
                 * columns are shared between rows and values hug the right edge,
                 * so digits line up. The PC card keeps its packed, left-hugging
                 * look. */
                if (!pc_layout) {
                    table_in[c].right = !prefbar_style_is_label(cell_style[c]);
                    if (!(current > 0.0f)) {
                        current = ::prefbar::estimate_text_width(
                            cell_text[c], static_cast<float>(cell_px),
                            g_digit_advances);
                    } else if (g_width_lags) {
                        current = ::prefbar::retarget_measured_width(
                            current,
                            g_prev_cell_valid[c] ? g_prev_cell_text[c] : nullptr,
                            cell_text[c], static_cast<float>(cell_px),
                            g_digit_advances);
                    }
                } else {
                    table_in[c].right = false;   /* every cell hugs the left of its column */
                }
                table_in[c].current = current;
                /* The PC card keeps its own rhythm; the grid follows the spacing setting. */
                table_in[c].height = ::prefbar::line_pitch(
                    cell_px, pc_layout ? ::prefbar::kSpacingNormal : spacing);
                table_in[c].own_column = prefbar_style_is_big(cell_style[c]);
            }
            /* Column gaps: 0.70 em on the grid (a little tighter than the
             * preview's 0.85 em), 1.05 em on the PC card. */
            const float column_gap = static_cast<float>(requested_font) * (pc_layout ? 1.05f : 0.70f);
            const float row_gap = pc_layout ? static_cast<float>(requested_font) * 0.16f : 0.0f;
            const ::prefbar::TableExtent extent = ::prefbar::layout_table(
                table_in, first_of, count_of, static_cast<std::size_t>(group_count),
                column_gap, row_gap, table_out, /*pack_after_first=*/pc_layout);

            const float origin_x = right_vertical_anchor
                ? screen_width - mx - card_pad_x - extent.width
                : mx + card_pad_x;
            const float origin_y = bottom_corner
                ? screen_height - my - card_pad_y - extent.height
                : my + card_pad_y;
            for (int c = 0; c < cell_count; ++c) {
                cell_x[c] = origin_x + table_out[c].x;
                cell_y[c] = origin_y + table_out[c].y;
            }
            table_left = origin_x;
            table_top = origin_y;
            table_right = origin_x + extent.width;
            table_bottom = origin_y + extent.height;
            table_bounds = true;
        }
    } else if (horizontal) {
        const float horizontal_gap =
            static_cast<float>(effective_font) * horizontal_gap_scale;
        const float available_width = screen_width > 2.0f * mx
            ? screen_width - 2.0f * mx : 0.0f;
        float group_widths[PREFBAR_ROWS]{};
        for (int g = 0; g < group_count; ++g)
            group_widths[g] = group_width(g, effective_font);
        std::size_t line_of[PREFBAR_ROWS]{};
        float line_width[::prefbar::kMaxWrapLines]{};
        std::size_t lines = ::prefbar::wrap_items(
            group_widths, static_cast<std::size_t>(group_count), horizontal_gap,
            available_width, line_of, line_width);
        if (lines > ::prefbar::kMaxWrapLines)
            lines = ::prefbar::kMaxWrapLines;
        if (lines < 1)
            lines = 1;
        /* Bottom corners reserve however many lines the bar really uses. */
        const float bar_y0 = bottom_corner
            ? screen_height - my - line_h * static_cast<float>(lines)
            : my;

        /* Live line widths: the wrap/fit decisions above used the reserved
         * widths (so groups never jump lines), but the drawn text is placed by
         * its real width and aligned as one flowed line. */
        float live_line_width[::prefbar::kMaxWrapLines]{};
        bool live_line_used[::prefbar::kMaxWrapLines]{};
        for (int g = 0; g < group_count; ++g) {
            std::size_t line = line_of[g];
            if (line >= ::prefbar::kMaxWrapLines)
                line = ::prefbar::kMaxWrapLines - 1;
            if (live_line_used[line])
                live_line_width[line] += horizontal_gap;
            live_line_width[line] += group_live_width(g, effective_font);
            live_line_used[line] = true;
        }
        for (std::size_t l = 0; l < lines; ++l)
            if (live_line_width[l] > text_extent_width)
                text_extent_width = live_line_width[l];

        float cursor = 0.0f;
        std::size_t current_line = static_cast<std::size_t>(-1);
        for (int g = 0; g < group_count; ++g) {
            std::size_t line = line_of[g];
            if (line >= ::prefbar::kMaxWrapLines)
                line = ::prefbar::kMaxWrapLines - 1;
            if (line != current_line) {
                current_line = line;
                float horizontal_x = mx;
                if (horizontal_alignment_mode == PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_RIGHT) {
                    horizontal_x = screen_width - mx - live_line_width[line];
                } else if (horizontal_alignment_mode != PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_LEFT) {
                    horizontal_x = (screen_width - live_line_width[line]) * 0.5f;
                }
                if (horizontal_x < mx)
                    horizontal_x = mx;
                cursor = horizontal_x;
            }
            for (int k = 0; k < group_cells[g]; ++k) {
                const int c = group_first[g] + k;
                cell_x[c] = cursor;
                cell_y[c] = bar_y0 + line_h * static_cast<float>(line);
                cursor += live[c];
                if (k + 1 < group_cells[g])
                    cursor += intra_gap;
            }
            cursor += horizontal_gap;
        }
    } else {
        for (int g = 0; g < group_count; ++g) {
            const float row_live = group_live_width(g, effective_font);
            if (row_live > text_extent_width)
                text_extent_width = row_live;
            /* Right-anchored rows end at the margin with their real text width. */
            float cursor = right_vertical_anchor
                ? ::prefbar::right_aligned_slot_x(screen_width, mx, row_live)
                : mx;
            const float row_y = y0 + line_h * static_cast<float>(group_row[g]);
            for (int k = 0; k < group_cells[g]; ++k) {
                const int c = group_first[g] + k;
                cell_x[c] = cursor;
                cell_y[c] = row_y;
                cursor += live[c];
                if (k + 1 < group_cells[g])
                    cursor += intra_gap;
            }
        }
    }

    /* Only touch PUI when a cell really has to move. Failed setters are retried
     * next frame rather than being cached as successful positions. */
    if (label_class) {
        for (int c = 0; c < cell_count; ++c) {
            if (!labels[c])
                continue;
            bool x_ok = true;
            bool y_ok = true;
            if (g_telemetry_cell_x[c] != cell_x[c]) {
                x_ok = set_property_direct(label_class, labels[c], "X", cell_x[c]);
                if (want_shadow && shadows[c])
                    x_ok = set_property_direct(
                        label_class, shadows[c], "X", cell_x[c] + 1.5f) && x_ok;
                if (x_ok)
                    g_telemetry_cell_x[c] = cell_x[c];
            }
            if (g_telemetry_cell_y[c] != cell_y[c]) {
                y_ok = set_property_direct(label_class, labels[c], "Y", cell_y[c]);
                if (want_shadow && shadows[c])
                    y_ok = set_property_direct(
                        label_class, shadows[c], "Y", cell_y[c] + 1.5f) && y_ok;
                if (y_ok)
                    g_telemetry_cell_y[c] = cell_y[c];
            }
            cell_positioned[c] =
                x_ok && y_ok &&
                g_telemetry_cell_x[c] == cell_x[c] &&
                g_telemetry_cell_y[c] == cell_y[c];
        }
    }

    if (background_enabled &&
        !managed_target(g_telemetry_background_handle)) {
        retry_missing_telemetry_background(
            root, static_cast<float>(background_opacity) / 100.0f);
    }
    MonoObject* background = managed_target(g_telemetry_background_handle);
    if (background) {
        /* Bounds come from our computed cell geometry, not PUI getters that may
         * lag behind the text just assigned. */
        bool have_bounds = false;
        float left = screen_width;
        float top = screen_height;
        float right = 0.0f;
        float bottom = 0.0f;
        const float cell_height = ::prefbar::line_pitch(effective_font, spacing);
        if (table_bounds) {
            /* A table's width is its columns, not the sum of its cell slots. */
            left = table_left;
            top = table_top;
            right = table_right;
            bottom = table_bottom;
            have_bounds = true;
        } else {
            for (int c = 0; c < cell_count; ++c) {
                if (!labels[c] || !cell_positioned[c])
                    continue;
                if (cell_y[c] < top) top = cell_y[c];
                if (cell_y[c] + cell_height > bottom) bottom = cell_y[c] + cell_height;
                have_bounds = true;
            }
            if (have_bounds) {
                /* Text flows; the backdrop only grows to fit the widest extent
                 * seen since the last rebuild, so it does not pulse. It stays
                 * anchored to its corner (or centred with a centred bar). */
                if (text_extent_width > g_text_panel_max_width)
                    g_text_panel_max_width = text_extent_width;
                const float max_width = g_text_panel_max_width;
                if (horizontal) {
                    if (horizontal_alignment_mode == PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_RIGHT)
                        left = screen_width - mx - max_width;
                    else if (horizontal_alignment_mode != PREFBAR_WIRE_FLAG_HORIZONTAL_ALIGN_LEFT)
                        left = (screen_width - max_width) * 0.5f;
                    else
                        left = mx;
                } else if (right_vertical_anchor) {
                    left = screen_width - mx - max_width;
                } else {
                    left = mx;
                }
                if (left < mx)
                    left = mx;
                right = left + max_width;
            }
        }

        const bool show_background = background_enabled && have_bounds;
        float panel_x = 0.0f;
        float panel_y = 0.0f;
        float panel_w = 1.0f;
        float panel_h = 1.0f;
        if (show_background) {
            const float kBackgroundPaddingX = card_pad_x;
            const float kBackgroundPaddingY = card_pad_y;
            /* PUI anchors glyphs to the bottom of the line box, so a line box
             * is not a glyph box. Pad the backdrop from the ink box so the
             * space above and below the text reads symmetrically. */
            const prefbar::InkBox ink =
                prefbar::ink_box(top, bottom, static_cast<float>(effective_font));
            panel_x = left > kBackgroundPaddingX
                ? left - kBackgroundPaddingX : 0.0f;
            panel_y = ink.top > kBackgroundPaddingY
                ? ink.top - kBackgroundPaddingY : 0.0f;
            const float panel_right = right + kBackgroundPaddingX < screen_width
                ? right + kBackgroundPaddingX : screen_width;
            const float panel_bottom = ink.bottom + kBackgroundPaddingY < screen_height
                ? ink.bottom + kBackgroundPaddingY : screen_height;
            panel_w = panel_right > panel_x ? panel_right - panel_x : 1.0f;
            panel_h = panel_bottom > panel_y ? panel_bottom - panel_y : 1.0f;
        }

        const bool background_ok = update_telemetry_background(
            background, show_background, panel_x, panel_y, panel_w, panel_h,
            static_cast<float>(background_opacity) / 100.0f);
        static bool background_warning_logged = false;
        if (!background_ok && !background_warning_logged) {
            log_line("prefbar: background Panel properties unavailable; text overlay remains available");
            background_warning_logged = true;
        } else if (background_ok) {
            background_warning_logged = false;
        }

        /* PC card: a narrow accent strip along the card's left edge. It is shown
         * with the card and hidden otherwise, like the backdrop itself. */
        const bool want_accent = pc_layout && show_background;
        if (want_accent && !managed_target(g_telemetry_accent_handle))
            ensure_telemetry_accent(root);
        MonoObject* accent = managed_target(g_telemetry_accent_handle);
        if (accent) {
            constexpr float kAccentWidth = 4.0f;
            (void)update_telemetry_background(
                accent, want_accent, panel_x, panel_y, kAccentWidth, panel_h, 1.0f,
                &g_accent_state, kAccentRed, kAccentGreen, kAccentBlue);
        }
    }

    static int logged = 0;
    if (logged++ < 5)
        log_line("prefbar: text applied cells=%d/%d count=%llu stale=%d banner=%d",
                 applied, cell_count, static_cast<unsigned long long>(count),
                 stale ? 1 : 0, banner ? 1 : 0);
    /* Remember what each cell showed, once per update, after everything that
     * pairs a lagging Width with the previous text has run. */
    for (int c = 0; c < PREFBAR_CELLS; ++c) {
        if (c < cell_count) {
            std::memcpy(g_prev_cell_text[c], cell_text[c], PREFBAR_ROW_LEN);
            g_prev_cell_valid[c] = true;
        } else {
            g_prev_cell_text[c][0] = '\0';
            g_prev_cell_valid[c] = false;
        }
    }
    g_telemetry_applied_count = count;
    g_telemetry_hidden = stale;
}


struct pad_state_t {
    std::uint32_t buttons{};
    bool valid{};
};

bool pad_read(pad_state_t* s) {
    s->valid = false;
    static int retry_cooldown = 0;
    static int consecutive_read_failures = 0;

    if (g_pad_init_state != 1) {
        if (++retry_cooldown < 30) {
            return false;
        }
        retry_cooldown = 0;

        int user = -1;
        int rc = sceUserServiceGetForegroundUser(&user);
        if (rc < 0 || user == -1 || static_cast<std::uint32_t>(user) == 0xffffffffu) {
            return false;
        }

        int h = scePadOpen(user, 0, 0, nullptr);
        if (h < 0)
            h = scePadGetHandle(user, 0, 0);

        if (h >= 0) {
            g_pad_handle = h;
            g_pad_user = user;
            g_pad_init_state = 1;
            consecutive_read_failures = 0;
            log_line("pad init: user=0x%x handle OK = 0x%x", user, h);
        } else {
            static int fail_log_count = 0;
            if (++fail_log_count <= 5) {
                log_line("pad init retry: user=0x%x scePadOpen=0x%x", user, h);
            }
            return false;
        }
    }

    static int user_check_counter = 0;
    if (++user_check_counter > 120) {
        user_check_counter = 0;
        int fg_user = -1;
        if (sceUserServiceGetForegroundUser(&fg_user) == 0 &&
            fg_user != -1 && static_cast<std::uint32_t>(fg_user) != 0xffffffffu &&
            fg_user != g_pad_user) {
            log_line("pad: foreground user changed 0x%x -> 0x%x, reopening pad", g_pad_user, fg_user);
            if (g_pad_handle >= 0) {
                scePadClose(g_pad_handle);
            }
            g_pad_handle = -1;
            g_pad_init_state = 0;
            return false;
        }
    }

    unsigned char raw[256];
    std::memset(raw, 0, sizeof raw);
    int read_rc = scePadReadState(g_pad_handle, raw);
    if (read_rc < 0) {
        if (++consecutive_read_failures > 15) {
            log_line("pad: read failed rc=0x%x for 15 frames, resetting handle 0x%x",
                     read_rc, g_pad_handle);
            if (g_pad_handle >= 0) {
                scePadClose(g_pad_handle);
            }
            g_pad_handle = -1;
            g_pad_init_state = 0;
            consecutive_read_failures = 0;
        }
        return false;
    }
    consecutive_read_failures = 0;

    std::uint32_t buttons;
    std::int32_t connected;
    std::memcpy(&buttons, raw + 0x00, 4);
    std::memcpy(&connected, raw + 0x4c, 4);

    if ((buttons & 0x80000000u) || connected == 0) {
        s->buttons = 0;
        s->valid = true;
        return true;
    }

    s->buttons = buttons;
    s->valid = true;
    return true;
}

/* Read the physical touchpad-click bit from the existing ShellUI pad reader.
 * Three press edges in a 1.5-second window toggle only the text overlay; FPS
 * sampling and the injected renderer stay resident. */
void process_prefbar_toggle_input() {
    if (!g_touchpad_toggle_enabled.load()) return;
    pad_state_t p{};
    if (!pad_read(&p) || !p.valid)
        return;

    constexpr std::uint32_t kTouchpadClickBit = 0x100000u;
    const bool down = (p.buttons & kTouchpadClickBit) != 0;
    if (g_touchpad_triple_click.update(down, prefbar_now_ms())) {
        g_prefbar_overlay_enabled = !g_prefbar_overlay_enabled;
        g_telemetry_applied_count = UINT64_MAX; /* force the next render pass to clear/redraw rows */

        const char* state = g_prefbar_overlay_enabled ? "ON" : "OFF";
        const int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd >= 0) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_port = htons(PREFBAR_CONTROL_PORT);
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            const char* msg = g_prefbar_overlay_enabled
                ? "PBCTL1:OVERLAY:ON" : "PBCTL1:OVERLAY:OFF";
            const auto sent = sendto(fd, msg, std::strlen(msg), 0,
                reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
            if (sent != static_cast<ssize_t>(std::strlen(msg)))
                log_line("input: triple touchpad click toggled overlay %s; debug event send failed errno=%d",
                         state, errno);
            else
                log_line("input: triple touchpad click toggled overlay %s; sampler notification queued", state);
            close(fd);
        } else {
            log_line("input: triple touchpad click toggled overlay %s; control socket failed errno=%d",
                     state, errno);
        }
    }
}

void application_update_hook(MonoObject* instance) {
    /*
     * The controller resumes ShellUI right after patching, before this
     * renderer has consumed the hook acknowledgement and set g_runtime_ready.
     * Until then act as a transparent pass-through: touch no pad/UI state and
     * just run the original Application.Update.
     */
    if (!g_runtime_ready.load()) {
        if (g_application_update_original)
            g_application_update_original(instance);
        return;
    }

    process_prefbar_toggle_input();
    prefbar_draw_text();

    if (g_application_update_original)
        g_application_update_original(instance);
}

bool install_update_hook(MonoClass* application_class) {
    record_stage("hook_lookup");
    MonoMethod* update = application_class
        ? mono_class_get_method_from_name_(
              application_class,
              "Update",
              0)
        : nullptr;
    record_stage("hook_compile");
    auto* address = update
        ? static_cast<std::uint8_t*>(mono_compile_method_(update))
        : nullptr;
    if (!address) {
        log_line("Application.Update compile failed");
        return false;
    }

    record_stage("hook_read_start");
    std::array<std::uint8_t, kAtomicPatchSize> expected{};
    if (!probe_hook_bytes(address, expected)) {
        return false;
    }
    record_stage("hook_read_ok");

    static constexpr std::uint8_t kAbsoluteJumpPrefix[6] = {
        0xff, 0x25, 0x00, 0x00, 0x00, 0x00,
    };

    const bool eta_chain =
        std::memcmp(
            expected.data(),
            kAbsoluteJumpPrefix,
            sizeof(kAbsoluteJumpPrefix)) == 0;

    record_stage("hook_prepare");
    std::size_t displaced_size = kAbsoluteJumpSize;
    application_update_t original_call = nullptr;

    if (eta_chain) {
        std::uint64_t previous_destination = 0;
        std::memcpy(
            &previous_destination,
            expected.data() + sizeof(kAbsoluteJumpPrefix),
            sizeof(previous_destination));

        if (previous_destination ==
            reinterpret_cast<std::uint64_t>(&application_update_hook)) {
            if (g_application_update_original &&
                g_hook_install_confirmed) {
                log_line(
                    "Application.Update hook already online method=%p",
                    static_cast<void*>(address));
                return true;
            }
            log_line(
                "Application.Update belongs to another resident renderer "
                "method=%p",
                static_cast<void*>(address));
            return false;
        }

        if (previous_destination < 0x10000ULL ||
            previous_destination >= 0x0000800000000000ULL ||
            previous_destination == reinterpret_cast<std::uint64_t>(address)) {
            log_line(
                "Application.Update etaHEN destination invalid method=%p "
                "destination=%p",
                static_cast<void*>(address),
                reinterpret_cast<void*>(previous_destination));
            return false;
        }

        original_call = reinterpret_cast<application_update_t>(
            previous_destination);
    } else {
        displaced_size = native_patch_length(expected.data());
        if (displaced_size == 0) {
            log_line(
                "Application.Update native prologue rejected "
                "method=%p bytes="
                "%02x%02x%02x%02x%02x%02x%02x%02x"
                "%02x%02x%02x%02x%02x%02x%02x%02x",
                static_cast<void*>(address),
                expected[0], expected[1], expected[2], expected[3],
                expected[4], expected[5], expected[6], expected[7],
                expected[8], expected[9], expected[10], expected[11],
                expected[12], expected[13], expected[14], expected[15]);
            return false;
        }

        record_stage("hook_trampoline");
        if (!prepare_trampoline(
                expected.data(),
                displaced_size,
                address + displaced_size)) {
            log_line(
                "Application.Update trampoline prepare failed method=%p "
                "mode=native-stopped-mdbg displaced=%zu",
                static_cast<void*>(address),
                displaced_size);
            return false;
        }
        original_call = reinterpret_cast<application_update_t>(
            &prefbar_update_trampoline);
    }

    std::array<std::uint8_t, kAtomicPatchSize> desired = expected;
    encode_absolute_jump(
        desired.data(),
        reinterpret_cast<const void*>(&application_update_hook));
    for (std::size_t i = kAbsoluteJumpSize;
         i < displaced_size;
         ++i) {
        desired[i] = 0x90;
    }

    g_application_update_original = original_call;

    std::uint64_t nonce = 0;
    record_stage("hook_request");
    if (!publish_hook_request(
            address,
            expected,
            desired,
            displaced_size,
            original_call,
            nonce)) {
        log_line(
            "Application.Update request publish failed method=%p",
            static_cast<void*>(address));
        return false;
    }

    log_line(
        "Application.Update request ready mode=%s method=%p hook=%p "
        "original=%p displaced=%zu nonce=0x%llx",
        eta_chain ? "etahen-stopped-chain" : "native-stopped-mdbg",
        static_cast<void*>(address),
        reinterpret_cast<void*>(&application_update_hook),
        reinterpret_cast<void*>(original_call),
        displaced_size,
        static_cast<unsigned long long>(nonce));

    ShellUiHookAck ack{};
    record_stage("hook_ack_wait");
    if (!wait_for_native_hook_ack(getpid(), nonce, ack)) {
        log_line(
            "Application.Update request timeout method=%p "
            "nonce=0x%llx",
            static_cast<void*>(address),
            static_cast<unsigned long long>(nonce));
        return false;
    }

    if (ack.status != static_cast<std::int32_t>(
            ShellUiHookStatus::Success) ||
        ack.phase != static_cast<std::uint8_t>(ShellUiHookAckPhase::Patch) ||
        ack.verified == 0 || ack.detached == 0 ||
        ack.auth_restored == 0) {
        log_line(
            "Application.Update request failed method=%p "
            "status=%d read_rc=%d write_rc=%d verified=%u "
            "restored=%u detached=%u auth_restored=%u",
            static_cast<void*>(address),
            ack.status,
            ack.read_rc,
            ack.write_rc,
            static_cast<unsigned>(ack.verified),
            static_cast<unsigned>(ack.restored),
            static_cast<unsigned>(ack.detached),
            static_cast<unsigned>(ack.auth_restored));
        return false;
    }

    log_line(
        "Application.Update hook online method=%p "
        "mode=%s original=%p hook=%p "
        "displaced=%zu stopped_patch=1 verified=1",
        static_cast<void*>(address),
        eta_chain ? "etahen-stopped-chain" : "native-stopped-mdbg",
        reinterpret_cast<void*>(original_call),
        reinterpret_cast<void*>(&application_update_hook),
        displaced_size);
    g_hook_install_confirmed = true;
    record_stage("hook_confirmed");
    return true;
}

}

bool initialize_runtime() {
    if (g_runtime_ready.load())
        return true;

    if (g_hook_attempted)
        return false;

    record_stage("mono_root_call");
    g_domain = mono_get_root_domain_();
    if (!g_domain) {
        log_line("root domain failed");
        return false;
    }
    mono_thread_attach_(g_domain);

    record_stage("mono_attached");

    g_pui_image = open_image(kPuiDll);
    MonoImage* app_system = open_image(kAppSystemDll);
    if (!g_pui_image || !app_system) {
        log_line("managed image open failed pui=%p app=%p",
                 static_cast<void*>(g_pui_image),
                 static_cast<void*>(app_system));
        return false;
    }

    record_stage("managed_images_ready");

    MonoClass* layer_manager = mono_class_from_name_(
        app_system,
        "Sce.Vsh.ShellUI.AppSystem",
        "LayerManager");
    g_find_scene_method = layer_manager
        ? mono_class_get_method_from_name_(
              layer_manager,
              "FindContainerSceneByPath",
              1)
        : nullptr;
    if (!g_find_scene_method) {
        log_line("FindContainerSceneByPath unavailable");
        return false;
    }

    if (!refresh_game_scene()) {
        log_line("Game ContainerScene unavailable at startup; overlay armed and waiting for a game to open");
    }

    record_stage("scene_ready");

    g_hook_attempted = true;
    MonoClass* application_class = mono_class_from_name_(
        g_pui_image,
        "Sce.PlayStation.PUI",
        "Application");
    record_stage("hook_setup");
    if (application_class && install_update_hook(application_class)) {
        g_background_render_mode = false;
        log_line("renderer backend selected mode=application-update-hook");
    } else {
        log_line("Application.Update hook failed or unavailable, falling back to legacy-guard");
        const MainThreadGuardResult guard = install_main_thread_guard();
        if (guard == MainThreadGuardResult::Installed) {
            g_background_render_mode = true;
            log_line(
                "renderer backend selected mode=legacy-background-pui "
                "Application.Update=untouched");
        } else {
            log_line(
                "renderer backend selection failed; fail-closed without "
                "Application.Update write");
            return false;
        }
    }

    g_runtime_ready.store(true);
    log_line(
        "runtime ready pid=%d scene_handle=%u gc_mode=pinned backend=%s",
        getpid(),
        g_game_scene_handle,
        g_background_render_mode
            ? "legacy-background-pui"
            : "application-update-hook");
    return true;
}

bool initialize_receiver() {
    if (g_receiver_fd >= 0)
        return true;

    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) {
        log_line("receiver socket failed");
        return false;
    }

    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    timeval receive_timeout{};
    receive_timeout.tv_sec = 0;
    receive_timeout.tv_usec = 33000;
    if (setsockopt(
            fd,
            SOL_SOCKET,
            SO_RCVTIMEO,
            &receive_timeout,
            sizeof(receive_timeout)) < 0) {
        log_line("receiver timeout setup failed");
        close(fd);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PREFBAR_WIRE_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(
            fd,
            reinterpret_cast<sockaddr*>(&addr),
            sizeof(addr)) < 0) {
        log_line("receiver bind failed port=%u", PREFBAR_WIRE_PORT);
        close(fd);
        return false;
    }

    g_receiver_fd = fd;
    log_line(
        "receiver ready port=%u mode=persistent-main-thread "
        "timeout_ms=2000 stale=1",
        PREFBAR_WIRE_PORT);
    return true;
}

[[noreturn]] void run_receiver_loop() {
    for (;;) {
        /* Keep the receive buffer aligned with the wire struct. The extra byte
         * lets the exact-size validator reject oversized datagrams as well. */
        unsigned char buf[sizeof(prefbar_wire_t) + 1U];
        const long n = static_cast<long>(recv(g_receiver_fd, buf, sizeof(buf), 0));
        if (n > 0)
            prefbar_ingest(buf, n);

        if (g_background_render_mode) {
            process_prefbar_toggle_input();
            prefbar_draw_text();
        }
    }
}

}
