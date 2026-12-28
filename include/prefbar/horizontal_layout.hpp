/*
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef PREFBAR_HORIZONTAL_LAYOUT_HPP
#define PREFBAR_HORIZONTAL_LAYOUT_HPP

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace prefbar {

/*
 * Compact rows pack several readings into one string ("CPU: 45% | 62C |
 * 3500MHz"). The renderer draws every reading in its own PUI label so each can
 * be measured and placed independently: compact/classic rows flow at the real
 * text width plus one space, while the same split feeds the grid/PC engine whose
 * reserved slots keep columns still.
 *
 * Splitting happens at " | ". The bar stays with the reading that follows it
 * (segment text is "| 62C"), so a separator is drawn as part of the next reading
 * without an extra space before it. At most max_segments pieces are produced;
 * the final piece keeps whatever text remains. Offsets are relative to text.
 */
constexpr std::size_t kMaxRowSegments = 4;

struct RowSegments {
    std::size_t count{};
    std::size_t begin[kMaxRowSegments]{};
    std::size_t length[kMaxRowSegments]{};
};

inline RowSegments split_row_segments(
    const char* text, std::size_t max_segments = kMaxRowSegments) noexcept {

    RowSegments out;
    if (!text || !text[0])
        return out;
    if (max_segments < 1)
        max_segments = 1;
    if (max_segments > kMaxRowSegments)
        max_segments = kMaxRowSegments;

    std::size_t length = 0;
    while (text[length])
        ++length;

    std::size_t start = 0;
    for (std::size_t i = 0; i + 2 < length && out.count + 1 < max_segments; ++i) {
        if (text[i] == ' ' && text[i + 1] == '|' && text[i + 2] == ' ' && i > start) {
            out.begin[out.count] = start;
            out.length[out.count] = i - start;
            ++out.count;
            start = i + 1;   /* the '|' opens the next segment */
        }
    }
    out.begin[out.count] = start;
    out.length[out.count] = length - start;
    ++out.count;
    return out;
}

/* Distance between stacked rows, as a multiple of the font size. Glyphs only fill
 * about three quarters of an em, so "tight" still keeps lines clearly apart
 * while "loose" is the original, airy look. */
constexpr unsigned kSpacingTight = 0;
constexpr unsigned kSpacingNormal = 1;
constexpr unsigned kSpacingLoose = 2;

inline float line_pitch_factor(unsigned spacing) noexcept {
    return spacing == kSpacingTight ? 1.04f : spacing == kSpacingLoose ? 1.30f : 1.12f;
}

inline float line_pitch(int font_px, unsigned spacing = kSpacingNormal) noexcept {
    return static_cast<float>(font_px) * line_pitch_factor(spacing);
}

/* Gap between the readings of one row: one space character, so compact rows read
 * like plain text ("A | B") instead of with reserved gaps. */
inline float intra_row_gap(int font_px) noexcept {
    return static_cast<float>(font_px) * 0.28f;
}

/*
 * Table layouts (grid and PC card). Every row is a group of cells; the cell at
 * position k of a row belongs to column k, and a column is as wide as its widest
 * cell. Labels hug the left edge of their column. Values hug the right edge, so
 * digits line up and a number gaining a digit grows leftwards instead of pushing
 * its neighbours around.
 */
constexpr std::size_t kMaxTableColumns = 8;
constexpr float kBigFontScale = 1.6f;

inline int table_cell_font_px(int base_font_px, bool big) noexcept {
    return big ? static_cast<int>(static_cast<float>(base_font_px) * kBigFontScale + 0.5f)
               : base_font_px;
}

struct TableCellIn {
    float slot{};      /* reserved (high-water) width */
    float current{};   /* width of the text right now; 0 when unknown */
    float height{};    /* line height of this cell's font */
    bool right{};      /* values hug the right edge of their column */
    /* A large headline number that must not widen the label column the other
     * rows share: in a packed table the rest of its row follows its own slot. */
    bool own_column{};
};

struct TableCellOut {
    float x{};
    float y{};
};

struct TableExtent {
    float width{};
    float height{};
};

/* Positions are relative to the table's top-left corner. */
inline TableExtent layout_table(
    const TableCellIn* cells,
    const std::size_t* group_first,
    const std::size_t* group_count,
    std::size_t groups,
    float column_gap,
    float row_gap,
    TableCellOut* out,
    bool pack_after_first = false) noexcept {

    TableExtent extent;
    if (!cells || !group_first || !group_count || !out || groups == 0)
        return extent;

    float column_width[kMaxTableColumns]{};
    float column_x[kMaxTableColumns]{};
    std::size_t columns = 0;
    for (std::size_t g = 0; g < groups; ++g) {
        for (std::size_t k = 0; k < group_count[g]; ++k) {
            const std::size_t col = k < kMaxTableColumns ? k : kMaxTableColumns - 1;
            const TableCellIn& measured_cell = cells[group_first[g] + k];
            if (pack_after_first && k == 0 && measured_cell.own_column) {
                if (col + 1 > columns)
                    columns = col + 1;
                continue;
            }
            const float w = measured_cell.slot;
            if (w > column_width[col])
                column_width[col] = w;
            if (col + 1 > columns)
                columns = col + 1;
        }
    }
    float x = 0.0f;
    for (std::size_t c = 0; c < columns; ++c) {
        column_x[c] = x;
        x += column_width[c] + (c + 1 < columns ? column_gap : 0.0f);
    }
    extent.width = x;
    if (pack_after_first) {
        /* Only the first column (labels) is shared. The rest of every row is laid
         * out one cell after another with a small gap, so a wide reading in one
         * row cannot push the readings of other rows apart. */
        extent.width = 0.0f;
        for (std::size_t g = 0; g < groups; ++g) {
            float row_width = (group_count[g] > 0 && cells[group_first[g]].own_column)
                ? cells[group_first[g]].slot : column_width[0];
            for (std::size_t k = 1; k < group_count[g]; ++k)
                row_width += column_gap + cells[group_first[g] + k].slot;
            if (row_width > extent.width)
                extent.width = row_width;
        }
    }

    float y = 0.0f;
    for (std::size_t g = 0; g < groups; ++g) {
        float row_height = 0.0f;
        for (std::size_t k = 0; k < group_count[g]; ++k) {
            const float h = cells[group_first[g] + k].height;
            if (h > row_height)
                row_height = h;
        }
        for (std::size_t k = 0; k < group_count[g]; ++k) {
            const std::size_t col = k < kMaxTableColumns ? k : kMaxTableColumns - 1;
            const TableCellIn& cell = cells[group_first[g] + k];
            float cx = column_x[col];
            if (pack_after_first && k >= 1) {
                cx = (cells[group_first[g]].own_column ? cells[group_first[g]].slot : column_width[0]) +
                    column_gap;
                for (std::size_t j = 1; j < k; ++j)
                    cx += cells[group_first[g] + j].slot + column_gap;
            } else if (cell.right) {
                const float w = cell.current > 0.0f ? cell.current : cell.slot;
                const float shift = column_width[col] - w;
                cx += shift > 0.0f ? shift : 0.0f;
            }
            /* Bottoms line up, so a large number shares its row's baseline. */
            out[group_first[g] + k] = TableCellOut{cx, y + (row_height - cell.height)};
        }
        y += row_height + (g + 1 < groups ? row_gap : 0.0f);
    }
    extent.height = y;
    return extent;
}

/*
 * Horizontal bars wrap instead of shrinking the text. Items (one per metric
 * group) fill a line left to right; when the next one does not fit, a new line
 * starts. The font is only reduced when even `max_lines` lines cannot hold them.
 */
constexpr std::size_t kMaxWrapLines = 4;
/* How many lines a horizontal bar may use before its text is shrunk. */
constexpr std::size_t kMaxHorizontalLines = 2;

/* Greedy wrap. Returns how many lines are needed (possibly more than
 * kMaxWrapLines). line_of[i] is the line of item i; line_width[l] is the width of
 * line l for l < kMaxWrapLines. */
inline std::size_t wrap_items(
    const float* widths,
    std::size_t count,
    float gap,
    float available,
    std::size_t* line_of,
    float* line_width) noexcept {

    if (!widths || count == 0)
        return 0;
    std::size_t lines = 1;
    float width = 0.0f;
    bool any = false;
    for (std::size_t i = 0; i < count; ++i) {
        const float needed = any ? width + gap + widths[i] : widths[i];
        if (any && needed > available) {
            if (line_width && lines - 1 < kMaxWrapLines)
                line_width[lines - 1] = width;
            ++lines;
            width = widths[i];
        } else {
            width = needed;
        }
        any = true;
        if (line_of)
            line_of[i] = lines - 1;
    }
    if (line_width && lines - 1 < kMaxWrapLines)
        line_width[lines - 1] = width;
    return lines;
}

/* Largest scale (never above target_scale, never below min_scale) at which the
 * items fit in max_lines lines. widths and gap are given at scale 1. */
inline float fit_wrap_scale(
    const float* widths,
    std::size_t count,
    float gap,
    float available,
    float target_scale,
    float min_scale,
    std::size_t max_lines) noexcept {

    if (!widths || count == 0 || target_scale <= min_scale)
        return target_scale < min_scale ? min_scale : target_scale;
    float scaled[64];
    if (count > 64)
        return target_scale;
    float scale = target_scale;
    for (int step = 0; step < 600; ++step) {
        for (std::size_t i = 0; i < count; ++i)
            scaled[i] = widths[i] * scale;
        if (wrap_items(scaled, count, gap * scale, available, nullptr, nullptr) <= max_lines)
            return scale;
        scale *= 0.99f;
        if (scale <= min_scale)
            return min_scale;
    }
    return min_scale;
}

/* Resolve a right-anchored row from its reserved slot width. Invalid geometry
 * falls back to the left margin rather than propagating NaN into a PUI Widget.
 */
inline float right_aligned_slot_x(
    float screen_width, float margin_x, float slot_width) noexcept {
    if (!std::isfinite(margin_x) || margin_x < 0.0f)
        return 0.0f;
    if (!std::isfinite(screen_width) || !std::isfinite(slot_width) ||
        slot_width < 0.0f)
        return margin_x;
    const float x = screen_width - margin_x - slot_width;
    return std::isfinite(x) && x > margin_x ? x : margin_x;
}

/* Vertical glyph box inside a PUI line box.
 *
 * PUI anchors glyphs at the baseline near the bottom of the line box: with the
 * 1.04 em pitch the empty space sits above the ink and glyph bottoms overshoot
 * the box by a hair. Measured on 3840x2160 ShellUI captures (font 26 logical,
 * 52 device px): ink top = line top + 0.376 em, ink bottom = line bottom +
 * 0.027 em. Padding a backdrop from the line box therefore leaves the text
 * visually low; pad it from the ink box instead.
 */
constexpr float kInkTopEm = 0.376f;
constexpr float kInkBottomEm = 0.027f;

struct InkBox {
    float top;
    float bottom;
};

inline InkBox ink_box(float line_top, float line_bottom, float font_px) noexcept {
    return {line_top + font_px * kInkTopEm, line_bottom + font_px * kInkBottomEm};
}

} // namespace prefbar

#endif // PREFBAR_HORIZONTAL_LAYOUT_HPP
