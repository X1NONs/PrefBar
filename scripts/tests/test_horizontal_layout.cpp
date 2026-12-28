/*
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Host regression tests for stable telemetry row widths.
 */
#include "prefbar/horizontal_layout.hpp"
#include "prefbar/reading_slots.hpp"

#include <cmath>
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


void test_line_pitch_is_tight_but_not_overlapping() {
    CHECK(prefbar::line_pitch(26) < 26.0f * 1.3f,
          "stacked rows must be closer than the old 1.3 em pitch");
    CHECK(prefbar::line_pitch(26) > 26.0f,
          "rows must stay further apart than one em so lines never touch");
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



/* ---- reading slots ---------------------------------------------------------- */
int missing_digits(const char* text) { return prefbar::analyze_reading(text).extra_digits; }

void test_capacity_follows_the_unit() {
    struct Case { const char* text; int missing; };
    const Case cases[] = {
        {"CPU: 42%", 1}, {"CPU: 100%", 0}, {"CPU: 5%", 2},
        {"FPS 59.9", 1}, {"FPS 100.0", 0}, {"FPS 5.0", 2},
        {"FT 16.7ms", 0}, {"FT 9.9ms", 1},
        {"1%L 55.0", 1}, {"1%L 5.0", 2},          /* the 1 is part of the label */
        {"| 61C", 0}, {"| 7C", 1}, {"SoC: 61C", 0},
        {"| 3500MHz", 0}, {"| 800MHz", 1}, {"| 2230MHz", 0},
        {"MEM: RAM 8420/16384MB", 1},              /* both numbers share MB */
        {"VRAM 58%", 1}, {"FAN 44%", 1},
        {"PWR 118W", 0}, {"PWR 95W", 1},
        {"M.2 43C", 0}, {"M.2 N/A", 0},            /* the 2 is part of the label */
        {"7.6/11.7G", 1}, {"60", 1}, {"240", 0},
        {"N/A", 0}, {"--", 0}, {"", 0},
    };
    for (const Case& c : cases)
        CHECK(missing_digits(c.text) == c.missing, "'%s' is missing %d digits, expected %d",
              c.text, missing_digits(c.text), c.missing);
}

void test_a_field_has_one_template_whatever_it_shows() {
    const char* groups[][4] = {
        {"CPU: 5%", "CPU: 45%", "CPU: 100%", nullptr},
        {"FPS 5.0", "FPS 59.9", "FPS 100.0", nullptr},
        {"FT 9.9ms", "FT 16.7ms", "FT 99.9ms", nullptr},
        {"1%L 5.0", "1%L 55.0", "1%L 100.0", nullptr},
        {"| 61C", "| 7C", "| 99C", nullptr},
        {"| 800MHz", "| 3500MHz", nullptr, nullptr},
        {"M.2 9C", "M.2 43C", "M.2 99C", nullptr},
        {"PWR 5W", "PWR 118W", nullptr, nullptr},
        {"MEM: RAM 900/16384MB", "MEM: RAM 8420/16384MB", "MEM: RAM 16384/16384MB", nullptr},
        {"7.6/11.7G", "10.2/11.7G", nullptr, nullptr},
        {"60", "9", "240", nullptr},
    };
    for (const auto& g : groups) {
        const auto first = prefbar::analyze_reading(g[0]).template_hash;
        for (int i = 1; i < 4 && g[i]; ++i)
            CHECK(prefbar::analyze_reading(g[i]).template_hash == first,
                  "'%s' and '%s' must share one template", g[0], g[i]);
    }
}

void test_different_fields_do_not_share_a_template() {
    const char* all[] = {"CPU: 45%", "VRAM 58%", "FAN 44%", "| 61C", "M.2 43C", "PWR 118W",
                         "| 3500MHz", "FT 16.7ms", "FPS 59.9", "N/A", "--"};
    const int n = static_cast<int>(sizeof all / sizeof all[0]);
    for (int i = 0; i < n; ++i)
        for (int j = i + 1; j < n; ++j)
            CHECK(prefbar::analyze_reading(all[i]).template_hash != prefbar::analyze_reading(all[j]).template_hash,
                  "'%s' and '%s' must not share a template", all[i], all[j]);
}

void test_a_value_past_its_limit_gets_its_own_template() {
    const auto spike = prefbar::analyze_reading("FT 1234.5ms");
    CHECK(spike.extra_digits == 0, "a four-digit frametime is not short of anything");
    CHECK(spike.template_hash != prefbar::analyze_reading("FT 16.7ms").template_hash,
          "it must not overwrite the normal frametime slot");
    CHECK(prefbar::analyze_reading("| 100C").template_hash != prefbar::analyze_reading("| 61C").template_hash,
          "a three-digit temperature has its own slot");
    CHECK(prefbar::analyze_reading("FT 111.1ms").template_hash != prefbar::analyze_reading("FT 16.7ms").template_hash,
          "so does a loading-screen frametime");
}

void test_shape_changes_exactly_when_the_digit_count_does() {
    CHECK(prefbar::analyze_reading("CPU: 45%").shape_hash == prefbar::analyze_reading("CPU: 12%").shape_hash,
          "same digit count, same shape");
    CHECK(prefbar::analyze_reading("CPU: 45%").shape_hash != prefbar::analyze_reading("CPU: 100%").shape_hash,
          "another digit count, another shape");
    CHECK(prefbar::analyze_reading("45%").shape_hash != prefbar::analyze_reading("45C").shape_hash,
          "another unit, another shape");
}

void test_padded_text_has_the_same_width_for_every_value() {
    const auto small = prefbar::analyze_reading("CPU: 5%");
    const auto large = prefbar::analyze_reading("CPU: 100%");
    CHECK(std::strcmp(small.padded, "CPU: 000%") == 0, "padded text is '%s'", small.padded);
    CHECK(prefbar::model_width(small.padded, 26) == prefbar::model_width(large.padded, 26),
          "worst-case width must not depend on the value");
    CHECK(prefbar::model_width("45%", 26) == prefbar::model_width("98%", 26), "digits are equally wide");
    CHECK(prefbar::model_width(nullptr, 26) == 0.0f, "null text");
}

void test_slot_table_writes_once() {
    prefbar::SlotTable<8> table;
    CHECK(table.get(5) == 0.0f, "unknown key");
    table.set(5, 100.0f);
    table.set(5, 150.0f);
    CHECK(table.get(5) == 100.0f, "a stored slot never changes");
    table.set(13, 70.0f);   /* collides with 5 in an 8 entry table */
    CHECK(table.get(13) == 70.0f && table.get(5) == 100.0f, "collisions keep both");
    for (std::uint32_t k = 100; k < 140; ++k)
        table.set(k, static_cast<float>(k));
    CHECK(table.get(139) == 139.0f, "a full table is cleared and keeps working");
}

void test_analysis_is_safe_with_odd_input() {
    CHECK(prefbar::analyze_reading(nullptr).extra_digits == 0, "null text");
    char longtext[300];
    std::memset(longtext, '7', sizeof longtext - 1);
    longtext[sizeof longtext - 1] = '\0';
    const auto r = prefbar::analyze_reading(longtext);
    CHECK(std::strlen(r.padded) < prefbar::kMaxReadingText, "long text never overflows the padded buffer");
    const auto d = prefbar::analyze_reading("123456789012345");
    CHECK(d.extra_digits == 0, "a long run of digits is already past any limit");
    CHECK(prefbar::analyze_reading("%L 5").extra_digits == 2, "stray punctuation does not confuse the scan");
    /* the large headline FPS number reserves two digits, other plain numbers three */
    CHECK(prefbar::analyze_reading("60", 2).extra_digits == 0, "a two-digit headline is not short of anything");
    CHECK(prefbar::analyze_reading("9", 2).extra_digits == 1, "one digit is short by one");
    CHECK(prefbar::analyze_reading("60", 2).template_hash != prefbar::analyze_reading("60", 3).template_hash,
          "different limits are different slots");
    CHECK(prefbar::analyze_reading("CPU: 45%", 2).extra_digits == 1, "units keep their own limit");
}

/* ---- compact/grid capacity profiles and real digit advances ------------------ */

/* Measured width of a reading through the mock font: real digit advances for the
 * digits and the rough model for everything else. The non-digit part cancels out
 * of worst_case_width(), so this is exactly what the helper can be tested on. */
float measured_text_width(const char* text, const float em[10], float font) {
    float w = 0.0f;
    for (const char* p = text; p && *p; ++p) {
        if (*p >= '0' && *p <= '9')
            w += em[*p - '0'];
        else
            w += prefbar::glyph_advance_em(static_cast<unsigned char>(*p));
    }
    return w * font;
}

void test_compact_and_grid_profiles_reserve_different_digit_counts() {
    /* Compact/Classic reserve two digits for rates and percentages; grid/PC three. */
    CHECK(prefbar::analyze_reading("CPU: 13%", 2, 2).extra_digits == 0,
          "a two-digit percentage fills the compact reserve");
    CHECK(prefbar::analyze_reading("CPU: 100%", 2, 2).extra_digits == 0,
          "100%% is past the compact reserve and not padded");
    CHECK(prefbar::analyze_reading("CPU: 100%", 2, 2).template_hash !=
              prefbar::analyze_reading("CPU: 13%", 2, 2).template_hash,
          "100%% gets its own slot instead of widening every percentage");
    CHECK(prefbar::analyze_reading("CPU: 13%", 3, 3).extra_digits == 1,
          "the grid profile still reserves three");
    CHECK(prefbar::analyze_reading("FPS 59.9", 2, 2).extra_digits == 0,
          "a two-digit frame rate fills the compact reserve");
    CHECK(prefbar::analyze_reading("FPS 9.9", 2, 2).extra_digits == 1,
          "a one-digit frame rate leaves one digit");
    CHECK(prefbar::analyze_reading("FPS 59.9", 3, 3).extra_digits == 1,
          "the default profile also reserves three for plain rates");
}

void test_worst_case_width_does_not_depend_on_the_value() {
    const float em[10] = {0.62f, 0.38f, 0.52f, 0.56f, 0.60f, 0.56f, 0.59f, 0.50f, 0.60f, 0.59f};
    prefbar::DigitAdvances digits;
    for (int i = 0; i < 10; ++i)
        digits.em[i] = em[i];
    digits.finish();
    CHECK(digits.ready, "a sane table of advances is ready");
    CHECK(digits.max_em == 0.62f, "the widest digit is the worst case");

    const auto wc = [&](const char* text, int plain, int percent) {
        return prefbar::worst_case_width(
            measured_text_width(text, em, 26.0f), text, 26.0f, digits, plain, percent);
    };

    const float mhz_wide = wc("3200MHz", 3, 3);
    const float mhz_narrow = wc("2230MHz", 3, 3);
    CHECK(std::fabs(mhz_wide - mhz_narrow) < 0.01f,
          "'3200MHz' and '2230MHz' must reserve the same width (%.2f vs %.2f)",
          mhz_wide, mhz_narrow);
    const float mhz_expected =
        (4.0f * digits.max_em + prefbar::glyph_advance_em('M') +
         prefbar::glyph_advance_em('H') + prefbar::glyph_advance_em('z')) * 26.0f;
    CHECK(std::fabs(mhz_wide - mhz_expected) < 0.01f,
          "four widest digits plus 'MHz' (got %.2f, want %.2f)", mhz_wide, mhz_expected);

    /* Compact padding: a one-digit percentage reserves exactly as much as a
     * two-digit one, and a three-digit one (past the compact reserve) more. */
    const float pct7 = wc("CPU: 7%", 2, 2);
    const float pct42 = wc("CPU: 42%", 2, 2);
    const float pct100 = wc("CPU: 100%", 2, 2);
    CHECK(std::fabs(pct7 - pct42) < 0.01f,
          "one and two digits reserve the same compact percentage (%.2f vs %.2f)", pct7, pct42);
    CHECK(pct100 > pct42 + 1.0f, "100%% reserves more than 42%% (%.2f vs %.2f)", pct100, pct42);
    const float pct_expected =
        (measured_text_width("CPU: 42%", em, 26.0f) - (em[4] + em[2]) * 26.0f +
         2.0f * digits.max_em * 26.0f);
    CHECK(std::fabs(pct42 - pct_expected) < 0.01f,
          "the compact percentage is two widest digits (got %.2f, want %.2f)", pct42, pct_expected);

    /* Label digits ("1%L", "M.2") are not readings: they keep their real width. */
    const float low_wide = wc("1%L 55.0", 2, 2);
    const float low_narrow = wc("1%L 5.0", 2, 2);
    CHECK(std::fabs(low_wide - low_narrow) < 0.01f,
          "the '1' in '1%%L' must not be widened (%.2f vs %.2f)", low_wide, low_narrow);
    const float low_expected =
        (measured_text_width("1%L 55.0", em, 26.0f) - (em[5] + em[5] + em[0]) * 26.0f +
         3.0f * digits.max_em * 26.0f);
    CHECK(std::fabs(low_wide - low_expected) < 0.01f,
          "only the reading digits are widened (got %.2f, want %.2f)", low_wide, low_expected);

    CHECK(prefbar::worst_case_width(0.0f, nullptr, 26.0f, digits, 2, 2) == 0.0f,
          "null text has no width");
}

void test_intra_row_gap_is_one_space() {
    CHECK(std::fabs(prefbar::intra_row_gap(26) - 0.28f * 26.0f) < 0.01f,
          "the gap between readings is one space (got %.2f px)", prefbar::intra_row_gap(26));
}

void test_text_width_estimate_uses_measured_digits() {
    const float em[10] = {0.62f, 0.38f, 0.52f, 0.56f, 0.60f, 0.56f, 0.59f, 0.50f, 0.60f, 0.59f};
    prefbar::DigitAdvances digits;
    for (int i = 0; i < 10; ++i)
        digits.em[i] = em[i];
    digits.finish();
    CHECK(std::fabs(prefbar::estimate_text_width("3200MHz", 26.0f, digits) -
                    measured_text_width("3200MHz", em, 26.0f)) < 0.01f,
          "the estimate must use the measured digit advances");
    CHECK(prefbar::estimate_text_width(nullptr, 26.0f, digits) == 0.0f, "null text");
}

void test_measured_width_retargets_to_the_current_text() {
    const float em[10] = {0.62f, 0.38f, 0.52f, 0.56f, 0.60f, 0.56f, 0.59f, 0.50f, 0.60f, 0.59f};
    prefbar::DigitAdvances digits;
    for (int i = 0; i < 10; ++i)
        digits.em[i] = em[i];
    digits.finish();

    const float measured_old = measured_text_width("FPS 9.9", em, 26.0f);
    const float exact = prefbar::retarget_measured_width(
        measured_old, "FPS 9.9", "FPS 60.0", 26.0f, digits);
    CHECK(std::fabs(exact - measured_text_width("FPS 60.0", em, 26.0f)) < 0.01f,
          "same field, new digits: the retargeted width must be exact (%.2f vs %.2f)",
          exact, measured_text_width("FPS 60.0", em, 26.0f));
    CHECK(std::fabs(exact - measured_old) > 1.0f, "different digits really do change the width");

    const float other = prefbar::retarget_measured_width(
        measured_old, "FPS 9.9", "PWR 118W", 26.0f, digits);
    CHECK(std::fabs(other - prefbar::estimate_text_width("PWR 118W", 26.0f, digits)) < 0.01f,
          "another field falls back to the estimate (%.2f vs %.2f)",
          other, prefbar::estimate_text_width("PWR 118W", 26.0f, digits));
}

void test_digit_advances_reject_unusable_measurements() {
    prefbar::DigitAdvances zero;
    zero.finish();
    CHECK(!zero.ready, "zero advances are not trusted");

    prefbar::DigitAdvances impossible;
    for (int i = 0; i < 10; ++i)
        impossible.em[i] = 0.6f;
    impossible.em[4] = 3.0f;
    impossible.finish();
    CHECK(!impossible.ready, "an impossible advance is not trusted");
}

void test_headline_number_does_not_widen_the_shared_column() {
    /* headline: big | label | value     rows below: label | value */
    auto build = [](float big_slot, prefbar::TableCellOut* out) {
        prefbar::TableCellIn cells[5] = {
            {big_slot, big_slot, 48, false, true}, {40, 40, 30, false}, {60, 60, 30, false},
            {44, 44, 30, false}, {70, 70, 30, false},
        };
        const std::size_t first[2] = {0, 3};
        const std::size_t count[2] = {3, 2};
        return prefbar::layout_table(cells, first, count, 2, 10.0f, 0.0f, out, true);
    };
    prefbar::TableCellOut two[5], three[5];
    build(50, two);
    build(75, three);
    CHECK(two[3].x == three[3].x && two[4].x == three[4].x,
          "rows below the headline must not move when the headline gains a digit (%.0f vs %.0f)",
          two[4].x, three[4].x);
    CHECK(three[1].x == two[1].x + 25, "the headline row's own cells follow its slot");
    CHECK(two[1].x == 50 + 10, "the label after the headline sits right after its slot");
    CHECK(two[4].x == 44 + 10, "other rows use the label column only");
}

void test_text_layouts_reserve_two_digits_for_rates_and_percentages() {
    const auto text = [](const char* s) { return prefbar::analyze_reading(s, 2, 2); };
    CHECK(text("CPU: 42%").extra_digits == 0 && text("FPS 59.9").extra_digits == 0 &&
              text("1%L 55.0").extra_digits == 0 && text("VRAM 58%").extra_digits == 0,
          "what a text row normally shows reserves nothing extra");
    CHECK(text("CPU: 5%").extra_digits == 1, "a single digit is short by one");
    CHECK(text("CPU: 100%").template_hash != text("CPU: 42%").template_hash &&
              text("FPS 100.0").template_hash != text("FPS 59.9").template_hash,
          "reaching 100 gets its own slot");
    CHECK(text("CPU: 100%").extra_digits == 0, "and is not short of anything");
    CHECK(text("| 3500MHz").extra_digits == 0 && text("MEM: RAM 8420/16384MB").extra_digits == 1,
          "other units keep their limits");
    /* the grid and PC card keep three digits */
    CHECK(prefbar::analyze_reading("CPU: 42%").extra_digits == 1 &&
              prefbar::analyze_reading("CPU: 42%").template_hash ==
                  prefbar::analyze_reading("CPU: 100%").template_hash,
          "the default profile still reserves three");
}
} // namespace

void test_backdrop_ink_box_pads_text_evenly() {
    /* A 26 px line box is 1.04 em tall; the ink sits below the box top. */
    const float font = 26.0f;
    const float line_top = 100.0f;
    const float line_bottom = line_top + font * 1.04f;
    const prefbar::InkBox ink = prefbar::ink_box(line_top, line_bottom, font);
    CHECK(std::fabs(ink.top - (line_top + font * 0.376f)) < 0.01f,
          "ink top sits 0.376 em below the line top, got %.3f", ink.top);
    CHECK(std::fabs(ink.bottom - (line_bottom + font * 0.027f)) < 0.01f,
          "ink bottom overshoots the line box by 0.027 em, got %.3f", ink.bottom);

    /* Padding the backdrop from the ink box leaves equal bands on both sides. */
    const float pad = 7.0f;
    const float panel_top = ink.top - pad;
    const float panel_bottom = ink.bottom + pad;
    CHECK(std::fabs((ink.top - panel_top) - (panel_bottom - ink.bottom)) < 0.01f,
          "backdrop padding is even above and below the ink");

    /* The offsets scale with the font, so a larger size stays centred. */
    const prefbar::InkBox big = prefbar::ink_box(0.0f, 48.0f * 1.04f, 48.0f);
    CHECK(std::fabs((big.top - 0.0f) / 48.0f - 0.376f) < 0.001f,
          "ink top offset tracks the font size, got %.4f", big.top / 48.0f);
}

int main() {
    test_right_anchor_geometry_fails_safe();
    test_compact_row_splits_into_independent_readings();
    test_segment_splitting_edge_cases();
    test_line_pitch_is_tight_but_not_overlapping();
    test_line_pitch_levels();
    test_table_columns_and_alignment();
    test_table_right_edge_is_stable_when_digits_change();
    test_table_big_cell_shares_the_row_baseline();
    test_table_is_safe_with_bad_input();
    test_headline_number_does_not_widen_the_shared_column();
    test_capacity_follows_the_unit();
    test_text_layouts_reserve_two_digits_for_rates_and_percentages();
    test_a_field_has_one_template_whatever_it_shows();
    test_different_fields_do_not_share_a_template();
    test_a_value_past_its_limit_gets_its_own_template();
    test_shape_changes_exactly_when_the_digit_count_does();
    test_padded_text_has_the_same_width_for_every_value();
    test_slot_table_writes_once();
    test_analysis_is_safe_with_odd_input();
    test_compact_and_grid_profiles_reserve_different_digit_counts();
    test_worst_case_width_does_not_depend_on_the_value();
    test_text_width_estimate_uses_measured_digits();
    test_intra_row_gap_is_one_space();
    test_measured_width_retargets_to_the_current_text();
    test_digit_advances_reject_unusable_measurements();
    test_packed_table_keeps_gaps_small_and_even();
    test_wrap_keeps_everything_on_one_line_when_it_fits();
    test_wrap_starts_a_second_line_only_when_needed();
    test_fit_scale_prefers_wrapping_over_shrinking();
    test_backdrop_ink_box_pads_text_evenly();
    if (failures != 0) {
        std::printf("%d layout test(s) failed\n", failures);
        return 1;
    }
    std::puts("All telemetry layout tests passed");
    return 0;
}
