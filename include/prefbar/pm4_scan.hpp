/* Copyright (C) 2026 OnionHEN Mod contributors — GPL-3.0-or-later.
 *
 * Read-only PM4 command-stream scanner for the internal-render-resolution
 * (RENDER) overlay field.
 *
 * It never touches the GPU: it only parses dwords the caller copies out of a
 * submitted DCB (and the indirect buffers it chains to), the same bytes the
 * command processor would consume. From the viewport-scale and screen-scissor
 * context registers in effect at each draw it recovers the 3D render extent
 * (before any upscale), the figure Digital Foundry counts by hand.
 *
 * Everything the console-specific numbers depend on — the register offsets, the
 * type-3 opcode set — is a constant here and confirmed against libSceAgc's
 * command-buffer builder, but the result is only trustworthy once calibrated on
 * hardware, so the daemon logs the raw votes and histogram on the first scan.
 *
 * Header-only so the daemon and the host test share one implementation; the
 * reader is a template so a host test can serve a synthetic stream from memory.
 */
#pragma once

#ifdef __cplusplus
extern "C++" {

#include <cstdint>
#include <cstdlib>
#include <vector>

namespace prefbar::pm4 {

/* ---- PM4 encoding ------------------------------------------------------- */

inline constexpr uint32_t kTypeShift = 30;
inline constexpr uint32_t kType3 = 3u;
inline constexpr uint32_t kType2 = 2u; /* single-dword filler */

inline constexpr uint32_t type3_opcode(uint32_t header) {
  return (header >> 8) & 0xFFu;
}
inline constexpr uint32_t type3_count(uint32_t header) {
  return (header >> 16) & 0x3FFFu; /* bodies = count + 1 dwords */
}
inline constexpr uint32_t packet_type(uint32_t header) {
  return header >> kTypeShift;
}

/* type-3 opcodes we care about */
inline constexpr uint32_t kOpNop = 0x10;
inline constexpr uint32_t kOpSetContextReg = 0x69;
inline constexpr uint32_t kOpIndirectBuffer = 0x3F;
inline constexpr uint32_t kOpIndirectBufferConst = 0x33;

/* Draw-initiator opcodes (any one of these consumes the current state).
 *
 * The set is the one settled on the 2026-12-03 GTA VI dumps
 * (BAO-CAO-PERF-STATS.md §2) and shared with onion/pm4_count.h. 0x26
 * INDEX_BASE, 0x2F NUM_INSTANCES, 0x34 STRMOUT_BUFFER_UPDATE and 0x36
 * DRAW_PREAMBLE are state packets, not draws: an earlier version of this list
 * mislabelled 0x2F and 0x34, which on ib4 would have added 58 phantom draws. */
inline constexpr bool is_draw_opcode(uint32_t op) {
  switch (op) {
  case 0x24: /* DRAW_INDIRECT */
  case 0x25: /* DRAW_INDEX_INDIRECT */
  case 0x27: /* DRAW_INDEX_2 */
  case 0x2C: /* DRAW_INDIRECT_MULTI */
  case 0x2D: /* DRAW_INDEX_AUTO */
  case 0x30: /* DRAW_INDEX_MULTI_AUTO */
  case 0x35: /* DRAW_INDEX_OFFSET_2 */
  case 0x38: /* DRAW_INDEX_INDIRECT_MULTI */
  case 0x9C: /* DRAW_*_MULTI, count in GPU memory */
  case 0x9D:
    return true;
  default:
    return false;
  }
}

/* ---- context register offsets (SET_CONTEXT_REG REG_OFFSET values) ------- */
/* reg_offset = (register byte address - 0x28000) / 4 */
inline constexpr uint32_t kRegScreenScissorTl = 0x0C; /* PA_SC_SCREEN_SCISSOR_TL */
inline constexpr uint32_t kRegScreenScissorBr = 0x0D; /* PA_SC_SCREEN_SCISSOR_BR */
inline constexpr uint32_t kRegVportXScale = 0x10F;    /* PA_CL_VPORT_XSCALE */
inline constexpr uint32_t kRegVportYScale = 0x111;    /* PA_CL_VPORT_YSCALE */
inline constexpr uint32_t kRegDbZInfo = 0x10;           /* DB_Z_INFO */
inline constexpr uint32_t kRegDbDepthSize = 0x16;       /* DB_DEPTH_SIZE */
inline constexpr uint32_t kDbTileSurfaceEnable = 1u << 29;
inline constexpr uint32_t kDbDepthTileMaxMask = 0x7FFu;
inline constexpr uint32_t kDbDepthHeightTileMaxShift = 11;

/* ---- scan results ------------------------------------------------------- */

struct VoteEntry {
  uint16_t w = 0;
  uint16_t h = 0;
  uint32_t count = 0;
  uint8_t src = 0; /* 1 = screen scissor, 2 = viewport scale */
  uint16_t depth_w = 0;
  uint16_t depth_h = 0;
};

struct DepthVote {
  uint16_t padded_w = 0;
  uint16_t padded_h = 0;
  uint32_t count = 0;
};

struct ScanConfig {
  uint32_t max_dwords = 512u * 1024u; /* total dwords walked across all IBs */
  uint32_t max_ib_depth = 3;          /* INDIRECT_BUFFER nesting */
  uint32_t max_votes = 24;            /* distinct (w,h,src) buckets kept */
  /* Buffers are read one page at a time and cut at the first page that
   * cannot be read, so a size guess that runs past the mapping still leaves
   * the readable prefix (power of two). */
  uint32_t page_bytes = 0x1000u;
};

struct ScanResult {
  bool valid_pm4 = false; /* at least one root buffer parsed as PM4 */
  uint32_t roots_ok = 0;  /* root buffers that parsed as PM4 */
  uint32_t dwords_walked = 0;
  uint32_t draws = 0;
  uint32_t reg_writes = 0;
  uint32_t ib_follows = 0;
  uint32_t ib_chains = 0;    /* INDIRECT_BUFFER with the CHAIN bit */
  uint32_t op_hist[256] = {}; /* type-3 opcode counts (calibration log) */
  std::vector<VoteEntry> votes; /* most voted first after finish() */
  std::vector<DepthVote> depth_votes; /* active PS4 DB_DEPTH_SIZE extents */
};

/* INDIRECT_BUFFER control dword: IB_SIZE[19:0] in dwords, CHAIN at bit 20
 * (the buffer continues there instead of returning, so a chain does not nest). */
inline constexpr uint32_t kIbSizeMask = 0xFFFFFu;
inline constexpr uint32_t kIbChainBit = 1u << 20;

/* One INDIRECT_BUFFER packet found in a ring: dword position and target. */
struct IbRef {
  uint32_t pos = 0;
  uint64_t va = 0;
  uint32_t size = 0; /* dwords */
  bool chain = false;
};

/* Decodes an INDIRECT_BUFFER packet at p (header + 3 body dwords). Accepts
 * opcode 0x3F / 0x33 with count 2, a dword-aligned 48-bit target above the
 * first page and a non-zero size. */
inline bool parse_ib(const uint32_t *p, uint32_t avail, IbRef *out) {
  if (avail < 4)
    return false;
  const uint32_t hdr = p[0];
  if (packet_type(hdr) != kType3 || type3_count(hdr) != 2)
    return false;
  const uint32_t op = type3_opcode(hdr);
  if (op != kOpIndirectBuffer && op != kOpIndirectBufferConst)
    return false;
  if ((p[1] & 3u) != 0 || (p[2] & 0xFFFF0000u) != 0)
    return false;
  const uint64_t va = (static_cast<uint64_t>(p[2]) << 32) | p[1];
  const uint32_t size = p[3] & kIbSizeMask;
  if (va < 0x1000u || size == 0)
    return false;
  out->va = va;
  out->size = size;
  out->chain = (p[3] & kIbChainBit) != 0;
  return true;
}

/* Every INDIRECT_BUFFER packet in a ring snapshot, in position order
 * (at most max entries). */
inline void find_ibs(const uint32_t *buf, uint32_t n, std::vector<IbRef> &out,
                     size_t max) {
  for (uint32_t i = 0; i + 4 <= n && out.size() < max; ++i) {
    IbRef r;
    if (parse_ib(buf + i, n - i, &r)) {
      r.pos = i;
      out.push_back(r);
      i += 3;
    }
  }
}

/* ---- scanner ------------------------------------------------------------ */

namespace detail {

inline uint16_t clamp_u16(int32_t v) {
  if (v < 0)
    return 0;
  if (v > 0xFFFF)
    return 0xFFFF;
  return static_cast<uint16_t>(v);
}

inline uint16_t scale_to_extent(uint32_t raw_float_bits) {
  float f;
  static_assert(sizeof(f) == sizeof(raw_float_bits), "float is 32-bit");
  __builtin_memcpy(&f, &raw_float_bits, sizeof(f));
  if (!(f == f) || f < 0.f)
    f = -f;            /* |scale|; also turns NaN handling into 0 below */
  if (!(f == f))
    return 0;
  const double px = 2.0 * static_cast<double>(f);
  if (px < 1.0 || px > 16384.0)
    return 0;
  return static_cast<uint16_t>(px + 0.5);
}

} // namespace detail

template <typename Reader> class Scanner {
public:
  Scanner(const ScanConfig &cfg, ScanResult &out, Reader read)
      : cfg_(cfg), out_(out), read_(read) {}

  /* Add one submitted DCB. Context registers persist across chained and
   * indirect buffers, and across DCB roots in the same GNM submit. */
  void add_root(uint64_t dcb_va, uint32_t size_dwords) {
    walk(dcb_va, size_dwords, 0, /*root=*/true, registers_);
  }

  void run(uint64_t dcb_va, uint32_t size_dwords) {
    add_root(dcb_va, size_dwords);
    finish();
  }

  void finish() {
    auto sort_votes = [](auto &votes) {
      for (size_t a = 1; a < votes.size(); ++a) {
        auto key = votes[a];
        size_t b = a;
        while (b > 0 && votes[b - 1].count < key.count) {
          votes[b] = votes[b - 1];
          --b;
        }
        votes[b] = key;
      }
    };
    sort_votes(out_.votes);
    sort_votes(out_.depth_votes);
  }

private:
  struct RegisterState {
    bool have_vp_x = false;
    bool have_vp_y = false;
    uint32_t vp_x_bits = 0;
    uint32_t vp_y_bits = 0;
    bool have_scissor = false;
    uint16_t sc_w = 0;
    uint16_t sc_h = 0;
    bool have_db_z_info = false;
    bool have_db_depth_size = false;
    uint32_t db_z_info = 0;
    uint32_t db_depth_size = 0;
  };

  bool depth_extent(const RegisterState &state, uint16_t *width,
                    uint16_t *height) const {
    if (!width || !height || !state.have_db_z_info ||
        !state.have_db_depth_size ||
        (state.db_z_info & kDbTileSurfaceEnable) == 0)
      return false;

    const uint32_t padded_w =
        ((state.db_depth_size & kDbDepthTileMaxMask) + 1u) * 8u;
    const uint32_t padded_h =
        (((state.db_depth_size >> kDbDepthHeightTileMaxShift) &
          kDbDepthTileMaxMask) + 1u) * 8u;
    if (padded_w == 0 || padded_h == 0 ||
        padded_w > 16384u || padded_h > 16384u)
      return false;

    *width = static_cast<uint16_t>(padded_w);
    *height = static_cast<uint16_t>(padded_h);
    return true;
  }

  void record_vote(uint16_t w, uint16_t h, uint8_t src,
                   const RegisterState &state) {
    if (w == 0 || h == 0)
      return;

    uint16_t depth_w = 0, depth_h = 0;
    (void)depth_extent(state, &depth_w, &depth_h);

    for (auto &v : out_.votes) {
      if (v.w == w && v.h == h && v.src == src &&
          v.depth_w == depth_w && v.depth_h == depth_h) {
        ++v.count;
        return;
      }
    }
    if (out_.votes.size() < cfg_.max_votes)
      out_.votes.push_back(VoteEntry{w, h, 1u, src, depth_w, depth_h});
  }

  void record_depth_vote(const RegisterState &state) {
    uint16_t padded_w = 0, padded_h = 0;
    if (!depth_extent(state, &padded_w, &padded_h))
      return;
    for (auto &v : out_.depth_votes) {
      if (v.padded_w == padded_w && v.padded_h == padded_h) {
        ++v.count;
        return;
      }
    }
    if (out_.depth_votes.size() < cfg_.max_votes)
      out_.depth_votes.push_back(DepthVote{padded_w, padded_h, 1u});
  }

  uint32_t read_prefix(uint64_t va, uint32_t *out, uint32_t n) {
    const uint64_t page = cfg_.page_bytes ? cfg_.page_bytes : 0x1000u;
    uint32_t got = 0;
    while (got < n) {
      const uint64_t cur = va + static_cast<uint64_t>(got) * 4u;
      uint64_t chunk = (page - (cur & (page - 1))) / 4u;
      if (chunk == 0)
        chunk = 1;
      if (chunk > n - got)
        chunk = n - got;
      if (!read_(cur, out + got, static_cast<uint32_t>(chunk)))
        break;
      got += static_cast<uint32_t>(chunk);
    }
    return got;
  }

  bool looks_like_pm4(const uint32_t *p, uint32_t n) const {
    uint32_t i = 0, seen = 0;
    while (i < n && seen < 8) {
      const uint32_t hdr = p[i];
      const uint32_t t = packet_type(hdr);
      if (t == kType3) {
        const uint32_t len = type3_count(hdr) + 2;
        if (len == 0 || i + len > n + 64)
          return false;
        i += len;
        ++seen;
      } else if (t == kType2) {
        ++i;
      } else {
        return false;
      }
    }
    return seen >= 2;
  }

  void walk(uint64_t va, uint32_t size_dwords, uint32_t depth, bool root,
            RegisterState &state) {
    if (depth > cfg_.max_ib_depth)
      return;

    std::vector<uint32_t> buf;
    while (va != 0 && size_dwords != 0) {
      if (out_.dwords_walked >= cfg_.max_dwords)
        return;
      uint32_t budget = cfg_.max_dwords - out_.dwords_walked;
      if (size_dwords > budget)
        size_dwords = budget;

      buf.resize(size_dwords);
      size_dwords = read_prefix(va, buf.data(), size_dwords);
      if (size_dwords == 0)
        return;

      if (root) {
        root = false;
        if (!looks_like_pm4(buf.data(), size_dwords))
          return;
        out_.valid_pm4 = true;
        ++out_.roots_ok;
      }

      uint64_t chain_va = 0;
      uint32_t chain_size = 0;
      uint32_t i = 0;
      while (i < size_dwords) {
        if (out_.dwords_walked >= cfg_.max_dwords)
          return;
        const uint32_t hdr = buf[i];
        const uint32_t t = packet_type(hdr);
        if (t != kType3) {
          ++i;
          ++out_.dwords_walked;
          continue;
        }
        const uint32_t op = type3_opcode(hdr);
        const uint32_t nbody = type3_count(hdr) + 1;
        const uint32_t body = i + 1;
        if (body + nbody > size_dwords)
          break;
        out_.dwords_walked += nbody + 1;
        ++out_.op_hist[op];

        if (op == kOpSetContextReg && nbody >= 2) {
          const uint32_t base = buf[body] & 0xFFFFu;
          for (uint32_t k = 1; k < nbody; ++k) {
            const uint32_t reg = base + (k - 1);
            const uint32_t val = buf[body + k];
            if (reg == kRegVportXScale) {
              state.vp_x_bits = val;
              state.have_vp_x = true;
            } else if (reg == kRegVportYScale) {
              state.vp_y_bits = val;
              state.have_vp_y = true;
            } else if (reg == kRegScreenScissorBr) {
              const int32_t brx = static_cast<int32_t>(val & 0xFFFFu);
              const int32_t bry = static_cast<int32_t>((val >> 16) & 0xFFFFu);
              state.sc_w = detail::clamp_u16(brx);
              state.sc_h = detail::clamp_u16(bry);
              state.have_scissor = (state.sc_w > 0 && state.sc_h > 0);
            } else if (reg == kRegDbZInfo) {
              state.db_z_info = val;
              state.have_db_z_info = true;
            } else if (reg == kRegDbDepthSize) {
              state.db_depth_size = val;
              state.have_db_depth_size = true;
            }
          }
          ++out_.reg_writes;
        } else if ((op == kOpIndirectBuffer || op == kOpIndirectBufferConst) &&
                   nbody >= 3) {
          const uint64_t ib_lo = buf[body];
          const uint64_t ib_hi = buf[body + 1] & 0xFFFFu;
          const uint64_t ib_va = (ib_hi << 32) | ib_lo;
          const uint32_t ctrl = buf[body + 2];
          const uint32_t ib_size = ctrl & kIbSizeMask;
          if ((ctrl & kIbChainBit) != 0) {
            ++out_.ib_chains;
            chain_va = ib_va;
            chain_size = ib_size;
            break;
          }
          ++out_.ib_follows;
          walk(ib_va, ib_size, depth + 1, /*root=*/false, state);
        } else if (is_draw_opcode(op)) {
          ++out_.draws;
          if (state.have_scissor)
            record_vote(state.sc_w, state.sc_h, /*src=*/1, state);
          if (state.have_vp_x && state.have_vp_y) {
            const uint16_t w = detail::scale_to_extent(state.vp_x_bits);
            const uint16_t h = detail::scale_to_extent(state.vp_y_bits);
            record_vote(w, h, /*src=*/2, state);
          }
          record_depth_vote(state);
        }

        i = body + nbody;
      }
      if (chain_va == va)
        return;
      va = chain_va;
      size_dwords = chain_size;
    }
  }

  const ScanConfig &cfg_;
  ScanResult &out_;
  Reader read_;
  RegisterState registers_{};
};

template <typename Reader>
inline void scan(uint64_t dcb_va, uint32_t size_dwords, const ScanConfig &cfg,
                 ScanResult &out, Reader read) {
  Scanner<Reader> s(cfg, out, read);
  s.run(dcb_va, size_dwords);
}

/* Pick the render mode from the votes: prefer the most-voted screen-scissor
 * size whose aspect matches the output within tol and whose width does not
 * exceed the output width; fall back to viewport-scale votes, then to the most
 * voted of any kind. Returns false if nothing plausible was seen. */
inline bool pick_mode(const ScanResult &res, uint32_t out_w, uint32_t out_h,
                      uint16_t *w, uint16_t *h) {
  if (!w || !h || res.votes.empty())
    return false;
  const double out_aspect =
      (out_w > 0 && out_h > 0) ? static_cast<double>(out_w) / out_h : 0.0;
  auto aspect_ok = [&](const VoteEntry &v) {
    if (out_aspect <= 0.0)
      return true;
    const double a = static_cast<double>(v.w) / v.h;
    const double d = a > out_aspect ? a - out_aspect : out_aspect - a;
    return d <= out_aspect * 0.06;
  };
  auto width_ok = [&](const VoteEntry &v) {
    return out_w == 0 || v.w <= out_w + 8;
  };
  for (uint8_t src : {uint8_t{1}, uint8_t{2}}) {
    for (const auto &v : res.votes) { /* already sorted by count desc */
      if (v.src == src && aspect_ok(v) && width_ok(v)) {
        *w = v.w;
        *h = v.h;
        return true;
      }
    }
  }
  *w = res.votes.front().w;
  *h = res.votes.front().h;
  return true;
}

/* Select a render vote only when its own draw had an active depth
 * surface with matching padded dimensions. The depth extent is stored in
 * 8-pixel tiles, so it may exceed the unpadded scene extent by 0..7 pixels. */
inline bool pick_depth_mode(const ScanResult &res, uint16_t *w, uint16_t *h) {
  if (!w || !h || res.votes.empty() || res.depth_votes.empty())
    return false;

  for (uint8_t src : {uint8_t{1}, uint8_t{2}}) {
    for (const auto &vote : res.votes) {
      if (vote.src != src || vote.depth_w < vote.w ||
          vote.depth_h < vote.h)
        continue;
      const uint32_t depth_pad_w =
          static_cast<uint32_t>(vote.depth_w) -
          static_cast<uint32_t>(vote.w);
      const uint32_t depth_pad_h =
          static_cast<uint32_t>(vote.depth_h) -
          static_cast<uint32_t>(vote.h);
      if (depth_pad_w <= 7u && depth_pad_h <= 7u) {
        *w = vote.w;
        *h = vote.h;
        return true;
      }
    }
  }
  return false;
}

} // namespace prefbar::pm4

} // extern "C++"
#endif
