/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host fixtures adapted from OnionHEN Mod's test_ctx_shadow.cpp:
 * https://github.com/windystrife/onionhen-mod
 */
#include "prefbar/ctx_shadow.hpp"
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace cs = prefbar::ctx_shadow;
namespace {
constexpr uint64_t kSec = 1000000000ULL;
int failures = 0;

void check(bool ok, const char* message) {
    if (!ok) {
        std::printf("FAIL: %s\n", message);
        ++failures;
    }
}
uint32_t float_bits(float value) {
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}
struct Regs {
    uint32_t depth_xy, z_info, screen_tl, screen_br, viewport_tl, viewport_br;
    uint32_t viewport[6];
};
/* Exact values from the two OnionHEN Mod GTA VI gameplay dumps. */
constexpr Regs kDump2560 = {
    0x059f09ffu, 0x22900983u, 0u, 0x05a00a00u,
    0x80000000u, 0x05a00a00u,
    {0x44a00000u, 0x44a00000u, 0xc4340000u, 0x44340000u, 0x3f800000u, 0u}
};
constexpr Regs kDump1280 = {
    0x02cf04ffu, 0x00000183u, 0u, 0x02d00500u,
    0x80000000u, 0x02d00500u,
    {0x44200000u, 0x44200000u, 0xc3b40000u, 0x43b40000u, 0x3f800000u, 0u}
};

std::vector<uint32_t> shadow(const Regs& r) {
    std::vector<uint32_t> data(cs::kShadowDwords, 0u);
    data[cs::kRegDbDepthSizeXy] = r.depth_xy;
    data[cs::kRegDbZInfo] = r.z_info;
    data[cs::kRegScreenScissorTl] = r.screen_tl;
    data[cs::kRegScreenScissorBr] = r.screen_br;
    data[cs::kRegVportScissor0Tl] = r.viewport_tl;
    data[cs::kRegVportScissor0Br] = r.viewport_br;
    for (uint32_t i = 0; i < 6; ++i)
        data[cs::kRegVportXscale + i] = r.viewport[i];
    return data;
}
cs::Sample sample(uint16_t w, uint16_t h, bool depth) {
    return cs::Sample{true, depth, w, h};
}
void add(cs::Window& window, cs::Sample s, int count, uint64_t time) {
    for (int i = 0; i < count; ++i) window.add(s, time);
}
void add(cs::Tracker& tracker, cs::Sample s, int count, uint64_t time) {
    for (int i = 0; i < count; ++i) tracker.add(s, time);
}

void test_real_dumps() {
    const auto a = shadow(kDump2560);
    const auto sa = cs::decode(a.data(), a.size());
    check(sa.valid && sa.depth && sa.w == 2560 && sa.h == 1440,
          "2560x1440 real-register fixture decodes");
    const auto b = shadow(kDump1280);
    const auto sb = cs::decode(b.data(), b.size());
    check(sb.valid && sb.depth && sb.w == 1280 && sb.h == 720,
          "1280x720 real-register fixture decodes");
}
void test_reject_bad_snapshots() {
    Regs r = kDump1280;
    std::memcpy(r.viewport, kDump2560.viewport, sizeof(r.viewport));
    auto data = shadow(r);
    check(!cs::decode(data.data(), data.size()).valid,
          "torn viewport/scissor state is rejected");

    r = kDump2560;
    r.viewport[1] = float_bits(1380.0f);
    data = shadow(r);
    check(!cs::decode(data.data(), data.size()).valid,
          "non-origin viewport is rejected");

    r = kDump2560;
    r.viewport[0] = float_bits(std::numeric_limits<float>::quiet_NaN());
    data = shadow(r);
    check(!cs::decode(data.data(), data.size()).valid,
          "NaN viewport is rejected");

    r = kDump2560;
    r.viewport[0] = r.viewport[1] = float_bits(std::numeric_limits<float>::infinity());
    data = shadow(r);
    check(!cs::decode(data.data(), data.size()).valid,
          "infinite viewport is rejected");

    data = shadow(kDump2560);
    check(!cs::decode(data.data(), cs::kShadowDwords - 1).valid,
          "short register snapshot is rejected");
}
void test_depth_and_scissor() {
    Regs r = kDump2560;
    r.depth_xy = kDump1280.depth_xy;
    auto data = shadow(r);
    auto s = cs::decode(data.data(), data.size());
    check(s.valid && !s.depth, "mismatched depth extent is not a scene pass");

    r = kDump2560;
    r.z_info = 0x22900980u;
    data = shadow(r);
    s = cs::decode(data.data(), data.size());
    check(s.valid && !s.depth, "unbound depth target is rejected");

    r = kDump2560;
    r.screen_br = 0x40004000u;
    data = shadow(r);
    check(cs::decode(data.data(), data.size()).valid,
          "viewport scissor can validate when screen scissor differs");

    r.viewport_br = 0x40004000u;
    data = shadow(r);
    check(!cs::decode(data.data(), data.size()).valid,
          "snapshot is rejected when neither scissor agrees");
}
void test_pick_largest_depth_scene() {
    cs::Window window(3 * kSec);
    add(window, sample(1280, 720, true), 9, kSec);
    add(window, sample(2560, 1440, true), 5, kSec);
    add(window, sample(640, 360, true), 3, kSec);
    add(window, sample(3200, 1800, false), 8, kSec);
    uint16_t w = 0, h = 0;
    check(window.pick_scene(3840, 2160, kSec, &w, &h) &&
          w == 2560 && h == 1440,
          "largest depth-matched scene extent wins over smaller/post-process passes");

    cs::Window no_depth(3 * kSec);
    add(no_depth, sample(3200, 1800, false), 6, kSec);
    check(!no_depth.pick_scene(3840, 2160, kSec, &w, &h),
          "passes without a matching depth target are excluded");

    cs::Window square(3 * kSec);
    add(square, sample(2048, 2048, true), 10, kSec);
    add(square, sample(2560, 1440, true), 3, kSec);
    check(square.pick_scene(3840, 2160, kSec, &w, &h) &&
          w == 2560 && h == 1440,
          "unusual-aspect shadow maps are excluded");
}
void test_tracker_hold_and_smaller_switch() {
    cs::Tracker tracker(3 * kSec, 10 * kSec);
    uint16_t w = 0, h = 0;
    add(tracker, sample(2560, 1440, true), 4, kSec);
    check(tracker.pick(3840, 2160, kSec, &w, &h) && w == 2560 && h == 1440,
          "tracker accepts first scene extent");
    for (uint64_t sec = 2; sec <= 8; ++sec) {
        add(tracker, sample(1280, 720, true), 3, sec * kSec);
        check(tracker.pick(3840, 2160, sec * kSec, &w, &h) &&
              w == 2560 && h == 1440,
              "tracker holds the previous extent through the hysteresis interval");
    }
    add(tracker, sample(1280, 720, true), 3, 12 * kSec);
    check(tracker.pick(3840, 2160, 12 * kSec, &w, &h) && w == 1280 && h == 720,
          "tracker accepts smaller extent after hold interval");

    cs::Tracker native(3 * kSec, 10 * kSec);
    add(native, sample(3840, 2160, true), 4, kSec);
    check(native.pick(3840, 2160, kSec, &w, &h) &&
          w == 3840 && h == 2160 && !native.holding(),
          "native resolution is reported only when no smaller scene extent was seen");
}
} // namespace

int main() {
    test_real_dumps();
    test_reject_bad_snapshots();
    test_depth_and_scissor();
    test_pick_largest_depth_scene();
    test_tracker_hold_and_smaller_switch();
    if (failures != 0) {
        std::printf("PrefBar RENDER host tests: %d failure(s)\n", failures);
        return 1;
    }
    std::puts("PrefBar RENDER host tests: all passed");
    return 0;
}
