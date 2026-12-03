/*
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Host regression tests for stable telemetry row widths.
 */
#include "prefbar/horizontal_layout.hpp"

#include <cstdio>
#include <cstring>
#include <limits>

namespace {
int failures = 0;

#define CHECK(condition, ...) do { \
    if (!(condition)) { \
        ++failures; \
        std::printf("FAIL line %d: ", __LINE__); \
        std::printf(__VA_ARGS__); \
        std::printf("\n"); \
    } \
} while (0)

void test_widths_only_grow_during_updates() {
    prefbar::StableWidthCache<3> cache;
    CHECK(cache.reserve(0, 0xA1u, 120.0f) == 120.0f,
          "first measurement should establish the slot width");
    CHECK(cache.reserve(0, 0xA1u, 112.0f) == 120.0f,
          "a shorter value must not shrink the slot");
    CHECK(cache.reserve(0, 0xA1u, 126.0f) == 126.0f,
          "a wider value must expand the slot");
    CHECK(cache.reserve(0, 0xA1u, 118.0f) == 126.0f,
          "the slot must remain stable after a wider value was observed");
}

void test_rows_have_independent_slots() {
    prefbar::StableWidthCache<3> cache;
    (void)cache.reserve(0, 0x10u, 100.0f);
    (void)cache.reserve(1, 0x20u, 220.0f);
    (void)cache.reserve(2, 0x30u, 80.0f);
    CHECK(cache.get(0) == 100.0f, "row zero width should be independent");
    CHECK(cache.get(1) == 220.0f, "row one width should be independent");
    CHECK(cache.get(2) == 80.0f, "row two width should be independent");
}

void test_font_scaling_preserves_reserved_geometry() {
    prefbar::StableWidthCache<2> cache;
    (void)cache.reserve(0, 0x10u, 200.0f);
    (void)cache.reserve(1, 0x20u, 100.0f);
    cache.scale(0.5f);
    CHECK(cache.get(0) == 100.0f && cache.get(1) == 50.0f,
          "font fitting should scale cached widths proportionally");
    CHECK(cache.reserve(0, 0x10u, 90.0f) == 100.0f,
          "scaled cache should still retain the high-water width");
    CHECK(cache.reserve(0, 0x10u, 105.0f) == 105.0f,
          "new measurements should expand the scaled slot when necessary");
}

void test_row_signature_tracks_structure_not_values() {
    const auto first = prefbar::stable_row_signature("FPS 59.8 | FT 9.9ms");
    const auto wider = prefbar::stable_row_signature("FPS 100.0 | FT 10.0ms");
    const auto different = prefbar::stable_row_signature("CPU: 72% | 70C");
    CHECK(first == wider,
          "numeric value changes should preserve the same row signature");
    CHECK(first != different,
          "a different metric row should receive a different signature");

    prefbar::StableWidthCache<2> cache;
    CHECK(cache.reserve(0, first, 180.0f) == 180.0f,
          "first row identity should establish its width");
    CHECK(cache.reserve(0, wider, 150.0f) == 180.0f,
          "same row with changed values should keep its width");
    CHECK(cache.reserve(0, different, 90.0f) == 90.0f,
          "new row identity should discard an unrelated old slot width");
}

void test_vertical_right_anchor_uses_stable_slot() {
    prefbar::StableWidthCache<1> cache;
    const auto signature = prefbar::stable_row_signature("CPU: 72% | 70C | 2400MHz");

    const float initial_width = cache.reserve(0, signature, 132.0f);
    const float initial_x = prefbar::right_aligned_slot_x(1920.0f, 24.0f, initial_width);

    const float expanded_width = cache.reserve(0, signature, 148.0f);
    const float expanded_x = prefbar::right_aligned_slot_x(1920.0f, 24.0f, expanded_width);
    CHECK(expanded_width == 148.0f && expanded_x < initial_x,
          "a newly observed widest value may expand the reserved vertical slot");

    const float shorter_width = cache.reserve(0, signature, 118.0f);
    const float shorter_x = prefbar::right_aligned_slot_x(1920.0f, 24.0f, shorter_width);
    CHECK(shorter_width == expanded_width,
          "shorter compact vertical values must not shrink their slot");
    CHECK(shorter_x == expanded_x,
          "right-anchored vertical row position must not jitter after shrinking values");
}

void test_right_anchor_geometry_fails_safe() {
    CHECK(prefbar::right_aligned_slot_x(1920.0f, 24.0f, 1900.0f) == 24.0f,
          "oversized rows should clamp to the configured margin");
    CHECK(prefbar::right_aligned_slot_x(
              std::numeric_limits<float>::quiet_NaN(), 24.0f, 100.0f) == 24.0f,
          "invalid screen width should fall back to the left margin");
    CHECK(prefbar::right_aligned_slot_x(
              1920.0f, 24.0f, std::numeric_limits<float>::infinity()) == 24.0f,
          "invalid slot width should fall back to the left margin");
    CHECK(prefbar::right_aligned_slot_x(1920.0f, -1.0f, 100.0f) == 0.0f,
          "invalid negative margin should fail safely");
}

void test_reset_and_invalid_measurements() {
    prefbar::StableWidthCache<1> cache;
    (void)cache.reserve(0, 0x01u, 90.0f);
    CHECK(cache.reserve(0, 0x01u, std::numeric_limits<float>::quiet_NaN()) == 90.0f,
          "NaN measurements must not poison an existing slot");
    CHECK(cache.reserve(0, 0x01u, std::numeric_limits<float>::infinity()) == 90.0f,
          "infinite measurements must not poison an existing slot");
    CHECK(cache.reserve(0, 0x01u, -1.0f) == 90.0f,
          "negative measurements must not shrink an existing slot");
    CHECK(cache.reserve(1, 0x02u, 50.0f) == 0.0f,
          "out-of-range row indices must be rejected");
    cache.scale(std::numeric_limits<float>::quiet_NaN());
    CHECK(cache.get(0) == 90.0f,
          "invalid scale factors must leave reserved widths unchanged");
    cache.reset();
    CHECK(cache.get(0) == 0.0f,
          "reset should clear widths when the layout is rebuilt");
}

bool segment_is(const char* text, const prefbar::RowSegments& s,
                std::size_t index, const char* expected) {
    return index < s.count &&
           s.length[index] == std::strlen(expected) &&
           std::strncmp(text + s.begin[index], expected, s.length[index]) == 0;
}

void test_compact_row_splits_into_independent_readings() {
    const char* row = "CPU: 45% | 62C | 3500MHz";
    const auto s = prefbar::split_row_segments(row);
    CHECK(s.count == 3, "three readings expected, got %zu", s.count);
    CHECK(segment_is(row, s, 0, "CPU: 45%"), "first reading keeps its label");
    CHECK(segment_is(row, s, 1, "| 62C"), "separator stays with the following reading");
    CHECK(segment_is(row, s, 2, "| 3500MHz"), "last reading keeps its separator");
}

void test_segment_signatures_ignore_digit_count() {
    const char* narrow = "CPU: 9% | 62C | 800MHz";
    const char* wide = "CPU: 100% | 100C | 3500MHz";
    const auto a = prefbar::split_row_segments(narrow);
    const auto b = prefbar::split_row_segments(wide);
    CHECK(a.count == b.count && a.count == 3, "segment count must not depend on digits");
    for (std::size_t i = 0; i < a.count; ++i) {
        char left[96]{};
        char right[96]{};
        std::memcpy(left, narrow + a.begin[i], a.length[i]);
        std::memcpy(right, wide + b.begin[i], b.length[i]);
        CHECK(prefbar::stable_row_signature(left) == prefbar::stable_row_signature(right),
              "segment %zu must keep one slot identity across digit changes", i);
    }
}

void test_segment_slots_keep_following_readings_still() {
    /* The 62C reading must stay put while the CPU percentage grows and shrinks. */
    prefbar::StableWidthCache<3> cache;
    const char* rows[] = {"CPU: 9% | 62C", "CPU: 45% | 62C", "CPU: 100% | 62C", "CPU: 7% | 62C"};
    const float widths[][2] = {{70.0f, 48.0f}, {82.0f, 48.0f}, {96.0f, 48.0f}, {64.0f, 48.0f}};
    float first_x = -1.0f;
    for (int n = 0; n < 4; ++n) {
        const auto s = prefbar::split_row_segments(rows[n]);
        float x = 0.0f;
        float second_x = 0.0f;
        for (std::size_t i = 0; i < s.count; ++i) {
            char text[96]{};
            std::memcpy(text, rows[n] + s.begin[i], s.length[i]);
            const float slot = cache.reserve(
                i, prefbar::stable_row_signature(text), widths[n][i]);
            if (i == 1)
                second_x = x;
            x += slot + prefbar::intra_row_gap(26);
        }
        if (n == 0) {
            first_x = second_x;
        } else if (n >= 2) {
            CHECK(second_x >= first_x, "slots may only grow");
        }
        if (n == 3) {
            CHECK(second_x == cache.get(0) + prefbar::intra_row_gap(26),
                  "62C must not move when the CPU value shrinks again");
        }
    }
}

void test_segment_splitting_edge_cases() {
    CHECK(prefbar::split_row_segments(nullptr).count == 0, "null text has no segments");
    CHECK(prefbar::split_row_segments("").count == 0, "empty text has no segments");

    const char* plain = "FPS 60.0";
    const auto one = prefbar::split_row_segments(plain);
    CHECK(one.count == 1 && segment_is(plain, one, 0, "FPS 60.0"),
          "a row without separators stays one segment");

    const char* lead = " | 62C";
    const auto leading = prefbar::split_row_segments(lead);
    CHECK(leading.count == 1 && segment_is(lead, leading, 0, " | 62C"),
          "a leading separator must not create an empty segment");

    const char* four = "A | B | C | D | E";
    const auto capped = prefbar::split_row_segments(four, 2);
    CHECK(capped.count == 2 && segment_is(four, capped, 0, "A") &&
              segment_is(four, capped, 1, "| B | C | D | E"),
          "the last permitted segment keeps the remaining text");
    const auto limited = prefbar::split_row_segments(four);
    CHECK(limited.count == prefbar::kMaxRowSegments,
          "segment count must never exceed the compile-time limit");

    const char* bars = "cores: 10 20 30 | |";
    const auto odd = prefbar::split_row_segments(bars);
    CHECK(odd.count > 0 && odd.count <= prefbar::kMaxRowSegments,
          "repeated separators must remain within the segment limit");
}


void test_estimates_never_become_the_permanent_slot() {
    prefbar::StableWidthCache<2> cache;
    /* Width unreadable on the first frame: a generous estimate stands in. */
    CHECK(cache.reserve_estimate(0, 0x11u, 240.0f) == 240.0f,
          "an estimate may be used until a real width exists");
    CHECK(cache.reserve_estimate(0, 0x11u, 250.0f) == 250.0f,
          "estimates may still grow while nothing was measured");
    /* The first real measurement replaces it, even though it is smaller. */
    CHECK(cache.reserve(0, 0x11u, 190.0f) == 190.0f,
          "a real width must replace the estimate instead of being capped by it");
    CHECK(cache.reserve_estimate(0, 0x11u, 300.0f) == 190.0f,
          "once measured, estimates are ignored");
    CHECK(cache.reserve(0, 0x11u, 175.0f) == 190.0f,
          "measured widths keep their high-water behaviour");
    CHECK(cache.reserve(0, 0x11u, 205.0f) == 205.0f,
          "measured widths still grow");
    CHECK(cache.reserve_estimate(1, 0x22u, std::numeric_limits<float>::quiet_NaN()) == 0.0f,
          "invalid estimates reserve nothing");
}
void test_line_pitch_is_tight_but_not_overlapping() {
    CHECK(prefbar::line_pitch(26) < 26.0f * 1.3f,
          "stacked rows must be closer than the old 1.3 em pitch");
    CHECK(prefbar::line_pitch(26) > 26.0f,
          "rows must stay further apart than one em so lines never touch");
}

void test_slots_relax_after_calm_but_never_while_in_use() {
    prefbar::StableWidthCache<1> cache;
    cache.set_decay_window_ms(10000);
    const auto sig = 0x5u;
    CHECK(cache.reserve(0, sig, 100.0f, 0) == 100.0f, "first reading sets the slot");
    CHECK(cache.reserve(0, sig, 140.0f, 1000) == 140.0f, "a wider reading grows it at once");
    /* narrow readings only: the 140 outlier stays reserved for two windows */
    CHECK(cache.reserve(0, sig, 100.0f, 9000) == 140.0f, "no shrink inside the window");
    CHECK(cache.reserve(0, sig, 100.0f, 15000) == 140.0f, "no shrink in the next window yet");
    CHECK(cache.reserve(0, sig, 100.0f, 22000) == 140.0f, "still inside the second window");
    CHECK(cache.reserve(0, sig, 100.0f, 26000) == 100.0f, "outlier forgotten after calm");
    /* seen again: grows again immediately */
    CHECK(cache.reserve(0, sig, 140.0f, 27000) == 140.0f, "outlier grows the slot back");
    /* a continuously wide value never lets the slot shrink */
    for (std::uint64_t t = 28000; t < 90000; t += 1000)
        CHECK(cache.reserve(0, sig, 140.0f, t) == 140.0f, "stays wide while it is used");
}

void test_decay_disabled_keeps_high_water() {
    prefbar::StableWidthCache<1> cache;
    CHECK(cache.reserve(0, 7u, 150.0f, 0) == 150.0f, "set");
    CHECK(cache.reserve(0, 7u, 90.0f, 10000000) == 150.0f, "default never shrinks");
}

void test_line_pitch_levels() {
    CHECK(prefbar::line_pitch(30, prefbar::kSpacingTight) < prefbar::line_pitch(30, prefbar::kSpacingNormal),
          "tight is tighter than normal");
    CHECK(prefbar::line_pitch(30, prefbar::kSpacingNormal) < prefbar::line_pitch(30, prefbar::kSpacingLoose),
          "loose is the airiest");
    CHECK(prefbar::line_pitch(30, prefbar::kSpacingTight) > 30.0f,
          "even tight rows stay further apart than one em");
    CHECK(prefbar::line_pitch(30) == prefbar::line_pitch(30, prefbar::kSpacingNormal),
          "default pitch is normal");
}

void test_table_columns_and_alignment() {
    /* row 0: label | value | value     row 1: label | value */
    prefbar::TableCellIn cells[5] = {
        {40, 40, 30, false}, {60, 60, 30, true}, {80, 80, 30, true},
        {40, 40, 30, false}, {90, 50, 30, true},
    };
    const std::size_t first[2] = {0, 3};
    const std::size_t count[2] = {3, 2};
    prefbar::TableCellOut out[5];
    const auto ext = prefbar::layout_table(cells, first, count, 2, 10.0f, 4.0f, out);
    /* columns: 40, 90 (widest of 60 and 90), 80 */
    CHECK(ext.width == 40 + 10 + 90 + 10 + 80, "table width is the sum of its columns, got %.0f", ext.width);
    CHECK(ext.height == 30 + 4 + 30, "two rows with a gap");
    CHECK(out[0].x == 0 && out[3].x == 0, "labels hug the left edge");
    CHECK(out[1].x == 50 + (90 - 60), "a narrow value hugs the right edge of its column");
    CHECK(out[4].x == 50 + (90 - 50), "a shorter current text moves right inside the same column");
    CHECK(out[2].x == 150, "third column starts after both earlier columns");
    CHECK(out[3].y == 34, "second row sits below the first");
}

void test_table_right_edge_is_stable_when_digits_change() {
    prefbar::TableCellIn a[2] = {{40, 40, 30, false}, {90, 90, 30, true}};
    prefbar::TableCellIn b[2] = {{40, 40, 30, false}, {90, 52, 30, true}};
    const std::size_t first[1] = {0};
    const std::size_t count[1] = {2};
    prefbar::TableCellOut oa[2], ob[2];
    (void)prefbar::layout_table(a, first, count, 1, 8.0f, 0.0f, oa);
    (void)prefbar::layout_table(b, first, count, 1, 8.0f, 0.0f, ob);
    CHECK(oa[1].x + 90 == ob[1].x + 52, "right edge must not move when the value gets shorter");
    CHECK(oa[0].x == ob[0].x, "label must not move at all");
}

void test_table_big_cell_shares_the_row_baseline() {
    prefbar::TableCellIn cells[2] = {{80, 80, 48, true}, {40, 40, 30, false}};
    const std::size_t first[1] = {0};
    const std::size_t count[1] = {2};
    prefbar::TableCellOut out[2];
    const auto ext = prefbar::layout_table(cells, first, count, 1, 8.0f, 0.0f, out);
    CHECK(ext.height == 48, "row height follows the tallest cell");
    CHECK(out[0].y == 0 && out[1].y == 18, "the shorter cell is bottom aligned with the big one");
}

void test_table_is_safe_with_bad_input() {
    prefbar::TableCellOut out[1];
    CHECK(prefbar::layout_table(nullptr, nullptr, nullptr, 1, 1, 1, out).width == 0, "null cells");
    prefbar::TableCellIn cells[1] = {{10, 10, 10, true}};
    const std::size_t first[1] = {0};
    const std::size_t count[1] = {0};
    CHECK(prefbar::layout_table(cells, first, count, 1, 1, 1, out).width == 0, "empty row");
    CHECK(prefbar::table_cell_font_px(30, true) > 30 && prefbar::table_cell_font_px(30, false) == 30,
          "big cells use a larger font");
}

void test_wrap_keeps_everything_on_one_line_when_it_fits() {
    const float w[3] = {100, 100, 100};
    std::size_t line_of[3]; float lw[prefbar::kMaxWrapLines] = {};
    CHECK(prefbar::wrap_items(w, 3, 10, 400, line_of, lw) == 1, "fits on one line");
    CHECK(line_of[0] == 0 && line_of[2] == 0 && lw[0] == 320, "line width includes gaps, got %.0f", lw[0]);
    CHECK(prefbar::wrap_items(w, 3, 10, 320, line_of, lw) == 1, "exactly fitting stays on one line");
}

void test_wrap_starts_a_second_line_only_when_needed() {
    const float w[4] = {100, 100, 100, 100};
    std::size_t line_of[4]; float lw[prefbar::kMaxWrapLines] = {};
    CHECK(prefbar::wrap_items(w, 4, 10, 330, line_of, lw) == 2, "needs two lines");
    CHECK(line_of[0] == 0 && line_of[2] == 0 && line_of[3] == 1, "the last item moves down");
    CHECK(lw[0] == 320 && lw[1] == 100, "line widths");
    CHECK(prefbar::wrap_items(w, 4, 10, 50, line_of, lw) == 4, "nothing fits: one item per line");
    CHECK(prefbar::wrap_items(nullptr, 0, 10, 50, nullptr, nullptr) == 0, "no items");
}

void test_fit_scale_prefers_wrapping_over_shrinking() {
    const float w[4] = {100, 100, 100, 100};
    /* 4 items need 430 on one line; with 2 lines 210 is enough */
    CHECK(prefbar::fit_wrap_scale(w, 4, 10, 300, 1.0f, 0.2f, 2) == 1.0f,
          "wrapping to two lines keeps full size");
    const float s = prefbar::fit_wrap_scale(w, 4, 10, 150, 1.0f, 0.2f, 2);
    CHECK(s < 1.0f && s > 0.5f, "shrinks only when two lines are not enough, got %.2f", s);
    float scaled[4];
    for (int i = 0; i < 4; ++i) scaled[i] = w[i] * s;
    CHECK(prefbar::wrap_items(scaled, 4, 10 * s, 150, nullptr, nullptr) <= 2, "the result really fits");
    CHECK(prefbar::fit_wrap_scale(w, 4, 10, 1, 1.0f, 0.3f, 2) == 0.3f, "never below the minimum");
    CHECK(prefbar::fit_wrap_scale(w, 4, 10, 1000, 0.9f, 0.3f, 2) == 0.9f, "never above the target");
}

void test_packed_table_keeps_gaps_small_and_even() {
    /* row 0: label | wide | small | small     row 1: label | small | small */
    prefbar::TableCellIn cells[7] = {
        {40, 40, 30, false}, {130, 130, 30, false}, {50, 50, 30, false}, {60, 60, 30, false},
        {40, 40, 30, false}, {50, 50, 30, false}, {60, 60, 30, false},
    };
    const std::size_t first[2] = {0, 4};
    const std::size_t count[2] = {4, 3};
    prefbar::TableCellOut out[7];
    const auto ext = prefbar::layout_table(cells, first, count, 2, 10.0f, 0.0f, out, true);
    CHECK(out[0].x == 0 && out[4].x == 0, "labels stay in the shared first column");
    CHECK(out[1].x == 50 && out[2].x == 50 + 130 + 10 && out[3].x == 50 + 130 + 10 + 50 + 10,
          "row 0 is packed: each cell follows the previous one by one small gap");
    CHECK(out[5].x == 50 && out[6].x == 50 + 50 + 10,
          "a wide cell in row 0 must not push row 1's cells apart (got %.0f)", out[6].x);
    CHECK(ext.width == 50 + 130 + 10 + 50 + 10 + 60, "extent is the widest packed row, got %.0f", ext.width);
    const auto shared = prefbar::layout_table(cells, first, count, 2, 10.0f, 0.0f, out, false);
    CHECK(shared.width > ext.width, "shared columns are wider than packed rows");
}

void test_spike_is_released_in_seconds_but_digit_flapping_stays_still() {
    prefbar::StableWidthCache<1> cache;
    cache.set_decay_window_ms(30000);
    cache.set_fast_window_ms(4000);
    cache.set_slack_px(14.0f);
    const auto sig = 0x9u;
    /* loading screen: a reading three digits wider than anything in gameplay */
    CHECK(cache.reserve(0, sig, 160.0f, 0) == 160.0f, "the spike is reserved at once");
    CHECK(cache.reserve(0, sig, 160.0f, 3000) == 160.0f, "still reserved while it is current");
    /* gameplay starts: normal width only */
    float w = 0;
    for (std::uint64_t t = 4000; t <= 16000; t += 1000)
        w = cache.reserve(0, sig, 100.0f, t);
    CHECK(w <= 100.0f + 14.0f, "the spike is released within ~12 s, slot is %.0f", w);
    CHECK(w >= 100.0f, "never narrower than the text");

    /* a value flipping between two and three digits stays put forever */
    prefbar::StableWidthCache<1> flap;
    flap.set_decay_window_ms(30000);
    flap.set_fast_window_ms(4000);
    flap.set_slack_px(14.0f);
    float first = 0;
    int moves = 0;
    for (int i = 0; i < 120; ++i) {
        const float width = (i % 2) ? 114.0f : 100.0f;
        const float slot = flap.reserve(0, sig, width, static_cast<std::uint64_t>(i) * 1000);
        if (i == 0) first = slot;
        if (slot != first) { ++moves; first = slot; }
        CHECK(slot >= width, "slot must hold the text");
    }
    CHECK(moves <= 1, "one-digit flapping moved the slot %d times", moves);
}

void test_fast_window_is_off_by_default() {
    prefbar::StableWidthCache<1> cache;
    cache.set_decay_window_ms(30000);
    CHECK(cache.reserve(0, 3u, 160.0f, 0) == 160.0f, "set");
    CHECK(cache.reserve(0, 3u, 100.0f, 12000) == 160.0f, "without a fast window the slow window rules");
}
} // namespace

int main() {
    test_widths_only_grow_during_updates();
    test_rows_have_independent_slots();
    test_font_scaling_preserves_reserved_geometry();
    test_row_signature_tracks_structure_not_values();
    test_vertical_right_anchor_uses_stable_slot();
    test_right_anchor_geometry_fails_safe();
    test_reset_and_invalid_measurements();
    test_compact_row_splits_into_independent_readings();
    test_segment_signatures_ignore_digit_count();
    test_segment_slots_keep_following_readings_still();
    test_segment_splitting_edge_cases();
    test_estimates_never_become_the_permanent_slot();
    test_line_pitch_is_tight_but_not_overlapping();
    test_slots_relax_after_calm_but_never_while_in_use();
    test_decay_disabled_keeps_high_water();
    test_line_pitch_levels();
    test_table_columns_and_alignment();
    test_table_right_edge_is_stable_when_digits_change();
    test_table_big_cell_shares_the_row_baseline();
    test_table_is_safe_with_bad_input();
    test_packed_table_keeps_gaps_small_and_even();
    test_spike_is_released_in_seconds_but_digit_flapping_stays_still();
    test_fast_window_is_off_by_default();
    test_wrap_keeps_everything_on_one_line_when_it_fits();
    test_wrap_starts_a_second_line_only_when_needed();
    test_fit_scale_prefers_wrapping_over_shrinking();
    if (failures != 0) {
        std::printf("%d layout test(s) failed\n", failures);
        return 1;
    }
    std::puts("All telemetry layout tests passed");
    return 0;
}
