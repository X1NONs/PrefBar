/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 * Adapted from OnionHEN Mod's GFX10 context-shadow decoder and render picker:
 * https://github.com/windystrife/onionhen-mod
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace prefbar::ctx_shadow {
constexpr uint64_t kShadowVa = 0xFE0008000ULL;
constexpr uint32_t kRegDbDepthSizeXy = 0x007;
constexpr uint32_t kRegDbZInfo = 0x010;
constexpr uint32_t kRegScreenScissorTl = 0x00C;
constexpr uint32_t kRegScreenScissorBr = 0x00D;
constexpr uint32_t kRegVportScissor0Tl = 0x094;
constexpr uint32_t kRegVportScissor0Br = 0x095;
constexpr uint32_t kRegVportXscale = 0x10F;
constexpr uint32_t kShadowDwords = kRegVportXscale + 6;

struct Sample {
    bool valid = false;
    bool depth = false;
    uint16_t w = 0;
    uint16_t h = 0;
};

inline float as_float(uint32_t value) {
    float result = 0.0f;
    std::memcpy(&result, &value, sizeof(result));
    return result;
}

inline Sample decode(const uint32_t* ctx, size_t n_dwords) {
    Sample sample;
    if (ctx == nullptr || n_dwords < kShadowDwords)
        return sample;

    const float xs = as_float(ctx[kRegVportXscale]);
    const float xo = as_float(ctx[kRegVportXscale + 1]);
    const float ys = as_float(ctx[kRegVportXscale + 2]);
    const float yo = as_float(ctx[kRegVportXscale + 3]);
    if (!(xs >= 64.f && xs <= 4096.f) || !(yo >= 64.f && yo <= 4096.f))
        return sample;
    if (std::fabs(xo - xs) > 0.5f || std::fabs(std::fabs(ys) - yo) > 0.5f)
        return sample;

    const uint32_t w = static_cast<uint32_t>(2.f * xs + 0.5f);
    const uint32_t h = static_cast<uint32_t>(2.f * yo + 0.5f);
    if (w == 0 || h == 0 || w > UINT16_MAX || h > UINT16_MAX)
        return sample;

    const uint32_t screen_br = ctx[kRegScreenScissorBr];
    const bool screen_ok = ctx[kRegScreenScissorTl] == 0 &&
                           (screen_br & 0xFFFFu) == w &&
                           (screen_br >> 16) == h;
    const uint32_t viewport_br = ctx[kRegVportScissor0Br];
    const bool viewport_ok =
        (ctx[kRegVportScissor0Tl] & 0x7FFF7FFFu) == 0 &&
        (viewport_br & 0x7FFFu) == w &&
        ((viewport_br >> 16) & 0x7FFFu) == h;
    if (!screen_ok && !viewport_ok)
        return sample;

    sample.valid = true;
    sample.w = static_cast<uint16_t>(w);
    sample.h = static_cast<uint16_t>(h);
    const uint32_t depth_xy = ctx[kRegDbDepthSizeXy];
    sample.depth = (ctx[kRegDbZInfo] & 3u) != 0 &&
                   (depth_xy & 0x3FFFu) + 1u == w &&
                   ((depth_xy >> 16) & 0x3FFFu) + 1u == h;
    return sample;
}

struct Candidate {
    uint16_t w = 0;
    uint16_t h = 0;
    uint32_t hits = 0;
    bool depth = false;
    uint64_t last_ns = 0;
};

inline bool same_aspect(uint32_t w, uint32_t h, uint32_t aw, uint32_t ah) {
    const int64_t a = static_cast<int64_t>(w) * ah;
    const int64_t b = static_cast<int64_t>(h) * aw;
    const int64_t d = a > b ? a - b : b - a;
    return d * 50 <= b;
}

class Window {
public:
    static constexpr size_t kMax = 16;
    static constexpr uint32_t kMinHits = 2;
    explicit Window(uint64_t span_ns) : span_ns_(span_ns) {}

    void clear() { n_ = 0; }
    size_t size() const { return n_; }
    const Candidate& at(size_t index) const { return c_[index]; }

    void add(const Sample& sample, uint64_t now_ns) {
        if (!sample.valid)
            return;
        expire(now_ns);
        for (size_t i = 0; i < n_; ++i) {
            if (c_[i].w == sample.w && c_[i].h == sample.h) {
                ++c_[i].hits;
                c_[i].depth = c_[i].depth || sample.depth;
                c_[i].last_ns = now_ns;
                return;
            }
        }
        size_t slot = n_;
        if (n_ == kMax) {
            slot = 0;
            for (size_t i = 1; i < n_; ++i)
                if (c_[i].last_ns < c_[slot].last_ns)
                    slot = i;
        } else {
            ++n_;
        }
        c_[slot] = Candidate{sample.w, sample.h, 1u, sample.depth, now_ns};
    }

    bool pick_scene(uint16_t output_w, uint16_t output_h, uint64_t now_ns,
                    uint16_t* width, uint16_t* height) const {
        if (!width || !height)
            return false;
        const Candidate* best = nullptr;
        for (size_t i = 0; i < n_; ++i) {
            const Candidate& candidate = c_[i];
            if (!scene_pass(candidate, output_w, output_h, now_ns))
                continue;
            if (output_w && output_h &&
                candidate.w >= output_w && candidate.h >= output_h)
                continue;
            if (!best || static_cast<uint32_t>(candidate.w) * candidate.h >
                         static_cast<uint32_t>(best->w) * best->h)
                best = &candidate;
        }
        if (!best)
            return false;
        *width = best->w;
        *height = best->h;
        return true;
    }

    bool has_native(uint16_t output_w, uint16_t output_h, uint64_t now_ns) const {
        if (!output_w || !output_h)
            return false;
        for (size_t i = 0; i < n_; ++i) {
            const Candidate& candidate = c_[i];
            if (candidate.w == output_w && candidate.h == output_h &&
                scene_pass(candidate, output_w, output_h, now_ns))
                return true;
        }
        return false;
    }

private:
    bool scene_pass(const Candidate& candidate, uint16_t output_w,
                    uint16_t output_h, uint64_t now_ns) const {
        if (!candidate.depth || candidate.hits < kMinHits ||
            candidate.last_ns + span_ns_ < now_ns)
            return false;
        const bool have_output = output_w && output_h;
        if (!same_aspect(candidate.w, candidate.h,
                         have_output ? output_w : 16u,
                         have_output ? output_h : 9u))
            return false;
        return !have_output ||
               (candidate.w <= output_w && candidate.h <= output_h);
    }

    void expire(uint64_t now_ns) {
        size_t kept = 0;
        for (size_t i = 0; i < n_; ++i)
            if (c_[i].last_ns + span_ns_ >= now_ns)
                c_[kept++] = c_[i];
        n_ = kept;
    }

    uint64_t span_ns_;
    Candidate c_[kMax]{};
    size_t n_ = 0;
};

class Tracker {
public:
    Tracker(uint64_t span_ns, uint64_t hold_ns)
        : win_(span_ns), hold_ns_(hold_ns) {}
    const Window& window() const { return win_; }
    bool holding() const { return held_; }

    void add(const Sample& sample, uint64_t now_ns) {
        win_.add(sample, now_ns);
        if (held_ && sample.valid && sample.depth &&
            sample.w == w_ && sample.h == h_)
            seen_ns_ = now_ns;
    }

    bool pick(uint16_t output_w, uint16_t output_h, uint64_t now_ns,
              uint16_t* width, uint16_t* height) {
        if (!width || !height)
            return false;
        uint16_t scene_w = 0, scene_h = 0;
        if (win_.pick_scene(output_w, output_h, now_ns, &scene_w, &scene_h)) {
            const uint32_t area = static_cast<uint32_t>(scene_w) * scene_h;
            const uint32_t held_area = static_cast<uint32_t>(w_) * h_;
            const bool take = !held_ || area > held_area ||
                (area < held_area && seen_ns_ + hold_ns_ < now_ns);
            if (take) {
                held_ = true;
                w_ = scene_w;
                h_ = scene_h;
                seen_ns_ = now_ns;
            }
        }
        if (held_) {
            *width = w_;
            *height = h_;
            return true;
        }
        if (win_.has_native(output_w, output_h, now_ns)) {
            *width = output_w;
            *height = output_h;
            return true;
        }
        return false;
    }

private:
    Window win_;
    uint64_t hold_ns_;
    bool held_ = false;
    uint16_t w_ = 0;
    uint16_t h_ = 0;
    uint64_t seen_ns_ = 0;
};

} // namespace prefbar::ctx_shadow
