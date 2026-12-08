#pragma once

#include "rank_mixer.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <numeric>
#include <optional>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>
#include <zlib.h>

namespace taiji::column {
using Bytes = std::vector<uint8_t>;
using View = std::span<const uint8_t>;
constexpr uint32_t limit = 32U << 20;

inline void put_word(Bytes& out, uint32_t value) {
  for (int s = 24; s >= 0; s -= 8) out.push_back(value >> s);
}

inline uint32_t word(View bytes) {
  return (uint32_t{bytes[0]} << 24) | (uint32_t{bytes[1]} << 16) | (uint32_t{bytes[2]} << 8) | bytes[3];
}

inline std::pair<Bytes, uint32_t> sort_rotations(View data) {
  const uint32_t n = data.size();
  std::vector<uint32_t> order(n), group(n), scratch(n), counts(std::max(n, 256U));
  for (auto c : data) ++counts[c];
  for (unsigned i = 1; i < 256; ++i) counts[i] += counts[i - 1];
  for (uint32_t i = n; i--;) order[--counts[data[i]]] = i;
  uint32_t groups = 1;
  for (uint32_t i = 1; i < n; ++i) {
    groups += data[order[i]] != data[order[i-1]];
    group[order[i]] = groups - 1;
  }
  for (uint32_t length = 1; length < n && groups < n; length *= 2) {
    std::fill_n(counts.begin(), groups, 0);
    for (uint32_t i = 0; i < n; ++i) {
      const uint32_t j = order[i];
      scratch[i] = j < length ? j + n - length : j - length;
      ++counts[group[scratch[i]]];
    }
    for (uint32_t i = 1; i < groups; ++i) counts[i] += counts[i-1];
    for (uint32_t i = n; i--;) order[--counts[group[scratch[i]]]] = scratch[i];
    const auto next = [=](uint32_t pos) { return pos + length < n ? pos + length : pos + length - n; };
    groups = 1;
    scratch[order[0]] = 0;
    for (uint32_t i = 1; i < n; ++i) {
      const auto a = order[i-1], b = order[i];
      groups += group[a] != group[b] || group[next(a)] != group[next(b)];
      scratch[b] = groups - 1;
    }
    group.swap(scratch);
  }
  Bytes column(n);
  uint32_t primary = 0;
  for (uint32_t i = 0; i < n; ++i) {
    const uint32_t start = order[i];
    if (!start) primary = i;
    column[i] = data[start ? start - 1 : n - 1];
  }
  return {std::move(column), primary};
}

inline Bytes unsort(View column, uint32_t row) {
  std::array<uint32_t, 256> first{};
  for (auto c : column) ++first[c];
  uint32_t sum = 0;
  for (auto& n : first) { const auto count = n; n = sum; sum += count; }
  std::vector<uint32_t> previous(column.size());
  for (size_t i = 0; i < column.size(); ++i) previous[i] = first[column[i]]++;
  Bytes plain(column.size());
  for (size_t i = plain.size(); i--;) {
    plain[i] = column[row];
    row = previous[row];
  }
  return plain;
}

struct Counts {
  uint16_t ones = 0, n = 0;

  unsigned predict(unsigned prior, unsigned weight) const {
    return (weight * prior + 4096U * ones + (n + weight) / 2) / (n + weight);
  }
  void observe(bool bit) {
    ones += bit;
    if (++n == 256) { ones = (ones + 1) / 2; n /= 2; }
  }
};

struct Branch {
  uint32_t seen = 0, run = 0;
  unsigned probability = 2048;
  bool last = false;
};

struct RecentSymbols {
  std::array<uint8_t, 256> symbols{}, positions{};
  std::array<Counts, 64> total{};
  std::array<std::array<Counts, 64>, 40> context{};
  std::array<std::array<Counts, 64>, 256> after{};
  unsigned previous_width = 0;

  RecentSymbols() {
    std::iota(symbols.begin(), symbols.end(), 0);
    positions = symbols;
  }

  template<class Exchange>
  uint8_t next(uint8_t symbol, uint8_t last, unsigned run, Exchange& exchange, mix::RankMixer* mixer) {
    const unsigned offset = run != 0;
    const unsigned target = unsigned(positions[symbol]) + 1 - offset;
    auto& local = context[previous_width * 5 + std::min<unsigned>(4, std::bit_width(run))];
    if (mixer) mixer->prepare(symbols);
    auto bit = [&](unsigned slot, bool actual, unsigned low, unsigned cut, unsigned high) {
      const auto prior = total[slot].predict(2048, 2);
      const auto p = after[last][slot].predict(local[slot].predict(prior, 16), 24);
      const bool result = mixer ? mixer->rank(slot, run, p, low, cut, high, actual, exchange) : exchange(p, actual);
      total[slot].observe(result);
      local[slot].observe(result);
      after[last][slot].observe(result);
      return result;
    };
    unsigned base = 1, width = 0;
    while (2 * base <= 256 - offset && bit(width, target >= 2 * base, base+offset-1, 2*base+offset-1, 256)) {
      base *= 2;
      ++width;
    }
    unsigned value = base;
    if (base < 256) {
      for (unsigned j = width; j > 0; --j) {
        const unsigned mask = 1U << (j - 1);
        const unsigned low = value + offset - 1;
        if (low >= 256) throw std::runtime_error("invalid symbol rank");
        const unsigned high = std::min(256U, low + 2*mask);
        if (bit(8 + width * (width - 1) / 2 + width - j, target & mask,
                low, std::min(high, low+mask), high)) value |= mask;
      }
    }
    const unsigned rank = value + offset - 1;
    if (rank >= symbols.size()) throw std::runtime_error("invalid symbol rank");
    const uint8_t chosen = symbols[rank];
    for (unsigned i = rank; i > 0; --i) {
      symbols[i] = symbols[i - 1];
      positions[symbols[i]] = i;
    }
    symbols[0] = chosen;
    positions[chosen] = 0;
    previous_width = std::min(width, 7U);
    return chosen;
  }
};

template<bool writing>
class BinaryRange {
  View data;
  Bytes& output;
  uint32_t lo = 0, hi = UINT32_MAX, value = 0;
  size_t read = 0;

public:
  BinaryRange(View bytes, Bytes& out) : data(bytes), output(out) {
    if constexpr (!writing) {
      if (data.size() < 4) throw std::runtime_error("short range payload");
      value = word(data);
      read = 4;
    }
  }

  bool operator()(unsigned p, bool actual) {
    p = std::clamp(p, 1U, 4095U);
    const uint32_t mid = lo + ((uint64_t{hi - lo} * p) >> 12);
    const bool bit = writing ? actual : value <= mid;
    if (bit) hi = mid; else lo = mid + 1;
    while ((lo >> 24) == (hi >> 24)) {
      if constexpr (writing) output.push_back(hi >> 24);
      else {
        if (read == data.size()) throw std::runtime_error("short range payload");
        value = (value << 8) | data[read++];
      }
      lo <<= 8;
      hi = (hi << 8) | 255;
    }
    return bit;
  }

  void finish() {
    if constexpr (writing) put_word(output, lo);
    else if (read != data.size() || value != lo) throw std::runtime_error("invalid range termination");
  }
};

template<bool writing>
Bytes code(View data, uint32_t n, unsigned version) {
  Bytes output;
  if constexpr (!writing) output.reserve(n);
  BinaryRange<writing> exchange(data, output);
  RecentSymbols recent;
  std::optional<mix::RankMixer> mixer;
  if (version >= 4) mixer.emplace(version);
  std::array<Branch, 256> nodes{};
  std::array<Counts, 16> runs{};
  std::array<std::array<Counts, 16>, 256> byte_runs{};
  constexpr unsigned contexts = 6 * 8 * 3;
  std::array<std::array<Counts, contexts>, 8> shared{};
  std::vector<std::array<Counts, contexts>> local(256);
  uint8_t last = 0, alternate = 0;
  unsigned run = 0;
  for (uint32_t i = 0; i < n; ++i) {
    uint8_t c = 0;
    if constexpr (writing) c = data[i];
    if (i) {
      const auto length = std::min<unsigned>(15, std::bit_width(run) - 1);
      auto& prior = runs[length];
      auto& specific = byte_runs[last][length];
      const auto p = specific.predict(prior.predict(2048, 2), 12);
      const bool same = mixer ? mixer->repeat(last, run, p, c == last, exchange) : exchange(p, c == last);
      prior.observe(same);
      specific.observe(same);
      if (same) {
        ++run;
        if (mixer) mixer->push(last);
        if constexpr (!writing) output.push_back(last);
        continue;
      }
    }
    if (version >= 3) {
      last = recent.next(c, last, run, exchange, mixer ? &*mixer : nullptr);
      if (mixer) mixer->push(last);
      run = 1;
      if constexpr (!writing) output.push_back(last);
      continue;
    }
    unsigned node = 1;
    for (unsigned depth = 0; depth < 8; ++depth) {
      auto& branch = nodes[node];
      const bool old = branch.last;
      const unsigned gap = version == 2 ? std::min<unsigned>(5, std::bit_width(i - branch.seen)) : 0;
      const unsigned streak = std::min<unsigned>(7, std::bit_width(branch.run));
      const unsigned alt = (256U + alternate) >> (7-depth);
      const unsigned hint = (alt >> 1) == node && i ? 1 + ((alt & 1) == old) : 0;
      const unsigned ctx = (gap * 8 + streak) * 3 + hint;
      auto& prior = shared[depth][ctx];
      auto& specific = local[node][ctx];
      bool bit;
      if (i && depth == 7 && node == ((256U + last) >> 1)) {
        bit = !(last & 1);
      } else {
        const unsigned p = old ? branch.probability : 4096 - branch.probability;
        const bool repeats = exchange(specific.predict(prior.predict(p, 16), 16),
                                      ((c >> (7-depth)) & 1) == old);
        bit = repeats == old;
      }
      prior.observe(bit == old);
      specific.observe(bit == old);
      branch.probability = (15 * branch.probability + (bit ? 4096 : 0) + 8) / 16;
      branch.last = bit;
      branch.run = bit == old ? branch.run + 1 : 1;
      branch.seen = i + 1;
      node = 2 * node + bit;
    }
    alternate = last;
    last = uint8_t(node - 256);
    run = 1;
    if constexpr (!writing) output.push_back(last);
  }
  exchange.finish();
  return output;
}

inline Bytes packet(View raw, View column, uint32_t primary, uint8_t version) {
  Bytes out{'T','J','B', version};
  put_word(out, raw.size());
  put_word(out, primary);
  put_word(out, crc32(0, raw.data(), raw.size()));
  auto payload = code<true>(column, raw.size(), version);
  out.insert(out.end(), payload.begin(), payload.end());
  return out;
}

inline Bytes restore(View frame) {
  if (frame.size() < 20 || (frame[3] < 1 || frame[3] > 6))
    throw std::runtime_error("invalid sorted column");
  uint32_t n = word(frame.subspan(4)), primary = word(frame.subspan(8));
  if (!n || n > limit || primary >= n) throw std::runtime_error("invalid sorted column length");
  auto raw = unsort(code<false>(frame.subspan(16), n, frame[3]), primary);
  if (crc32(0, raw.data(), raw.size()) != word(frame.subspan(12))) throw std::runtime_error("column checksum mismatch");
  return raw;
}
}  // namespace taiji::column
