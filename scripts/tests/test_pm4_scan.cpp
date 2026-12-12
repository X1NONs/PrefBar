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
uint32_t pack_xy(int32_t x, int32_t y) {
  return static_cast<uint32_t>(static_cast<uint16_t>(x)) |
         (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16);
}
/* Screen scissor corners are signed 16-bit values; BR is exclusive. */
void set_scissor(std::vector<uint32_t>& out, int32_t tl_x, int32_t tl_y,
                 int32_t br_x, int32_t br_y) {
  set_reg(out, pm4::kRegScreenScissorTl, pack_xy(tl_x, tl_y));
  set_reg(out, pm4::kRegScreenScissorBr, pack_xy(br_x, br_y));
}
void set_viewport(std::vector<uint32_t>& out, uint32_t render_w,
                  uint32_t render_h) {
  set_reg(out, pm4::kRegVportXScale, float_bits(render_w / 2.0f));
  set_reg(out, pm4::kRegVportYScale, float_bits(render_h / 2.0f));
}
void set_depth_state(std::vector<uint32_t>& out, uint32_t depth_w,
                     uint32_t depth_h, bool enabled = true) {
  const uint32_t pitch_tiles = (depth_w + 7u) / 8u - 1u;
  const uint32_t height_tiles = (depth_h + 7u) / 8u - 1u;
  const uint32_t depth_size =
      (pitch_tiles & 0x7FFu) | ((height_tiles & 0x7FFu) << 11);
  set_reg(out, pm4::kRegDbZInfo,
          enabled ? (pm4::kDbZFormat32Float | pm4::kDbTileSurfaceEnable) : 0u);
  set_reg(out, pm4::kRegDbDepthSize, depth_size);
}
/* CB_COLOR0_INFO FORMAT[6:2]; FORMAT 10 = 8_8_8_8, 0 = invalid. */
void set_color_target(std::vector<uint32_t>& out, bool valid) {
  set_reg(out, pm4::kRegCbColor0Info, valid ? (10u << 2) : 0u);
}
void set_scene_state(std::vector<uint32_t>& out, uint32_t render_w,
                     uint32_t render_h, uint32_t depth_w, uint32_t depth_h,
                     bool depth_enabled = true) {
  set_depth_state(out, depth_w, depth_h, depth_enabled);
  set_scissor(out, 0, 0, static_cast<int32_t>(render_w),
              static_cast<int32_t>(render_h));
  set_viewport(out, render_w, render_h);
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
pm4::ScanSelection select(const pm4::ScanResult& result, uint32_t out_w,
                          uint32_t out_h) {
  pm4::ScanSelection selection{};
  pm4::select_scene_mode(result, out_w, out_h, &selection);
  return selection;
}
const pm4::VoteEntry* find_vote(const pm4::ScanResult& result, uint16_t w,
                                uint16_t h, uint8_t src) {
  for (const auto& vote : result.votes)
    if (vote.w == w && vote.h == h && vote.src == src)
      return &vote;
  return nullptr;
}
pm4::ScanSelection found(uint16_t w, uint16_t h) {
  pm4::ScanSelection selection{};
  selection.found = true;
  selection.w = w;
  selection.h = h;
  return selection;
}

/* ---- original regression coverage -------------------------------------- */

void test_depth_surface_match() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "root command buffer is recognized as PM4");
  check(result.draws == 1, "draw packet is counted");
  check(result.depth_votes.size() == 1, "active depth surface is recorded");
  check(result.last_draw_db_z_info != 0 &&
            result.last_draw_db_depth_size != 0,
        "at-draw depth register values are captured for diagnostics");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "depth-matched 1920x1080 scene extent is selected");
}
void test_depth_mismatch_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 2560, 1440);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "mismatch fixture is valid PM4");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(!picked.found && picked.status == pm4::kCandidateDepthMismatch,
        "unrelated larger depth surface does not validate the scene extent");
}
void test_disabled_depth_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1280, 720, 1280, 720, false);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "disabled-depth fixture is valid PM4");
  check(!select(result, 1280, 720).found,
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
  check(result.draws == 1, "draw in indirect buffer is counted");
  const pm4::ScanSelection picked = select(result, 2560, 1440);
  check(picked.found && picked.w == 2560 && picked.h == 1440,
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
  check(result.roots_ok == 2, "both submitted DCB roots pass PM4 validation");
  check(result.draws == 1, "draw in second DCB is counted");
  const pm4::ScanSelection picked = select(result, 1280, 720);
  check(picked.found && picked.w == 1280 && picked.h == 720,
        "register state from earlier DCB persists into next DCB");
}
void test_tile_padding_tolerance() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1919, 1079, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1919 && picked.h == 1079,
        "depth target's 8-pixel tile padding is accepted");
}
void test_aligned_depth_allocation_accepted() {
  /* Observed on hardware: 1920x1080 drawable extent in a 2048x1152 depth
   * allocation. Engines align depth surfaces beyond the drawable extent. */
  std::vector<uint32_t> words;
  set_depth_state(words, 2048, 1152);
  set_scissor(words, 0, 0, 1920, 1080);
  set_viewport(words, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::VoteEntry* vote = find_vote(result, 1920, 1080, 1);
  check(vote != nullptr &&
            pm4::evaluate_vote(*vote, result, 3840, 2160) ==
                pm4::kCandidateAccept,
        "1920x1080 vote matches a 2048x1152 aligned depth allocation");
  const pm4::ScanSelection picked = select(result, 3840, 2160);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "aligned depth allocation selects the drawable 1920x1080 extent");
}
void test_depth_alignment_slack_bounded() {
  std::vector<uint32_t> words;
  set_depth_state(words, 2304, 1296);
  set_scissor(words, 0, 0, 1920, 1080);
  set_viewport(words, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::VoteEntry* vote = find_vote(result, 1920, 1080, 1);
  check(vote != nullptr &&
            pm4::evaluate_vote(*vote, result, 3840, 2160) ==
                pm4::kCandidateDepthMismatch,
        "depth more than one 256-pixel alignment step larger is rejected");
}
void test_depth_aspect_mismatch_rejected() {
  std::vector<uint32_t> words;
  /* Within the 256-pixel slack, but the depth target is not a padded version
   * of the same aspect (2176x1080 vs 1920x1080). */
  set_depth_state(words, 2176, 1080);
  set_scissor(words, 0, 0, 1920, 1080);
  set_viewport(words, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::VoteEntry* vote = find_vote(result, 1920, 1080, 1);
  check(vote != nullptr &&
            pm4::evaluate_vote(*vote, result, 3840, 2160) ==
                pm4::kCandidateDepthMismatch,
        "a depth target with the wrong aspect does not validate the vote");
}
void test_small_vote_against_large_depth_rejected() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_scissor(words, 0, 0, 256, 256);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::VoteEntry* vote = find_vote(result, 256, 256, 1);
  check(vote != nullptr &&
            pm4::evaluate_vote(*vote, result, 3840, 2160) ==
                pm4::kCandidateDepthMismatch,
        "a tiny vote cannot borrow an unrelated large depth surface");
}

/* ---- scissor TL/BR semantics ------------------------------------------- */

void test_scissor_uses_both_corners() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_scissor(words, 100, 50, 2020, 1130);
  set_viewport(words, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "offset-scissor fixture is valid PM4");
  check(find_vote(result, 1920, 1080, 1) != nullptr,
        "scissor extent is BR minus TL, not the raw BR corner");
  check(find_vote(result, 2020, 1130, 1) == nullptr,
        "raw BR corner is never used as the extent");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "offset scissor selects the correct scene extent");
}
void test_scissor_br_is_exclusive() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_scissor(words, 0, 0, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(find_vote(result, 1920, 1080, 1) != nullptr,
        "BR (1920,1080) with TL (0,0) is a 1920x1080 scissor");
  check(find_vote(result, 1921, 1081, 1) == nullptr,
        "no arbitrary off-by-one is added to the exclusive BR corner");
}
void test_scissor_negative_origin() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_scissor(words, -100, -50, 1820, 1030);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(find_vote(result, 1920, 1080, 1) != nullptr,
        "signed negative scissor origin still yields the correct extent");
}
void test_scissor_inverted_rejected() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_scissor(words, 1920, 1080, 0, 0);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(find_vote(result, 0, 0, 1) == nullptr &&
            find_vote(result, 1920, 1080, 1) == nullptr,
        "inverted scissor corners do not vote");
  check(!select(result, 1920, 1080).found,
        "inverted scissor cannot become a candidate");
}
void test_scissor_tl_only_rejected() {
  std::vector<uint32_t> words;
  set_depth_state(words, 1920, 1080);
  set_reg(words, pm4::kRegScreenScissorTl, pack_xy(0, 0));
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(result.votes.empty(), "TL without BR does not produce a scissor vote");
}
void test_depth_format_required() {
  std::vector<uint32_t> words;
  set_reg(words, pm4::kRegDbZInfo, pm4::kDbTileSurfaceEnable);
  set_reg(words, pm4::kRegDbDepthSize, (191u) | (134u << 11));
  set_scissor(words, 0, 0, 1536, 1080);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(!select(result, 1920, 1080).found,
        "DB_Z_INFO without a valid FORMAT cannot validate a scene extent");
}

/* ---- scene vs auxiliary passes ----------------------------------------- */

void test_depth_only_square_pass_rejected() {
  std::vector<uint32_t> words;
  /* Main scene: 1920x1080, color and depth. */
  set_scene_state(words, 1920, 1080, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  /* Shadow map: 256x256, depth only, far more draws than the main scene. */
  set_scene_state(words, 256, 256, 256, 256);
  set_color_target(words, false);
  for (int i = 0; i < 40; ++i)
    draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::VoteEntry* shadow = find_vote(result, 256, 256, 1);
  check(shadow != nullptr, "the offscreen square pass is seen and voted");
  check(shadow != nullptr &&
            pm4::evaluate_vote(*shadow, result, 3840, 2160) ==
                pm4::kCandidateNoColor,
        "depth-only shadow pass is rejected when color state is exposed");
  const pm4::ScanSelection picked = select(result, 3840, 2160);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "256x256 shadow pass loses to the main scene");
}
void test_draw_count_alone_does_not_win() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  /* Larger draw count on a small auxiliary target. */
  set_scene_state(words, 512, 512, 512, 512);
  set_color_target(words, true);
  for (int i = 0; i < 64; ++i)
    draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "a 64-draw 512x512 auxiliary pass does not beat the main scene");
}
void test_color_only_auxiliary_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 1920, 1080);
  set_color_target(words, true);
  draw(words);
  /* Fullscreen post-processing: color target, no active depth surface. */
  set_scene_state(words, 1920, 1080, 1920, 1080, false);
  set_color_target(words, true);
  for (int i = 0; i < 8; ++i)
    draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(result.depth_draws == 1, "only the scene draw has an active depth");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "color-only post pass is rejected without invalidating the main scene");
}
void test_multiple_depth_surfaces() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1024, 1024, 1024, 1024);
  set_color_target(words, false);
  for (int i = 0; i < 8; ++i)
    draw(words);
  set_scene_state(words, 1280, 720, 1280, 720);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(result.depth_votes.size() >= 2, "both depth surfaces are recorded");
  const pm4::ScanSelection picked = select(result, 1280, 720);
  check(picked.found && picked.w == 1280 && picked.h == 720,
        "the color+depth scene wins over the depth-only square target");
}
void test_tiny_square_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 256, 256, 256, 256);
  set_color_target(words, true);
  for (int i = 0; i < 50; ++i)
    draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(!picked.found && picked.status == pm4::kCandidateTooSmall,
        "a small square pass is not reported as the internal resolution");
}
void test_large_square_scene_accepted() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1080, 1080, 1080, 1080);
  set_color_target(words, true);
  for (int i = 0; i < 2; ++i)
    draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1080 && picked.h == 1080,
        "a large square scene target is not rejected merely for being square");
}
void test_nonstandard_aspect_accepted() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1440, 1080, 1440, 1080);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1440 && picked.h == 1080,
        "a plausible 4:3 internal extent is accepted");
}
void test_candidate_larger_than_output_rejected() {
  std::vector<uint32_t> words;
  set_scene_state(words, 2560, 1440, 2560, 1440);
  set_color_target(words, true);
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(!picked.found && picked.status == pm4::kCandidateTooLarge,
        "an extent larger than the output mode is rejected");
}
void test_color_not_required_when_unobserved() {
  std::vector<uint32_t> words;
  set_scene_state(words, 1920, 1080, 1920, 1080);
  /* No CB_COLOR0_INFO write at all: the stream does not expose color state. */
  draw(words);
  pm4::ScanResult result{};
  scan_one(words, &result);
  check(!result.color_state_seen, "fixture never exposes color state");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "selection does not require color state the stream never exposes");
}

/* ---- multi-submission consistency -------------------------------------- */

void test_window_requires_repeat() {
  pm4::SceneWindow window(10ULL * 1000000000ULL, 2);
  uint16_t w = 0, h = 0;
  window.add(found(1920, 1080), 0);
  check(!window.pick(0, &w, &h),
        "a single observation is not published as a confirmed candidate");
  window.add(found(1920, 1080), 1000000000ULL);
  check(window.pick(1000000000ULL, &w, &h) && w == 1920 && h == 1080,
        "a candidate seen in two submissions is confirmed");
}
void test_window_tracks_changing_dimensions() {
  pm4::SceneWindow window(10ULL * 1000000000ULL, 2);
  uint16_t w = 0, h = 0;
  window.add(found(1920, 1080), 0);
  window.add(found(1920, 1080), 1000000000ULL);
  check(window.pick(1000000000ULL, &w, &h) && w == 1920,
        "initial 1920x1080 scene is confirmed");
  window.add(found(1600, 900), 2000000000ULL);
  window.add(found(1600, 900), 3000000000ULL);
  check(window.pick(3000000000ULL, &w, &h) && w == 1920,
        "the larger confirmed candidate wins while both are fresh");
  window.add(found(1600, 900), 12000000000ULL);
  check(window.pick(12000000000ULL, &w, &h) && w == 1600 && h == 900,
        "after the old candidate expires the new resolution takes over");
  window.add(found(1920, 1080), 13000000000ULL);
  check(window.pick(13000000000ULL, &w, &h) && w == 1600,
        "one observation of a returning resolution is not enough");
  window.add(found(1920, 1080), 14000000000ULL);
  check(window.pick(14000000000ULL, &w, &h) && w == 1920,
        "a re-confirmed higher resolution is adopted");
}
void test_root_prefix_resync() {
  /* Some GNM DCBs start with type-0/type-1 packets before the first type-3
   * command. The scanner must find the PM4 start instead of dropping the DCB. */
  std::vector<uint32_t> words(4, 0u); /* type-0 NOP prefix */
  set_scene_state(words, 1920, 1080, 1920, 1080);
  draw(words);
  pm4::ScanResult result{};
  check(scan_one(words, &result), "root with a non-PM4 prefix is still scanned");
  check(result.roots_resynced == 1, "prefix resync is counted");
  check(result.roots_rejected == 0, "no root is rejected when a PM4 start exists");
  check(result.draws == 1, "draw after the prefix is counted");
  const pm4::ScanSelection picked = select(result, 1920, 1080);
  check(picked.found && picked.w == 1920 && picked.h == 1080,
        "prefix-resynced scene is selectable");
}
void test_garbage_root_rejected() {
  std::vector<uint32_t> words(32, 0xDEADBEEFu);
  pm4::ScanResult result{};
  check(!scan_one(words, &result), "garbage root is not valid PM4");
  check(result.roots_rejected == 1, "garbage root rejection is counted");
  check(result.roots_resynced == 0, "garbage root is not falsely resynced");
}
} // namespace

int main() {
  test_depth_surface_match();
  test_depth_mismatch_rejected();
  test_disabled_depth_rejected();
  test_state_flows_into_indirect_buffer();
  test_state_flows_across_submitted_dcbs();
  test_tile_padding_tolerance();
  test_aligned_depth_allocation_accepted();
  test_depth_alignment_slack_bounded();
  test_depth_aspect_mismatch_rejected();
  test_small_vote_against_large_depth_rejected();
  test_scissor_uses_both_corners();
  test_scissor_br_is_exclusive();
  test_scissor_negative_origin();
  test_scissor_inverted_rejected();
  test_scissor_tl_only_rejected();
  test_depth_format_required();
  test_depth_only_square_pass_rejected();
  test_draw_count_alone_does_not_win();
  test_color_only_auxiliary_rejected();
  test_multiple_depth_surfaces();
  test_tiny_square_rejected();
  test_large_square_scene_accepted();
  test_nonstandard_aspect_accepted();
  test_candidate_larger_than_output_rejected();
  test_color_not_required_when_unobserved();
  test_window_requires_repeat();
  test_window_tracks_changing_dimensions();
  test_root_prefix_resync();
  test_garbage_root_rejected();
  if (failures != 0) {
    std::printf("PS4 PM4 host tests: %d failure(s)\n", failures);
    return 1;
  }
  std::puts("PS4 PM4 host tests: all passed");
  return 0;
}
