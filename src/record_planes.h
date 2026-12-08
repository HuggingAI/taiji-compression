#pragma once

#include "sorted_column.h"

#include <cmath>

namespace taiji::planes {
using column::Bytes;
using column::View;
constexpr unsigned max_width = 128;

inline unsigned record_width(View raw) {
  constexpr unsigned window = 2048;
  if (raw.size() < window + max_width) return 0;
  std::array<unsigned, max_width + 1> hits{};
  unsigned sum = 0;
  for (unsigned stride = 1; stride <= max_width; ++stride) {
    for (unsigned sample = 0; sample < 4; ++sample) {
      const size_t begin = max_width + (raw.size() - window - max_width) * (2 * sample + 1) / 8;
      for (size_t i = begin; i < begin + window; ++i) hits[stride] += raw[i] == raw[i-stride];
    }
    sum += hits[stride];
  }
  const unsigned best = *std::max_element(hits.begin(), hits.end());
  if (best < window / 8 || best * max_width * 10 <= sum * 12) return 0;
  for (unsigned stride = 1; stride <= max_width; ++stride)
    if (hits[stride] * 100 >= best * 94) return stride > 1 ? stride : 0;
  return 0;
}

inline uint8_t residual(unsigned mode, uint8_t value, uint8_t last, uint8_t older) {
  if (mode == 1) return value - last;
  if (mode == 2) return value ^ last;
  if (mode == 3) return value - 2 * last + older;
  return value;
}

inline Bytes choose_modes(View raw, unsigned width) {
  using Histogram = std::array<uint32_t, 256>;
  Bytes modes(width, 0);
  for (unsigned lane = 0; lane < width; ++lane) {
    std::array<Histogram, 4> counts{};
    uint8_t last = 0, older = 0;
    for (size_t i = lane; i < raw.size(); i += width) {
      for (unsigned mode = 0; mode < 4; ++mode) ++counts[mode][residual(mode, raw[i], last, older)];
      older = last;
      last = raw[i];
    }
    double best = 0;
    for (unsigned mode = 0; mode < 4; ++mode) {
      double score = 0;
      for (uint32_t n : counts[mode]) if (n) score += n * std::log2(n);
      if (score > best) { best = score; modes[lane] = mode; }
    }
  }
  return modes;
}

template<bool decode>
Bytes transform(View input, View modes) {
  Bytes output(input.size());
  size_t cursor = 0;
  for (size_t lane = 0; lane < modes.size(); ++lane) {
    const unsigned mode = modes[lane];
    if (mode > 3) throw std::runtime_error("invalid field predictor");
    uint8_t last = 0, older = 0;
    for (size_t pos = lane; pos < input.size(); pos += modes.size(), ++cursor) {
      uint8_t value;
      if constexpr (decode) {
        const auto error = input[cursor];
        value = mode == 2 ? error ^ last : error - residual(mode, 0, last, older);
        output[pos] = value;
      } else {
        value = input[pos];
        output[cursor] = residual(mode, value, last, older);
      }
      older = last;
      last = value;
    }
  }
  return output;
}
}  // namespace taiji::planes
