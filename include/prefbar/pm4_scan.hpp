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
inline constexpr uint32_t kRegCbColor0Info = 0x31C;     /* CB_COLOR0_INFO */
inline constexpr uint32_t kDbZFormatMask = 0x3u;        /* FORMAT[1:0], 0 = invalid */
inline constexpr uint32_t kDbZFormat32Float = 0x3u;     /* V_028040_Z_32_FLOAT */
inline constexpr uint32_t kDbTileSurfaceEnable = 1u << 29;
inline constexpr uint32_t kCbColorFormatMask = 0x7Cu; /* FORMAT[6:2], 0 = invalid */
inline constexpr uint32_t kDbDepthTileMaxMask = 0x7FFu;
inline constexpr uint32_t kDbDepthHeightTileMaxShift = 11;
/* DB_DEPTH_SIZE describes the allocated depth surface, which engines commonly
 * align up to a 256-pixel boundary. The drawable extent (scissor/viewport) can
 * therefore be up to one alignment step smaller than the depth target. */
inline constexpr uint32_t kDepthAlignmentSlack = 256u;
/* PA_SC_SCREEN_SCISSOR_BR is the exclusive bottom-right corner: a scissor set
 * to (0,0)-(1920,1080) covers x in [0,1920), y in [0,1080). The GNM builder
 * (sceGnmDrawCmdSetScreenScissor) likewise accepts right/bottom up to 16384,
 * one past the largest 16384-pixel extent. Both corners are signed 16-bit
 * fields; left/top may be negative for off-screen windows. */

/* ---- scan results ------------------------------------------------------- */

struct VoteEntry {
  uint16_t w = 0;
  uint16_t h = 0;
  uint32_t count = 0;
  uint8_t src = 0; /* 1 = screen scissor, 2 = viewport scale */
  uint16_t depth_w = 0;
  uint16_t depth_h = 0;
  bool color = false; /* a valid CB_COLOR0 target was bound at the draw */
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
  uint32_t roots_rejected = 0; /* roots with no plausible PM4 start */
  uint32_t roots_resynced = 0; /* roots that needed a type-3 prefix skip */
  uint32_t dwords_walked = 0;
  uint32_t draws = 0;
  uint32_t reg_writes = 0;
  uint32_t ib_follows = 0;
  uint32_t ib_chains = 0;    /* INDIRECT_BUFFER with the CHAIN bit */
  uint32_t scissor_draws = 0; /* draws with a usable TL/BR scissor extent */
  uint32_t vport_draws = 0;   /* draws with usable viewport X/Y scales */
  uint32_t depth_draws = 0;   /* draws with an active depth surface */
  uint32_t color_draws = 0;   /* draws with a valid color target bound */
  uint32_t db_z_writes = 0;   /* DB_Z_INFO context-register writes */
  uint32_t db_depth_size_writes = 0; /* DB_DEPTH_SIZE writes */
  /* Register values in effect at the most recent draw. Lets diagnostics show
   * whether depth was disabled (format 0) or simply not programmed yet. */
  uint32_t last_draw_db_z_info = 0;
  uint32_t last_draw_db_depth_size = 0;
  /* True once CB_COLOR0_INFO has been written at any point. When false the
   * stream never exposed color-target state (for example because the state was
   * set before the hook was installed), so selection must not require it. */
  bool color_state_seen = false;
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

/* Signed 16-bit register field (screen-scissor corners are signed). */
inline int32_t sext16(uint32_t value) {
  const uint32_t field = value & 0xFFFFu;
  return (field & 0x8000u) ? static_cast<int32_t>(field) - 0x10000
                           : static_cast<int32_t>(field);
}

/* Exclusive BR corner minus TL corner. Returns false for empty, inverted or
 * implausibly large extents so an incomplete register snapshot cannot vote. */
inline bool scissor_extent(int32_t tl_x, int32_t tl_y, int32_t br_x,
                           int32_t br_y, uint16_t *w, uint16_t *h) {
  const int32_t extent_w = br_x - tl_x;
  const int32_t extent_h = br_y - tl_y;
  if (!w || !h || extent_w <= 0 || extent_h <= 0 || extent_w > 16384 ||
      extent_h > 16384)
    return false;
  *w = static_cast<uint16_t>(extent_w);
  *h = static_cast<uint16_t>(extent_h);
  return true;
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
    bool have_scissor_tl = false;
    int32_t sc_tl_x = 0;
    int32_t sc_tl_y = 0;
    bool have_scissor_br = false;
    int32_t sc_br_x = 0;
    int32_t sc_br_y = 0;
    bool have_color_info = false;
    uint32_t color_info = 0;
    bool have_db_z_info = false;
    bool have_db_depth_size = false;
    uint32_t db_z_info = 0;
    uint32_t db_depth_size = 0;
  };

  /* TL defaults to (0,0): that is the context-reset value, and a game that
   * only programs BR still means an origin-0 scissor. */
  bool scissor_extent(const RegisterState &state, uint16_t *width,
                      uint16_t *height) const {
    if (!state.have_scissor_br)
      return false;
    return detail::scissor_extent(state.have_scissor_tl ? state.sc_tl_x : 0,
                                  state.have_scissor_tl ? state.sc_tl_y : 0,
                                  state.sc_br_x, state.sc_br_y, width, height);
  }

  bool color_target_active(const RegisterState &state) const {
    return state.have_color_info &&
           (state.color_info & kCbColorFormatMask) != 0;
  }

  bool depth_extent(const RegisterState &state, uint16_t *width,
                    uint16_t *height) const {
    if (!width || !height || !state.have_db_z_info ||
        !state.have_db_depth_size ||
        (state.db_z_info & kDbZFormatMask) == 0)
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
                   const RegisterState &state, bool color) {
    if (w == 0 || h == 0)
      return;

    uint16_t depth_w = 0, depth_h = 0;
    (void)depth_extent(state, &depth_w, &depth_h);

    for (auto &v : out_.votes) {
      if (v.w == w && v.h == h && v.src == src &&
          v.depth_w == depth_w && v.depth_h == depth_h &&
          v.color == color) {
        ++v.count;
        return;
      }
    }
    if (out_.votes.size() < cfg_.max_votes)
      out_.votes.push_back(VoteEntry{w, h, 1u, src, depth_w, depth_h, color});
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

  /* Some GNM DCBs begin with type-0/type-1 prefix packets before the first
   * type-3 command. Search a bounded prefix for a plausible PM4 start instead
   * of discarding the whole root. Returns UINT32_MAX when none is found. */
  uint32_t find_pm4_start(uint32_t *buf, uint32_t n) const {
    const uint32_t limit = n < 64u ? n : 64u;
    for (uint32_t offset = 0; offset < limit; ++offset) {
      if (looks_like_pm4(buf + offset, n - offset))
        return offset;
    }
    return UINT32_MAX;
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

      uint32_t start_index = 0;
      if (root) {
        root = false;
        if (!looks_like_pm4(buf.data(), size_dwords)) {
          const uint32_t offset =
              find_pm4_start(buf.data(), size_dwords);
          if (offset == UINT32_MAX) {
            ++out_.roots_rejected;
            return;
          }
          start_index = offset;
          out_.dwords_walked += offset;
          ++out_.roots_resynced;
        }
        out_.valid_pm4 = true;
        ++out_.roots_ok;
      }

      uint64_t chain_va = 0;
      uint32_t chain_size = 0;
      uint32_t i = start_index;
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
            } else if (reg == kRegScreenScissorTl) {
              state.sc_tl_x = detail::sext16(val);
              state.sc_tl_y = detail::sext16(val >> 16);
              state.have_scissor_tl = true;
            } else if (reg == kRegScreenScissorBr) {
              state.sc_br_x = detail::sext16(val);
              state.sc_br_y = detail::sext16(val >> 16);
              state.have_scissor_br = true;
            } else if (reg == kRegCbColor0Info) {
              state.color_info = val;
              state.have_color_info = true;
            } else if (reg == kRegDbZInfo) {
              state.db_z_info = val;
              state.have_db_z_info = true;
              ++out_.db_z_writes;
            } else if (reg == kRegDbDepthSize) {
              state.db_depth_size = val;
              state.have_db_depth_size = true;
              ++out_.db_depth_size_writes;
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
          out_.last_draw_db_z_info =
              state.have_db_z_info ? state.db_z_info : 0;
          out_.last_draw_db_depth_size =
              state.have_db_depth_size ? state.db_depth_size : 0;
          uint16_t sc_w = 0, sc_h = 0;
          const bool have_scissor = scissor_extent(state, &sc_w, &sc_h);
          if (have_scissor)
            ++out_.scissor_draws;

          uint16_t vp_w = 0, vp_h = 0;
          bool have_vport = false;
          if (state.have_vp_x && state.have_vp_y) {
            vp_w = detail::scale_to_extent(state.vp_x_bits);
            vp_h = detail::scale_to_extent(state.vp_y_bits);
            have_vport = vp_w != 0 && vp_h != 0;
          }
          if (have_vport)
            ++out_.vport_draws;

          uint16_t depth_w = 0, depth_h = 0;
          if (depth_extent(state, &depth_w, &depth_h))
            ++out_.depth_draws;

          if (state.have_color_info)
            out_.color_state_seen = true;
          const bool color = color_target_active(state);
          if (color)
            ++out_.color_draws;

          if (have_scissor)
            record_vote(sc_w, sc_h, /*src=*/1, state, color);
          if (have_vport)
            record_vote(vp_w, vp_h, /*src=*/2, state, color);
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

/* ---- scene-pass selection ---------------------------------------------- */

/* Why a vote was accepted or rejected. Kept small and printable so the first
 * few hardware scans can log the exact reason a candidate (for example a
 * 256x256 offscreen pass) did or did not win. */
enum CandidateStatus : uint8_t {
  kCandidateAccept = 0,
  kCandidateNoCandidate,
  kCandidateZeroExtent,
  kCandidateNoDepth,
  kCandidateDepthMismatch,
  kCandidateNoColor,
  kCandidateTooSmall,
  kCandidateTooLarge,
  kCandidateOddAspect,
};

inline const char *candidate_status_name(CandidateStatus status) {
  switch (status) {
  case kCandidateAccept:
    return "ok";
  case kCandidateNoCandidate:
    return "none";
  case kCandidateZeroExtent:
    return "zero";
  case kCandidateNoDepth:
    return "no-depth";
  case kCandidateDepthMismatch:
    return "depth";
  case kCandidateNoColor:
    return "no-color";
  case kCandidateTooSmall:
    return "small";
  case kCandidateTooLarge:
    return "large";
  case kCandidateOddAspect:
    return "aspect";
  }
  return "?";
}

struct ScanSelection {
  bool found = false;
  uint16_t w = 0;
  uint16_t h = 0;
  uint16_t depth_w = 0;
  uint16_t depth_h = 0;
  uint32_t votes = 0;
  uint8_t src = 0;
  bool color = false;
  CandidateStatus status = kCandidateNoCandidate;
};

/* Relative aspect comparison: |w/ref_w - h/ref_h| <= tolerance_percent. */
inline bool aspect_matches(uint32_t w, uint32_t h, uint32_t ref_w,
                           uint32_t ref_h, uint32_t tolerance_percent = 6) {
  if (ref_w == 0 || ref_h == 0)
    return false;
  const int64_t a = static_cast<int64_t>(w) * ref_h;
  const int64_t b = static_cast<int64_t>(h) * ref_w;
  const int64_t d = a > b ? a - b : b - a;
  return d * 100 <= b * tolerance_percent;
}

/* Evaluate one vote without changing selection state. The rules are ordered so
 * the first failing rule is the most specific explanation:
 *
 *  - the draw must have had an active depth surface whose 8-pixel-tiled extent
 *    matches the vote (0..7 pixels of padding);
 *  - if the command stream exposed color-target state at all, the draw must
 *    also have had a valid CB_COLOR0 target, which rejects depth-only shadow
 *    passes;
 *  - both axes must be at least 320x180 and at least 1/4 of the output mode;
 *  - a candidate may not exceed the output mode;
 *  - a nonstandard aspect is only accepted when at least one axis is at least
 *    half the output extent. This keeps a large square or 4:3 scene while
 *    rejecting small square shadow/reflection targets. */
inline CandidateStatus evaluate_vote(const VoteEntry &vote,
                                     const ScanResult &res, uint32_t out_w,
                                     uint32_t out_h) {
  if (vote.w == 0 || vote.h == 0)
    return kCandidateZeroExtent;

  if (vote.depth_w == 0 || vote.depth_h == 0)
    return kCandidateNoDepth;
  if (vote.depth_w < vote.w || vote.depth_h < vote.h)
    return kCandidateDepthMismatch;
  const uint32_t pad_w =
      static_cast<uint32_t>(vote.depth_w) - static_cast<uint32_t>(vote.w);
  const uint32_t pad_h =
      static_cast<uint32_t>(vote.depth_h) - static_cast<uint32_t>(vote.h);
  /* The depth surface may be aligned up beyond the drawable extent (for
   * example 1920x1080 drawn into a 2048x1152 depth allocation). Accept at most
   * one 256-pixel alignment step per axis, and keep the depth target's aspect
   * close to the drawable extent so an unrelated shared depth buffer cannot
   * validate a much smaller pass. */
  if (pad_w > kDepthAlignmentSlack || pad_h > kDepthAlignmentSlack ||
      !aspect_matches(vote.depth_w, vote.depth_h, vote.w, vote.h,
                      /*tolerance_percent=*/10))
    return kCandidateDepthMismatch;

  if (res.color_state_seen && !vote.color)
    return kCandidateNoColor;

  const bool have_output = out_w >= 320 && out_h >= 180;
  const uint32_t ref_w = have_output ? out_w : 1280u;
  const uint32_t ref_h = have_output ? out_h : 720u;

  if (vote.w < 320 || vote.h < 180)
    return kCandidateTooSmall;
  if (static_cast<uint32_t>(vote.w) * 4u < ref_w ||
      static_cast<uint32_t>(vote.h) * 4u < ref_h)
    return kCandidateTooSmall;

  if (have_output && (static_cast<uint32_t>(vote.w) > out_w + 8u ||
                      static_cast<uint32_t>(vote.h) > out_h + 8u))
    return kCandidateTooLarge;

  if (!aspect_matches(vote.w, vote.h, ref_w, ref_h) &&
      static_cast<uint32_t>(vote.w) * 2u < ref_w &&
      static_cast<uint32_t>(vote.h) * 2u < ref_h)
    return kCandidateOddAspect;

  return kCandidateAccept;
}

inline uint32_t vote_area(const VoteEntry &vote) {
  return static_cast<uint32_t>(vote.w) * vote.h;
}

/* Choose the scene pass: among all votes that pass evaluate_vote(), prefer the
 * largest extent, then the highest vote count, then a screen-scissor vote over
 * a viewport vote. Draw count alone can never win: a 321-draw shadow pass loses
 * to a larger plausible scene pass. */
inline bool select_scene_mode(const ScanResult &res, uint32_t out_w,
                              uint32_t out_h, ScanSelection *selection) {
  if (!selection)
    return false;
  *selection = ScanSelection{};

  const VoteEntry *best = nullptr;
  for (const VoteEntry &vote : res.votes) {
    if (evaluate_vote(vote, res, out_w, out_h) != kCandidateAccept)
      continue;
    if (!best) {
      best = &vote;
      continue;
    }
    const uint32_t area = vote_area(vote);
    const uint32_t best_area = vote_area(*best);
    if (area > best_area ||
        (area == best_area && vote.count > best->count) ||
        (area == best_area && vote.count == best->count &&
         vote.src < best->src))
      best = &vote;
  }

  if (!best) {
    if (!res.votes.empty()) {
      /* Keep the highest-voted candidate's details visible so diagnostics can
       * explain why the scan it would have won was rejected. */
      const VoteEntry &top = res.votes.front();
      selection->w = top.w;
      selection->h = top.h;
      selection->depth_w = top.depth_w;
      selection->depth_h = top.depth_h;
      selection->votes = top.count;
      selection->src = top.src;
      selection->color = top.color;
      selection->status = evaluate_vote(top, res, out_w, out_h);
    }
    return false;
  }

  selection->found = true;
  selection->w = best->w;
  selection->h = best->h;
  selection->depth_w = best->depth_w;
  selection->depth_h = best->depth_h;
  selection->votes = best->count;
  selection->src = best->src;
  selection->color = best->color;
  selection->status = kCandidateAccept;
  return true;
}

/* Confirmed-candidate window. A per-scan selection must be seen in at least
 * `min_hits` scans within `span_ns` before it is published, which keeps a
 * one-frame offscreen pass from becoming RENDER. The largest confirmed
 * candidate wins; when a game permanently changes resolution the old entry
 * expires after the span and the new one takes over. Bounded to kMax entries. */
struct SceneCandidate {
  uint16_t w = 0;
  uint16_t h = 0;
  uint32_t hits = 0;
  uint64_t last_ns = 0;
};

class SceneWindow {
public:
  static constexpr size_t kMax = 8;

  explicit SceneWindow(uint64_t span_ns = 8ULL * 1000000000ULL,
                       uint32_t min_hits = 2)
      : span_ns_(span_ns), min_hits_(min_hits ? min_hits : 1u) {}

  void clear() { n_ = 0; }
  size_t size() const { return n_; }
  const SceneCandidate &at(size_t index) const { return c_[index]; }

  void add(const ScanSelection &selection, uint64_t now_ns) {
    if (!selection.found || selection.w == 0 || selection.h == 0)
      return;
    expire(now_ns);
    for (size_t i = 0; i < n_; ++i) {
      if (c_[i].w == selection.w && c_[i].h == selection.h) {
        ++c_[i].hits;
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
    c_[slot] = SceneCandidate{selection.w, selection.h, 1u, now_ns};
  }

  bool pick(uint64_t now_ns, uint16_t *w, uint16_t *h) const {
    if (!w || !h)
      return false;
    const SceneCandidate *best = nullptr;
    for (size_t i = 0; i < n_; ++i) {
      const SceneCandidate &candidate = c_[i];
      if (candidate.hits < min_hits_ ||
          candidate.last_ns + span_ns_ < now_ns)
        continue;
      if (!best ||
          static_cast<uint32_t>(candidate.w) * candidate.h >
              static_cast<uint32_t>(best->w) * best->h ||
          (candidate.w == best->w && candidate.h == best->h &&
           candidate.hits > best->hits))
        best = &candidate;
    }
    if (!best)
      return false;
    *w = best->w;
    *h = best->h;
    return true;
  }

private:
  void expire(uint64_t now_ns) {
    size_t kept = 0;
    for (size_t i = 0; i < n_; ++i)
      if (c_[i].last_ns + span_ns_ >= now_ns)
        c_[kept++] = c_[i];
    n_ = kept;
  }

  uint64_t span_ns_;
  uint32_t min_hits_;
  SceneCandidate c_[kMax]{};
  size_t n_ = 0;
};

/* Compatibility wrapper used by the existing tests and callers: select with no
 * known output mode (16:9 reference) and require the depth match. */
inline bool pick_depth_mode(const ScanResult &res, uint16_t *w, uint16_t *h) {
  if (!w || !h || res.votes.empty())
    return false;
  ScanSelection selection{};
  if (!select_scene_mode(res, 0, 0, &selection) || !selection.found)
    return false;
  *w = selection.w;
  *h = selection.h;
  return true;
}

} // namespace prefbar::pm4

} // extern "C++"
#endif
