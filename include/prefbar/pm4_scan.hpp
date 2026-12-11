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

/* ---- scan results ------------------------------------------------------- */

struct VoteEntry {
  uint16_t w = 0;
  uint16_t h = 0;
  uint32_t count = 0;
  uint8_t src = 0; /* 1 = screen scissor, 2 = viewport scale */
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

  /* dcb_va/size_dwords: the submitted command buffer. */
  void run(uint64_t dcb_va, uint32_t size_dwords) {
    walk(dcb_va, size_dwords, 0, /*root=*/true);
    finish();
  }

private:
  void record_vote(uint16_t w, uint16_t h, uint8_t src) {
    if (w == 0 || h == 0)
      return;
    for (auto &v : out_.votes) {
      if (v.w == w && v.h == h && v.src == src) {
        ++v.count;
        return;
      }
    }
    if (out_.votes.size() < cfg_.max_votes)
      out_.votes.push_back(VoteEntry{w, h, 1u, src});
  }

  /* Reads up to n dwords at va page by page; returns how many were read before
   * the first unreadable page (0 if the first page fails). */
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

  /* Validate that a window of dwords looks like PM4 (a few type-3 headers in a
   * row with sane counts). Used to accept the root buffer and IB targets. */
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

  void walk(uint64_t va, uint32_t size_dwords, uint32_t depth, bool root) {
    if (depth > cfg_.max_ib_depth)
      return;

    /* Register state carries across CHAIN links (same logical buffer). */
    bool have_vp_x = false, have_vp_y = false;
    uint32_t vp_x_bits = 0, vp_y_bits = 0;
    bool have_scissor = false;
    uint16_t sc_w = 0, sc_h = 0;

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
          ++i; /* type-2 filler, or an unexpected dword: resync by 1 */
          ++out_.dwords_walked;
          continue;
        }
        const uint32_t op = type3_opcode(hdr);
        const uint32_t nbody = type3_count(hdr) + 1;
        const uint32_t body = i + 1;
        if (body + nbody > size_dwords)
          break; /* truncated tail */
        out_.dwords_walked += nbody + 1; /* whole packet counts toward the cap */
        ++out_.op_hist[op];

        if (op == kOpSetContextReg && nbody >= 2) {
          const uint32_t base = buf[body] & 0xFFFFu;
          for (uint32_t k = 1; k < nbody; ++k) {
            const uint32_t reg = base + (k - 1);
            const uint32_t val = buf[body + k];
            if (reg == kRegVportXScale) {
              vp_x_bits = val;
              have_vp_x = true;
            } else if (reg == kRegVportYScale) {
              vp_y_bits = val;
              have_vp_y = true;
            } else if (reg == kRegScreenScissorBr) {
              const int32_t brx = static_cast<int32_t>(val & 0xFFFFu);
              const int32_t bry = static_cast<int32_t>((val >> 16) & 0xFFFFu);
              sc_w = detail::clamp_u16(brx);
              sc_h = detail::clamp_u16(bry);
              have_scissor = (sc_w > 0 && sc_h > 0);
            }
          }
          ++out_.reg_writes;
        } else if ((op == kOpIndirectBuffer || op == kOpIndirectBufferConst) &&
                   nbody >= 3) {
          const uint64_t ib_lo = buf[body];
          const uint64_t ib_hi = buf[body + 1] & 0xFFFFu;
          const uint64_t ib_va = (ib_hi << 32) | ib_lo;
          const uint32_t ctrl = buf[body + 2];
          const uint32_t ib_size = ctrl & kIbSizeMask; /* dwords */
          if ((ctrl & kIbChainBit) != 0) {
            /* CHAIN ends this buffer: continue there at the same depth. */
            ++out_.ib_chains;
            chain_va = ib_va;
            chain_size = ib_size;
            break;
          }
          ++out_.ib_follows;
          walk(ib_va, ib_size, depth + 1, /*root=*/false);
        } else if (is_draw_opcode(op)) {
          ++out_.draws;
          if (have_scissor)
            record_vote(sc_w, sc_h, /*src=*/1);
          if (have_vp_x && have_vp_y) {
            const uint16_t w = detail::scale_to_extent(vp_x_bits);
            const uint16_t h = detail::scale_to_extent(vp_y_bits);
            record_vote(w, h, /*src=*/2);
          }
        }

        i = body + nbody;
      }
      if (chain_va == va)
        return; /* self-chain: nothing new to read */
      va = chain_va;
      size_dwords = chain_size;
    }
  }

  void finish() {
    /* stable sort by descending vote count (small N, insertion sort). */
    auto &v = out_.votes;
    for (size_t a = 1; a < v.size(); ++a) {
      VoteEntry key = v[a];
      size_t b = a;
      while (b > 0 && v[b - 1].count < key.count) {
        v[b] = v[b - 1];
        --b;
      }
      v[b] = key;
    }
  }

  const ScanConfig &cfg_;
  ScanResult &out_;
  Reader read_;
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
  if (res.votes.empty())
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

} // namespace prefbar::pm4

} // extern "C++"
#endif
