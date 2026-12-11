/* SPDX-License-Identifier: GPL-3.0-or-later
 * Host fixtures for the PS4 GCN PM4 scanner.
 */
#include "prefbar/pm4_scan.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <vector>

namespace pm4 = prefbar::pm4;

namespace {
int failures = 0;
void check(bool condition, const char* message) {
  if (!condition) {
    std::printf("FAIL: %s\n", message);
    ++failures;
  }
}
uint32_t float_bits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}
void packet(std::vector<uint32_t>& out, uint32_t opcode,
            const std::vector<uint32_t>& body) {
  const uint32_t count = static_cast<uint32_t>(body.size() - 1);
  out.push_back((pm4::kType3 << pm4::kTypeShift) |
                (count << 16) | (opcode << 8));
  out.insert(out.end(), body.begin(), body.end());
}
void set_reg(std::vector<uint32_t>& out, uint32_t reg, uint32_t value) {
  packet(out, pm4::kOpSetContextReg, {reg, value});
}
void draw(std::vector<uint32_t>& out) { packet(out, 0x2D, {0}); }
void nop(std::vector<uint32_t>& out) { packet(out, pm4::kOpNop, {0}); }

void set_scene_state(std::vector<uint32_t>& out, uint32_t render_w,
                     uint32_t render_h, uint32_t depth_w,
                     uint32_t depth_h, bool depth_enabled = true) {
  const uint32_t pitch_tiles = (depth_w + 7u) / 8u - 1u;
  const uint32_t height_tiles = (depth_h + 7u) / 8u - 1u;
  const uint32_t depth_size =
      (pitch_tiles & 0x7FFu) | ((height_tiles & 0x7FFu) << 11);
  set_reg(out, pm4::kRegDbZInfo,
          depth_enabled ? pm4::kDbTileSurfaceEnable : 0u);
  set_reg(out, pm4::kRegDbDepthSize, depth_size);
  set_reg(out, pm4::kRegScreenScissorBr,
          (render_w & 0xFFFFu) | ((render_h & 0xFFFFu) << 16));
  set_reg(out, pm4::kRegVportXScale, float_bits(render_w / 2.0f));
  set_reg(out, pm4::kRegVportYScale, float_bits(render_h / 2.0f));
}
using Memory = std::map<uint64_t, std::vector<uint32_t>>;
auto make_reader(const Memory& memory) {
  const Memory* memory_ptr = &memory;
  return [memory_ptr](uint64_t va, uint32_t* dst, uint32_t dwords) {
    const uint64_t bytes = static_cast<uint64_t>(dwords) * sizeof(uint32_t);
    for (const auto& entry : *memory_ptr) {
      const uint64_t base = entry.first;
      const uint64_t length =
          static_cast<uint64_t>(entry.second.size()) * sizeof(uint32_t);
      if (va < base || va - base > length || bytes > length - (va - base))
        continue;
      std::memcpy(dst,
                  reinterpret_cast<const uint8_t*>(entry.second.data()) +
                      static_cast<size_t>(va - base),
                  static_cast<size_t>(bytes));
      return true;
    }
    return false;
  };
}
bool scan_one(const std::vector<uint32_t>& words, pm4::ScanResult* result) {
  Memory memory{{0x10000, words}};
  pm4::ScanConfig config{};
  config.max_ib_depth = 3;
  auto reader = make_reader(memory);
  pm4::scan(0x10000, static_cast<uint32_t>(words.size()), config, *result, reader);
  return result->valid_pm4;
}
void test_depth_surface_match() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "root command buffer is recognized as PM4");
  check(result.draws == 1, "draw packet is counted");
  check(result.depth_votes.size() == 1, "active depth surface is recorded");
  uint16_t w = 0, h = 0;
  check(pm4::pick_depth_mode(result, &w, &h) && w == 1920 && h == 1080,
        "depth-matched 1920x1080 scene extent is selected");
}
void test_depth_mismatch_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 2560, 1440);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "mismatch fixture is valid PM4");
  uint16_t w = 0, h = 0;
  check(!pm4::pick_depth_mode(result, &w, &h),
        "unrelated larger depth surface does not validate the scene extent");
}
void test_disabled_depth_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1280, 720, 1280, 720, false);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "disabled-depth fixture is valid PM4");
  uint16_t w = 0, h = 0;
  check(!pm4::pick_depth_mode(result, &w, &h),
        "depth-disabled draw cannot become a BC render candidate");
}
void test_state_flows_into_indirect_buffer() {
  Memory memory;
  std::vector<uint32_t> root;
  set_scene_state(root, 2560, 1440, 2560, 1440);
  std::vector<uint32_t> child;
  draw(child);
  nop(child);
  constexpr uint64_t child_va = 0x20000;
  packet(root, pm4::kOpIndirectBuffer,
         {static_cast<uint32_t>(child_va),
          static_cast<uint32_t>(child_va >> 32),
          static_cast<uint32_t>(child.size())});
  memory.emplace(0x10000, root);
  memory.emplace(child_va, child);
  pm4::ScanConfig config{};
  pm4::ScanResult result{};
  auto reader = make_reader(memory);
  pm4::Scanner<decltype(reader)> scanner(config, result, reader);
  scanner.add_root(0x10000, static_cast<uint32_t>(root.size()));
  scanner.finish();
  uint16_t w = 0, h = 0;
  check(result.draws == 1, "draw in indirect buffer is counted");
  check(pm4::pick_depth_mode(result, &w, &h) && w == 2560 && h == 1440,
        "parent DCB viewport/depth state is inherited by its IB");
}
void test_state_flows_across_submitted_dcbs() {
  Memory memory;
  std::vector<uint32_t> first;
  set_scene_state(first, 1280, 720, 1280, 720);
  nop(first);
  std::vector<uint32_t> second;
  draw(second);
  nop(second);
  memory.emplace(0x10000, first);
  memory.emplace(0x20000, second);
  pm4::ScanConfig config{};
  pm4::ScanResult result{};
  auto reader = make_reader(memory);
  pm4::Scanner<decltype(reader)> scanner(config, result, reader);
  scanner.add_root(0x10000, static_cast<uint32_t>(first.size()));
  scanner.add_root(0x20000, static_cast<uint32_t>(second.size()));
  scanner.finish();
  uint16_t w = 0, h = 0;
  check(result.roots_ok == 2, "both submitted DCB roots pass PM4 validation");
  check(result.draws == 1, "draw in second DCB is counted");
  check(pm4::pick_depth_mode(result, &w, &h) && w == 1280 && h == 720,
        "register state from earlier DCB persists into next DCB");
}
void test_tile_padding_tolerance() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1919, 1079, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  uint16_t w = 0, h = 0;
  check(pm4::pick_depth_mode(result, &w, &h) && w == 1919 && h == 1079,
        "depth target's 8-pixel tile padding is accepted");
}
} // namespace

int main() {
  test_depth_surface_match();
  test_depth_mismatch_rejected();
  test_disabled_depth_rejected();
  test_state_flows_into_indirect_buffer();
  test_state_flows_across_submitted_dcbs();
  test_tile_padding_tolerance();
  if (failures != 0) {
    std::printf("PS4 PM4 host tests: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("PS4 PM4 host tests: all passed");
  return 0;
}
