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
 * Hash the row's non-numeric structure. Numeric runs are normalized so a
 * value changing from one to three digits does not create a new slot.
 */
inline std::uint32_t stable_row_signature(const char* text) noexcept {
    std::uint32_t hash = 2166136261u;
    bool in_number = false;
    if (!text)
        return hash;

    const auto mix = [&hash](std::uint8_t value) noexcept {
        hash ^= value;
        hash *= 16777619u;
    };
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(text); *p; ++p) {
        const bool numeric = (*p >= '0' && *p <= '9') || *p == '.' ||
                             *p == '-' || *p == '+';
        if (numeric) {
            if (!in_number)
                mix(static_cast<std::uint8_t>('#'));
            in_number = true;
        } else {
            mix(*p);
            in_number = false;
        }
    }
    return hash;
}

/*
 * Compact rows pack several readings into one string ("CPU: 45% | 62C |
 * 3500MHz"). A single PUI label cannot keep the later readings still when an
 * earlier number gains or loses a digit, so the renderer draws every reading in
 * its own label and gives each one its own reserved slot.
 *
 * Splitting happens at " | ". The bar stays with the reading that follows it
 * (segment text is "| 62C"), so every separator sits at the left edge of a
 * fixed slot. At most max_segments pieces are produced; the final piece
 * keeps whatever text remains. Offsets are relative to text.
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

/* Gap between the readings of one row; roughly one space character. */
inline float intra_row_gap(int font_px) noexcept {
    return static_cast<float>(font_px) * 0.24f;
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
            const float w = cells[group_first[g] + k].slot;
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
            float row_width = column_width[0];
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
                cx = column_width[0] + column_gap;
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

/*
 * Retain the widest measured text for each layout row. PUI labels use
 * FitWidthToText, so their measured widths can fluctuate as telemetry changes.
 * Keeping each slot at its high-water mark prevents repeated back-and-forth
 * movement. A slot can expand when a genuinely wider value appears, but never
 * shrinks until the layout is rebuilt.
 */
template <std::size_t Count>
class StableWidthCache {
public:
    void reset() noexcept {
        widths_.fill(0.0f);
        signatures_.fill(0u);
        initialized_.fill(false);
        measured_.fill(false);
        current_peak_.fill(0.0f);
        previous_peak_.fill(0.0f);
        window_start_.fill(0u);
        fast_current_.fill(0.0f);
        fast_previous_.fill(0.0f);
        fast_start_.fill(0u);
    }

    /*
     * How long a slot keeps room for a value it has not seen again. 0 (the
     * default) keeps the widest value forever. With a window, a slot grows at
     * once but only relaxes when no value in the last two windows needed the
     * space, so one outlier ("CPU: 100%") cannot leave a wide gap for the rest
     * of the session while values still never move back and forth.
     */
    void set_decay_window_ms(std::uint64_t window_ms) noexcept {
        decay_window_ms_ = window_ms;
    }

    /*
     * Second, much shorter memory. A slot may never be more than `slack_px` wider
     * than what the last two fast windows needed, however recently the slow
     * window saw something wider. This releases the room reserved for a startup
     * or loading-screen spike within seconds, while a value that flips between
     * one and two digits (which differs by less than `slack_px`) keeps its slot
     * and stays perfectly still. 0 disables the fast window.
     */
    void set_fast_window_ms(std::uint64_t window_ms) noexcept {
        fast_window_ms_ = window_ms;
    }
    void set_slack_px(float slack_px) noexcept {
        slack_px_ = slack_px > 0.0f ? slack_px : 0.0f;
    }

    /* A width that PUI really reported. It replaces any earlier estimate. */
    float reserve(std::size_t index, std::uint32_t signature, float measured,
                  std::uint64_t now_ms = 0) noexcept {
        if (index >= Count)
            return 0.0f;
        const bool valid = std::isfinite(measured) && measured > 0.0f;
        if (!initialized_[index] || signatures_[index] != signature) {
            initialized_[index] = true;
            signatures_[index] = signature;
            widths_[index] = valid ? measured : 0.0f;
            measured_[index] = valid;
            current_peak_[index] = valid ? measured : 0.0f;
            previous_peak_[index] = 0.0f;
            window_start_[index] = now_ms;
            fast_current_[index] = current_peak_[index];
            fast_previous_[index] = 0.0f;
            fast_start_[index] = now_ms;
        } else if (valid && !measured_[index]) {
            /* First real value: drop whatever the estimate had reserved. */
            widths_[index] = measured;
            measured_[index] = true;
            current_peak_[index] = measured;
            previous_peak_[index] = 0.0f;
            window_start_[index] = now_ms;
            fast_current_[index] = measured;
            fast_previous_[index] = 0.0f;
            fast_start_[index] = now_ms;
        } else if (valid) {
            roll_window(index, now_ms);
            roll_fast_window(index, now_ms);
            if (measured > current_peak_[index])
                current_peak_[index] = measured;
            if (measured > fast_current_[index])
                fast_current_[index] = measured;
            float peak = previous_peak_[index] > current_peak_[index]
                ? previous_peak_[index] : current_peak_[index];
            if (decay_window_ms_ && fast_window_ms_) {
                const float recent = fast_previous_[index] > fast_current_[index]
                    ? fast_previous_[index] : fast_current_[index];
                if (recent + slack_px_ < peak)
                    peak = recent + slack_px_;
            }
            widths_[index] = decay_window_ms_ ? peak
                                              : (peak > widths_[index] ? peak : widths_[index]);
        }
        return widths_[index];
    }

    /*
     * Fallback for when PUI cannot report a width. Estimates are crude (they
     * overshoot real text), so they must never become the permanent slot: they
     * only stand in until the first real measurement arrives, and are ignored
     * once one has.
     */
    float reserve_estimate(
        std::size_t index, std::uint32_t signature, float estimate) noexcept {
        if (index >= Count)
            return 0.0f;
        const bool valid = std::isfinite(estimate) && estimate > 0.0f;
        if (!initialized_[index] || signatures_[index] != signature) {
            initialized_[index] = true;
            signatures_[index] = signature;
            widths_[index] = valid ? estimate : 0.0f;
            measured_[index] = false;
        } else if (!measured_[index] && valid && estimate > widths_[index]) {
            widths_[index] = estimate;
        }
        return widths_[index];
    }

    void scale(float factor) noexcept {
        if (!std::isfinite(factor) || factor <= 0.0f)
            return;
        for (float& width : widths_)
            width *= factor;
        for (float& peak : current_peak_)
            peak *= factor;
        for (float& peak : previous_peak_)
            peak *= factor;
        for (float& peak : fast_current_)
            peak *= factor;
        for (float& peak : fast_previous_)
            peak *= factor;
        slack_px_ *= factor;
    }

    float get(std::size_t index) const noexcept {
        return index < Count ? widths_[index] : 0.0f;
    }

private:
    void roll_window(std::size_t index, std::uint64_t now_ms) noexcept {
        if (!decay_window_ms_ || now_ms < window_start_[index])
            return;
        const std::uint64_t elapsed = now_ms - window_start_[index];
        if (elapsed >= 2 * decay_window_ms_) {
            previous_peak_[index] = 0.0f;
            current_peak_[index] = 0.0f;
            window_start_[index] = now_ms;
        } else if (elapsed >= decay_window_ms_) {
            previous_peak_[index] = current_peak_[index];
            current_peak_[index] = 0.0f;
            window_start_[index] = now_ms;
        }
    }

    void roll_fast_window(std::size_t index, std::uint64_t now_ms) noexcept {
        if (!fast_window_ms_ || now_ms < fast_start_[index])
            return;
        const std::uint64_t elapsed = now_ms - fast_start_[index];
        if (elapsed >= 2 * fast_window_ms_) {
            fast_previous_[index] = 0.0f;
            fast_current_[index] = 0.0f;
            fast_start_[index] = now_ms;
        } else if (elapsed >= fast_window_ms_) {
            fast_previous_[index] = fast_current_[index];
            fast_current_[index] = 0.0f;
            fast_start_[index] = now_ms;
        }
    }

    std::uint64_t decay_window_ms_{0};
    std::uint64_t fast_window_ms_{0};
    float slack_px_{0.0f};
    std::array<float, Count> fast_current_{};
    std::array<float, Count> fast_previous_{};
    std::array<std::uint64_t, Count> fast_start_{};
    std::array<float, Count> current_peak_{};
    std::array<float, Count> previous_peak_{};
    std::array<std::uint64_t, Count> window_start_{};
    std::array<float, Count> widths_{};
    std::array<std::uint32_t, Count> signatures_{};
    std::array<bool, Count> initialized_{};
    std::array<bool, Count> measured_{};
};

} // namespace prefbar

#endif // PREFBAR_HORIZONTAL_LAYOUT_HPP
