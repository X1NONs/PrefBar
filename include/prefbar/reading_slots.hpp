/*
 * PrefBar - fixed room for readings
 * Copyright (C) 2026 X1NONs
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * A reading such as "CPU: 45%" changes width when it gains or loses a digit, or
 * swaps one digit for a wider one. The renderer reserves a slot as wide as its
 * worst case for the grid and PC columns and for compact/classic wrap and
 * font-fit decisions; compact/classic text itself flows at its real width. The
 * worst case is a property of the text's shape (its unit and how many digits
 * that unit can have), never of what the reading showed earlier, so there is no
 * learning period and nothing to forget.
 *
 * The PS5 UI font does not draw digits at one width ("3200MHz" is about 5% wider
 * than "2230MHz"), so the worst case is built from the widest real digit. The
 * advance of every digit is measured once from the console's own font (see
 * `worst_case_width`); the rough tables below only stand in until then.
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
    /* Digits that belong to the reading itself (not to a label such as "M.2"), and
     * the sum of their real advances when a table of them was given. */
    int reading_digits{};
    float reading_digit_em{};
};

namespace detail {

inline bool is_digit(char c) noexcept { return c >= '0' && c <= '9'; }

/* True when two readings differ only in their digits (and how many there are). */
inline bool same_non_digits(const char* a, const char* b) noexcept {
    while (*a || *b) {
        while (*a && is_digit(*a))
            ++a;
        while (*b && is_digit(*b))
            ++b;
        if (*a != *b)
            return false;
        if (*a) {
            ++a;
            ++b;
        }
    }
    return true;
}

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
inline int capacity_for_unit(
    const char* unit, int plain_capacity, int percent_capacity) noexcept {
    if (starts_with(unit, "MHz"))
        return 4;
    if (starts_with(unit, "MB"))
        return 5;
    /* Only digits that really occur in play are reserved. A frametime of 100 ms
     * or more is a loading screen, and 100 degrees is an emergency; reserving a
     * third digit for them would leave every normal reading a digit too wide.
     * Such a value still gets the room it needs, it just is not pre-reserved.
     * Compact/Classic reserve two digits for percentages, grid/PC three. */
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

inline ReadingShape analyze_reading(
    const char* text, int plain_capacity = 3, int percent_capacity = 3,
    const float* digit_advance_em = nullptr) noexcept {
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
            if (detail::is_digit(*q) && !label) {
                ++shape.reading_digits;
                if (digit_advance_em)
                    shape.reading_digit_em += digit_advance_em[*q - '0'];
            }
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
 * Advance of each digit as a fraction of the font size, measured from the
 * console's own font. Only the widest one is needed for the worst case.
 */
struct DigitAdvances {
    float em[10]{};
    float max_em{};
    bool ready{};

    void finish() noexcept {
        max_em = 0.0f;
        ready = true;
        for (float v : em) {
            if (!(v > 0.2f && v < 1.2f))   /* not a sane digit advance */
                ready = false;
            if (v > max_em)
                max_em = v;
        }
    }
};

/*
 * Width of a reading's worst case, from one real measurement of `text`: every
 * digit of the reading becomes the widest digit and the text is padded to the
 * digit count its unit can reach. Digits that belong to a label stay as they are.
 * The result is the same whichever value the measured text showed, so a slot made
 * from it cannot drift when digits change.
 */
inline float worst_case_width(
    float measured_px,
    const char* text,
    float font_px,
    const DigitAdvances& digits,
    int plain_capacity = 3,
    int percent_capacity = 3) noexcept {

    const ReadingShape shape =
        analyze_reading(text, plain_capacity, percent_capacity, digits.em);
    return measured_px - shape.reading_digit_em * font_px +
           static_cast<float>(shape.reading_digits + shape.extra_digits) *
               digits.max_em * font_px;
}

/*
 * Width of the text as it is drawn now: measured digit advances where they are
 * known, the rough model for everything else. Used to right-align a value while
 * Label.Width still describes the previous text.
 */
inline float estimate_text_width(
    const char* text, float font_px, const DigitAdvances& digits) noexcept {
    if (!text)
        return 0.0f;
    float em = 0.0f;
    for (const char* p = text; *p; ++p) {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (c >= '0' && c <= '9' && digits.ready)
            em += digits.em[c - '0'];
        else
            em += glyph_advance_em(c);
    }
    return em * font_px;
}

/*
 * Recover the width of `to_text` from a measurement of `from_text`. Within one
 * field only the digits change, so the measured width minus the old digits plus
 * the new ones is exact; anything else falls back to the estimate.
 */
inline float retarget_measured_width(
    float measured_px,
    const char* from_text,
    const char* to_text,
    float font_px,
    const DigitAdvances& digits,
    int plain_capacity = 3,
    int percent_capacity = 3) noexcept {

    if (!to_text)
        return 0.0f;
    if (!from_text || !digits.ready ||
        !detail::same_non_digits(from_text, to_text))
        return estimate_text_width(to_text, font_px, digits);
    const ReadingShape from = analyze_reading(
        from_text, plain_capacity, percent_capacity, digits.em);
    const ReadingShape to = analyze_reading(
        to_text, plain_capacity, percent_capacity, digits.em);
    const float width = measured_px - from.reading_digit_em * font_px +
                        to.reading_digit_em * font_px;
    return width > 0.0f ? width : estimate_text_width(to_text, font_px, digits);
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
