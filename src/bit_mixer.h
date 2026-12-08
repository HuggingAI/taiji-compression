#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <numeric>

namespace taiji::mix {
struct LogOdds {
  static constexpr int LIMIT = 768;
  std::array<int, 4096> stretch{};
  std::array<unsigned, 2 * LIMIT + 1> squash{};

  LogOdds() {
    std::array<int, 4096> logs{};
    for (unsigned i = 1; i < logs.size(); ++i) {
      const unsigned exponent = std::bit_width(i) - 1;
      uint64_t x = uint64_t(i) << (30 - exponent);
      int log = 64 * exponent;
      for (unsigned step = 32; step; step /= 2) {
        x = (x*x) >> 30;
        if (x >= (2ULL << 30)) { x >>= 1; log += step; }
      }
      logs[i] = log;
    }
    for (unsigned p = 1; p < 4096; ++p) stretch[p] = logs[p] - logs[4096-p];
    stretch[0] = -LIMIT;
    for (int s = -LIMIT; s <= LIMIT; ++s) {
      auto it = std::lower_bound(stretch.begin()+1, stretch.end(), s);
      unsigned p = std::clamp<unsigned>(it - stretch.begin(), 1, 4095);
      // Use the midpoint of a quantized probability interval, including the neutral one.
      if (stretch[p] == s) {
        auto end = std::upper_bound(it, stretch.end(), s);
        p = (p + unsigned(end-stretch.begin())-1) / 2;
      }
      squash[s+LIMIT] = p;
    }
  }
};

template<size_t N>
struct Weights {
  using Features = std::array<int, N>;
  Features values;
  int bias = 0;

  int predict(const Features& features) const {
    return bias + std::inner_product(values.begin(), values.end(), features.begin(), 0) / 256;
  }

  void observe(const Features& features, int error) {
    bias = std::clamp(bias + error / 1024, -384, 384);
    for (size_t j = 0; j < N; ++j) {
      const int gradient = error * features[j];
      const int step = (gradient + (gradient >= 0 ? 65536 : -65536)) / 131072;
      values[j] = std::clamp(values[j] + step, -512, 2048);
    }
  }
};

}  // namespace taiji::mix
