/*
 * PrefBar - fixed room for readings
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A reading such as "CPU: 45%" changes width when it gains or loses a digit. To
 * keep everything after it still, the renderer gives every reading a slot as
 * wide as its worst case. The worst case is a property of the text's shape (its
 * unit and how many digits that unit can have), never of what the reading showed
 * earlier, so there is no learning period and nothing to forget.
 *
 * The PS5 UI font draws every digit at the same width, so the width of a reading
 * depends only on how many digits it has, not on which ones.
 */
#ifndef PREFBAR_READING_SLOTS_HPP
#define PREFBAR_READING_SLOTS_HPP

#include <array>
#include <cstddef>
#include <cstdint>

namespace prefbar {

/* Advance of one digit, as a fraction of the font size. */
constexpr float kDigitEm = 0.60f;

/* Rough glyph advances (fraction of the font size) of the PS5 UI font. Only used
 * until a real measurement of the same text shape is available. */
inline float glyph_advance_em(unsigned char c) noexcept {
    if (c >= '0' && c <= '9')
        return kDigitEm;
    switch (c) {
    case ' ':
    case '.':
    case ':':
    case ',':
    case '|':
        return 0.28f;
    case '-':
        return 0.44f;
    case '/':
        return 0.34f;
    case '%':
        return 0.83f;
    default:
        return 0.67f;
    }
}

inline float model_width(const char* text, float font_px) noexcept {
    if (!text)
        return 0.0f;
    float em = 0.0f;
    for (; *text; ++text)
        em += glyph_advance_em(static_cast<unsigned char>(*text));
    return em * font_px;
}

constexpr std::size_t kMaxReadingText = 96;

struct ReadingShape {
    /* Same hash means same width: the text with every digit read as '0'. */
    std::uint32_t shape_hash{};
    /* Same for every value a field can show: each reading padded to the digit
     * count its unit can reach. This is the key a slot is stored under. */
    std::uint32_t template_hash{};
    /* How many digits the text is short of its worst case. */
    int extra_digits{};
    /* The padded text, for the rough width model. */
    char padded[kMaxReadingText]{};
};

namespace detail {

inline bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

inline std::uint32_t mix(std::uint32_t hash, unsigned char c) noexcept {
    return (hash ^ c) * 16777619u;
}

inline bool starts_with(const char* text, const char* prefix) noexcept {
    for (; *prefix; ++text, ++prefix)
        if (*text != *prefix)
            return false;
    return true;
}

/* End of a number: digits with an optional fraction. */
inline const char* skip_number(const char* p) noexcept {
    while (is_digit(*p))
        ++p;
    if (*p == '.' && is_digit(p[1])) {
        ++p;
        while (is_digit(*p))
            ++p;
    }
    return p;
}

inline bool at_boundary(char c) noexcept {
    return c == '\0' || c == ' ' || c == '|' || c == '/';
}

/* Integer digits a reading can have, from the unit that follows it. */
inline int capacity_for_unit(const char* unit, int plain_capacity, int percent_capacity) noexcept {
    if (starts_with(unit, "MHz"))
        return 4;
    if (starts_with(unit, "MB"))
        return 5;
    /* Only digits that really occur in play are reserved. A frametime of 100 ms
     * or more is a loading screen, and 100 degrees is an emergency; reserving a
     * third digit for them would leave every normal reading a digit too wide.
     * Such a value still gets the room it needs, it just is not pre-reserved. */
    if (starts_with(unit, "ms"))
        return 2;
    if (unit[0] == '%')
        return percent_capacity;
    if (unit[0] == 'C' && at_boundary(unit[1]))
        return 2;
    if (unit[0] == 'W' && at_boundary(unit[1]))
        return 3;
    if (unit[0] == 'G' && at_boundary(unit[1]))
        return 2;
    return plain_capacity;   /* frame rates and other numbers without a unit */
}

}  // namespace detail

/*
 * `plain_capacity` is how many digits a number without a unit (a frame rate)
 * reserves, `percent_capacity` the same for a percentage. The compact and classic
 * text layouts pass 2 for both, because that is what those fields show in play
 * and a third digit would sit as a visible gap in front of every separator.
 * Reaching 100 then moves its own row once instead of being pre-reserved.
 */
inline ReadingShape analyze_reading(
    const char* text, int plain_capacity = 3, int percent_capacity = 3) noexcept {
    ReadingShape shape;
    std::uint32_t shape_hash = 2166136261u;
    std::uint32_t template_hash = 2166136261u;
    std::size_t out = 0;
    const auto emit = [&](char c) {
        template_hash = detail::mix(template_hash, static_cast<unsigned char>(c));
        if (out + 1 < kMaxReadingText)
            shape.padded[out++] = c;
    };

    const char* p = text ? text : "";
    while (*p) {
        if (!detail::is_digit(*p)) {
            shape_hash = detail::mix(shape_hash, static_cast<unsigned char>(*p));
            emit(*p);
            ++p;
            continue;
        }

        const char* start = p;
        const char* int_end = p;
        while (detail::is_digit(*int_end))
            ++int_end;
        const char* end = detail::skip_number(start);
        const int integer_digits = static_cast<int>(int_end - start);

        /* Digits that belong to a label ("M.2", "1%L") never change. */
        const bool label =
            (start - text >= 2 && start[-1] == '.' && start[-2] == 'M') ||
            (end[0] == '%' && end[1] == 'L');

        int capacity = integer_digits;
        if (!label) {
            const char* unit = end;
            /* "8420/16384MB": both numbers share the unit after the second. */
            if (*unit == '/' && detail::is_digit(unit[1]))
                unit = detail::skip_number(unit + 1);
            capacity = detail::capacity_for_unit(unit, plain_capacity, percent_capacity);
            if (capacity < integer_digits)
                capacity = integer_digits;
        }
        for (int k = integer_digits; k < capacity; ++k) {
            emit('0');
            ++shape.extra_digits;
        }
        for (const char* q = start; q < end; ++q) {
            const char c = detail::is_digit(*q) ? '0' : *q;
            shape_hash = detail::mix(shape_hash, static_cast<unsigned char>(c));
            emit(c);
        }
        p = end;
    }
    shape.padded[out] = '\0';
    shape.shape_hash = shape_hash;
    shape.template_hash = template_hash;
    return shape;
}

/*
 * Widths found so far, by key (a template and a font size). A key is written
 * once and never changed, so a slot cannot drift. Fixed size; if it ever fills
 * up it is cleared and relearned.
 */
template <std::size_t Count>
class SlotTable {
public:
    void clear() noexcept {
        for (Entry& e : entries_)
            e = Entry{};
        used_ = 0;
    }

    float get(std::uint32_t key) const noexcept {
        std::size_t i = key % Count;
        for (std::size_t n = 0; n < Count; ++n, i = (i + 1) % Count) {
            if (!entries_[i].used)
                return 0.0f;
            if (entries_[i].key == key)
                return entries_[i].width;
        }
        return 0.0f;
    }

    void set(std::uint32_t key, float width) noexcept {
        if (used_ * 4 >= Count * 3)
            clear();
        std::size_t i = key % Count;
        for (std::size_t n = 0; n < Count; ++n, i = (i + 1) % Count) {
            if (!entries_[i].used) {
                entries_[i] = Entry{key, width, true};
                ++used_;
                return;
            }
            if (entries_[i].key == key)
                return;   /* never rewritten */
        }
    }

private:
    struct Entry {
        std::uint32_t key{};
        float width{};
        bool used{};
    };
    std::array<Entry, Count> entries_{};
    std::size_t used_{};
};

}  // namespace prefbar

#endif /* PREFBAR_READING_SLOTS_HPP */
